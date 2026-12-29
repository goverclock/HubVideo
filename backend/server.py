# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""HubVideo media API. Bind only to loopback behind a TLS reverse proxy."""
import argparse
import asyncio
import contextlib
import hmac
import json
import logging
import os
from pathlib import Path
import re
import secrets
import sqlite3
import stat
import sys
import time
from urllib.parse import urlsplit

from aiohttp import web

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "Hub-Switch" / "source"))
from video_source import Library, VIDEO_TYPES
from shared_files import SharedFiles, RequestError

PREFIX = "/media-api/v1"
PICTURES = {".jpg", ".jpeg", ".webp", ".png", ".bmp", ".gif"}
ID = re.compile("[a-f0-9]{64}")
LIMIT = 315360000000


def private_file(path, data):
    with open(path, "x", encoding="utf-8",
              opener=lambda p, flags: os.open(p, flags, 0o600)) as file:
        file.write(data)


def load_key(state):
    key = (state / "media.key").read_text(encoding="ascii").strip()
    if not re.fullmatch(r"[A-Za-z0-9._~-]{32,180}", key):
        raise ValueError("Invalid key file")
    return key


def export_config(state, url, destination):
    parts = urlsplit(url)
    if (not url.startswith("https://") or not parts.hostname or parts.username is not None
            or len(url) > 511 or any(c in url for c in "?#\\") or any(c.isspace() for c in url)):
        raise ValueError("Expected a public HTTPS API base URL")
    private_file(destination, json.dumps({"base_url": url.rstrip("/") + "/", "api_key": load_key(state)}))


def visible(name):
    return all(not part.startswith(".") and part.casefold() != "switchgallery"
               for part in name.split("/"))


class Catalog:
    def __init__(self, folder):
        self.files = SharedFiles(folder)
        self.index = Library(folder, include=self.allowed)

    def allowed(self, path):
        relative = path.relative_to(self.files.root).as_posix()
        try:
            return visible(relative) and self.files.path(relative) == path and path.is_file()
        except (RequestError, OSError):
            return False

    def entry(self, digest):
        item = self.index.entries.get(digest)
        if not item or not self.allowed(item[0]):
            raise web.HTTPNotFound()
        return item

    def listing(self, name):
        if name and not visible(name):
            raise web.HTTPNotFound()
        return [{"name": row["name"], "directory": row["directory"], "size": row["size"]}
                for row in self.files.listing(name)
                if visible(row["name"]) and (row["directory"] or
                    Path(row["name"]).suffix.lower() in PICTURES | VIDEO_TYPES.keys())]


def progress(db, entries=None, digest=None):
    with contextlib.closing(sqlite3.connect(db, timeout=3)) as conn, conn:
        conn.row_factory = sqlite3.Row
        conn.execute("""CREATE TABLE IF NOT EXISTS progress (
            id TEXT PRIMARY KEY, title TEXT, position_ms INTEGER, duration_ms INTEGER,
            completed INTEGER, updated_ms INTEGER)""")
        if entries is not None:
            conn.executemany("""INSERT INTO progress VALUES
                (:id,:title,:position_ms,:duration_ms,:completed,:updated_ms)
                ON CONFLICT(id) DO UPDATE SET title=excluded.title,
                  position_ms=excluded.position_ms,duration_ms=excluded.duration_ms,
                  completed=excluded.completed,updated_ms=excluded.updated_ms
                WHERE excluded.updated_ms > progress.updated_ms""", entries)
            return {"accepted": True}
        rows = conn.execute("""SELECT * FROM progress WHERE ? IS NULL OR id=?
                               ORDER BY updated_ms DESC LIMIT 400""", (digest, digest))
        return {"entries": [dict(row, completed=bool(row["completed"])) for row in rows]}


