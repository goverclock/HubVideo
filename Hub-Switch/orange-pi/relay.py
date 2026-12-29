# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""Run the local read-only source and reconnect the private Pi tunnel when necessary."""
from pathlib import Path
import argparse
import ipaddress
import json
import subprocess
import sys
from threading import Thread
from time import sleep

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from hub_video import HubHTTPServer, Library


def supervise(config_path):
    cfg = json.loads(config_path.read_text(encoding="utf-8"))
    source = Library(Path(cfg["library"]), cfg["token"], cfg["prefix"])
    permitted = ipaddress.IPv4Network("127.0.0.0/8")
    ssh = [
        "ssh.exe", "-NT", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
        "-o", "ConnectTimeout=8", "-o", "ExitOnForwardFailure=yes",
        "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=3",
        "-o", "HostName=" + str(ipaddress.IPv4Address(cfg["pi_address"])),
        "-R", f"127.0.0.1:18765:127.0.0.1:{int(cfg['port'])}", cfg.get("ssh_alias", "hub-media"),
    ]
    with HubHTTPServer(("127.0.0.1", cfg["port"]), source, permitted) as server:
        Thread(target=server.serve_forever, daemon=True).start()
        while True:
            # Closing the Windows source should also close its SSH forwarding socket.
            with subprocess.Popen(ssh, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                  stderr=sys.stderr, creationflags=subprocess.CREATE_NO_WINDOW) as tunnel:
                try:
                    status = tunnel.wait()
                except KeyboardInterrupt:
                    tunnel.terminate()
                    return
            print(f"Tunnel exited ({status}), retrying in 5 seconds.", flush=True)
            sleep(5)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--config", type=Path, required=True)
    supervise(cli.parse_args().config)
