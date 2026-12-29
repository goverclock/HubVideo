# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Read-only HTTPS access to the Hub library over Windows Mobile Hotspot."""
import argparse
from datetime import datetime, timezone
import errno
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from ipaddress import IPv4Address, IPv4Network
import json
import os
from pathlib import Path
import re
import secrets
import ssl
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit


HOST = "192.168.137.1"
PORT = 17832
SUBNET = IPv4Network("192.168.137.0/24")


def provision(directory, host):
    pairing = directory / "switch"
    pairing.mkdir(parents=True, exist_ok=True)
    settings = pairing / "hotspot.json"
    cert = pairing / "hotspot-ca.pem"
    key = directory / "hotspot-private.pem"
    if not any(path.exists() for path in (settings, cert, key)):
        from cryptography import x509
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec

        private = ec.generate_private_key(ec.SECP256R1())
        name = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, "HubVideo Hotspot")])
        certificate = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
                       .public_key(private.public_key()).serial_number(x509.random_serial_number())
                       .not_valid_before(datetime(2020, 1, 1, tzinfo=timezone.utc))
                       .not_valid_after(datetime(2040, 1, 1, tzinfo=timezone.utc))
                       .add_extension(x509.SubjectAlternativeName([x509.IPAddress(IPv4Address(host))]), False)
                       .add_extension(x509.BasicConstraints(ca=True, path_length=0), True)
                       .sign(private, hashes.SHA256()))
        key.write_bytes(private.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                              serialization.NoEncryption()))
        cert.write_bytes(certificate.public_bytes(serialization.Encoding.PEM))
        settings.write_text(json.dumps({"api_key": secrets.token_urlsafe(32)}), encoding="utf-8")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(cert, key)
    return tls, json.loads(settings.read_text(encoding="utf-8"))["api_key"]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        self.request.settimeout(15)
        super().setup()

    def log_message(self, *args):
        pass

    def do_GET(self):
        self.serve(True)

    def do_HEAD(self):
        self.serve(False)

    def send_json(self, value, body):
        data = json.dumps(value, ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        if body:
            self.wfile.write(data)

    def serve(self, body):
        server = self.server
        if not hmac.compare_digest(self.headers.get("Authorization", "").encode(),
                                   server.authorization):
            self.send_error(401)
            return
        try:
            url = urlsplit(self.path)
            if url.path == "/videos":
                self.send_json(server.library.catalog(), body)
                return
            if url.path == "/files":
                path = parse_qs(url.query).get("path", [""])[0]
                self.send_json(server.files.listing(path), body)
                return
            if url.path == "/files/content":
                paths = parse_qs(url.query, errors="strict").get("path", [])
                if len(paths) != 1:
                    self.send_error(400)
                    return
                file = server.files.path(paths[0])
                if file.suffix.lower() in {".jpg", ".jpeg", ".png", ".webp", ".gif", ".bmp"} and file.is_file():
                    with file.open("rb") as stream:
                        server.shared_module.stream_file(self, stream, "application/octet-stream")
                    return
            match = re.fullmatch(r"/videos/([0-9a-f]{64})/content", url.path)
            entry = server.library.entries.get(match[1]) if match else None
            if entry:
                relative = entry[0].relative_to(server.library.root).as_posix()
                with server.files.path(relative).open("rb") as stream:
                    stamp = os.fstat(stream.fileno())
                    if (stamp.st_size, stamp.st_mtime_ns, stamp.st_ino) == entry[1]:
                        server.shared_module.stream_file(self, stream, server.video_types[entry[0].suffix.lower()])
                        return
        except (ConnectionError, TimeoutError, ssl.SSLError):
            self.close_connection = True
            return
        except (OSError, ValueError, server.shared_module.RequestError):
            pass
        self.send_error(404)


class HotspotServer(ThreadingHTTPServer):
    daemon_threads = True

    def verify_request(self, request, address):
        return IPv4Address(address[0]) in self.network

    def process_request_thread(self, request, client_address):
        try:
            request.settimeout(5)
            with self.tls.wrap_socket(request, server_side=True) as encrypted:
                super().process_request_thread(encrypted, client_address)
        except (OSError, ssl.SSLError):
            self.close_request(request)


def refresh(library, index):
    try:
        entries = json.loads(index.read_text(encoding="utf-8"))
        library.entries = {
            digest: (library.root / relative, tuple(stamp), digest)
            for digest, relative, stamp in entries
        }
    except (OSError, TypeError, ValueError):
        pass
    library.refresh()
    entries = [(digest, file.relative_to(library.root).as_posix(), stamp)
               for digest, (file, stamp, _) in library.entries.items()]
    staged = index.with_suffix(".tmp")
    staged.write_text(json.dumps(entries, ensure_ascii=False), encoding="utf-8")
    staged.replace(index)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True, type=Path)
    parser.add_argument("--source-tools", required=True, type=Path)
    parser.add_argument("--state", required=True, type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.source_tools.resolve(strict=True)))
    from video_source import Library, shared_files, VIDEO_TYPES

    tls, token = provision(args.state, HOST)
    library = Library(args.library)
    refresh(library, args.state / "catalog-index.json")
    print(f"Hub Hotspot indexed {len(library.entries)} videos", flush=True)
    while True:
        try:
            server = HotspotServer((HOST, PORT), Handler)
            break
        except OSError as error:
            if error.errno != errno.EADDRNOTAVAIL and getattr(error, "winerror", None) != 10049:
                raise
            time.sleep(2)
    with server:
        server.tls, server.network = tls, SUBNET
        server.authorization = ("Bearer " + token).encode()
        server.library, server.shared_module = library, shared_files
        server.video_types = VIDEO_TYPES
        server.files = shared_files.SharedFiles(library.root)
        threading.Thread(target=library.scan_forever, name="hotspot-video-index", daemon=True).start()
        print(f"Hub Hotspot listening on {HOST}:{PORT}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
