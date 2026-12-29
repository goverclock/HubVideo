# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Run the installed Hub video source and its paired LAN album receiver in one process."""
from pathlib import Path
import sys
import threading
import time


def album_worker(library, state):
    while True:
        try:
            from hub_screenshots import serve_album
            serve_album(library, state)
        except Exception as exc:
            # Album setup failures must not take down the video tunnel.
            try:
                (state / "album-error.log").write_text(
                    time.strftime("%Y-%m-%d %H:%M:%S ") + type(exc).__name__, encoding="utf-8")
            except OSError:
                pass
        time.sleep(30)


def main():
    if len(sys.argv) < 3:
        raise SystemExit("hub_source.py <video_source.py> <library> [video source options]")
    source = Path(sys.argv[1]).resolve(strict=True)
    if source.name != "video_source.py":
        raise SystemExit("Expected the installed video_source.py")
    library = Path(sys.argv[2]).resolve(strict=True)
    state = Path(__file__).resolve().parents[1] / ".HubVideo-build" / "hotspot"
    sys.argv = sys.argv[1:]
    sys.path.insert(0, str(source.parent))
    import video_source
    if Path(video_source.__file__).resolve() != source:
        raise SystemExit("Wrong video source module")
    threading.Thread(target=album_worker, args=(library, state), name="switch-gallery", daemon=True).start()
    video_source.main()


if __name__ == "__main__":
    main()