def checked_entries(value):
    if not isinstance(value, list) or not 1 <= len(value) <= 3:
        raise web.HTTPBadRequest()
    for item in value:
        if not isinstance(item, dict):
            raise web.HTTPBadRequest()
        pos, duration, stamp = (item.get(k) for k in ("position_ms", "duration_ms", "updated_ms"))
        title, done = item.get("title"), item.get("completed")
        if (not isinstance(item.get("id"), str) or not ID.fullmatch(item["id"])
                or not isinstance(title, str) or not 1 <= len(title) <= 240
                or any(ord(c) < 32 or 0xd800 <= ord(c) <= 0xdfff for c in title)
                or type(done) is not bool or any(type(x) is not int for x in (pos, duration, stamp))
                or not 0 <= pos <= (duration or LIMIT) <= LIMIT or (done and pos != 0)
                or not 1 <= stamp <= int(time.time()*1000) + 86400000):
            raise web.HTTPBadRequest()
    return value


async def read_json(request):
    if request.content_type != "application/json":
        raise web.HTTPUnsupportedMediaType()
    try:
        obj = await request.json()
    except (ValueError, UnicodeError):
        raise web.HTTPBadRequest()
    if not isinstance(obj, dict):
        raise web.HTTPBadRequest()
    return obj


async def stream(request, path, signature=None, benchmark=False):
    with path.open("rb") as f:
        info = os.fstat(f.fileno())
        size = info.st_size
        if not stat.S_ISREG(info.st_mode) or not size:
            raise web.HTTPNotFound()
        if signature and signature != (size, info.st_mtime_ns, info.st_ino):
            raise web.HTTPConflict()
        if not signature and size > 64 * 1024 * 1024:
            raise web.HTTPRequestEntityTooLarge(max_size=64 * 1024 * 1024, actual_size=size)
        header = "bytes=0-33554431" if benchmark else request.headers.get("Range")
        start, end = 0, size
        headers = {"Accept-Ranges": "bytes", "Content-Type": VIDEO_TYPES.get(
            path.suffix.lower(), "application/octet-stream")}
        if header is not None:
            match = re.fullmatch(r"bytes=(\d{0,18})-(\d{0,18})", header, re.ASCII)
            if not match or not any(match.groups()):
                start = size
            elif match[1]:
                start = int(match[1])
                if match[2]:
                    end = min(size, int(match[2]) + 1)
            else:
                start = max(0, size - int(match[2]))
            if start >= end:
                raise web.HTTPRequestRangeNotSatisfiable(headers={"Content-Range": f"bytes */{size}"})
            headers["Content-Range"] = f"bytes {start}-{end-1}/{size}"
        headers["Content-Length"] = str(end-start)
        response = web.StreamResponse(status=206 if header is not None else 200, headers=headers)
        await response.prepare(request)
        if request.method != "HEAD":
            f.seek(start)
            remaining = end - start
            while remaining:
                block = await asyncio.to_thread(f.read, min(remaining, 256 * 1024))
                if not block:
                    request.transport.close()
                    break
                await response.write(block)
                remaining -= len(block)
        return response


