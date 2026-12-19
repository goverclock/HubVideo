"""Prepare the standalone home-menu title from the native Hub client."""
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from zipfile import ZipFile
import argparse
import json
import os
import shutil
import struct
import sys
from PIL import Image
from nxmp_fonts import with_chinese_fonts
from nxmp_http import with_safe_http_directory

PROJECT = Path(__file__).resolve().parents[1]
WORKSPACE = PROJECT.parent
STATE = WORKSPACE / ".hub-switch-build"
sys.path.insert(0, str(PROJECT))
from make_client import PLAYER_ARCHIVE_SHA, nxmp_config, set_homebrew_title

TITLE_ID = 0x05C820C3AA1E0000
ROOT = "sdmc:/config/HubVideo"
CONTROL_LANGUAGES = (
    "AmericanEnglish", "BritishEnglish", "Japanese", "French",
    "German", "LatinAmericanSpanish", "Spanish", "Italian",
    "Dutch", "CanadianFrench", "Portuguese", "Russian",
    "Korean", "TraditionalChinese", "SimplifiedChinese", "BrazilianPortuguese",
)


def asset_header(root, runtime, bundle):
    lines = [
        f'#define HUB_ROOT "{root}"',
        f'#define HUB_RUNTIME "{runtime}"',
        '#define HUB_TARGET HUB_RUNTIME "/HubVideo.nro"',
        'typedef struct { const char *name; size_t size; int editable; unsigned char digest[32]; } HubAsset;',
        'static const HubAsset HUB_ASSETS[] = {',
    ]
    for item in sorted(bundle.rglob("*")):
        if not item.is_file():
            continue
        relative = item.relative_to(bundle).as_posix()
        size = item.stat().st_size
        digest = ", ".join(f"0x{byte:02x}" for byte in sha256(item.read_bytes()).digest())
        editable = int(relative in {"config.ini", "eqpresets.ini"})
        lines.append(f'    {{"{relative}", {size}u, {editable}, {{{digest}}}}},')
    return "\n".join(lines + ["};", ""])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("output", type=Path)
    variant = cli.add_mutually_exclusive_group()
    variant.add_argument("--live-relay", action="store_true")
    variant.add_argument("--hubvideo-nro", type=Path)
    args = cli.parse_args()
    out = args.output.resolve()
    if out.exists():
        cli.error("Choose a new output directory")
    build = out / "build"
    bundle = build / "package/romfs/bundle"
    bundle.mkdir(parents=True)
    if args.hubvideo_nro:
        root = ROOT
        nro = args.hubvideo_nro.read_bytes()
        # Fail before packaging if build paths leaked into the distributable.
        for local_dir in (WORKSPACE, Path.home()):
            for path in {str(local_dir), local_dir.as_posix()}:
                if any(path.encode(enc) in nro for enc in ("utf-8", "utf-16-le")):
                    raise ValueError("HubVideo contains a local build path")
        length, = struct.unpack_from("<I", nro, 0x18)
        if nro[0x10:0x14] != b"NRO0" or nro[length:length + 4] != b"ASET":
            raise ValueError("Expected the HubVideo NRO")
        _, _, pos, size = struct.unpack_from("<4Q", nro, length + 8)
        metadata = nro[length + pos:length + pos + size]
        if size != 0x4000 or metadata[:0x200].split(b"\0", 1)[0] != b"HubVideo":
            raise ValueError("Expected HubVideo title metadata")
        version = metadata[0x3060:0x3070].split(b"\0", 1)[0].decode("ascii")
        cfg = b""
    else:
        root = ROOT
        nro, cfg, version = prepare_nxmp_bundle(bundle, args.live_relay)
    (bundle / "HubVideo.nro").write_bytes(nro)
    runtime = root + "/runtime-" + sha256(nro + cfg).hexdigest()[:12]
    (build / "payload.h").write_text(asset_header(root, runtime, bundle), encoding="ascii")
    template = Path(os.environ.get("HUB_NTON_ASSETS", WORKSPACE / "deps/NTON/nton/assets"))
    for part in ("control", "exefs", "logo"):
        (build / "package" / part).mkdir()
    for file in ("logo/NintendoLogo.png", "logo/StartupMovie.gif"):
        shutil.copyfile(template / file, build / "package" / file)
    npdm = bytearray((template / "exefs/main.npdm").read_bytes())
    aci, _, acid, _ = struct.unpack_from("<4I", npdm, 0x70)
    if npdm[aci:aci + 4] != b"ACI0" or npdm[acid + 0x200:acid + 0x204] != b"ACID":
        raise ValueError("Unexpected program metadata template")
    npdm[0x20:0x30] = b"HubVideo".ljust(16, b"\0")
    struct.pack_into("<Q", npdm, aci + 0x10, TITLE_ID)
    struct.pack_into("<QQ", npdm, acid + 0x210, TITLE_ID, TITLE_ID)
    (build / "package/exefs/main.npdm").write_bytes(npdm)

    length, = struct.unpack_from("<I", nro, 0x18)
    icon, icon_size, pos, size = struct.unpack_from("<4Q", nro, length + 8)
    control = bytearray(nro[length + pos:length + pos + size])
    control[0x3025] = 0
    for offset in (0x3038, 0x3078, *range(0x30B0, 0x30F0, 8)):
        struct.pack_into("<Q", control, offset, TITLE_ID)
    struct.pack_into("<Q", control, 0x3070, TITLE_ID + 0x1000)
    struct.pack_into("<QQ", control, 0x3080, 0, 0)
    control[0x30F0:0x30F2] = bytes((2, 0))
    languages = CONTROL_LANGUAGES if args.hubvideo_nro else ("AmericanEnglish",)
    if args.hubvideo_nro:
        if control[0x3215]:
            raise ValueError("Expected uncompressed application title data")
        control[:0x3000] = control[:0x300] * len(languages)
        struct.pack_into("<I", control, 0x302C, (1 << len(languages)) - 1)
    control_dir = build / "package/control"
    (control_dir / "control.nacp").write_bytes(control)
    # The upstream NRO uses a progressive JPEG. Match the baseline encoding
    # used by the HOME Menu icons already verified on this console.
    icon_data = BytesIO()
    with Image.open(BytesIO(nro[length + icon:length + icon + icon_size])) as image:
        if image.size != (256, 256):
            raise ValueError("Unexpected source icon dimensions")
        image.convert("RGB").save(icon_data, format="JPEG", quality=93, subsampling=0,
                                  progressive=False, optimize=False)
    for language in languages:
        (control_dir / f"icon_{language}.dat").write_bytes(icon_data.getvalue())

    launcher = PROJECT / "nsp/launcher"
    shutil.copytree(launcher / "src", out / "src")
    shutil.copyfile(PROJECT / "nsp/cache.c", out / "src/cache.c")
    shutil.copytree(launcher / "tools", out / "tools")
    (out / "VERSION").write_text(version + "\n")
    print(f"Prepared HubVideo {version} for {TITLE_ID:016X}")


