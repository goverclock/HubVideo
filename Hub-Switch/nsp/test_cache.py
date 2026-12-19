"""Execute the Switch cache code against a simulated SD card and extracted NSP."""
from hashlib import file_digest
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

PROJECT = Path(__file__).resolve().parents[1]
WORKSPACE = PROJECT.parent
BUILD = Path(sys.argv[1]).resolve()
OFF = WORKSPACE / "deps"
SHA = OFF / "switch-tools/src"
REFERENCE = PROJECT / "nsp/tests"


def digest(file):
    with file.open("rb") as src:
        return file_digest(src, "sha256").digest()


with tempfile.TemporaryDirectory(dir=BUILD.parent) as tmp:
    root = Path(tmp)
    host = (REFERENCE / "host.h").read_text()
    (root / "host.h").write_text(host + "\n#define R_SUCCEEDED(x) ((x) == 0)\n")
    source = (PROJECT / "nsp/cache.c").read_text()
    source = source.replace('#include <switch.h>', '#include "host.h"')
    source = source.replace('#include <switch/crypto/sha256.h>', '')
    (root / "cache.c").write_text(source.replace("romfs:/", "rom/").replace("sdmc:/", "sd/"))
    header = (BUILD / "payload.h").read_text()
    (root / "payload.h").write_text(header.replace("sdmc:/", "sd/"))
    harness = (REFERENCE / "test.c").read_text().replace("prepare_off_game", "prepare_hub")
    (root / "test.c").write_text(harness)
    exe = root / "cache-test.exe"
    subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", SHA,
                    root / "cache.c", root / "test.c", SHA / "sha256.c", "-o", exe], check=True)
    shutil.copytree(BUILD / "verification/romfs", root / "rom")
    (root / "sd").mkdir()

    def run():
        return subprocess.run([exe], cwd=root).returncode

    assert run() == 0
    config_root = root / "sd/config"
    app, = config_root.iterdir()
    runtime, = app.glob("runtime-*")
    source_root = root / "rom/bundle"
    for f in source_root.rglob("*"):
        if f.is_file():
            assert digest(f) == digest(runtime / f.relative_to(source_root))
    assert not (root / "sd/switch").exists()
    config = runtime / "config.ini" if (runtime / "config.ini").is_file() else app / "media-api.json"
    config.write_text("user settings")
    hist = app / ("history.db" if app.name == "HubVideo" else "history.json")
    hist.write_bytes(b"existing playback history")
    player = runtime / "HubVideo.nro"
    player.write_bytes(b"corrupt")
    assert run() == 0
    assert digest(player) == digest(source_root / "HubVideo.nro")
    assert config.read_text() == "user settings" and hist.read_bytes() == b"existing playback history"
print("First launch, cache verification, restore and playback history retention passed.")
