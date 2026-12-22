#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""Health check for ATORCH T3 unified BLE-to-TCP SCPI gateway.

Connects to localhost:<port>, queries *IDN?, and restarts the gateway systemd
service only on genuine daemon failure (socket refused/timeout or hung BLE
transaction). If an ATE client already holds the single TCP slot ("Port already
in use") or the meter is powered off ("BLE not connected"), treats the gateway
daemon as healthy unless --require-ble is explicitly set.
"""

import argparse
import configparser
import re
import socket
import subprocess
import sys
from typing import Optional, Tuple

_INSTANCE_NAME_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,31}$")


def resolve_target_from_config(config_path: str,
                               instance: Optional[str] = None) -> Tuple[str, int, str]:
    cp = configparser.ConfigParser()
    if not cp.read(config_path, encoding="utf-8"):
        raise FileNotFoundError(f"Config file not found or unreadable: {config_path}")
    if "gateway" not in cp:
        raise ValueError("Missing [gateway] section in config")
    gw = cp["gateway"]
    if instance is not None:
        inst_name = instance.strip()
        if not _INSTANCE_NAME_RE.match(inst_name):
            raise ValueError(f"Invalid instance name {inst_name!r}")
        sec = f"instance:{inst_name}"
        if sec not in cp:
            raise ValueError(f"Missing [{sec}] section in {config_path}")
        bind_host = cp[sec].get("bind_host", gw.get("bind_host", "0.0.0.0")).strip()
        port = cp.getint(sec, "port", fallback=cp.getint("gateway", "port", fallback=5026))
        service = f"t3-ble-gateway@{inst_name}.service"
    else:
        bind_host = gw.get("bind_host", "0.0.0.0").strip()
        port = cp.getint("gateway", "port", fallback=5026)
        service = "t3-ble-gateway.service"
    host = "127.0.0.1" if bind_host in ("", "0.0.0.0", "::", "*") else bind_host
    return host, port, service


def check_once(host: str, port: int, timeout: float,
               require_ble: bool = False) -> Tuple[bool, str]:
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
    if line == "BLE not connected":
        if require_ble:
            return False, "BLE not connected"
        return True, "standby (BLE not connected)"
    if line.startswith("ATORCH,T3,"):
        return True, f"ok ({line})"
    return False, f"unexpected response: {line!r}"


def main(argv: Optional[list] = None) -> int:
    ap = argparse.ArgumentParser(description="ATORCH T3 SCPI gateway health check")
    ap.add_argument("--config", default=None, help="Optional INI config path (/etc/t3-ble-gateway.conf)")
    ap.add_argument("--instance", default=None, help="Optional [instance:<name>] section")
    ap.add_argument("--host", default=None)
    ap.add_argument("--port", type=int, default=None)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--service", default=None)
    ap.add_argument("--no-restart", action="store_true")
    ap.add_argument("--quiet", "-q", action="store_true", help="Suppress stdout when healthy")
    ap.add_argument("--require-ble", action="store_true", help="Fail if BLE meter is absent/disconnected")
    args = ap.parse_args(argv)

    cfg_host, cfg_port, cfg_service = "127.0.0.1", 5026, "t3-ble-gateway.service"
    if args.config is not None or args.instance is not None:
        cfg_path = args.config or "/etc/t3-ble-gateway.conf"
        try:
            cfg_host, cfg_port, cfg_service = resolve_target_from_config(cfg_path, args.instance)
        except Exception as exc:
            print(f"[t3-scpi-healthcheck] FAIL: config error: {exc}", file=sys.stderr)
            return 2

    host = args.host if args.host is not None else cfg_host
    port = args.port if args.port is not None else cfg_port
    service = args.service if args.service is not None else cfg_service

    ok, msg = check_once(host, port, args.timeout, require_ble=args.require_ble)
    if ok:
        if not args.quiet:
            print(f"[t3-scpi-healthcheck] {msg}")
        return 0

    print(f"[t3-scpi-healthcheck] FAIL: {msg}", file=sys.stderr)
    if not args.no_restart:
        print(f"[t3-scpi-healthcheck] Restarting {service}...", file=sys.stderr)
        subprocess.run(["/usr/bin/systemctl", "restart", service], check=False)
    return 1


if __name__ == "__main__":
    sys.exit(main())