def prepare_nxmp_bundle(bundle, live_relay):
    source = STATE / "nxmp-0.9.3.zip"
    if sha256(source.read_bytes()).hexdigest() != PLAYER_ARCHIVE_SHA:
        raise ValueError("Unexpected upstream player")
    lan = json.loads((STATE / "hub-video.local.json").read_text(encoding="utf8"))
    relay = json.loads((STATE / "hub-relay.local.json").read_text(encoding="utf8")) if live_relay else None
    version = "1.1.0" if relay else "1.0.4"
    with ZipFile(source) as player:
        upstream = with_safe_http_directory(player.read("nxmp/nxmp.nro"))
        chinese = player.read("nxmp/langs/nxmp-cn-s.json").decode("utf-8-sig")
        player_with_fonts = with_chinese_fonts(upstream, chinese, lan["library"])
        nro = set_homebrew_title(player_with_fonts, version)
        cfg = nxmp_config(player.read("nxmp/config.ini"), lan, "/config/HubVideo", relay)
        (bundle / "config.ini").write_bytes(cfg)
        for item in player.infolist():
            name = item.filename.removeprefix("nxmp/")
            if not item.is_dir() and (name.startswith(("langs/", "mpv/")) or name == "eqpresets.ini"):
                path = bundle / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(player.read(item))
    return nro, cfg, version


if __name__ == "__main__":
    main()
