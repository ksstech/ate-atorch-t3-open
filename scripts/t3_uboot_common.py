#!/usr/bin/env python3
"""Shared BR35 UBOOT, USB backend, SCSI wait, and SHA-256 helpers for ATORCH T3 scripts.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import hashlib
import pathlib
import subprocess
import sys
import time

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL_DIR = REPO_ROOT / "third_party" / "jl-uboot-tool"
PROBE_SCRIPT = REPO_ROOT / "scripts" / "t3_uboot_probe.py"
SAME_METER_SCRIPT = REPO_ROOT / "scripts" / "t3_uboot_same_meter.py"
OTHER_METER_EXIT_CODE = 9

T3_VID = 0x0483
T3_PIDS = (0x5750, 0x5B50)

DEFAULT_FLASH_SIZE = 0x200000  # 2 MiB full SPI NOR backup
APP_SLOT_OFFSET = 0x5000
APP_SLOT_MAX_SIZE = 0x133000   # 0x5000..0x138000 (never touch >= 0x138000 VM/BTIF/cal)

KEY_MAC_SECTOR_ADDR = 0x1FF000  # factory MAC, unique per meter; no script writes here
KEY_MAC_SECTOR_SIZE = 0x1000
KEY_MAC_IN_SECTOR_OFFSET = 0xF40


class UbootError(RuntimeError):
    """Error during BR35 UBOOT entry or device discovery carrying a stable exit code."""

    def __init__(self, message: str, exit_code: int = 1) -> None:
        super().__init__(message)
        self.exit_code = exit_code


def get_usb_backend():
    """Prefer system libusb-1.0 on Linux/macOS; fall back to libusb_package if present."""
    try:
        import usb.backend.libusb1 as libusb1

        backend = libusb1.get_backend()
        if backend is not None:
            return backend
    except Exception:
        pass
    try:
        import libusb_package

        return libusb_package.get_libusb1_backend()
    except Exception:
        return None


def sha256_file(path: pathlib.Path) -> str:
    """Compute lowercase hex SHA-256 digest of a file in 64 KiB chunks."""
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def validate_slot_file(slot: pathlib.Path) -> int:
    """Validate that a packed 0x5000 slot exists, is 32-byte aligned, and fits below 0x138000."""
    if not slot.exists():
        raise ValueError(f"slot file not found: {slot}")
    size = slot.stat().st_size
    if size == 0 or size > APP_SLOT_MAX_SIZE or (size % 32) != 0:
        raise ValueError(
            f"invalid slot size {size} (must be 32-byte aligned and <= 0x{APP_SLOT_MAX_SIZE:x})"
        )
    return size


def wait_for_uboot_sg(
    timeout_s: int = 20,
    vh_port: str | None = None,
    tag: str = "t3_uboot",
) -> bool:
    """Wait until jldevfind sees a JieLi UBOOT/UDISK/DEVICE on /dev/sg*."""
    tool_dir_str = str(TOOL_DIR)
    if tool_dir_str not in sys.path:
        sys.path.insert(0, tool_dir_str)
    import jldevfind  # type: ignore

    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if vh_port:
            subprocess.run(
                ["/usr/local/bin/vhclientx86_64", "-t", f"USE,{vh_port}"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        devs = jldevfind.find_jl_devices()
        if devs:
            for d in devs:
                print(f"[{tag}] Found UBOOT device: {d['name']}")
            return True
        time.sleep(1)
    return False


def ensure_uboot(
    skip_reboot: bool,
    vh_port: str | None,
    tag: str = "t3_uboot",
) -> bool:
    """Ensure a BR35UBOOT1.00 /dev/sg* device is present (entering UBOOT via EP0 if needed).

    Returns True if this call moved a meter from APP mode to UBOOT, False if one was there already.
    """
    if skip_reboot:
        if not wait_for_uboot_sg(timeout_s=25, vh_port=vh_port, tag=tag):
            raise UbootError("--skip-reboot set but no BR35UBOOT1.00 found on /dev/sg*", exit_code=3)
        return False

    if wait_for_uboot_sg(timeout_s=2, vh_port=vh_port, tag=tag):
        return False

    print(f"[{tag}] No BR35UBOOT device yet; triggering UBOOT via USB EP0...")
    rc = subprocess.run([sys.executable, str(PROBE_SCRIPT), "--reboot"]).returncode
    if rc != 0:
        raise UbootError(f"t3_uboot_probe.py --reboot failed (rc={rc})", exit_code=2)
    print(f"[{tag}] Waiting up to 25s for BR35UBOOT1.00 (/dev/sg*)...")
    if not wait_for_uboot_sg(timeout_s=25, vh_port=vh_port, tag=tag):
        raise UbootError("Timed out waiting for BR35UBOOT1.00 on /dev/sg*", exit_code=3)
    return True


def require_single_uboot(device: str | None) -> None:
    """Refuse several UBOOT devices without --device: jluboottool would ask which one for every command."""
    if device:
        return
    if str(TOOL_DIR) not in sys.path:
        sys.path.insert(0, str(TOOL_DIR))
    import jldevfind  # type: ignore

    paths = [d["path"] for d in jldevfind.find_jl_devices()]
    if len(paths) > 1:
        raise UbootError(f"several meters are in UBOOT ({', '.join(paths)}). Leave only one connected, "
                         "or choose it with --device.", exit_code=3)


def key_mac_read_cmd(sector_path: pathlib.Path) -> str:
    """Return the jluboottool command that reads the factory MAC sector into sector_path."""
    return f"read 0x{KEY_MAC_SECTOR_ADDR:x} 0x{KEY_MAC_SECTOR_SIZE:x} {sector_path}"


def load_key_mac(sector_path: pathlib.Path) -> bytes | None:
    """Return the 8-byte factory MAC record from a sector read by key_mac_read_cmd, or None if incomplete."""
    if not sector_path.exists() or sector_path.stat().st_size != KEY_MAC_SECTOR_SIZE:
        return None
    return sector_path.read_bytes()[KEY_MAC_IN_SECTOR_OFFSET : KEY_MAC_IN_SECTOR_OFFSET + 8]


def build_uboot_base_cmd(device: str | None = None) -> list[str]:
    """Build the base jluboottool.py command line for BR35."""
    cmd = [sys.executable, str(TOOL_DIR / "jluboottool.py"), "--chip", "br35"]
    if device:
        cmd.extend(["--device", device])
    return cmd


def build_same_meter_cmd(base_cmd: list[str], key_mac: bytes, commands: list[str]) -> list[str]:
    """Run jluboottool commands only if the meter has this factory MAC, all over one open USB device.

    The program exits with OTHER_METER_EXIT_CODE before the first command if it is another meter.
    """
    return [base_cmd[0], str(SAME_METER_SCRIPT), *base_cmd[2:], f"check_mac {key_mac.hex()}", *commands]


def reset_uboot_device(base_cmd: list[str], tag: str = "t3_uboot") -> int:
    """Issue BR35 UBOOT reset back to APP mode, tolerating expected USB disconnect status."""
    print(
        f"[{tag}] Resetting device back to APP mode "
        "(a 'host status:07' / 'interrupted' message from jluboottool on reset is benign)..."
    )
    rst = subprocess.run(base_cmd + ["reset"], cwd=str(TOOL_DIR))
    if rst.returncode != 0:
        print(
            f"[{tag}] WARNING: reset returned rc={rst.returncode} "
            "(device may have already disconnected on reset)"
        )
    return rst.returncode
