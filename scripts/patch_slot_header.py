#!/usr/bin/env python3
"""Shrink app_area_head[2] ("VM") to 32 KiB (0x008000) in a packed ATORCH T3 slot image.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Why this exists:
  Stock AC707N app_area_head[2] declares VM at 0x138000 with len = 0x0BA000 (744 KiB,
  0x138000..0x1F1FFF), even though SDK runtime config (TCFG_VM_SIZE = 32 in sdk_config.h,
  vm_max_sector_align_size_config = TCFG_VM_SIZE in user_cfg.c) caps vm.a at 32 KiB
  (0x138000..0x13FFFF, 8 x 4 KiB sectors).

  Patching entry[2] ("VM") len to 0x008000 at slot-pack time (without modifying
  .ref/Open-Atorch-T3/scripts/pack_t3_slot.py) formally bounds VM to 0x138000..0x13FFFF
  and unlocks 0x140000..0x1F1FFF (712 KiB = 178 x 4 KiB sectors) for LittleFS
  (0x140000..0x1EFFFF) and on-device T3C1 A/B calibration (0x1F0000..0x1F1FFF).
"""
from __future__ import annotations

import argparse
import pathlib
import struct
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from t3_uboot_common import APP_SLOT_MAX_SIZE, sha256_file  # noqa: E402

APP_HEAD_SIZE = 0x100
APP_SCRAMBLE_KEY = 0x8D07
ENTRY_FMT = "<HHIIBBH16s"
VM_EXPECTED_ADDR = 0x00138000
DEFAULT_VM_SIZE = 0x00008000  # 32 KiB (8 x 4 KiB sectors, matching TCFG_VM_SIZE = 32)
STOCK_VM_SIZE = 0x000BA000    # 744 KiB stock descriptor length


def crc16_xmodem(data: bytes | bytearray | memoryview) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def jl_lfsr_crypt(data: bytes | bytearray | memoryview, key: int) -> bytes:
    s = key & 0xFFFF
    out = bytearray(len(data))
    for i, b in enumerate(data):
        out[i] = b ^ (s & 0xFF)
        s = (((s << 1) ^ 0x1021) & 0xFFFF) if (s & 0x8000) else ((s << 1) & 0xFFFF)
    return bytes(out)


def transform_slot_prefix(buf: bytes | bytearray | memoryview, nbytes: int) -> bytearray:
    if nbytes % 32 != 0:
        raise ValueError(f"Transform length {nbytes} must be 32-byte aligned")
    out = bytearray(nbytes)
    for rel in range(0, nbytes, 32):
        out[rel : rel + 32] = jl_lfsr_crypt(
            buf[rel : rel + 32], (APP_SCRAMBLE_KEY ^ (rel >> 2)) & 0xFFFF
        )
    return out


