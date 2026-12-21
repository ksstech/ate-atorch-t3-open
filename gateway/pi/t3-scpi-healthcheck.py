#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""Health check for ATORCH T3 unified BLE-to-TCP SCPI gateway.

Connects to localhost:<port>, queries *IDN?, and restarts t3-ble-gateway.service
if the BLE gateway is down or unresponsive. If an ATE client already holds the
single TCP slot ("Port already in use"), treats the gateway as healthy so
active measurements are never disrupted.
"""

import argparse
import socket
import subprocess
import sys


def check_once(host: str, port: int, timeout: float) -> tuple[bool, str]:
    try:
        with socket.create_connection((host, port), timeout=timeout) as sock:
            sock.settimeout(timeout)
            sock.sendall(b"*IDN?\n")
            buf = b""
            while not buf.endswith(b"\n") and len(buf) < 512:
                chunk = sock.recv(512)
                if not chunk:
                    break
                buf += chunk
            line = buf.decode("ascii", errors="replace").strip()
    except OSError as exc:
        return False, f"socket error: {exc}"

    if "Port already in use" in line:
        return True, "busy (client connected)"
    if line.startswith("ATORCH,T3,"):
        return True, f"ok ({line})"
    return False, f"unexpected response: {line!r}"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5026)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--service", default="t3-ble-gateway.service")
    ap.add_argument("--no-restart", action="store_true")
    args = ap.parse_args()

    ok, msg = check_once(args.host, args.port, args.timeout)
    if ok:
        print(f"[t3-scpi-healthcheck] {msg}")
        return 0

    print(f"[t3-scpi-healthcheck] FAIL: {msg}", file=sys.stderr)
    if not args.no_restart:
        print(f"[t3-scpi-healthcheck] Restarting {args.service}...", file=sys.stderr)
        subprocess.run(["/usr/bin/systemctl", "restart", args.service], check=False)
    return 1


if __name__ == "__main__":
    sys.exit(main())
