# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""End-to-end checks for NXMP directory links and MP4 seeking."""
from http.client import HTTPConnection
import ipaddress
from pathlib import Path
import re
import tempfile
import threading
import unittest
from urllib.parse import quote

from hub_video import HubHTTPServer, Library, private_network


class TestHubVideo(unittest.TestCase):
    def test_lan_rejects_public_addresses(self):
        with self.assertRaises(ValueError):
            private_network("0.0.0.0", "0.0.0.0/0")
        with self.assertRaises(ValueError):
            private_network("8.8.8.8", "8.8.8.0/24")

    def test_relay_prefix_and_key_both_required(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            token = "test_" + "Z" * 38
            media = root / "demo.mp4"
            media.write_bytes(b"fixture")
            library = Library(root, token, "switch-media")
            self.assertEqual(library.resolve_request(f"/switch-media/{token}/demo.mp4"), media.resolve())
            self.assertIn(f'/switch-media/{token}/demo.mp4'.encode(), library.directory_html(root))
            with self.assertRaises(FileNotFoundError):
                library.resolve_request(f"/{token}/demo.mp4")
            with self.assertRaises(FileNotFoundError):
                library.resolve_request("/switch-media/wrong/demo.mp4")

    def test_playback_transport(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work) / "library"
            root.mkdir()
            folder = root / "测试 & 片库"
            folder.mkdir()
            payload = bytes(range(256)) * 2048
            file = folder / "第 1 集 +.mp4"
            file.write_bytes(payload)
            (folder / "private.txt").write_text("private")
            (root.parent / "outside.mp4").write_bytes(b"outside")
            token = "test_" + "Z" * 38
            with HubHTTPServer(("127.0.0.1", 0), Library(root, token),
                               ipaddress.IPv4Network("127.0.0.0/8")) as server:
                runner = threading.Thread(target=server.serve_forever, daemon=True)
                runner.start()
                try:
                    def request(path, method="GET", headers=None):
                        client = HTTPConnection(*server.server_address, timeout=5)
                        try:
                            client.request(method, path, headers=headers or {})
                            response = client.getresponse()
                            return response.status, response.headers, response.read()
                        finally:
                            client.close()
                    status, _, page = request("/" + token)
                    self.assertEqual(status, 200)
                    entries = re.findall(rb'<a href="([^"]+)">([^<]+)</a>', page)
                    self.assertEqual(len(entries), 1)
                    path = entries[0][0].decode()
                    self.assertTrue(entries[0][1].endswith(b"/"))
                    # The NXMP browser adds a slash to the href, including for nested folders.
                    status, _, page = request("/" + path)
                    self.assertEqual(status, 200)
                    self.assertNotIn(b"private.txt", page)
                    video, = re.findall(rb'<a href="([^"]+)">[^<]+\.mp4</a>', page)
                    video = "/" + video.decode()
                    status, headers, body = request(video)
                    self.assertEqual((status, body), (200, payload))
                    self.assertEqual(headers["Accept-Ranges"], "bytes")
                    status, headers, body = request(video, "HEAD")
                    self.assertEqual((status, int(headers["Content-Length"]), body), (200, len(payload), b""))
                    for spec, want in [("bytes=4097-8231", payload[4097:8232]),
                                       ("bytes=-181", payload[-181:]),
                                       ("bytes=500000-", payload[500000:])]:
                        status, headers, body = request(video, headers={"Range": spec})
                        self.assertEqual((status, body), (206, want))
                        self.assertEqual(int(headers["Content-Length"]), len(want))
                    status, _, _ = request(video, headers={"Range": "bytes=9999999-"})
                    self.assertEqual(status, 416)
                    for bad in ["/", "/wrong", f"/{token}/%2E%2E/outside.mp4",
                                f"/{token}/%2Foutside.mp4", f"/{token}/" + quote(folder.name) + "/private.txt"]:
                        self.assertEqual(request(bad)[0], 404)
                    self.assertEqual(request(video, "POST")[0], 501)
                finally:
                    server.shutdown()
                    runner.join()


if __name__ == "__main__":
    unittest.main()
