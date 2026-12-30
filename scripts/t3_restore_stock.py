#!/usr/bin/env python3
"""MAC-verified, readback-checked stock flash restore tool for ATORCH T3 (AC707N / BR35).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

SAFETY INVARIANTS:
  1. Fail-closed offline validation of the 2 MiB (0x200000) backup before any USB access:
     - Exact size 2,097,152 B and raw 0x10..0x16 == b"AC707N".
     - 0xFFFF LFSR descramble + CRC-16/XMODEM hcrc check of root[0..5]
       (uboot.boot, isd_config.ini, app_dir_head @ 0x005000, key_mac @ 0x1FF000, otp_cfg).
     - 0x8D07 ^ (rel >> 2) LFSR descramble + CRC-16/XMODEM check of 0x005000 app_area_head
       entry[0] (hcrc0, dcrc0) and entry[1] (hcrc1, dcrc1).
     - 0x1FFF40..0x1FFF47 key_mac check: non-trivial 6-byte LE MAC + big-endian (>H) CRC-16/XMODEM.
  2. Live physical-unit MAC enforcement in BR35UBOOT1.00:
     - Reads 0x1FF000..0x1FFFFF (4 KiB) first and aborts (exit 7, zero bytes erased/written)
       if live 0x1FFF40..0x1FFF47 does not match the backup's key_mac byte-for-byte.
  3. Protected boundaries:
     - Never writes < 0x005000 (uboot.boot / isd_config.ini / otp_cfg) or >= 0x1FF000 (key_mac).
     - Default restore range: 0x005000..0x1FEFFF (506 x 4 KiB = 2,072,576 B: app slot + VM + BTIF + EXIF + DATA + 0x1FE000).
     - Optional --slot-only:  0x005000..0x137FFF (307 x 4 KiB = 1,257,472 B: app slot only).
  4. Full readback SHA-256 verification inside the halted UBOOT session before resetting.
"""
from __future__ import annotations

import argparse
import dataclasses
import hashlib
import pathlib
import struct
import subprocess
import sys
import tempfile

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from t3_uboot_common import (
    APP_SLOT_MAX_SIZE,
    APP_SLOT_OFFSET,
    DEFAULT_FLASH_SIZE,
    KEY_MAC_IN_SECTOR_OFFSET,
    KEY_MAC_SECTOR_ADDR,
    KEY_MAC_SECTOR_SIZE,
    TOOL_DIR,
    UbootError,
    build_uboot_base_cmd,
    ensure_uboot,
    read_key_mac,
    require_single_uboot,
    reset_uboot_device,
    sha256_file,
    wait_for_uboot_sg,
)

ROOT_SCRAMBLE_KEY = 0xFFFF
APP_SCRAMBLE_KEY = 0x8D07
APP_HEAD_SIZE = 0x100
ENTRY_FMT = "<HHIIBBH16s"

KEY_MAC_ABS_OFFSET = KEY_MAC_SECTOR_ADDR + KEY_MAC_IN_SECTOR_OFFSET  # 0x1FFF40

FULL_RESTORE_END = 0x1FF000   # 0x005000..0x1FEFFF (506 x 4 KiB = 2,072,576 B)
SLOT_RESTORE_END = 0x138000   # 0x005000..0x137FFF (307 x 4 KiB = 1,257,472 B)

EXPECTED_ROOT_ENTRIES: tuple[tuple[str, int | None, int | None], ...] = (
    ("uboot.boot", 0x0000C0, None),
    ("isd_config.ini", None, None),
    ("app_dir_head", APP_SLOT_OFFSET, None),
    ("key_mac", KEY_MAC_SECTOR_ADDR, KEY_MAC_SECTOR_SIZE),
    ("otp_cfg", None, None),
)


@dataclasses.dataclass(frozen=True)
class ValidatedBackup:
    mac6_le: bytes
    key_mac_8b: bytes
    key_mac_crc: int
    app_len: int
    dcrc0: int
    dcrc1: int
    full_sha256: str

    @property
    def mac_colon_msb(self) -> str:
        return ":".join(f"{b:02X}" for b in reversed(self.mac6_le))

    @property
    def mac_le_hex(self) -> str:
        return self.mac6_le.hex()


