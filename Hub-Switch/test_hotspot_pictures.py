# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Run with the HubShare tools directory on PYTHONPATH."""
from http.client import HTTPConnection
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
from threading import Thread
import unittest
from urllib.parse import quote
import shared_files
from hub_hotspot import Handler


class PictureTest(unittest.TestCase):
    def test_content(self):
        with tempfile.TemporaryDirectory() as folder, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            path = "Comis/测试 #1/02.PNG"
            page = Path(folder) / path
            page.parent.mkdir(parents=True)
            page.write_bytes(b"page-data")
            (Path(folder) / "private.txt").write_bytes(b"private")
            server.files = shared_files.SharedFiles(Path(folder))
            server.shared_module = shared_files
            server.authorization = b"Bearer test"
            Thread(target=server.serve_forever, daemon=True).start()

            def fetch(route, token="Bearer test", **headers):
                conn = HTTPConnection(*server.server_address, timeout=3)
                try:
                    conn.request("GET", route, headers=dict(headers, Authorization=token))
                    response = conn.getresponse()
                    return response.status, response.read()
                finally:
                    conn.close()

            try:
                listing = fetch("/files?path=" + quote(path.rsplit("/", 1)[0]))
                self.assertEqual(json.loads(listing[1])[0]["name"], page.name)
                route = "/files/content?path=" + quote(path, safe="")
                self.assertEqual(fetch(route), (200, b"page-data"))
                self.assertEqual(fetch(route, Range="bytes=1-3"), (206, b"age"))
                self.assertEqual(fetch(route, "wrong")[0], 401)
                for invalid in ("private.txt", "../escape.png", "missing.png"):
                    self.assertEqual(fetch("/files/content?path=" + invalid)[0], 404)
            finally:
                server.shutdown()


if __name__ == "__main__":
    unittest.main()
