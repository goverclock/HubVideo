# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Read-only acceptance test. Never print keys or media data."""
import argparse
import asyncio
from pathlib import Path
from urllib.parse import urlsplit

from aiohttp import ClientSession, ClientTimeout
from server import load_key, ID


async def verify(url, state):
    base = url.rstrip("/") + "/"
    parsed = urlsplit(base)
    if not (parsed.scheme == "https" or
            (parsed.scheme == "http" and parsed.hostname == "127.0.0.1")):
        raise SystemExit("Expected HTTPS or local loopback")
    if parsed.username is not None or parsed.query or parsed.fragment:
        raise SystemExit("Use the API base URL without credentials or query parameters")
    token = "Bearer " + load_key(state)
    async with ClientSession(timeout=ClientTimeout(total=20)) as client:
        async def get(route, status=200, auth=True, **headers):
            if auth:
                headers["Authorization"] = token
            async with client.get(base+route, headers=headers, allow_redirects=False) as response:
                if response.status != status:
                    raise SystemExit(f"Expected HTTP {status}, received {response.status}")
                if status == 206:
                    if not response.headers.get("Content-Range","").startswith("bytes 0-0/") or len(await response.read()) != 1:
                        raise SystemExit("Invalid Range response")
                elif status == 200:
                    return await response.json()
        await get("videos", 401, False)
        videos = await get("videos")
        if not isinstance(videos, list) or not isinstance(await get("files"), list):
            raise SystemExit("Invalid catalog")
        if not isinstance((await get("video-progress")).get("entries"), list):
            raise SystemExit("Invalid progress response")
        print("Authentication, library, files and progress OK. Video count:", len(videos))
        if not videos:
            raise SystemExit("No videos; add a sample and retry after indexing")
        digest = videos[0]["id"]
        if not ID.fullmatch(digest):
            raise SystemExit("Invalid video ID")
        await get("videos/"+digest+"/content", 206, Range="bytes=0-0")
        print("Range OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("url", nargs="?", default="http://127.0.0.1:17834/media-api/v1/")
    args = parser.parse_args()
    asyncio.run(verify(args.url, args.state))