def crc16_xmodem(data: bytes) -> int:
    """CRC-16/XMODEM (poly=0x1021, init=0x0000, refin=false, refout=false, xorout=0x0000)."""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def jl_lfsr_crypt(data: bytes, key: int) -> bytes:
    """JieLi 16-bit XMODEM-LFSR stream cipher over a byte block."""
    s = key & 0xFFFF
    out = bytearray(len(data))
    for i, b in enumerate(data):
        out[i] = b ^ (s & 0xFF)
        s = (((s << 1) ^ 0x1021) & 0xFFFF) if (s & 0x8000) else ((s << 1) & 0xFFFF)
    return bytes(out)


def descramble_app_prefix(scrambled: bytes, nbytes: int) -> bytes:
    """Descramble the first nbytes (rounded up to 32 B) of the 0x005000 app slot."""
    aligned = min(len(scrambled), ((nbytes + 31) // 32) * 32)
    out = bytearray(aligned)
    for rel in range(0, aligned, 32):
        dec = jl_lfsr_crypt(scrambled[rel : rel + 32], (APP_SCRAMBLE_KEY ^ (rel >> 2)) & 0xFFFF)
        out[rel : rel + len(dec)] = dec
    return bytes(out)


def validate_key_mac_8b(km8: bytes, label: str = "key_mac") -> tuple[bytes, int]:
    """Validate 8-byte key_mac record (6-byte LE MAC + big-endian >H CRC-16/XMODEM)."""
    if len(km8) != 8:
        raise ValueError(f"{label}: expected 8 bytes, got {len(km8)}")
    mac6 = km8[:6]
    if mac6 in (b"\x00" * 6, b"\xff" * 6):
        raise ValueError(f"{label}: invalid all-zero or erased 0xFF factory MAC ({mac6.hex()})")
    stored_crc = struct.unpack_from(">H", km8, 6)[0]
    calc_crc = crc16_xmodem(mac6)
    if calc_crc != stored_crc:
        raise ValueError(
            f"{label}: CRC-16 mismatch on MAC {mac6.hex()} "
            f"(calc=0x{calc_crc:04x}, stored=0x{stored_crc:04x})"
        )
    return mac6, stored_crc


def validate_backup_bytes(raw: bytes, label: str = "backup") -> ValidatedBackup:
    """Strictly validate a full 2 MiB ATORCH T3 backup image offline."""
    if len(raw) != DEFAULT_FLASH_SIZE:
        raise ValueError(
            f"{label}: invalid file size {len(raw)} B (expected exact 2 MiB = {DEFAULT_FLASH_SIZE} B)"
        )
    if raw[0x10:0x16] != b"AC707N":
        raise ValueError(f"{label}: missing 'AC707N' signature at 0x10..0x16 ({raw[0x10:0x16]!r})")

    # 1. Validate root[0..5] (0x000000..0x0000BF, each 32 B scrambled with 0xFFFF)
    root0 = jl_lfsr_crypt(raw[0:32], ROOT_SCRAMBLE_KEY)
    hcrc_r0, _dcrc_r0, _addr_r0, len_r0, *_ = struct.unpack_from(ENTRY_FMT, root0, 0)
    if crc16_xmodem(root0[2:32]) != hcrc_r0:
        raise ValueError(f"{label}: root[0] flash header hcrc mismatch")
    if len_r0 != KEY_MAC_SECTOR_ADDR:
        raise ValueError(f"{label}: unexpected root[0] flash length 0x{len_r0:x}")

    for idx, (exp_name, exp_addr, exp_len) in enumerate(EXPECTED_ROOT_ENTRIES, start=1):
        dec = jl_lfsr_crypt(raw[idx * 32 : (idx + 1) * 32], ROOT_SCRAMBLE_KEY)
        hcrc, _dcrc, addr, length, _attr, _res, _eidx, raw_name = struct.unpack_from(
            ENTRY_FMT, dec, 0
        )
        if crc16_xmodem(dec[2:32]) != hcrc:
            raise ValueError(f"{label}: root[{idx}] ({exp_name}) hcrc mismatch")
        name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="replace")
        if name != exp_name:
            raise ValueError(f"{label}: root[{idx}] name {name!r} != expected {exp_name!r}")
        if exp_addr is not None and addr != exp_addr:
            raise ValueError(
                f"{label}: root[{idx}] ({exp_name}) addr 0x{addr:x} != expected 0x{exp_addr:x}"
            )
        if exp_len is not None and length != exp_len:
            raise ValueError(
                f"{label}: root[{idx}] ({exp_name}) len 0x{length:x} != expected 0x{exp_len:x}"
            )

    # 2. Validate app slot @ 0x005000 (hcrc0, hcrc1, dcrc0, dcrc1)
    slot_raw = raw[APP_SLOT_OFFSET : APP_SLOT_OFFSET + APP_SLOT_MAX_SIZE]
    head_plain = descramble_app_prefix(slot_raw, APP_HEAD_SIZE)
    hcrc0, dcrc0, _addr0, len0, *_ = struct.unpack_from(ENTRY_FMT, head_plain, 0)
    hcrc1, dcrc1, addr1, len1, *_ = struct.unpack_from(ENTRY_FMT, head_plain, 32)
    if crc16_xmodem(head_plain[2:32]) != hcrc0:
        raise ValueError(f"{label}: app_area_head entry[0] hcrc mismatch")
    if crc16_xmodem(head_plain[34:64]) != hcrc1:
        raise ValueError(f"{label}: app_area_head entry[1] hcrc mismatch")
    if addr1 != APP_HEAD_SIZE:
        raise ValueError(f"{label}: unexpected entry[1] addr 0x{addr1:x}")
    if len1 == 0 or APP_HEAD_SIZE + len1 > APP_SLOT_MAX_SIZE:
        raise ValueError(f"{label}: invalid app.bin length 0x{len1:x}")
    if len0 != APP_HEAD_SIZE + len1:
        raise ValueError(f"{label}: entry[0] len 0x{len0:x} != 0x100 + 0x{len1:x}")

    plain_used = descramble_app_prefix(slot_raw, APP_HEAD_SIZE + len1)
    app_bytes = plain_used[APP_HEAD_SIZE : APP_HEAD_SIZE + len1]
    calc_dcrc1 = crc16_xmodem(app_bytes)
    if calc_dcrc1 != dcrc1:
        raise ValueError(
            f"{label}: app.bin dcrc1 mismatch (calc=0x{calc_dcrc1:04x}, stored=0x{dcrc1:04x})"
        )
    calc_dcrc0 = crc16_xmodem(plain_used[0x20 : APP_HEAD_SIZE + len1])
    if calc_dcrc0 != dcrc0:
        raise ValueError(
            f"{label}: app_area_head dcrc0 mismatch (calc=0x{calc_dcrc0:04x}, stored=0x{dcrc0:04x})"
        )

    # 3. Validate key_mac @ 0x1FFF40..0x1FFF47
    km8 = raw[KEY_MAC_ABS_OFFSET : KEY_MAC_ABS_OFFSET + 8]
    mac6, km_crc = validate_key_mac_8b(km8, label=f"{label} key_mac@0x1FFF40")

    return ValidatedBackup(
        mac6_le=mac6,
        key_mac_8b=km8,
        key_mac_crc=km_crc,
        app_len=len1,
        dcrc0=dcrc0,
        dcrc1=dcrc1,
        full_sha256=hashlib.sha256(raw).hexdigest(),
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="MAC-verified, readback-checked stock flash restore for ATORCH T3"
    )
    parser.add_argument(
        "--backup", type=pathlib.Path, required=True, help="Full 2 MiB (2,097,152 B) stock backup .bin"
    )
    parser.add_argument(
        "--slot-only",
        action="store_true",
        help="Restore only 0x005000..0x137FFF (307 x 4 KiB app slot) instead of full 0x005000..0x1FEFFF (506 x 4 KiB)",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Validate backup offline (and live MAC if --verify-live-mac) without erasing or writing flash",
    )
    parser.add_argument(
        "--verify-live-mac",
        action="store_true",
        help="With --dry-run, also read 0x1FF000..0x1FFFFF from attached T3 in UBOOT to verify unit identity",
    )
    parser.add_argument("--vh-port", default=None, help="Optional VirtualHere port (e.g. hub.123)")
    parser.add_argument("--device", default=None, help="Explicit /dev/sgX path")
    parser.add_argument("--skip-reboot", action="store_true", help="Device is already in BR35UBOOT1.00")
    parser.add_argument("--no-reset", action="store_true", help="Stay in UBOOT after completion")
    parser.add_argument("--retries", type=int, default=3, help="Max write+verify attempts (default 3)")
    args = parser.parse_args(argv)

    backup_path = args.backup.expanduser().resolve()
    if not backup_path.exists():
        print(f"[t3_restore] ERROR: backup file not found: {backup_path}", file=sys.stderr)
        return 1

    raw = backup_path.read_bytes()
    try:
        info = validate_backup_bytes(raw, label=backup_path.name)
    except ValueError as exc:
        print(f"[t3_restore] ERROR: {exc}", file=sys.stderr)
        return 1

    write_start = APP_SLOT_OFFSET
    write_end = SLOT_RESTORE_END if args.slot_only else FULL_RESTORE_END
    # Hard boundary invariant: never write < 0x005000 (bootloader) or >= 0x1FF000 (key_mac)
    assert write_start == 0x005000 and write_end in (0x138000, 0x1FF000)
    write_len = write_end - write_start
    payload = raw[write_start:write_end]
    want_sha = hashlib.sha256(payload).hexdigest()
    mode_desc = "slot-only (app slot)" if args.slot_only else "full state (app slot + VM/BTIF/EXIF/DATA/0x1FE000)"

    print(
        f"[t3_restore] Validated backup: {backup_path.name} (2097152 B, SHA-256={info.full_sha256})\n"
        f"[t3_restore] Backup key_mac:  {info.mac_colon_msb} (LE={info.mac_le_hex}, CRC16=0x{info.key_mac_crc:04x})\n"
        f"[t3_restore] Backup app.bin:  {info.app_len} B (0x{info.app_len:x}, dcrc0=0x{info.dcrc0:04x}, dcrc1=0x{info.dcrc1:04x})\n"
        f"[t3_restore] Target range:    0x{write_start:06x}..0x{write_end - 1:06x} "
        f"({write_len} B = {write_len // 4096} x 4 KiB sectors, {mode_desc})\n"
        f"[t3_restore] Protected:       0x000000..0x004fff (bootloader) and 0x1ff000..0x1fffff (key_mac)"
    )

    if args.dry_run and not args.verify_live_mac:
        print("[t3_restore] Dry-run OK (offline validation passed; zero USB or flash operations performed).")
        return 0

    try:
        ensure_uboot(skip_reboot=args.skip_reboot, vh_port=args.vh_port, tag="t3_restore")
        require_single_uboot(args.device)
    except UbootError as exc:
        print(f"[t3_restore] ERROR: {exc}", file=sys.stderr)
        return exc.exit_code

    base_cmd = build_uboot_base_cmd(device=args.device)
    keep_in_uboot_on_write_fail = False
    try:
        with tempfile.TemporaryDirectory() as td:
            tdp = pathlib.Path(td)
            live_km_sec = tdp / "live_key_mac_1ff000.bin"
            km_cmd = base_cmd + [
                f"read 0x{KEY_MAC_SECTOR_ADDR:x} 0x{KEY_MAC_SECTOR_SIZE:x} {live_km_sec}"
            ]
            print("[t3_restore] Reading live 0x1FF000..0x1FFFFF key_mac sector to verify physical unit identity...")
            km_res = subprocess.run(km_cmd, cwd=str(TOOL_DIR))
            if km_res.returncode != 0 or not live_km_sec.exists() or live_km_sec.stat().st_size != KEY_MAC_SECTOR_SIZE:
                print(
                    f"[t3_restore] ERROR: failed to read live key_mac sector (rc={km_res.returncode}). Aborting with zero writes.",
                    file=sys.stderr,
                )
                return 4

            live_km8 = live_km_sec.read_bytes()[KEY_MAC_IN_SECTOR_OFFSET : KEY_MAC_IN_SECTOR_OFFSET + 8]
            try:
                live_mac6, live_crc = validate_key_mac_8b(live_km8, label="live key_mac@0x1FFF40")
            except ValueError as exc:
                print(f"[t3_restore] ERROR: {exc}. Aborting with zero writes.", file=sys.stderr)
                return 7

            live_colon = ":".join(f"{b:02X}" for b in reversed(live_mac6))
            if live_km8 != info.key_mac_8b:
                print(
                    "[t3_restore] ERROR: PHYSICAL UNIT MAC MISMATCH — REFUSING TO CROSS-FLASH BACKUP!\n"
                    f"  Connected unit key_mac: {live_colon} (LE={live_mac6.hex()}, CRC16=0x{live_crc:04x})\n"
                    f"  Backup file key_mac:    {info.mac_colon_msb} (LE={info.mac_le_hex}, CRC16=0x{info.key_mac_crc:04x})\n"
                    "  Zero bytes were erased or written.",
                    file=sys.stderr,
                )
                return 7

            print(f"[t3_restore] Live physical-unit MAC match confirmed: {live_colon} (CRC16=0x{live_crc:04x}).")
            if args.dry_run:
                print("[t3_restore] Dry-run + live MAC check OK (zero bytes erased or written).")
                return 0

            payload_path = tdp / "restore_payload.bin"
            verify_path = tdp / "readback.bin"
            payload_path.write_bytes(payload)

            wr_cmd = base_cmd + [
                f"write 0x{write_start:x} {payload_path}",
                f"read 0x{write_start:x} 0x{write_len:x} {verify_path}",
            ]
            max_attempts = max(1, args.retries)
            verified = False
            last_rc = 4
            for attempt in range(1, max_attempts + 1):
                if attempt > 1:  # the meter was re-enumerated, so another one may be connected now
                    keep_in_uboot_on_write_fail = True
                    try:
                        require_single_uboot(args.device)
                    except UbootError as exc:
                        print(f"[t3_restore] ERROR: {exc}", file=sys.stderr)
                        return exc.exit_code
                    now = read_key_mac(base_cmd, tdp)
                    if now is None:
                        print("[t3_restore] ERROR: could not check that this is still the same meter. "
                              "Not writing again.", file=sys.stderr)
                        return last_rc
                    if now != info.key_mac_8b:
                        print("[t3_restore] ERROR: a different meter is connected now. Nothing was written to it. "
                              "Connect only the meter this backup is from and restore it again.", file=sys.stderr)
                        return 7
                    keep_in_uboot_on_write_fail = False
                if verify_path.exists():
                    verify_path.unlink()
                print(
                    f"[t3_restore] Attempt {attempt}/{max_attempts}: writing 0x{write_start:x}..0x{write_end:x} "
                    "and reading back (staying in UBOOT)..."
                )
                res = subprocess.run(wr_cmd, cwd=str(TOOL_DIR))
                if res.returncode != 0:
                    print(
                        f"[t3_restore] WARNING: write/read failed (rc={res.returncode}) on attempt {attempt}/{max_attempts}",
                        file=sys.stderr,
                    )
                    last_rc = 4
                elif not verify_path.exists() or verify_path.stat().st_size != write_len:
                    print(
                        f"[t3_restore] WARNING: readback missing or truncated on attempt {attempt}/{max_attempts}",
                        file=sys.stderr,
                    )
                    last_rc = 5
                else:
                    got_sha = sha256_file(verify_path)
                    if got_sha == want_sha:
                        verified = True
                        break
                    print(
                        f"[t3_restore] WARNING: readback SHA-256 mismatch on attempt {attempt}/{max_attempts}!\n"
                        f"  want: {want_sha}\n  got:  {got_sha}",
                        file=sys.stderr,
                    )
                    last_rc = 6

                if attempt < max_attempts:
                    print("[t3_restore] Waiting for BR35UBOOT1.00 to re-enumerate before retry...")
                    if not wait_for_uboot_sg(timeout_s=20, vh_port=args.vh_port, tag="t3_restore"):
                        keep_in_uboot_on_write_fail = True
                        print(
                            "[t3_restore] ERROR: UBOOT device did not return for retry; see docs/INSTALL.md §10.",
                            file=sys.stderr,
                        )
                        return last_rc

            if not verified:
                keep_in_uboot_on_write_fail = True
                print(
                    "[t3_restore] ERROR: all restore+verify attempts failed. Device kept in UBOOT (no reset).",
                    file=sys.stderr,
                )
                return last_rc

            print(f"[t3_restore] VERIFIED OK: readback SHA-256 matches {want_sha}.")
            return 0
    finally:
        if not args.no_reset and not keep_in_uboot_on_write_fail:
            reset_uboot_device(base_cmd, tag="t3_restore")


if __name__ == "__main__":
    sys.exit(main())

