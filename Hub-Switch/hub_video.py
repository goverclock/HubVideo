# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Serve the local Hub video library over a private LAN for the Switch client."""
from __future__ import annotations

import argparse
import hmac
import html
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import Path
import re
import stat
from urllib.parse import quote, unquote, urlsplit


def is_link(path: Path) -> bool:
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    )


def parse_range(value: str, size: int) -> tuple[int, int]:
    match = re.fullmatch(r"bytes=(\d{0,20})-(\d{0,20})", value)
    if not match or not any(match.groups()) or size == 0:
        raise ValueError("Invalid range")
    first, last = match.groups()
    if not first:
        length = int(last)
        if length == 0:
            raise ValueError("Empty suffix")
        return max(0, size - length), size - 1
    start = int(first)
    end = min(size - 1, int(last)) if last else size - 1
    if start > end:
        raise ValueError("Out of bounds")
    return start, end


class Library:
    def __init__(self, directory: Path, token: str, prefix: str = "") -> None:
        directory = directory.absolute()
        if not directory.is_dir() or is_link(directory):
            raise ValueError("The library must be a real directory")
        self.root = directory.resolve(strict=True)
        if not re.fullmatch(r"[A-Za-z0-9_-]{32,96}", token):
            raise ValueError("Invalid library key")
        if prefix and not re.fullmatch(r"[a-z0-9-]{1,32}", prefix):
            raise ValueError("Invalid library URL prefix")
        self.token = token
        self.prefix = prefix
        self.href = "/" + "/".join(filter(None, (prefix, token))) + "/"

    def resolve_request(self, path: str) -> Path:
        segments = path.strip("/").split("/")
        if self.prefix:
            if len(segments) < 2 or segments[0] != self.prefix:
                raise FileNotFoundError
            segments = segments[1:]
        if not hmac.compare_digest(segments[0].encode(), self.token.encode()):
            raise FileNotFoundError
        target = self.root
        for segment in segments[1:]:
            part = unquote(segment, errors="strict")
            if not part or part.startswith(".") or part.endswith((" ", ".")) or any(
                ch in part for ch in '/\\:\0'
            ):
                raise FileNotFoundError
            target = target / part
            if is_link(target) or not target.resolve(strict=True).is_relative_to(self.root):
                raise FileNotFoundError
        if target.is_file() and target.suffix.lower() != ".mp4":
            raise FileNotFoundError
        if not (target.is_file() or target.is_dir()):
            raise FileNotFoundError
        return target

    def directory_html(self, directory: Path) -> bytes:
        rows = []
        for file in directory.resolve(strict=True).iterdir():
            if file.name.startswith(".") or is_link(file):
                continue
            if file.is_dir():
                suffix = "/"
            elif file.is_file() and file.suffix.lower() == ".mp4":
                suffix = ""
            else:
                continue
            # NXMP prefixes the server address and a slash to the href.
            relative = file.relative_to(self.root).parts
            link = self.href + "/".join(quote(part, safe="") for part in relative) + suffix
            label = html.escape(file.name) + suffix
            rows.append((suffix == "", file.name.casefold(), f'<a href="{link}">{label}</a>'))
        return ("<!doctype html><meta charset=utf-8><title>Hub</title><pre>\n"
                + "\n".join(line for _, _, line in sorted(rows)) + "\n</pre>").encode("utf-8")


class HubHTTPServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address, library: Library, allowed_network):
        self.library = library
        self.allowed_network = allowed_network
        super().__init__(address, Handler)

    def verify_request(self, request, client_address):
        return ipaddress.ip_address(client_address[0]) in self.allowed_network


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        self.request.settimeout(15)
        super().setup()

    def log_message(self, fmt, *args):
        # Request paths include the library key.
        return

    def do_GET(self):
        self.serve(head_only=False)

    def do_HEAD(self):
        self.serve(head_only=True)

    def response(self, status, length, kind):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(length))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")

    def serve(self, head_only):
        try:
            url = urlsplit(self.path)
            if url.scheme or url.netloc or url.query or url.fragment:
                raise FileNotFoundError
            path = self.server.library.resolve_request(url.path)
            if path.is_dir():
                body = self.server.library.directory_html(path)
                self.response(HTTPStatus.OK, len(body), "text/html; charset=utf-8")
                self.end_headers()
                if not head_only:
                    self.wfile.write(body)
            else:
                with path.open("rb") as source:
                    self.serve_file(source, head_only)
        except (FileNotFoundError, PermissionError, UnicodeError, ValueError):
            self.send_error(HTTPStatus.NOT_FOUND)
        except (BrokenPipeError, ConnectionResetError, TimeoutError):
            self.close_connection = True

    def serve_file(self, source, head_only):
        size = os.fstat(source.fileno()).st_size
        status = HTTPStatus.OK
        start, end = 0, size - 1
        raw_range = self.headers.get("Range")
        if raw_range:
            try:
                start, end = parse_range(raw_range, size)
            except ValueError:
                self.response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE, 0, "video/mp4")
                self.send_header("Content-Range", f"bytes */{size}")
                self.end_headers()
                return
            status = HTTPStatus.PARTIAL_CONTENT
        remaining = end - start + 1
        self.response(status, remaining, "video/mp4")
        self.send_header("Accept-Ranges", "bytes")
        if raw_range:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.end_headers()
        if head_only:
            return
        source.seek(start)
        while remaining:
            block = source.read(min(remaining, 256 * 1024))
            if not block:
                self.close_connection = True
                break
            self.wfile.write(block)
            remaining -= len(block)


def private_network(bind: str, subnet: str):
    network = ipaddress.IPv4Network(subnet)
    address = ipaddress.IPv4Address(bind)
    rfc1918 = tuple(map(ipaddress.IPv4Network, ["10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"]))
    if address.is_loopback and network.subnet_of(ipaddress.IPv4Network("127.0.0.0/8")):
        return network
    if address not in network or not any(network.subnet_of(block) for block in rfc1918):
        raise ValueError("Bind to a private IPv4 address on your LAN")
    return network


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True)
    args = parser.parse_args()
    cfg = json.loads(args.config.read_text(encoding="utf-8"))
    bind, port = cfg["bind"], cfg["port"]
    library = Library(Path(cfg["library"]), cfg["token"], cfg.get("prefix", ""))
    network = private_network(bind, cfg["subnet"])
    with HubHTTPServer((bind, port), library, network) as server:
        print(f"HubVideo listening on {bind}:{port}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
