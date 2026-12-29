# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Read-only video index shared by the hotspot and the standalone server."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import subprocess
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import shared_files

SOCKET = '/var/lib/opi-video-link/source.sock'
BASE = '/mylight/media/'
VIDEO_TYPES = {'.' + suffix: mime for mime, extensions in (
    ('video/mp4', 'mp4 m4v mp4v mpv4 f4v'),
    ('video/x-matroska', 'mkv mk3d'),
    ('video/webm', 'webm'),
    ('video/quicktime', 'mov qt'),
    ('video/x-msvideo', 'avi divx xvid'),
    ('video/x-ms-wmv', 'wmv'),
    ('video/x-ms-asf', 'asf'),
    ('video/x-flv', 'flv'),
    ('video/mpeg', 'mpg mpeg mpe m1v m2v vob mod vro m2p'),
    ('video/mp2t', 'ts mts m2ts m2t trp tp tod'),
    ('video/3gpp', '3gp 3gpp'),
    ('video/3gpp2', '3g2 3gpp2'),
    ('video/ogg', 'ogv ogm'),
    ('application/vnd.rn-realmedia', 'rm rmvb'),
    ('video/dv', 'dv dif'),
    ('application/mxf', 'mxf'),
    ('video/h264', 'h264 264 avc'),
    ('video/h265', 'h265 265 hevc'),
    ('video/av1', 'av1 obu'),
    ('video/x-ivf', 'ivf'),
    ('video/x-ms-wtv', 'wtv'),
    ('video/x-nut', 'nut'),
    ('video/x-mjpeg', 'mjpeg mjpg'),
) for suffix in extensions.split()}


class Library:
    def __init__(self, root, include=None):
        self.root = root.resolve(strict=True)
        self.include = include
        self.lock = threading.Lock()
        self.entries = {}
        self.index_ready = False

    def scan_forever(self):
        while True:
            try:
                self.refresh()
            except OSError:
                # Keep the last complete snapshot if the library cannot be scanned.
                pass
            time.sleep(5)

    def refresh(self):
        with self.lock:
            known = {entry[0]: entry for entry in self.entries.values()}
            found = {}
            for path in sorted(p for p in self.root.rglob('*') if p.suffix.lower() in VIDEO_TYPES):
                try:
                    if self.include is not None and not self.include(path):
                        continue
                    if self.root not in path.resolve().parents or not path.is_file():
                        continue
                    info = path.stat()
                    if not info.st_size:
                        continue
                    signature = (info.st_size, info.st_mtime_ns, info.st_ino)
                    entry = known.get(path)
                    if entry is None or entry[1] != signature:
                        digest = hashlib.sha256()
                        with path.open('rb') as source:
                            for data in iter(lambda: source.read(4 * 1024 * 1024), b''):
                                digest.update(data)
                            end = os.fstat(source.fileno())
                        if signature != (end.st_size, end.st_mtime_ns, end.st_ino):
                            continue
                        entry = (path, signature, digest.hexdigest())
                except OSError:
                    # A file can disappear or be locked by Windows during an upload.
                    continue
                found[entry[2]] = entry
            self.entries = found
            self.index_ready = True

    def catalog(self):
        return [dict(id=k, size=v[1][0], container=v[0].suffix.lower()[1:],
                     title=str(v[0].relative_to(self.root).with_suffix('')).replace('\\', ' / '))
                for k,v in self.entries.items()]
