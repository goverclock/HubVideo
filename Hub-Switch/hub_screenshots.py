# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Paired local receiver for HubVideo screenshots and original album clips."""
import argparse
import hmac
import io
import json
import os
import re
import socket
import stat
import tempfile
import threading
from http.server import BaseHTTPRequestHandler
from ipaddress import IPv4Address, IPv4Network
from pathlib import Path
from urllib.parse import urlsplit, parse_qs

from PIL import Image
from hub_hotspot import HOST, HotspotServer, provision

PORT = 17833
LAN = tuple(map(IPv4Network, ("192.168.0.0/16", "172.16.0.0/12", "10.0.0.0/8", "127.0.0.0/8")))
GAME = re.compile(r"\[([0-9A-F]{16})\]$")
PAGE = r"[0-9]{8}-[0-9]{6}-[0-9]{3}-[01](?:\.jpg|(?:-extra)?\.mp4)"
PART = re.compile(r"\.hub-upload-(" + PAGE + r"\.[0-9]+\.part)")
CHUNK = 1024 * 1024
ROUTE = re.compile(r"/shots/([0-9A-F]{16})/(" + PAGE + ")")


def local(ip):
    return any(IPv4Address(ip) in subnet for subnet in LAN)


def ordinary(path, directory):
    info = path.lstat()
    return (not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and (stat.S_ISDIR if directory else stat.S_ISREG)(info.st_mode))


class Album:
    def __init__(self, library):
        self.root = library.resolve(strict=True) / "SwitchGallery"
        self.lock = threading.Lock()
        self.root.mkdir(exist_ok=True)
        self.games()

    def games(self):
        if not ordinary(self.root, True):
            raise ValueError("Invalid screenshot directory")
        return {m[1]: p for p in self.root.iterdir() if (m := GAME.search(p.name)) and ordinary(p, True)}

    def manifest(self):
        with self.lock:
            result = {}
            for game, folder in self.games().items():
                for p in folder.iterdir():
                    part = PART.fullmatch(p.name)
                    if (part or re.fullmatch(PAGE, p.name)) and ordinary(p, False):
                        result[game + "/" + (part[1] if part else p.name)] = p.stat().st_size
            return result

    def destination(self, game, filename, title):
        if not re.fullmatch("[0-9A-F]{16}", game) or not re.fullmatch(PAGE, filename):
            raise ValueError()
        folder = self.games().get(game)
        if not folder:
            label = re.sub(r'[\x00-\x1f<>:"/\\|?*]', " ", title).strip(" .")[:55].strip(" .")
            folder = self.root / ((label + " " if label else "") + "[" + game + "]")
            folder.mkdir()
        if not ordinary(folder, True):
            raise ValueError()
        return folder / filename

    def movie(self, game, filename, title, data, offset, size):
        if (not filename.endswith(".mp4") or not 0 <= offset < size <= 4 * 1024**3
                or offset % CHUNK or len(data) != min(CHUNK, size - offset)
                or (offset == 0 and (len(data) < 12 or data[4:8] != b"ftyp"))):
            raise ValueError()
        with self.lock:
            target = self.destination(game, filename, title)
            if target.exists():
                return False
            part = target.with_name(f".hub-upload-{filename}.{size}.part")
            if part.exists():
                if not ordinary(part, False) or part.stat().st_nlink != 1:
                    raise ValueError()
                present = part.stat().st_size
                if present == size:
                    self.publish(part, target)
                    return offset + len(data) == size
                if present // CHUNK * CHUNK != offset:
                    return False
                mode = "r+b"
            else:
                if offset:
                    return False
                mode = "xb"
            with part.open(mode) as f:
                f.seek(offset)
                f.write(data)
                f.truncate()
            if offset + len(data) == size:
                self.publish(part, target)
            return True

    @staticmethod
    def publish(temp, target):
        if os.name == "nt":
            temp.rename(target)
        else:
            os.link(temp, target)
            temp.unlink()

    def save(self, game, filename, title, data):
        if not filename.endswith(".jpg") or not data.startswith(b"\xff\xd8"):
            raise ValueError()
        with Image.open(io.BytesIO(data), formats=["JPEG"]) as picture:
            if picture.width > 4096 or picture.height > 4096:
                raise ValueError()
            picture.load()
        with self.lock:
            target = self.destination(game, filename, title)
            if target.exists():
                return ordinary(target, False) and target.stat().st_size == len(data) and target.read_bytes() == data
            with tempfile.NamedTemporaryFile(dir=target.parent, prefix=".hub-upload-", suffix=".part", delete=False) as f:
                temp = Path(f.name)
            try:
                temp.write_bytes(data)
                self.publish(temp, target)
            finally:
                temp.unlink(missing_ok=True)
            return True


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, result):
        body = json.dumps(result).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def serve(self):
        if not hmac.compare_digest(self.headers.get("Authorization", "").encode(), self.server.authorization):
            return self.send_error(401)
        try:
            if self.command == "GET" and self.path == "/shots":
                return self.reply({"files": self.server.album.manifest()})
            url = urlsplit(self.path)
            match = ROUTE.fullmatch(url.path)
            if not match or self.command != "POST":
                return self.send_error(404)
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 8 * 1024 * 1024 or self.headers.get("Transfer-Encoding"):
                return self.send_error(413)
            args = parse_qs(url.query, errors="strict", max_num_fields=3)
            title = args.get("name", [""])[0]
            data = self.rfile.read(length)
            if len(data) != length:
                return self.send_error(400)
            if match[2].endswith(".mp4"):
                saved = self.server.album.movie(match[1], match[2], title, data,
                                                int(args.get("offset", ["-1"])[0]), int(args.get("size", ["0"])[0]))
            else:
                saved = self.server.album.save(match[1], match[2], title, data)
            self.reply({"saved": saved})
        except (ValueError, Image.DecompressionBombError, SyntaxError):
            self.send_error(400)
        except OSError:
            self.send_error(503)

    do_GET = do_POST = serve


class Receiver(HotspotServer):
    allow_reuse_address = False

    def verify_request(self, request, address):
        return local(address[0])


def discover(udp):
    while True:
        try:
            data, addr = udp.recvfrom(64)
            if local(addr[0]) and data == b"HubVideo/album/1?":
                udp.sendto(b"HubVideo/album/1!", addr)
        except ConnectionResetError:
            continue


def serve_album(library, state):
    tls, token = provision(state, HOST)
    with Receiver(("", PORT), Handler) as server, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        server.tls = tls
        server.authorization = ("Bearer " + token).encode()
        server.album = Album(library)
        udp.bind(("", PORT))
        threading.Thread(target=discover, args=(udp,), daemon=True).start()
        server.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--state", type=Path, required=True)
    args = parser.parse_args()
    serve_album(args.library, args.state)
