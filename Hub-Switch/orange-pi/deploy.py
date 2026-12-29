# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Install the Switch-only HTTPS reverse-proxy location on a media server."""
from base64 import b64decode
from pathlib import Path
import subprocess
import sys
import tempfile

VHOST = Path("/etc/nginx/sites-enabled/hub-media").resolve(strict=True)
SNIPPET = Path("/etc/nginx/snippets/hub-switch-media.conf")
ANCHOR = b"    include /etc/nginx/snippets/hub-source.conf;\n"
INCLUDE = b"    include /etc/nginx/snippets/hub-switch-media.conf;\n"


def replace(path, data, mode):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        local = Path(temp.name)
        temp.write(data)
        temp.flush()
    local.chmod(mode)
    local.replace(path)


def main():
    if VHOST != Path("/etc/nginx/sites-available/hub-media"):
        raise RuntimeError("Unexpected public virtual host")
    snippet = b64decode(sys.argv[1], validate=True)
    old = VHOST.read_bytes()
    if INCLUDE in old and SNIPPET.is_file() and SNIPPET.read_bytes() == snippet:
        subprocess.run(["nginx", "-t"], check=True)
        return
    if old.count(ANCHOR) != 1 or INCLUDE in old or SNIPPET.exists():
        raise RuntimeError("Unexpected existing Switch proxy configuration")
    backup_path = Path("/var/backups/hub-switch-media")
    backup_path.mkdir(mode=0o700, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=backup_path, prefix="hub-media.", delete=False) as backup:
        backup.write(old)
    mode = VHOST.stat().st_mode & 0o777
    try:
        replace(SNIPPET, snippet, 0o644)
        replace(VHOST, old.replace(ANCHOR, ANCHOR + INCLUDE), mode)
        subprocess.run(["nginx", "-t"], check=True)
        subprocess.run(["systemctl", "reload", "nginx"], check=True)
    except BaseException:
        replace(VHOST, old, mode)
        SNIPPET.unlink(missing_ok=True)
        subprocess.run(["systemctl", "reload", "nginx"], check=False)
        raise
    print("Installed the independent Switch media route")


if __name__ == "__main__":
    main()
