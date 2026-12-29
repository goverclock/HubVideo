# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Loopback-only tests with throwaway media and fresh credentials."""
import asyncio
import hashlib
import importlib.util
import json
from pathlib import Path
import secrets
from tempfile import TemporaryDirectory
from unittest import mock, main

from aiohttp.test_utils import AioHTTPTestCase
import server

API = server.PREFIX
VIDEO = bytes(range(256)) * 2048
DIGEST = hashlib.sha256(VIDEO).hexdigest()
URL = API + "/videos/" + DIGEST + "/content"


class MediaTests(AioHTTPTestCase):
    async def get_application(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.state = root / "private"
        self.state.mkdir()
        self.key = secrets.token_urlsafe(32)
        server.private_file(self.state / "media.key", self.key)
        self.auth = {"Authorization": "Bearer " + self.key}
        self.library = root / "library"
        folder = self.library / "示例"
        folder.mkdir(parents=True)
        self.video = folder / "01.MP4"
        self.video.write_bytes(VIDEO)
        (folder / "封面 #1.PNG").write_bytes(b"image fixture")
        (folder / "notes.txt").write_text("unpublished")
        (folder / ".hidden.mp4").write_bytes(b"private")
        (self.library / "SwitchGallery").mkdir()
        (self.library / "SwitchGallery" / "item.mp4").write_bytes(b"private")
        return server.create_app(self.library, self.state, getattr(self, "direct", False))

    async def test_auth(self):
        for route in ("/videos", "/files", "/files/content", "/video-progress", "/cache-benchmark"):
            async with self.client.get(API + route) as r:
                self.assertEqual(r.status, 401)
                self.assertIn("no-store", r.headers["Cache-Control"])
        async with self.client.get(URL, headers={"Authorization": "Bearer invalid"}) as r:
            self.assertEqual(r.status, 401)
        async with self.client.post(API + "/video-progress", json={}) as r:
            self.assertEqual(r.status, 401)

    async def test_index_and_files(self):
        async with self.client.get(API + "/videos", headers=self.auth) as r:
            self.assertEqual(await r.json(), [{"id": DIGEST, "size": len(VIDEO),
                                                "title": "示例 / 01", "container": "mp4"}])
        async with self.client.get(API + "/files", headers=self.auth, params={"path": "示例"}) as r:
            self.assertEqual({x["name"] for x in await r.json()}, {"01.MP4", "封面 #1.PNG"})
        async with self.client.get(API + "/files/content", headers=self.auth,
                                   params={"path": "示例/封面 #1.PNG"}) as r:
            self.assertEqual(await r.read(), b"image fixture")
        for name in ("../private/media.key", "示例/notes.txt", "示例/01.MP4", "示例/../../a.png",
                     "SwitchGallery/item.png", "示例/.hidden.png"):
            async with self.client.get(API + "/files/content", headers=self.auth, params={"path": name}) as r:
                self.assertEqual(r.status, 404)

    async def test_video(self):
        async with self.client.head(URL, headers=self.auth) as r:
            self.assertEqual((r.status, r.content_length), (200, len(VIDEO)))
        async with self.client.get(URL, headers=self.auth) as r:
            self.assertEqual(await r.read(), VIDEO)
        for spec, start, end in (("0-7", 0, 8), ("-16", len(VIDEO)-16, len(VIDEO)), ("754-", 754, len(VIDEO))):
            async with self.client.get(URL, headers={**self.auth, "Range": "bytes=" + spec}) as r:
                self.assertEqual(r.status, 206)
                self.assertEqual(r.headers["Content-Range"], f"bytes {start}-{end-1}/{len(VIDEO)}")
                self.assertEqual(await r.read(), VIDEO[start:end])
        async with self.client.get(URL, headers={**self.auth, "Range": "bytes=900000-"}) as r:
            self.assertEqual(r.status, 416)
        self.video.write_bytes(b"changed")
        async with self.client.get(URL, headers=self.auth) as r:
            self.assertEqual(r.status, 409)

    async def test_benchmark(self):
        async with self.client.get(API + "/cache-benchmark?id=" + DIGEST, headers=self.auth) as r:
            self.assertEqual(r.status, 206)
            self.assertEqual(await r.read(), VIDEO)

    async def test_progress(self):
        route = API + "/video-progress"
        item = dict(id=DIGEST, title="01", position_ms=17000, duration_ms=45000,
                    completed=False, updated_ms=2000)
        for record in [item, dict(item, updated_ms=1000, position_ms=2000)]:
            async with self.client.post(route, json={"entries": [record]}, headers=self.auth) as r:
                self.assertTrue((await r.json())["accepted"])
        for path in [route, route + "?id=" + DIGEST]:
            async with self.client.get(path, headers=self.auth) as r:
                self.assertEqual((await r.json())["entries"], [item])
        async with self.client.post(route, json={"entries": [dict(item, completed=True)]},
                                    headers=self.auth) as r:
            self.assertEqual(r.status, 400)
        done = dict(item, completed=True, position_ms=0, updated_ms=3000)
        async with self.client.post(route, json={"entries": [done]}, headers=self.auth) as r:
            self.assertEqual(r.status, 200)
        self.assertEqual(server.progress(self.state/"progress.sqlite3")["entries"], [done])

    async def test_isolation(self):
        with self.assertRaises(ValueError):
            server.create_app(self.state, self.state)
        with self.assertRaises(ValueError):
            server.export_config(self.state, "http://example.invalid", self.state/"bad.json")
        config = self.state / "media-api.json"
        server.export_config(self.state, "https://example.invalid/media-api/v1", config)
        self.assertEqual(json.loads(config.read_text())["api_key"], self.key)
        with self.assertRaises(FileExistsError):
            server.export_config(self.state, "https://example.invalid", config)

    async def test_direct_disabled(self):
        async with self.client.post(API + "/connect", json={}, headers=self.auth) as r:
            self.assertEqual(r.status, 501)


if importlib.util.find_spec("aiortc"):
    class DirectTests(AioHTTPTestCase):
        direct = True
        get_application = MediaTests.get_application

        @mock.patch("aioice.ice.get_host_addresses", return_value=["127.0.0.1"])
        async def test_channel(self, _addresses):
            from aiortc import RTCPeerConnection, RTCConfiguration, RTCSessionDescription
            peer = RTCPeerConnection(RTCConfiguration(iceServers=[]))
            channel = peer.createDataChannel("hub-original-v1")
            queue = asyncio.Queue()
            channel.on("message", queue.put_nowait)
            channel.on("open", lambda: channel.send(json.dumps({"at": 33, "n": 2048})))
            try:
                await peer.setLocalDescription(await peer.createOffer())
                # Exercise actual local ICE/SCTP without contacting public STUN.
                with mock.patch("video_peer.RTCIceServer", return_value=None), \
                        mock.patch("video_peer.RTCConfiguration", return_value=RTCConfiguration(iceServers=[])):
                    async with self.client.post(API + "/connect", headers=self.auth,
                            json={"id": DIGEST, "sdp": peer.localDescription.sdp}) as r:
                        self.assertEqual(r.status, 200)
                        result = await r.json()
                await peer.setRemoteDescription(RTCSessionDescription(sdp=result["sdp"], type="answer"))
                self.assertEqual(json.loads(await asyncio.wait_for(queue.get(), 8)),
                                 {"id": DIGEST, "at": 33, "n": 2048})
                self.assertEqual(await asyncio.wait_for(queue.get(), 5), VIDEO[33:2081])
            finally:
                from video_peer import finish_peer
                await finish_peer(peer)


if __name__ == "__main__":
    main()
