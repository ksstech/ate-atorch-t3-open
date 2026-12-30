#!/usr/bin/env python3
"""Readback-verified 0x5000 slot flasher for ATORCH T3 (AC707N / BR35).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

SAFETY:
  - Strictly enforces slot size <= 0x133000 (0x5000..0x138000) so VM/BTIF/EXIF/
    key_mac at >= 0x138000 can NEVER be overwritten.
  - Refuses a slot built for another meter model than the firmware found in the device.
  - Remembers the factory MAC read together with that firmware and compares it before every
    retry, so a meter swapped after a USB drop is never written.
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

from t3_model import MODELS, detect_app_model, detect_slot_model, detect_usb_model, may_be_d5p, unscramble_slot
from t3_restore_stock import validate_key_mac_8b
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
    key_mac_read_cmd,
    load_key_mac,
    read_key_mac,
    require_single_uboot,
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


def model_problem(target: str, installed: str | None, d5p_possible: bool,
                  usb_model: str | None, confirmed: str | None) -> str | None:
    """Say why a slot for the target model must not be written, or return None if it may be.

    A known mismatch is always refused. --model (confirmed) only settles what the meter cannot tell.
    """
    if installed is not None and installed != target:
        return (f"this slot is for {target}, but the meter runs {installed} firmware. If the wrong firmware "
                "was flashed before, restore the meter's own backup first (docs/INSTALL.md §10.1).")
    if confirmed == target:
        return None
    if installed is None:
        return (f"the installed firmware is not recognised. If the name printed on the meter is {target}, "
                f"run this again with --model {target}.")
    if d5p_possible and usb_model != target:
        return ("this stock firmware runs on both the XT369P and the unsupported D5P, and the USB name of the "
                "meter could not be read. If the name printed on the meter is XT369P, run this again with "
                "--model XT369P. Never do this on a D5P.")
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Flash & readback-verify T3 0x5000 slot")
    parser.add_argument("--slot", type=pathlib.Path, required=True, help="Packed slot .bin")
    parser.add_argument("--vh-port", default=None, help="Optional VirtualHere port (e.g. hub.123)")
    parser.add_argument("--device", default=None, help="Explicit /dev/sgX path")
    parser.add_argument("--skip-reboot", action="store_true", help="Device is already in BR35UBOOT1.00")
    parser.add_argument("--retries", type=int, default=3, help="Max write+verify attempts on transient USB drop (default 3)")
    parser.add_argument("--model", choices=MODELS, default=None,
                        help="Confirm the model printed on the meter, when the script cannot tell it. "
                             "Does not override a known mismatch")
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

    target = slot_model or args.model
    usb_model = None if args.skip_reboot else detect_usb_model(read_app_product())
    if usb_model is not None and usb_model != target:
        print(f"[t3_flash] ERROR: this slot is for {target}, but the connected meter is a {usb_model}. "
              "Nothing was written.", file=sys.stderr)
        return 7

    try:
        entered = ensure_uboot(skip_reboot=args.skip_reboot, vh_port=args.vh_port, tag="t3_flash")
        require_single_uboot(args.device)
    except UbootError as exc:
        print(f"[t3_flash] ERROR: {exc}", file=sys.stderr)
        return exc.exit_code
    if not entered:
        usb_model = None  # another meter was in UBOOT already, so the USB name is not from this one

    max_attempts = max(1, args.retries)
    with tempfile.TemporaryDirectory() as td:
        verify_path = pathlib.Path(td) / "readback.bin"
        base_cmd = build_uboot_base_cmd(device=args.device)

        old_path, mac_path = pathlib.Path(td) / "installed.bin", pathlib.Path(td) / "key_mac.bin"
        print("[t3_flash] Reading the installed firmware to check the meter model...")
        res = subprocess.run(
            base_cmd + [f"read 0x{APP_SLOT_OFFSET:x} 0x{APP_SLOT_MAX_SIZE:x} {old_path}", key_mac_read_cmd(mac_path)],
            cwd=str(TOOL_DIR),
        )
        key_mac = load_key_mac(mac_path)
        if (res.returncode != 0 or key_mac is None
                or not old_path.exists() or old_path.stat().st_size != APP_SLOT_MAX_SIZE):
            print("[t3_flash] ERROR: could not read the installed firmware. Nothing was written.", file=sys.stderr)
            return 4
        installed = unscramble_slot(old_path.read_bytes())
        problem = model_problem(target, detect_app_model(installed), may_be_d5p(installed), usb_model, args.model)
        if problem:
            print(f"[t3_flash] ERROR: {problem} Nothing was written.", file=sys.stderr)
            reset_uboot_device(base_cmd, tag="t3_flash")
            return 7
        print(f"[t3_flash] Meter model: {target}")
        try:
            validate_key_mac_8b(key_mac)
        except ValueError:
            print("[t3_flash] WARNING: this meter has no valid factory MAC, so it cannot be recognised again "
                  "after a USB drop. Not retrying if the write fails.", file=sys.stderr)
            max_attempts = 1

        # R1-10 + R2-02: write + readback BEFORE reset, with UBOOT re-wait & retry on transient USB drop
        wr_cmd = base_cmd + [
            f"write 0x{APP_SLOT_OFFSET:x} {slot}",
            f"read 0x{APP_SLOT_OFFSET:x} 0x{size:x} {verify_path}",
        ]
        verified = False
        last_rc = 4
        for attempt in range(1, max_attempts + 1):
            if attempt > 1:  # the meter was re-enumerated, so another one may be connected now
                try:
                    require_single_uboot(args.device)
                except UbootError as exc:
                    print(f"[t3_flash] ERROR: {exc}", file=sys.stderr)
                    return exc.exit_code
                now = read_key_mac(base_cmd, pathlib.Path(td))
                if now is None:
                    print("[t3_flash] ERROR: could not check that this is still the same meter. Not writing again.",
                          file=sys.stderr)
                    return last_rc
                if now != key_mac:
                    print("[t3_flash] ERROR: a different meter is connected now. Nothing was written to it.\n"
                          "  The first meter may be partly written: connect only that one and flash it again. If its "
                          "firmware is not recognised, add --model.", file=sys.stderr)
                    return 7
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
