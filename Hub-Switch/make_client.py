"""Build the Switch SD-card ZIP from the verified upstream NXMP release."""
import argparse
from configparser import ConfigParser
from hashlib import sha256
from io import StringIO
import json
from pathlib import Path
import secrets
import struct
from zipfile import ZipFile, ZIP_DEFLATED

PLAYER_ARCHIVE_SHA = "9a1dec7af9721ca6ad9f83788f9df0721f5be35017e719f08ff5bac0839d1b3f"


def set_homebrew_title(nro: bytes, version: str = "1.0.0") -> bytes:
    data = bytearray(nro)
    size, = struct.unpack_from("<I", data, 0x18)
    magic, asset_version, icon, icon_length, nacp, length, romfs, romfs_length = struct.unpack_from(
        "<4sI6Q", data, size
    )
    if (data[16:20] != b"NRO0" or magic != b"ASET" or asset_version != 0 or length != 0x4000
            or icon + icon_length > nacp or nacp + length > romfs
            or size + romfs + romfs_length != len(data)):
        raise ValueError("Unexpected upstream NRO layout")
    for lang in range(16):
        pos = size + nacp + lang * 0x300
        data[pos:pos + 0x200] = b"HubVideo".ljust(0x200, b"\0")
        data[pos + 0x200:pos + 0x300] = b"Based on NXMP (proconsule and darkxex)".ljust(0x100, b"\0")
    data[size + nacp + 0x3060:size + nacp + 0x3070] = version.encode("ascii").ljust(16, b"\0")
    return bytes(data)


def nxmp_config(base: bytes, cfg: dict, data_path="/switch/HubVideo", relay=None) -> bytes:
    parser = ConfigParser(interpolation=None)
    parser.optionxform = str
    parser.read_string(base.decode("utf-8-sig"))
    parser["Main"].update({
        "startpath": data_path,
        "dbpath": data_path + "/history.db",
        "enabled_extensions": ".mp4",
        "touchenable": "true",
        "playeswipeseek": "true",
        "shortseek": "5",
        "longseek": "60",
        "usedb": "true",
        "hwdec": "true",
        "useoc": "false",
        "intlangstr": "./langs/nxmp-cn-s.json",
    })
    parser.remove_section("Network")
    parser["Network"] = {"Hub - LAN": f"http://{cfg['bind']}:{cfg['port']}/{cfg['token']}"}
    if relay:
        parser["Network"]["Hub - Orange Pi"] = f"{relay['origin']}/{relay['prefix']}/{relay['token']}"
    out = StringIO()
    parser.write(out)
    return out.getvalue().encode("utf-8")


def main():
    from hub_video import Library, private_network

    cli = argparse.ArgumentParser(description=__doc__)
    for name in ("player", "config", "library", "out"):
        cli.add_argument("--" + name, type=Path, required=True)
    cli.add_argument("--bind", required=True)
    cli.add_argument("--subnet", required=True)
    cli.add_argument("--port", type=int, default=8765)
    args = cli.parse_args()
    private_network(args.bind, args.subnet)
    if not 1024 <= args.port <= 65535:
        cli.error("Choose a port from 1024 to 65535")
    if args.out.exists():
        cli.error("Output ZIP already exists")
    raw = args.player.read_bytes()
    if sha256(raw).hexdigest() != PLAYER_ARCHIVE_SHA:
        cli.error("Expected the verified NXMP v0.9.3 release archive")
    old = json.loads(args.config.read_text(encoding="utf-8")) if args.config.exists() else {}
    token = old.get("token") or secrets.token_urlsafe(32)
    library = Library(args.library, token)
    cfg = {
        "library": str(library.root), "bind": args.bind, "subnet": args.subnet,
        "port": args.port, "token": token,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    prefix = "switch/HubVideo/"
    with ZipFile(args.player) as original, ZipFile(args.out, "x", ZIP_DEFLATED, compresslevel=3) as sd:
        sd.writestr(prefix + "HubVideo.nro", set_homebrew_title(original.read("nxmp/nxmp.nro")))
        sd.writestr(prefix + "config.ini", nxmp_config(original.read("nxmp/config.ini"), cfg))
        for info in original.infolist():
            rel = info.filename.removeprefix("nxmp/")
            if not info.is_dir() and (rel.startswith(("langs/", "mpv/")) or rel == "eqpresets.ini"):
                sd.writestr(prefix + rel, original.read(info))
        credits = Path(__file__).resolve().parent / "NXMP.md"
        sd.write(credits, prefix + "NXMP.md")
    args.config.parent.mkdir(parents=True, exist_ok=True)
    staged = args.config.with_suffix(".tmp")
    staged.write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    staged.replace(args.config)
    print(f"Prepared Switch ZIP at {args.out} and PC service config at {args.config}.")


if __name__ == "__main__":
    main()
