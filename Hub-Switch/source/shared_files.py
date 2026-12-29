# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Browse and transfer ordinary files inside the desktop library."""

import errno
import json
import os
from pathlib import Path
import re
import stat
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlsplit
import uuid

BASE = "/mylight/media/files/"
CHUNK = 512 * 1024
TEMP_PREFIX = ".hub-upload-"
UPLOAD_TTL = 600
RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9¹²³])", re.I)


class RequestError(Exception):
    def __init__(self, status):
        self.status = status


def valid_component(name):
    return (bool(name) and name not in (".", "..") and not name.endswith((" ", "."))
            and not name.lower().startswith(TEMP_PREFIX)
            and not RESERVED.fullmatch(name.partition(".")[0].rstrip(" "))
            and not any(char in '<>:"\\|?*/' or ord(char) < 32 for char in name))


def ordinary(info):
    return not (stat.S_ISLNK(info.st_mode)
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def file_stamp(info):
    return "-".join(str(value) for value in (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns))


class SharedFiles:
    def __init__(self, root):
        self.root = root.resolve(strict=True)
        self.uploads = {}
        self.lock = threading.Lock()

    def path(self, value, new=False):
        parts = value.split("/") if value else []
        if len(value) > 4000 or (new and not parts) or not all(map(valid_component, parts)):
            raise RequestError(400)
        current = self.root
        for index, name in enumerate(parts):
            current = current / name
            last = index == len(parts) - 1
            try:
                info = current.lstat()
            except FileNotFoundError:
                if last and new:
                    return current
                raise
            if not ordinary(info) or (not last and not stat.S_ISDIR(info.st_mode)):
                raise RequestError(404)
            # Windows can accept a DOS short name for a reserved long name.
            if current.resolve(strict=True).name.casefold() != name.casefold():
                raise RequestError(404)
            if last and new:
                raise RequestError(409)
        return current

    def listing(self, value):
        directory = self.path(value)
        entries = []
        with os.scandir(directory) as children:
            for child in children:
                if not valid_component(child.name):
                    continue
                try:
                    info = os.lstat(child.path)
                except FileNotFoundError:
                    continue
                folder = stat.S_ISDIR(info.st_mode)
                if ordinary(info) and (folder or stat.S_ISREG(info.st_mode)):
                    item = {"name": child.name, "directory": folder, "size": 0 if folder else info.st_size}
                    if not folder:
                        item["stamp"] = file_stamp(info)
                    entries.append(item)
        return sorted(entries, key=lambda item: (not item["directory"], item["name"].casefold(), item["name"]))

def stream_file(handler, stream, content_type, download=False):
    size = os.fstat(stream.fileno()).st_size
    start, end = 0, size - 1
    header = handler.headers.get("Range")
    if header:
        match = re.fullmatch(r"bytes=([0-9]{0,18})-([0-9]{0,18})", header)
        if match and size and (match[1] or match[2]):
            if match[1]:
                start = int(match[1])
                end = min(end, int(match[2])) if match[2] else end
            else:
                start = max(0, size - int(match[2]))
        else:
            start = size
        if start > end:
            handler.send_response(416)
            handler.send_header("Content-Range", f"bytes */{size}")
            handler.send_header("Content-Length", "0")
            handler.end_headers()
            return
    handler.send_response(206 if header else 200)
    handler.send_header("Content-Type", content_type)
    handler.send_header("Accept-Ranges", "bytes")
    if download:
        handler.send_header("Content-Disposition", "attachment")
    if header:
        handler.send_header("Content-Range", f"bytes {start}-{end}/{size}")
    remaining = end - start + 1
    handler.send_header("Content-Length", str(remaining))
    handler.end_headers()
    if handler.command == "HEAD":
        return
    try:
        stream.seek(start)
        while remaining:
            block = stream.read(min(256 * 1024, remaining))
            if not block:
                break
            handler.wfile.write(block)
            remaining -= len(block)
    except (BrokenPipeError, ConnectionResetError, TimeoutError):
        return
