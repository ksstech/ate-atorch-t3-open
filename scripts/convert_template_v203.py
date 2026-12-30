#!/usr/bin/env python3
"""Convert a stock V2.0.3 OEM slot template (T3 or XT369P) to the V2.0.4 flash layout.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Stock V2.0.3 declares VM at 0x133000 (T3) or 0x136000 (XT369P), each seen on one unit; T3 V2.0.4
and this firmware use 0x138000. This writes a NEW template with the V2.0.4 VM/PRCT entries. app.bin and the OEM
resources stay byte-identical; everything after them (including old VM records) becomes blank.

The output is only for packing slots. Restore stock firmware from your full backup instead.
"""
from __future__ import annotations

import argparse
import pathlib
import struct
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from patch_slot_header import (  # noqa: E402
    APP_HEAD_SIZE,
    ENTRY_FMT,
    STOCK_VM_SIZE,
    VM_EXPECTED_ADDR,
    crc16_xmodem,
    transform_slot_prefix,
    verify_plain_header_and_app,
)
from t3_uboot_common import APP_SLOT_MAX_SIZE, APP_SLOT_OFFSET, sha256_file  # noqa: E402

REF_DIR = SCRIPT_DIR.parent / ".ref"
TEMPLATE_SIZE = APP_SLOT_OFFSET + APP_SLOT_MAX_SIZE  # 0x138000
V203_VM_LAYOUTS = ((0x00133000, 0x000BF000), (0x00136000, 0x000BC000))  # T3, XT369P (address, size)
OTA_RES_MAX_SIZE = 0xE000  # T3_OTA_RES_MAX_SIZE in firmware/core/t3_ota.h
BLANK = b"\xff" * 32


def _entry(plain: bytes | bytearray, idx: int) -> tuple:
    return struct.unpack_from(ENTRY_FMT, plain, idx * 32)


def _set_addr_len(plain: bytearray, idx: int, addr: int, length: int) -> None:
    _hcrc, dcrc, _addr, _len, attr, res, eidx, name = _entry(plain, idx)
    body = struct.pack("<HIIBBH16s", dcrc, addr, length, attr, res, eidx, name)
    plain[idx * 32 : (idx + 1) * 32] = struct.pack("<H", crc16_xmodem(body)) + body