def create_app(folder, state, direct=False):
    folder, state = folder.resolve(strict=True), state.resolve(strict=True)
    if (not folder.is_dir() or folder == state or folder in state.parents or state in folder.parents
            or folder == ROOT or folder in ROOT.parents):
        raise ValueError("Choose a dedicated media directory, separate from state and source code")
    catalog = Catalog(folder)
    db = state / "progress.sqlite3"
    token = ("Bearer " + load_key(state)).encode("ascii")
    peers = None

    @web.middleware
    async def guard(request, handler):
        auth = request.headers.getall("Authorization", [])
        if len(auth) != 1 or not hmac.compare_digest(auth[0].encode("utf-8", "replace"), token):
            raise web.HTTPUnauthorized()
        try:
            return await handler(request)
        except (RequestError, FileNotFoundError, PermissionError, NotADirectoryError, IsADirectoryError):
            raise web.HTTPNotFound()

    async def headers(request, response):
        response.headers["Cache-Control"] = "private, no-store"
        response.headers["X-Content-Type-Options"] = "nosniff"

    async def scan():
        while True:
            await asyncio.sleep(10)
            try:
                await asyncio.to_thread(catalog.index.refresh)
            except OSError:
                logging.warning("Scan failed; keeping previous catalog")

    async def startup(app):
        nonlocal peers
        if direct:
            from video_peer import PeerHost
            peers = PeerHost()
        await asyncio.to_thread(catalog.index.refresh)
        print("Indexed videos:", len(catalog.index.entries), flush=True)
        task = asyncio.create_task(scan())
        try:
            yield
        finally:
            task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await task
            if peers:
                await peers.shutdown()

    async def videos(request):
        return web.json_response(catalog.index.catalog())

    async def content(request):
        benchmark = request.path.endswith("/cache-benchmark")
        digest = request.query.get("id") if benchmark else request.match_info["id"]
        path, signature, _ = catalog.entry(digest)
        return await stream(request, path, signature, benchmark)

    async def files(request):
        return web.json_response(await asyncio.to_thread(catalog.listing, request.query.get("path", "")))

    async def picture(request):
        name = request.query.get("path", "")
        if not visible(name) or Path(name).suffix.lower() not in PICTURES:
            raise web.HTTPNotFound()
        path = catalog.files.path(name)
        if not path.is_file():
            raise web.HTTPNotFound()
        return await stream(request, path)

    async def watch(request):
        digest = request.query.get("id")
        if digest is not None and not ID.fullmatch(digest):
            raise web.HTTPBadRequest()
        rows = None
        if request.method == "POST":
            rows = checked_entries((await read_json(request)).get("entries"))
        return web.json_response(await asyncio.to_thread(progress, db, rows, digest))

    async def connect(request):
        if not peers:
            raise web.HTTPNotImplemented()
        obj = await read_json(request)
        offer = obj.get("sdp")
        if (not isinstance(obj.get("id"), str) or not isinstance(offer, str)
                or not offer.startswith("v=0") or len(re.findall("^m=", offer, re.M)) != 1
                or not re.search("^m=application ", offer, re.M)):
            raise web.HTTPBadRequest()
        entry = catalog.entry(obj["id"])
        try:
            answer = await asyncio.wait_for(peers.answer(entry, offer), timeout=15)
        except Exception:
            raise web.HTTPServiceUnavailable()
        return web.json_response(answer)

    app = web.Application(middlewares=[guard], client_max_size=32769)
    app.on_response_prepare.append(headers)
    app.cleanup_ctx.append(startup)
    for route, handler in [("videos", videos), ("videos/{id}/content", content),
                           ("cache-benchmark", content), ("files", files),
                           ("files/content", picture), ("video-progress", watch)]:
        app.router.add_get(PREFIX + "/" + route, handler)
    app.router.add_post(PREFIX + "/video-progress", watch)
    app.router.add_post(PREFIX + "/connect", connect)
    return app


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state", type=Path, required=True, help="Private directory outside the library")
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("init")
    pair = sub.add_parser("pair")
    pair.add_argument("url")
    pair.add_argument("output", type=Path)
    serve = sub.add_parser("serve")
    serve.add_argument("--library", type=Path, required=True)
    serve.add_argument("--port", type=int, default=17834)
    serve.add_argument("--direct", action="store_true")
    args = parser.parse_args()
    if args.action == "init":
        args.state.mkdir(mode=0o700, parents=True, exist_ok=True)
        private_file(args.state / "media.key", secrets.token_urlsafe(32) + "\n")
        print("Generated media.key. Keep it private.")
    elif args.action == "pair":
        export_config(args.state, args.url, args.output)
        print("Generated media-api.json. Copy to the Switch privately.")
    else:
        web.run_app(create_app(args.library, args.state, args.direct),
                    host="127.0.0.1", port=args.port, access_log=None)


if __name__ == "__main__":
    main()