def verify_plain_header_and_app(plain_prefix: bytes | bytearray, label: str = "slot") -> tuple[int, int, int, int]:
    """Verify app_area_head entries[0..7] hcrc, entry[1] dcrc1, entry[0] dcrc0, and entry[2] VM."""
    if len(plain_prefix) < APP_HEAD_SIZE:
        raise ValueError(f"{label}: slot smaller than 256 B header ({len(plain_prefix)} B)")

    for idx in range(8):
        ent = plain_prefix[idx * 32 : (idx + 1) * 32]
        if all(b == 0xFF for b in ent) or all(b == 0x00 for b in ent):
            continue
        hcrc = struct.unpack_from("<H", ent, 0)[0]
        calc_hcrc = crc16_xmodem(ent[2:32])
        if calc_hcrc != hcrc:
            raise ValueError(
                f"{label}: app_area_head[{idx}] hcrc mismatch (calc=0x{calc_hcrc:04x}, stored=0x{hcrc:04x})"
            )

    hcrc0, dcrc0, _addr0, len0, _attr0, _res0, _idx0, name0 = struct.unpack_from(ENTRY_FMT, plain_prefix, 0)
    hcrc1, dcrc1, addr1, len1, _attr1, _res1, _idx1, name1 = struct.unpack_from(ENTRY_FMT, plain_prefix, 32)
    _hcrc2, _dcrc2, addr2, len2, _attr2, _res2, _idx2, name2 = struct.unpack_from(ENTRY_FMT, plain_prefix, 64)

    if name0.split(b"\x00", 1)[0] != b"app_area_head":
        raise ValueError(f"{label}: entry[0] unexpected name {name0!r}")
    if name1.split(b"\x00", 1)[0] != b"app.bin":
        raise ValueError(f"{label}: entry[1] unexpected name {name1!r}")
    if addr1 != APP_HEAD_SIZE or len1 == 0 or (len1 % 32) != 0:
        raise ValueError(f"{label}: invalid entry[1] addr=0x{addr1:x} len=0x{len1:x}")
    if len0 != APP_HEAD_SIZE + len1:
        raise ValueError(f"{label}: entry[0] len 0x{len0:x} != 0x100 + 0x{len1:x}")
    if len(plain_prefix) < len0:
        raise ValueError(f"{label}: truncated app payload ({len(plain_prefix)} < {len0})")

    if name2.split(b"\x00", 1)[0] != b"VM":
        raise ValueError(f"{label}: entry[2] is not 'VM' (got {name2!r})")
    if addr2 != VM_EXPECTED_ADDR:
        raise ValueError(
            f"{label}: entry[2] VM addr 0x{addr2:08x} != expected 0x{VM_EXPECTED_ADDR:08x}"
        )

    calc_dcrc1 = crc16_xmodem(memoryview(plain_prefix)[APP_HEAD_SIZE : APP_HEAD_SIZE + len1])
    if calc_dcrc1 != dcrc1:
        raise ValueError(f"{label}: entry[1] dcrc1 mismatch (calc=0x{calc_dcrc1:04x}, stored=0x{dcrc1:04x})")

    calc_dcrc0 = crc16_xmodem(memoryview(plain_prefix)[0x20:len0])
    if calc_dcrc0 != dcrc0:
        raise ValueError(f"{label}: entry[0] dcrc0 mismatch (calc=0x{calc_dcrc0:04x}, stored=0x{dcrc0:04x})")

    _ = (hcrc0, hcrc1)
    return len1, dcrc0, dcrc1, len2


