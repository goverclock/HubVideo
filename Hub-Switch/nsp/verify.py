"""Verify packaged HubVideo metadata, runtime and content archives."""
from configparser import ConfigParser
from pathlib import Path
import struct
import sys
from PIL import Image
from nxmp_fonts import FONT_TABLE, LAYOUT, chinese_codepoints
from nxmp_http import HTTP_LENGTH_OFFSET, NEW_HTTP_LENGTH

from prepare import CONTROL_LANGUAGES, ROOT, TITLE_ID, WORKSPACE

from package_check import verify_package

build = Path(sys.argv[1])
version = (build.parent / "VERSION").read_text().strip()
base = build / "package"
bundle = base / "romfs/bundle"
is_native = version.startswith("2.")
control = (base / "control/control.nacp").read_bytes()
assert control[:0x200].rstrip(b"\0") == b"HubVideo"
assert (base / "exefs/main.npdm").read_bytes()[0x20:0x30].rstrip(b"\0") == b"HubVideo"
assert control[0x3060:0x3070].rstrip(b"\0").decode() == version
assert struct.unpack_from("<Q", control, 0x3078)[0] == TITLE_ID
icon_path = base / "control/icon_AmericanEnglish.dat"
with Image.open(icon_path) as icon:
    assert icon.format == "JPEG" and icon.size == (256, 256)
    assert not icon.info.get("progressive") and "icc_profile" not in icon.info
    icon.verify()
if is_native and tuple(map(int, version.split("."))) >= (2, 1, 0):
    assert struct.unpack_from("<I", control, 0x302C)[0] == (1 << len(CONTROL_LANGUAGES)) - 1
    icon_bytes = icon_path.read_bytes()
    assert len(icon_bytes) <= 102400
    for index, language in enumerate(CONTROL_LANGUAGES):
        assert control[index * 0x300:(index + 1) * 0x300] == control[:0x300]
        assert (icon_path.parent / f"icon_{language}.dat").read_bytes() == icon_bytes
nro = (bundle / "HubVideo.nro").read_bytes()
assert nro[16:20] == b"NRO0"
if is_native:
    assert {f.name for f in bundle.iterdir()} == {"HubVideo.nro"}
    assert b"romfs:/hub/ca.pem" in nro and b"media-api.json" in nro
else:
    cfg = ConfigParser(interpolation=None)
    cfg.read(bundle / "config.ini", encoding="utf8")
    assert cfg["Main"]["dbpath"] == "/config/HubVideo/history.db"
    assert "Hub - LAN" in cfg["Network"]
    assert ("Hub - Orange Pi" in cfg["Network"]) == (version == "1.1.0")
    assert nro[HTTP_LENGTH_OFFSET:HTTP_LENGTH_OFFSET + len(NEW_HTTP_LENGTH)] == NEW_HTTP_LENGTH
    ranges = LAYOUT.unpack_from(nro, FONT_TABLE)
    coverage = {x for lo, hi in zip(ranges[::2], ranges[1::2]) if lo
                for x in range(lo, hi + 1)}
    assert chinese_codepoints((bundle / "langs/nxmp-cn-s.json").read_text("utf-8-sig")) <= coverage
assert (base / "exefs/main").read_bytes()[:4] == b"NSO0"
elf = (build / "HubVideo.elf").read_bytes()
root = ROOT
assert root.encode() + b"/runtime-" in elf
if is_native:
    assert b"/config/HubVideo\x00" in nro
assert b"sdmc:/hbmenu.nro" not in elf
verify_package(Path(sys.argv[2]))
