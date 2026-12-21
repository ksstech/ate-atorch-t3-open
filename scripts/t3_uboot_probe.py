#!/usr/bin/env python3
"""Passive USB probe and JieLi BR35 UBOOT trigger for ATORCH T3.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Protocol (verified against Open-Atorch-T3 enter_uboot.py):
  - Device in APP mode: VID 0x0483, PID 0x5750 (stock) or 0x5B50 (custom)
  - Control transfer IN: bmRequestType=0x83, bRequest=0x00, wValue=0x00FC, wIndex=0x00FE
  - wLength=8 -> passive probe; returns 8x 0xFF if UBOOT jump hook is present
  - wLength=0 -> reboots into BR35UBOOT1.00 (VID 0x4C4A, PID 0x2942)
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import usb.core
import usb.util

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from t3_uboot_common import T3_PIDS, T3_VID, get_usb_backend

BM_REQUEST_TYPE = 0x83
B_REQUEST = 0x00
W_VALUE = 0x00FC
W_INDEX = 0x00FE


def main() -> int:
    parser = argparse.ArgumentParser(description="ATORCH T3 USB UBOOT probe/trigger")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--probe", action="store_true", help="Passive probe only (default)")
    mode.add_argument("--reboot", action="store_true", help="Probe and reboot into BR35UBOOT1.00")
    args = parser.parse_args()

    backend = get_usb_backend()
    if backend is None:
        print("[t3_uboot_probe] ERROR: libusb1 backend unavailable.", file=sys.stderr)
        return 2

    dev = None
    for pid in T3_PIDS:
        dev = usb.core.find(idVendor=T3_VID, idProduct=pid, backend=backend)
        if dev is not None:
            break

    if dev is None:
        print(
            f"[t3_uboot_probe] No ATORCH T3 in APP mode (VID=0x{T3_VID:04X}, PID=0x5750/0x5B50) found.\n"
            "  If already in UBOOT, check VID=0x4C4A PID=0x2942 (BR35UBOOT1.00).",
            file=sys.stderr,
        )
        return 1

    try:
        mfr = usb.util.get_string(dev, dev.iManufacturer) or ""
        prod = usb.util.get_string(dev, dev.iProduct) or ""
        serial = usb.util.get_string(dev, dev.iSerialNumber) or ""
    except Exception:
        mfr, prod, serial = "", "", ""

    print(f"[t3_uboot_probe] Found USB {dev.idVendor:04x}:{dev.idProduct:04x} mfr={mfr!r} prod={prod!r} sn={serial!r}")

    if mfr.strip() == "IAP" or "V1.0.1" in prod:
        print(
            "[t3_uboot_probe] Device is in ATORCH HID-IAP bootloader (not APP mode).",
            file=sys.stderr,
        )
        return 5

    try:
        resp = bytes(dev.ctrl_transfer(BM_REQUEST_TYPE, B_REQUEST, W_VALUE, W_INDEX, 8, timeout=2000))
    except usb.core.USBError as exc:
        print(f"[t3_uboot_probe] USB control transfer failed: {exc}", file=sys.stderr)
        print("  Hint: run with sudo or install a udev rule for 0483:5750.", file=sys.stderr)
        return 3

    print(f"[t3_uboot_probe] Probe response: {resp.hex(' ')}")
    if resp != b"\xff" * 8:
        print("[t3_uboot_probe] Unexpected response (expected 8x ff). Aborting.", file=sys.stderr)
        return 4

    print("[t3_uboot_probe] JieLi UBOOT hook confirmed (8x 0xFF).")
    if not args.reboot:
        return 0

    print("[t3_uboot_probe] Sending reboot trigger (wLength=0)...")
    try:
        dev.ctrl_transfer(BM_REQUEST_TYPE, B_REQUEST, W_VALUE, W_INDEX, 0, timeout=2000)
    except usb.core.USBError as exc:
        print(f"[t3_uboot_probe] USB disconnect during reset (expected): {exc}")
    finally:
        try:
            usb.util.dispose_resources(dev)
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
