#!/usr/bin/env python3
"""Read-only full 2 MB SPI NOR flash backup for ATORCH T3 (AC707N / BR35).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Never writes to flash. Executes all verification reads inside a single
BR35UBOOT1.00 session (so stock firmware cannot append FlashDB/VM state in
>= 0x138000 between passes), verifies identical SHA-256 hashes, then resets:
  jluboottool.py --chip br35 "read 0x0 0x200000 <out_1>" "read 0x0 0x200000 <out_2>"
  jluboottool.py --chip br35 reset
"""
from __future__ import annotations

import argparse
import datetime as dt
import pathlib
import subprocess
import sys

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from t3_uboot_common import (
    DEFAULT_FLASH_SIZE as DEFAULT_SIZE,
    PROBE_SCRIPT,
    REPO_ROOT,
    TOOL_DIR,
    build_uboot_base_cmd,
    ensure_uboot,
    reset_uboot_device,
    sha256_file,
    wait_for_uboot_sg,
)


def verify_dump(out_path: pathlib.Path, size: int) -> str:
    """Validate dump size, AC707N header, NVRAM region summary, and write .sha256 sidecar."""
    if not out_path.exists():
        raise RuntimeError(f"Dump file missing: {out_path}")
    actual = out_path.stat().st_size
    if actual != size:
        raise RuntimeError(f"Unexpected dump size for {out_path}: {actual} != {size}")

    data = out_path.read_bytes()
    hdr = data[0x10:0x16]
    print(f"[t3_backup] Header @ 0x10 ({out_path.name}): {hdr!r}")
    if b"AC707N" not in data[0x00:0x40]:
        raise RuntimeError(f"AC707N header not found in 0x00..0x40 of {out_path}")

    tail = data[0x138000:]
    non_ff = sum(1 for b in tail if b != 0xFF)
    print(f"[t3_backup] VM/BTIF/key_mac (>= 0x138000): {non_ff} / {len(tail)} bytes != 0xFF")

    digest = sha256_file(out_path)
    sha_path = pathlib.Path(f"{out_path}.sha256")
    sha_path.write_text(f"{digest}  {out_path.name}\n", encoding="ascii")
    print(f"[t3_backup] OK {out_path} ({actual} B) SHA-256={digest}")
    return digest


def dump_session(
    out_paths: list[pathlib.Path],
    size: int,
    device: str | None,
    skip_reboot: bool,
    no_reset: bool,
    vh_port: str | None,
) -> tuple[list[tuple[pathlib.Path, str]], bool]:
    """Run all requested full-flash reads inside one halted UBOOT session, then reset.

    Returns ([(path, sha256), ...], verified_ok). Any error after entering UBOOT still
    resets the device back to APP mode via finally unless --no-reset is set.
    """
    for p in out_paths:
        p.parent.mkdir(parents=True, exist_ok=True)

    ensure_uboot(skip_reboot=skip_reboot, vh_port=vh_port, tag="t3_backup")

    base_cmd = build_uboot_base_cmd(device=device)

    hashes: list[tuple[pathlib.Path, str]] = []
    verified_ok = False
    try:
        read_cmds = [f"read 0x0 0x{size:x} {p}" for p in out_paths]
        print(
            f"[t3_backup] Reading 0x{size:x} bytes x{len(out_paths)} in a single UBOOT session "
            "(no intervening APP boot)..."
        )
        res = subprocess.run(base_cmd + read_cmds, cwd=str(TOOL_DIR))
        if res.returncode != 0:
            raise RuntimeError(f"jluboottool.py read failed (rc={res.returncode})")

        for p in out_paths:
            hashes.append((p, verify_dump(p, size)))

        unique = {h for _, h in hashes}
        if len(hashes) == 1:
            print(
                f"[t3_backup] OK: 1 dump captured (not cross-verified; pass --count 2 "
                f"for dual-read verification, SHA-256={next(iter(unique))})"
            )
            verified_ok = True
        elif len(unique) != 1:
            print("[t3_backup] ERROR: SHA-256 mismatch across dumps!", file=sys.stderr)
            for p, h in hashes:
                print(f"  {h}  {p}", file=sys.stderr)
            verified_ok = False
        else:
            print(f"[t3_backup] VERIFIED: all {len(hashes)} dumps identical (SHA-256={next(iter(unique))})")
            verified_ok = True
    finally:
        if not no_reset:
            reset_uboot_device(base_cmd, tag="t3_backup")

    return hashes, verified_ok


def main() -> int:
    parser = argparse.ArgumentParser(description="Read-only 2 MB flash backup for ATORCH T3")
    parser.add_argument("--out-dir", type=pathlib.Path, default=REPO_ROOT / "backups")
    parser.add_argument("--prefix", default="t3_flash_backup")
    parser.add_argument("--count", type=int, default=2, help="Number of dumps to take and compare")
    parser.add_argument("--device", default=None, help="Explicit /dev/sgX device path")
    parser.add_argument("--vh-port", default=None, help="Optional VirtualHere port address (e.g. hub.123) to auto-reattach on reboot")
    parser.add_argument("--skip-reboot", action="store_true", help="Device is already in BR35UBOOT1.00")
    parser.add_argument("--no-reset", action="store_true", help="Leave device in BR35UBOOT1.00 after backup")
    args = parser.parse_args()

    if args.count < 1:
        print("[t3_backup] ERROR: --count must be >= 1", file=sys.stderr)
        return 2

    out_dir = args.out_dir.expanduser().resolve()
    ts = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    out_paths = [out_dir / f"{args.prefix}_{ts}_{i}.bin" for i in range(1, args.count + 1)]
    try:
        _, verified_ok = dump_session(
            out_paths=out_paths,
            size=DEFAULT_SIZE,
            device=args.device,
            skip_reboot=args.skip_reboot,
            no_reset=args.no_reset,
            vh_port=args.vh_port,
        )
    except Exception as exc:
        print(f"[t3_backup] ERROR: {exc}", file=sys.stderr)
        return 1

    return 0 if verified_ok else 1


if __name__ == "__main__":
    sys.exit(main())