def patch_slot_bytes(raw_slot: bytes | bytearray, vm_size: int = DEFAULT_VM_SIZE, label: str = "slot") -> bytes:
    """Patch entry[2] ('VM') length in a scrambled 0x005000 slot image and verify all CRCs."""
    slot_len = len(raw_slot)
    if slot_len < APP_HEAD_SIZE + 32 or (slot_len % 32) != 0 or slot_len > APP_SLOT_MAX_SIZE:
        raise ValueError(
            f"{label}: invalid slot size {slot_len} B (must be 32-B aligned in 288..{APP_SLOT_MAX_SIZE})"
        )
    if vm_size < 0x1000 or (vm_size % 0x1000) != 0 or (VM_EXPECTED_ADDR + vm_size) > 0x1F2000:
        raise ValueError(f"{label}: invalid vm_size 0x{vm_size:x} (must be 4 KiB-aligned within 0x138000..0x1F2000)")

    head_plain = transform_slot_prefix(raw_slot, APP_HEAD_SIZE)
    len0 = struct.unpack_from("<I", head_plain, 8)[0]
    if len0 < APP_HEAD_SIZE + 32 or (len0 % 32) != 0 or len0 > slot_len:
        raise ValueError(f"{label}: invalid entry[0] len0=0x{len0:x} for slot_len=0x{slot_len:x}")

    plain_prefix = transform_slot_prefix(raw_slot, len0)
    app_len, _old_dcrc0, dcrc1, old_vm_len = verify_plain_header_and_app(plain_prefix, label=label)

    # Update entry[2] ("VM", offset 64..95) length to vm_size and recompute hcrc2
    _hcrc2, dcrc2, addr2, _len2, attr2, res2, idx2, name2 = struct.unpack_from(ENTRY_FMT, plain_prefix, 64)
    ent2_body = struct.pack("<HIIBBH16s", dcrc2, addr2, vm_size, attr2, res2, idx2, name2)
    hcrc2 = crc16_xmodem(ent2_body)
    struct.pack_into("<H", plain_prefix, 64, hcrc2)
    plain_prefix[66:96] = ent2_body

    # Recompute entry[0] ("app_area_head", offset 0..31) dcrc0 and hcrc0
    _hcrc0, _dcrc0, addr0, len0_cur, attr0, res0, idx0, name0 = struct.unpack_from(ENTRY_FMT, plain_prefix, 0)
    dcrc0 = crc16_xmodem(memoryview(plain_prefix)[0x20:len0_cur])
    ent0_body = struct.pack("<HIIBBH16s", dcrc0, addr0, len0_cur, attr0, res0, idx0, name0)
    hcrc0 = crc16_xmodem(ent0_body)
    struct.pack_into("<H", plain_prefix, 0, hcrc0)
    plain_prefix[2:32] = ent0_body

    # Re-scramble modified 256 B header into a copy of the full slot and self-verify round-trip
    out = bytearray(raw_slot)
    out[0:APP_HEAD_SIZE] = transform_slot_prefix(plain_prefix, APP_HEAD_SIZE)

    verify_prefix = transform_slot_prefix(out, len0)
    v_app_len, v_dcrc0, v_dcrc1, v_vm_len = verify_plain_header_and_app(verify_prefix, label=f"{label}[patched]")
    if (v_app_len, v_dcrc0, v_dcrc1, v_vm_len) != (app_len, dcrc0, dcrc1, vm_size):
        raise RuntimeError(f"{label}: post-patch self-verification mismatch")
    if out[APP_HEAD_SIZE:] != raw_slot[APP_HEAD_SIZE:]:
        raise RuntimeError(f"{label}: payload bytes past 0x100 unexpectedly modified")

    _ = old_vm_len
    return bytes(out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Shrink app_area_head[2] ('VM') length to 32 KiB (0x8000) in a packed T3 slot image."
    )
    ap.add_argument("--slot", type=pathlib.Path, required=True, help="Input packed slot binary")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Output slot binary (default: in-place --slot)")
    ap.add_argument(
        "--vm-size",
        type=lambda s: int(s, 0),
        default=DEFAULT_VM_SIZE,
        help="Target VM partition length in bytes (default: 0x8000 = 32 KiB)",
    )
    args = ap.parse_args(argv)

    slot_path = args.slot.resolve()
    out_path = args.out.resolve() if args.out else slot_path
    if not slot_path.is_file():
        print(f"[patch_slot_header] ERROR: slot file not found: {slot_path}", file=sys.stderr)
        return 1

    try:
        raw = slot_path.read_bytes()
        head_before = transform_slot_prefix(raw, APP_HEAD_SIZE)
        old_vm_len = struct.unpack_from("<I", head_before, 64 + 8)[0]
        patched = patch_slot_bytes(raw, vm_size=args.vm_size, label=slot_path.name)
        head_after = transform_slot_prefix(patched, APP_HEAD_SIZE)
        hcrc0, dcrc0 = struct.unpack_from("<HH", head_after, 0)
        hcrc2 = struct.unpack_from("<H", head_after, 64)[0]
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_bytes(patched)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"[patch_slot_header] ERROR: {exc}", file=sys.stderr)
        return 1

    sha = sha256_file(out_path)
    print(
        f"[patch_slot_header] Patched {out_path.name}: VM@0x138000 len 0x{old_vm_len:x} -> 0x{args.vm_size:x} "
        f"({args.vm_size // 1024} KiB) | hcrc2=0x{hcrc2:04x} dcrc0=0x{dcrc0:04x} hcrc0=0x{hcrc0:04x} | "
        f"SHA-256={sha}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
