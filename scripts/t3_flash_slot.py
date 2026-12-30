#!/usr/bin/env python3
"""Readback-verified 0x5000 slot flasher for ATORCH T3 (AC707N / BR35).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

SAFETY:
  - Strictly enforces slot size <= 0x133000 (0x5000..0x138000) so VM/BTIF/EXIF/
    key_mac at >= 0x138000 can NEVER be overwritten.
  - Refuses a slot built for another meter model than the firmware found in the device.
  - Reads back exact written length from 0x5000 and compares SHA-256 before reset.
"""
from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys
import tempfile

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from t3_model import MODELS, detect_slot_model
from t3_uboot_common import (
    APP_SLOT_MAX_SIZE,
    APP_SLOT_OFFSET,
    PROBE_SCRIPT,
    REPO_ROOT,
    T3_PIDS,
    T3_VID,
    TOOL_DIR,
    UbootError,
    build_uboot_base_cmd,
    ensure_uboot,
    get_usb_backend,
    reset_uboot_device,
    sha256_file,
    validate_slot_file,
    wait_for_uboot_sg,
)


def read_app_product() -> str:
    """Return the USB product name of a meter in APP mode, or "" if there is none."""
    try:
        import usb.core
        import usb.util

        backend = get_usb_backend()
        for pid in T3_PIDS:
            dev = usb.core.find(idVendor=T3_VID, idProduct=pid, backend=backend)
            if dev is not None:
                return usb.util.get_string(dev, dev.iProduct) or ""
    except Exception:
        pass  # t3_uboot_probe.py reports USB problems next
    return ""


def main() -> int:
    parser = argparse.ArgumentParser(description="Flash & readback-verify T3 0x5000 slot")
    parser.add_argument("--slot", type=pathlib.Path, required=True, help="Packed slot .bin")
    parser.add_argument("--vh-port", default=None, help="Optional VirtualHere port (e.g. hub.123)")
    parser.add_argument("--device", default=None, help="Explicit /dev/sgX path")
    parser.add_argument("--skip-reboot", action="store_true", help="Device is already in BR35UBOOT1.00")
    parser.add_argument("--retries", type=int, default=3, help="Max write+verify attempts on transient USB drop (default 3)")
    parser.add_argument("--model", choices=MODELS, default=None,
                        help="Model of the connected meter; only needed when its firmware cannot be recognised")
    args = parser.parse_args()

    slot = args.slot.expanduser().resolve()
    try:
        size = validate_slot_file(slot)
    except ValueError as exc:
        print(f"[t3_flash] ERROR: {exc}", file=sys.stderr)
        return 1

    slot_model = detect_slot_model(slot.read_bytes())
    if slot_model is None and args.model is None:
        print("[t3_flash] ERROR: cannot tell which meter this slot is for. "
              "If you are sure, name the connected meter with --model.", file=sys.stderr)
        return 1
    if slot_model and args.model and slot_model != args.model:
        print(f"[t3_flash] ERROR: this slot is for {slot_model}, not {args.model}.", file=sys.stderr)
        return 1

    want_sha = sha256_file(slot)
    print(f"[t3_flash] Slot: {slot} ({size} B = 0x{size:x}, SHA-256={want_sha})")
    print(f"[t3_flash] Write range: 0x{APP_SLOT_OFFSET:x}..0x{APP_SLOT_OFFSET + size:x} (< 0x138000 VM boundary)")

    # Stock XT369P firmware also runs on the D5P, which has another current scale. Only the USB name differs.
    if not args.skip_reboot and "D5P" in read_app_product():
        print("[t3_flash] ERROR: the connected meter is a D5P, which is not supported.", file=sys.stderr)
        return 7

    try:
        ensure_uboot(skip_reboot=args.skip_reboot, vh_port=args.vh_port, tag="t3_flash")
    except UbootError as exc:
        print(f"[t3_flash] ERROR: {exc}", file=sys.stderr)
        return exc.exit_code

    max_attempts = max(1, args.retries)
    with tempfile.TemporaryDirectory() as td:
        verify_path = pathlib.Path(td) / "readback.bin"
        base_cmd = build_uboot_base_cmd(device=args.device)

        if args.model is None:
            old_path = pathlib.Path(td) / "installed.bin"
            print("[t3_flash] Reading the installed firmware to check the meter model...")
            res = subprocess.run(
                base_cmd + [f"read 0x{APP_SLOT_OFFSET:x} 0x{APP_SLOT_MAX_SIZE:x} {old_path}"], cwd=str(TOOL_DIR)
            )
            if res.returncode != 0 or not old_path.exists() or old_path.stat().st_size != APP_SLOT_MAX_SIZE:
                print("[t3_flash] ERROR: could not read the installed firmware. Nothing was written.", file=sys.stderr)
                return 4
            dev_model = detect_slot_model(old_path.read_bytes())
            if dev_model != slot_model:
                print(
                    f"[t3_flash] ERROR: this slot is for {slot_model}, but the meter runs "
                    f"{dev_model or 'unrecognised'} firmware. Nothing was written.\n"
                    "  If you are sure which meter is connected, name it with --model.",
                    file=sys.stderr,
                )
                reset_uboot_device(base_cmd, tag="t3_flash")
                return 7
            print(f"[t3_flash] Meter model: {dev_model}")

        # R1-10 + R2-02: write + readback BEFORE reset, with UBOOT re-wait & retry on transient USB drop
        wr_cmd = base_cmd + [
            f"write 0x{APP_SLOT_OFFSET:x} {slot}",
            f"read 0x{APP_SLOT_OFFSET:x} 0x{size:x} {verify_path}",
        ]
        verified = False
        last_rc = 4
        for attempt in range(1, max_attempts + 1):
            if verify_path.exists():
                verify_path.unlink()
            print(f"[t3_flash] Attempt {attempt}/{max_attempts}: writing slot to 0x5000 and reading back (staying in UBOOT)...")
            res = subprocess.run(wr_cmd, cwd=str(TOOL_DIR))
            if res.returncode != 0:
                print(f"[t3_flash] WARNING: write/read failed (rc={res.returncode}) on attempt {attempt}/{max_attempts}", file=sys.stderr)
                last_rc = 4
            elif not verify_path.exists() or verify_path.stat().st_size != size:
                print(f"[t3_flash] WARNING: readback file missing or truncated on attempt {attempt}/{max_attempts}", file=sys.stderr)
                last_rc = 5
            else:
                got_sha = sha256_file(verify_path)
                if got_sha == want_sha:
                    verified = True
                    break
                print(
                    f"[t3_flash] WARNING: readback SHA-256 mismatch on attempt {attempt}/{max_attempts}!\n"
                    f"  want: {want_sha}\n  got:  {got_sha}",
                    file=sys.stderr,
                )
                last_rc = 6

            if attempt < max_attempts:
                print("[t3_flash] Waiting for BR35UBOOT1.00 to re-enumerate before retry...")
                if not wait_for_uboot_sg(timeout_s=20, vh_port=args.vh_port, tag="t3_flash"):
                    print("[t3_flash] ERROR: UBOOT device did not return for retry; see docs/INSTALL.md (Recovery & Rollback).", file=sys.stderr)
                    return last_rc

        if not verified:
            print("[t3_flash] ERROR: all write+verify attempts failed. Device kept in UBOOT (no reset).", file=sys.stderr)
            return last_rc

        print(f"[t3_flash] VERIFIED OK: readback SHA-256 matches {want_sha}. Resetting device...")
        reset_uboot_device(base_cmd, tag="t3_flash")

    print("[t3_flash] Done. Device reset into verified firmware.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
