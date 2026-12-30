#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""Closed-loop UI test harness for ATORCH T3 Open Firmware (unified build).

Unlocks disruptive DIAG:* commands at runtime with SYST:DIAG ON (and always
re-locks with SYST:DIAG OFF on exit), drives the T3 UI over LAN TCP SCPI
(<pi-host>:5026) using DIAG:TOUCh:TAP / DIAG:ROTate / DIAG:UI:STATe?, and
optionally captures USB camera frames via SSH from <pi-ssh>:/dev/video0.
"""
from __future__ import annotations

import argparse
import pathlib
import socket
import subprocess
import sys
import time


def scpi_send(sock: socket.socket, cmd: str) -> None:
    sock.sendall((cmd + "\n").encode("ascii"))


def scpi_query(sock: socket.socket, cmd: str) -> str:
    scpi_send(sock, cmd)
    buf = b""
    while not buf.endswith(b"\n"):
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf += chunk
    return buf.decode("ascii", errors="replace").strip()


def capture_frame(pi_host: str, out_path: pathlib.Path) -> None:
    remote_tmp = f"/tmp/{out_path.name}"
    cmd = (
        f"v4l2-ctl -d /dev/video0 --set-fmt-video=width=1280,height=720,"
        f"pixelformat=MJPG --stream-mmap --stream-skip=4 --stream-count=1 "
        f"--stream-to={remote_tmp}"
    )
    subprocess.run(
        ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", pi_host, cmd],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    subprocess.run(
        ["scp", "-q", f"{pi_host}:{remote_tmp}", str(out_path)],
        check=True,
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5026)
    ap.add_argument("--pi-ssh", default=None, help="Optional user@host for remote /dev/video0 capture")
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--no-camera", action="store_true")
    args = ap.parse_args()

    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Sequence: (name, command, expected_substr)
    # Updated for v0.5.1 2x3 MENU/GRAPHS tiles, 2x2 VIBMENU, and cycle_page ring:
    # HOME -> VI -> VP -> IP -> USB -> RIPP -> VIB -> ATT -> MIC -> SPEC -> BARO -> ABOUT -> DIAG
    steps = [
        ("01_home",        "DIAG:UI:PAGE HOME",       "PAGE=HOME"),
        ("01b_home_minmax","DIAG:TOUCh:TAP 120,100",  "HOME=0"),
        ("01c_home_big",   "DIAG:TOUCh:TAP 120,100",  "HOME=2"),
        ("01d_home_hero",  "DIAG:TOUCh:TAP 120,100",  "HOME=1"),
        ("02_menu",        "DIAG:TOUCh:TAP 40,228",   "PAGE=MENU"),
        ("03_graphs",     "DIAG:TOUCh:TAP 60,55",    "PAGE=GRAPHS"),
        ("04_graph_vi",   "DIAG:TOUCh:TAP 60,55",    "PAGE=GRAPH_VI"),
        ("05_twin_60s",   "DIAG:TOUCh:TAP 228,198",  "TWIN=60"),
        ("06_quick_vp",   "DIAG:TOUCh:TAP 120,100",  "PAGE=GRAPH_VP"),
        ("07_quick_ip",   "DIAG:TOUCh:TAP 120,100",  "PAGE=GRAPH_IP"),
        ("08_graph_usb",  "DIAG:TOUCh:TAP 200,228",  "PAGE=GRAPH_USB"),
        ("09_graph_ripp", "DIAG:TOUCh:TAP 200,228",  "PAGE=GRAPH_RIPP"),
        ("10_graph_vib",  "DIAG:TOUCh:TAP 200,228",  "PAGE=GRAPH_VIB"),
        ("11_att",        "DIAG:TOUCh:TAP 200,228",  "PAGE=ATT"),
        ("12_vibmenu",    "DIAG:UI:PAGE MENU",       "PAGE=MENU"),
        ("13_vib_tile",   "DIAG:TOUCh:TAP 180,55",   "PAGE=VIBMENU"),
        ("14_baro",       "DIAG:UI:PAGE BARO",       "PAGE=BARO"),
        ("15_about",      "DIAG:TOUCh:TAP 200,228",  "PAGE=ABOUT"),
        ("16_rot90",      "DIAG:ROTate 90",          "ROT=90"),
        ("17_rot180",     "DIAG:ROTate 180",         "ROT=180"),
        ("18_rot270",     "DIAG:ROTate 270",         "ROT=270"),
        ("19_rot0_home",  "DIAG:ROTate 0",           "ROT=0"),
    ]

    with socket.create_connection((args.host, args.port), timeout=10) as s:
        s.settimeout(5.0)
        idn = scpi_query(s, "*IDN?")
        print(f"[autotest] *IDN? -> {idn}")

        # Unlock disruptive DIAG:* commands for the duration of the run
        scpi_send(s, "SYST:DIAG ON")
        if scpi_query(s, "SYST:DIAG?") != "1":
            print("[autotest] ERROR: firmware did not unlock diagnostics (SYST:DIAG? != 1)", file=sys.stderr)
            return 2

        try:
            # Dismiss the 3 s unlock advisory popup cleanly before driving UI steps
            time.sleep(0.4)
            scpi_send(s, "DIAG:TOUCh:TAP 120,120")
            time.sleep(0.3)

            # Lock to 0 deg and default HERO HOME layout first so run starts deterministic
            scpi_send(s, "DIAG:ROTate 0")
            scpi_send(s, "DISP:HOME HERO")
            time.sleep(0.5)

            failures = 0
            for name, cmd, expect in steps:
                scpi_send(s, cmd)
                if name == "19_rot0_home":
                    time.sleep(0.3)
                    scpi_send(s, "DIAG:UI:PAGE HOME")
                # Poll DIAG:UI:STATe? up to 1.5s until expected state reflects
                state = ""
                ok = False
                for _ in range(5):
                    time.sleep(0.35)
                    state = scpi_query(s, "DIAG:UI:STATe?")
                    if expect in state:
                        ok = True
                        break
                mark = "PASS" if ok else "FAIL"
                if not ok:
                    failures += 1
                print(f"[autotest] {mark} {name:14s} | cmd={cmd:24s} | state={state}")
                if not args.no_camera and args.pi_ssh:
                    img = out_dir / f"{name}.jpg"
                    capture_frame(args.pi_ssh, img)

            err = scpi_query(s, "SYST:ERR?")
            print(f"[autotest] SYST:ERR? -> {err}")
            return 1 if failures else 0
        finally:
            try:
                scpi_send(s, "SYST:DIAG OFF")
                _ = scpi_query(s, "SYST:DIAG?")
            except OSError:
                pass


if __name__ == "__main__":
    sys.exit(main())