def _check_v203(plain: bytearray) -> tuple[int, int]:
    """Return the app.bin length and VM address, or raise ValueError unless this is an intact V2.0.3 slot."""
    for idx in range(APP_HEAD_SIZE // 32):
        ent = plain[idx * 32 : (idx + 1) * 32]
        if ent in (BLANK, b"\x00" * 32):
            continue
        if crc16_xmodem(ent[2:]) != struct.unpack_from("<H", ent)[0]:
            raise ValueError(f"header entry {idx} checksum mismatch (corrupt or not a T3 template)")

    names = [_entry(plain, i)[7].split(b"\x00", 1)[0] for i in range(4)]
    if names != [b"app_area_head", b"app.bin", b"VM", b"PRCT"]:
        raise ValueError(f"unexpected header entries {names}")

    vm, prct = _entry(plain, 2)[2:4], _entry(plain, 3)[2:4]
    if vm[0] == VM_EXPECTED_ADDR:
        raise ValueError("VM is already at 0x138000 (V2.0.4 layout); use this template as it is")
    if vm not in V203_VM_LAYOUTS or prct != (0, vm[0]):
        raise ValueError(
            f"unknown layout: VM 0x{vm[0]:x}/0x{vm[1]:x}, PRCT 0x{prct[0]:x}/0x{prct[1]:x}"
        )

    dcrc0, len0 = _entry(plain, 0)[1], _entry(plain, 0)[3]
    dcrc1, addr1, len1 = _entry(plain, 1)[1:4]
    app_end = APP_HEAD_SIZE + len1
    if (addr1 != APP_HEAD_SIZE or len1 == 0 or len1 % 32 or len0 != app_end
            or APP_SLOT_OFFSET + app_end >= vm[0]):
        raise ValueError(f"invalid app.bin entry (addr 0x{addr1:x}, len 0x{len1:x})")
    if crc16_xmodem(plain[APP_HEAD_SIZE:app_end]) != dcrc1:
        raise ValueError("app.bin checksum (dcrc1) mismatch")
    if crc16_xmodem(plain[0x20:app_end]) != dcrc0:
        raise ValueError("slot checksum (dcrc0) mismatch")
    return len1, vm[0]


def convert_template(raw: bytes) -> tuple[bytes, int]:
    """Return (converted template, OEM resource length)."""
    if len(raw) != TEMPLATE_SIZE:
        raise ValueError(f"size {len(raw)} B, expected {TEMPLATE_SIZE} B (0x138000)")
    slot = raw[APP_SLOT_OFFSET:]
    plain = transform_slot_prefix(slot, len(slot))
    app_len, vm_addr = _check_v203(plain)
    app_end = APP_HEAD_SIZE + app_len

    # Same rule as firmware/core/t3_ota.c: resources end at the first unwritten 32-byte block.
    vm_rel = vm_addr - APP_SLOT_OFFSET
    res_end = app_end
    while res_end < vm_rel and slot[res_end : res_end + 32] != BLANK:
        res_end += 32
    if res_end == app_end:
        raise ValueError("no OEM resources found after app.bin")
    if res_end - app_end > OTA_RES_MAX_SIZE:
        raise ValueError(
            f"OEM resources too large ({res_end - app_end} B): BLE OTA preserves at most {OTA_RES_MAX_SIZE} B"
        )
    # Only the 32-byte programmer marker right before VM may follow; anything else is unknown data.
    if any(b != 0xFF for b in slot[res_end : vm_rel - 32]):
        raise ValueError(f"unexpected data after the OEM resources (0x{APP_SLOT_OFFSET + res_end:x})")

    # Blank in descrambled form, because pack_t3_slot.py trims trailing 0xFF after descrambling.
    plain[res_end:] = b"\xff" * (len(plain) - res_end)
    _set_addr_len(plain, 2, VM_EXPECTED_ADDR, STOCK_VM_SIZE)
    _set_addr_len(plain, 3, 0, VM_EXPECTED_ADDR)
    struct.pack_into("<H", plain, 2, crc16_xmodem(plain[0x20:app_end]))
    struct.pack_into("<H", plain, 0, crc16_xmodem(plain[2:32]))

    out = raw[:APP_SLOT_OFFSET] + bytes(transform_slot_prefix(plain, len(plain)))
    check = transform_slot_prefix(out[APP_SLOT_OFFSET:], len(plain))
    verify_plain_header_and_app(check, label="converted template")
    if out[APP_SLOT_OFFSET + APP_HEAD_SIZE : APP_SLOT_OFFSET + res_end] != slot[APP_HEAD_SIZE:res_end]:
        raise RuntimeError("app.bin or OEM resources changed during conversion")
    return out, res_end - app_end


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Convert a stock V2.0.3 slot template to the V2.0.4 layout.")
    ap.add_argument("template", nargs="?", type=pathlib.Path, default=REF_DIR / "t3_oem_slot_template_138000.bin",
                    help="V2.0.3 template, never modified (default: .ref/t3_oem_slot_template_138000.bin)")
    ap.add_argument("out", nargs="?", type=pathlib.Path, default=REF_DIR / "t3_oem_slot_template_v203_138000.bin",
                    help="new template (default: .ref/t3_oem_slot_template_v203_138000.bin)")
    args = ap.parse_args(argv)

    try:
        converted, res_len = convert_template(args.template.read_bytes())
        if args.out.exists():
            # Never overwrite: this also protects the input, whatever path or link names it.
            if args.out.read_bytes() != converted:
                raise ValueError(f"{args.out} already exists with different content; not overwriting it")
        else:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            with args.out.open("xb") as f:
                f.write(converted)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"[convert_template] ERROR: {args.template.name}: {exc}", file=sys.stderr)
        return 1

    print(f"[convert_template] {args.out}: VM -> 0x138000, resources {res_len} B, "
          f"SHA-256={sha256_file(args.out)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
