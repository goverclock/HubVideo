# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
import http.client
import io
import json
from pathlib import Path
import socket
import ssl
import tempfile
import threading
import unittest
from urllib.parse import quote

from PIL import Image
from hub_screenshots import Album, Receiver, Handler, HOST, provision, CHUNK


class AlbumTest(unittest.TestCase):
    def test_paired_upload(self):
        with tempfile.TemporaryDirectory() as directory, Receiver(("127.0.0.1", 0), Handler) as server:
            root = Path(directory)
            server.album = Album(root)
            self.assertEqual(server.album.root.name, "SwitchGallery")
            server.tls, token = provision(root / "test-state", HOST)
            server.authorization = ("Bearer " + token).encode()
            threading.Thread(target=server.serve_forever, daemon=True).start()
            tls = ssl.create_default_context(cafile=str(root / "test-state/switch/hotspot-ca.pem"))
            connection = http.client.HTTPSConnection(HOST, timeout=4, context=tls)
            connection.sock = tls.wrap_socket(socket.create_connection(server.server_address, timeout=4),
                                              server_hostname=HOST)

            def request(route, body=None):
                connection.request("GET" if body is None else "POST", route, body,
                                   {"Authorization": "Bearer " + token, "Content-Type": "image/jpeg"})
                response = connection.getresponse()
                payload = response.read()
                self.assertEqual(response.status, 200)
                return json.loads(payload)

            try:
                stream = io.BytesIO()
                Image.new("RGB", (12, 8), "red").save(stream, "JPEG")
                data = stream.getvalue()
                game = "0102030405060708"
                name = "20261219-102030-000-1.jpg"
                path = game + "/" + name
                self.assertEqual(request("/shots"), {"files": {}})
                self.assertTrue(request("/shots/" + path + "?name=" + quote("测试: /游戏"), data)["saved"])
                self.assertTrue(request("/shots/" + path + "?name=renamed", data)["saved"])
                self.assertFalse(request("/shots/" + path, data + b"extra")["saved"])
                self.assertEqual(request("/shots"), {"files": {path: len(data)}})
                self.assertTrue(request("/shots/0000000000000000/" + name, data)["saved"])
                self.assertEqual(len(server.album.games()), 2)
                self.assertEqual((server.album.games()[game] / name).read_bytes(), data)
                clip = path[:-3] + "mp4"
                payload = b"\x00\x00\x00\x14ftypmp42" + bytes(CHUNK) + b"final"
                route = f"/shots/{clip}?size={len(payload)}&offset="
                self.assertTrue(request(route + "0", payload[:CHUNK])["saved"])
                server.album = Album(root)
                partial = request("/shots")["files"]
                self.assertNotIn(clip, partial)
                self.assertEqual(partial[f"{clip}.{len(payload)}.part"], CHUNK)
                self.assertFalse(request(route + "0", payload[:CHUNK])["saved"])
                self.assertTrue(request(route + str(CHUNK), payload[CHUNK:])["saved"])
                self.assertEqual(request("/shots")["files"][clip], len(payload))
                self.assertEqual((server.album.games()[game] / clip.split("/")[1]).read_bytes(), payload)
                self.assertFalse(request(route + "0", payload[:CHUNK])["saved"])
                self.assertFalse(list(server.album.root.rglob("*.part")))
                for invalid in (("../", name, data), (game, "../../file.jpg", data), (game, name, b"bad")):
                    with self.assertRaises(ValueError):
                        server.album.save(invalid[0], invalid[1], "", invalid[2])
                connection.request("GET", "/shots")
                self.assertEqual(connection.getresponse().status, 401)
            finally:
                connection.close()
                server.shutdown()


if __name__ == "__main__":
    unittest.main()
