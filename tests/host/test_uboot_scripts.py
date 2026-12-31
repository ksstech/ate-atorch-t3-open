#!/usr/bin/env python3
"""Host unit tests for scripts/t3_uboot_common.py, t3_backup.py, and t3_flash_slot.py.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import hashlib
import importlib.util
import io
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPTS_DIR = REPO_ROOT / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))


def _load_script(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, str(SCRIPTS_DIR / filename))
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


uboot_common = _load_script("t3_uboot_common", "t3_uboot_common.py")
t3_backup = _load_script("t3_backup", "t3_backup.py")
t3_flash_slot = _load_script("t3_flash_slot", "t3_flash_slot.py")
t3_restore_stock = _load_script("t3_restore_stock", "t3_restore_stock.py")
patch_slot_header = _load_script("patch_slot_header", "patch_slot_header.py")
convert_v203 = _load_script("convert_template_v203", "convert_template_v203.py")
t3_model = _load_script("t3_model", "t3_model.py")


def _build_synthetic_2mb_backup(mac6_le: bytes = b"\x01\x00\x00\x00\x00\x02",
                                app_payload: bytes = b"\x5a" * 64) -> bytearray:
    """Build a valid 2 MiB synthetic AC707N SDFILE backup passing all CRC-16 checks."""
    import struct as st

    img = bytearray(b"\xff" * 0x200000)

    def make_entry(dcrc: int, addr: int, length: int, attr: int, idx: int, name: bytes) -> bytes:
        body = st.pack("<HIIBBH16s", dcrc, addr, length, attr, 0, idx, name.ljust(16, b"\x00")[:16])
        hcrc = t3_restore_stock.crc16_xmodem(body)
        return st.pack("<H", hcrc) + body

    # root[0]: plain raw[0x10:0x16] must equal b"AC707N" AFTER 0xFFFF LFSR scramble!
    keystream_32 = t3_restore_stock.jl_lfsr_crypt(b"\x00" * 32, 0xFFFF)
    want_raw_name = b"AC707N" + b"\x00" * 10
    plain_r0_name = bytes(a ^ b for a, b in zip(want_raw_name, keystream_32[16:32]))
    r0_plain = make_entry(0x8020, 0xC94C102F, 0x1FF000, 0x21, 0, plain_r0_name)
    img[0:32] = t3_restore_stock.jl_lfsr_crypt(r0_plain, 0xFFFF)
    assert img[0x10:0x16] == b"AC707N"

    root_specs = [
        (0x75A6, 0x0000C0, 0x0045F0, 0x00, 0, b"uboot.boot"),
        (0x1D7D, 0x0046B0, 0x000087, 0x02, 0, b"isd_config.ini"),
        (0xFFFF, 0x005000, 0xFFFFFFFF, 0x81, 0, b"app_dir_head"),
        (0xFFFF, 0x1FF000, 0x001000, 0x12, 0, b"key_mac"),
        (0xFFFF, 0x004737, 0x000100, 0x32, 0xFFFF, b"otp_cfg"),
    ]
    for i, (dc, ad, ln, at, ix, nm) in enumerate(root_specs, start=1):
        img[i * 32 : (i + 1) * 32] = t3_restore_stock.jl_lfsr_crypt(
            make_entry(dc, ad, ln, at, ix, nm), 0xFFFF
        )

    # 0x005000 app slot (0x100 header + app_payload)
    assert len(app_payload) % 32 == 0
    plain_slot = bytearray(b"\xff" * (0x100 + len(app_payload)))
    plain_slot[0x100 : 0x100 + len(app_payload)] = app_payload
    dcrc1 = t3_restore_stock.crc16_xmodem(app_payload)
    plain_slot[32:64] = make_entry(dcrc1, 0x100, len(app_payload), 0x82, 0, b"app.bin")
    plain_slot[64:96] = make_entry(0xFFFF, 0x00138000, 0x000BA000, 0x12, 0, b"VM")
    plain_slot[96:128] = make_entry(0xFFFF, 0x00000000, 0x00138000, 0x92, 0, b"PRCT")
    plain_slot[128:160] = make_entry(0xFFFF, 0x001F2000, 0x00001000, 0x92, 0, b"BTIF")
    plain_slot[160:192] = make_entry(0xFFFF, 0x001F3000, 0x00001000, 0x92, 1, b"EXIF")
    dcrc0 = t3_restore_stock.crc16_xmodem(bytes(plain_slot[0x20 : 0x100 + len(app_payload)]))
    plain_slot[0:32] = make_entry(dcrc0, 0x0C000100, 0x100 + len(app_payload), 0x83, 0, b"app_area_head")
    for rel in range(0, len(plain_slot), 32):
        img[0x5000 + rel : 0x5000 + rel + 32] = t3_restore_stock.jl_lfsr_crypt(
            bytes(plain_slot[rel : rel + 32]), (0x8D07 ^ (rel >> 2)) & 0xFFFF
        )

    # DATA region marker (0x1F4000) & key_mac @ 0x1FFF40..0x1FFF47
    img[0x1F4000:0x1F4004] = b"FDB0"
    km_crc = t3_restore_stock.crc16_xmodem(mac6_le)
    img[0x1FFF40:0x1FFF48] = mac6_le + st.pack(">H", km_crc)
    return img


class TestUbootCommon(unittest.TestCase):
    def test_sha256_file_matches_hashlib(self) -> None:
        payload = b"ATORCH-T3-AC707N" * 8192  # > 64 KiB chunk size
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td) / "sample.bin"
            p.write_bytes(payload)
            self.assertEqual(
                uboot_common.sha256_file(p),
                hashlib.sha256(payload).hexdigest(),
            )

    def test_validate_slot_file_bounds_and_alignment(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = pathlib.Path(td)
            # Missing
            with self.assertRaises(ValueError):
                uboot_common.validate_slot_file(tdp / "missing.bin")
            # Empty
            empty = tdp / "empty.bin"
            empty.write_bytes(b"")
            with self.assertRaises(ValueError):
                uboot_common.validate_slot_file(empty)
            # Unaligned
            unaligned = tdp / "unaligned.bin"
            unaligned.write_bytes(b"\xaa" * 33)
            with self.assertRaises(ValueError):
                uboot_common.validate_slot_file(unaligned)
            # Valid 32-byte aligned within 0x133000
            valid = tdp / "valid.bin"
            valid.write_bytes(b"\x55" * 64)
            self.assertEqual(uboot_common.validate_slot_file(valid), 64)
            # Exceeds APP_SLOT_MAX_SIZE (0x133000 -> would cross 0x138000 boundary)
            too_big = tdp / "too_big.bin"
            with too_big.open("wb") as f:
                f.seek(uboot_common.APP_SLOT_MAX_SIZE + 32 - 1)
                f.write(b"\x00")
            with self.assertRaises(ValueError):
                uboot_common.validate_slot_file(too_big)

    def test_build_uboot_base_cmd(self) -> None:
        cmd = uboot_common.build_uboot_base_cmd()
        self.assertEqual(cmd[-2:], ["--chip", "br35"])
        self.assertTrue(cmd[1].endswith("jluboottool.py"))
        cmd_dev = uboot_common.build_uboot_base_cmd("/dev/sg2")
        self.assertEqual(cmd_dev[-4:], ["--chip", "br35", "--device", "/dev/sg2"])


def _key_mac_sector(mac6_le: bytes) -> bytes:
    crc = t3_restore_stock.crc16_xmodem(mac6_le)
    return b"\xff" * 0xF40 + mac6_le + crc.to_bytes(2, "big") + b"\xff" * (0x1000 - 0xF48)


def _uboot_devices(count: int):
    """Pretend that this many meters are in UBOOT."""
    fake = mock.Mock()
    fake.find_jl_devices.return_value = [{"path": f"/dev/sg{i}", "name": f"sg{i}"} for i in range(count)]
    return mock.patch.dict(sys.modules, {"jldevfind": fake})


def _scrambled_slot(text: bytes, size: int) -> bytes:
    plain = b"\xff" * 0x120 + text
    return bytes(patch_slot_header.transform_slot_prefix(plain.ljust(size, b"\xff"), size))


def _installed_slot(text: bytes, leftover: bytes = b"") -> bytes:
    """Flash from 0x5000 on: an app with this text, then the end of a longer firmware that was there before."""
    img = _build_synthetic_2mb_backup(app_payload=text.ljust(-(-(len(text) + 32) // 32) * 32, b"\x5a"))[0x5000:0x138000]
    if leftover:
        img[0x100000:] = _scrambled_slot(b"\xff" * (0x100000 - 0x120) + leftover, 0x133000)[0x100000:]
    return bytes(img)


class TestModelCheck(unittest.TestCase):
    T3_NEW, T3_STOCK = b"ATORCH,T3,%s,%s", b"\x00T3_BLE\x00"
    XT_NEW, XT_STOCK = b"ATORCH,XT369P,%s,%s", b"\x00XT369P_BLE\x00"

    def _flash(self, slot_text: bytes, installed: bytes, *extra: str, product: str = "",
               entered: bool = True, macs: tuple = (b"meterA",), failed_writes: int = 0,
               meters: int = 1) -> tuple[int, list[str]]:
        slot_bytes, cmds, mac_reads = _scrambled_slot(slot_text, 4096), [], list(macs)

        def fake_run(cmd, cwd=None, **kwargs):
            nonlocal failed_writes
            for tok in cmd:
                if tok.startswith(("read 0x1ff000 ", "check_mac ")):
                    mac = mac_reads.pop(0) if len(mac_reads) > 1 else mac_reads[0]
                    if tok.startswith("read "):
                        if mac is not None:
                            pathlib.Path(tok.split(" ", 3)[3]).write_bytes(_key_mac_sector(mac))
                        continue
                    cmds.append("check")
                    if mac is None or _key_mac_sector(mac)[0xF40:0xF48].hex() != tok.split(" ")[1]:
                        return subprocess.CompletedProcess(cmd, 1 if mac is None else 9)
                if tok.startswith("write ") and failed_writes:
                    failed_writes -= 1
                    cmds.append("failed write")
                    return subprocess.CompletedProcess(cmd, 1)
                if tok.startswith("read 0x5000 0x133000 "):
                    pathlib.Path(tok.split(" ", 3)[3]).write_bytes(
                        installed if len(installed) == 0x133000 else _installed_slot(installed))
                elif tok.startswith("read 0x5000 "):
                    pathlib.Path(tok.split(" ", 3)[3]).write_bytes(slot_bytes)
                if tok == "reset" or tok.startswith(("read ", "write ")):
                    cmds.append(tok.split(" ")[0])
            return subprocess.CompletedProcess(cmd, 0)

        with tempfile.TemporaryDirectory() as td:
            slot = pathlib.Path(td) / "slot.bin"
            slot.write_bytes(slot_bytes)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot), *extra]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot", return_value=entered), \
                 mock.patch.object(t3_flash_slot, "read_app_product", return_value=product), \
                 mock.patch.object(t3_flash_slot, "wait_for_uboot_sg", return_value=True), \
                 _uboot_devices(meters), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run):
                return t3_flash_slot.main(), cmds

    FLASHED, REFUSED = (0, ["read", "check", "write", "read", "reset"]), (7, ["read", "reset"])
    XT_USB = "ATORCH XT369P V2.0.3"

    def test_matching_models_are_flashed(self) -> None:
        for slot, installed in ((self.T3_NEW, self.T3_STOCK), (self.T3_NEW, self.T3_NEW), (self.XT_NEW, self.XT_NEW)):
            self.assertEqual(self._flash(slot, installed), self.FLASHED)
        self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK, product=self.XT_USB), self.FLASHED)

    def test_other_model_is_never_written(self) -> None:
        for slot, installed, model in ((self.T3_NEW, self.XT_STOCK, "T3"), (self.XT_NEW, self.T3_STOCK, "XT369P"),
                                       (self.T3_NEW, self.XT_NEW, "T3"), (self.XT_NEW, self.T3_NEW, "XT369P")):
            for extra in ((), ("--model", model), ("--model", model, "--skip-reboot")):
                self.assertEqual(self._flash(slot, installed, *extra), self.REFUSED)
        self.assertEqual(self._flash(self.T3_NEW, self.T3_STOCK, "--model", "T3", product=self.XT_USB), (7, []))

    def test_unrecognised_firmware_needs_the_model(self) -> None:
        for installed in (b"nothing known", self.T3_NEW + self.XT_STOCK):
            self.assertEqual(self._flash(self.XT_NEW, installed), self.REFUSED)
            self.assertEqual(self._flash(self.XT_NEW, installed, "--model", "XT369P"), self.FLASHED)
        self.assertEqual(self._flash(self.XT_NEW, b"", "--model", "T3"), (1, []))
        self.assertEqual(self._flash(b"other", self.T3_STOCK), (1, []))

    def test_stock_shared_with_d5p_needs_usb_name_or_model(self) -> None:
        # No USB name, bootloader started by hand, or the USB name of another meter
        self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK), self.REFUSED)
        self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK, "--skip-reboot", product=self.XT_USB, entered=False),
                         self.REFUSED)
        self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK, product=self.XT_USB, entered=False), self.REFUSED)
        self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK, "--model", "XT369P", "--skip-reboot"), self.FLASHED)

    def test_only_the_installed_app_counts(self) -> None:
        # Open firmware is shorter than stock, so the stock name can stay in flash behind it
        for own, stock in ((self.XT_NEW, self.XT_STOCK), (self.T3_NEW, self.T3_STOCK)):
            self.assertEqual(self._flash(own, _installed_slot(own, stock)), self.FLASHED)
        self.assertEqual(self._flash(self.XT_NEW, _installed_slot(self.XT_NEW, self.XT_STOCK), "--skip-reboot"),
                         self.FLASHED)
        # Leftovers of open firmware do not vouch for the stock firmware in front of them
        self.assertEqual(self._flash(self.XT_NEW, _installed_slot(self.XT_STOCK, self.XT_NEW)), self.REFUSED)
        self.assertEqual(self._flash(self.XT_NEW, _installed_slot(b"nothing known", self.XT_NEW)), self.REFUSED)
        self.assertEqual(self._flash(self.T3_NEW, _installed_slot(self.XT_NEW, self.T3_STOCK)), self.REFUSED)
        # A damaged app or header, as after an interrupted write, needs --model
        for pos in (0x100, 0x20, 0x28, 0x10):
            damaged = bytearray(_installed_slot(self.XT_NEW))
            damaged[pos] ^= 1
            self.assertEqual(self._flash(self.XT_NEW, bytes(damaged)), self.REFUSED)
            self.assertEqual(self._flash(self.XT_NEW, bytes(damaged), "--model", "XT369P"), self.FLASHED)

    def test_refusal_ends_with_nothing_was_written(self) -> None:
        with mock.patch.object(sys, "stderr", io.StringIO()) as err:
            self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK), self.REFUSED)
        self.assertIn("NOT FLASHED: nothing was written", err.getvalue().splitlines()[-1])

    def test_d5p_is_refused(self) -> None:
        for extra in ((), ("--model", "XT369P")):
            self.assertEqual(self._flash(self.XT_NEW, self.XT_STOCK, *extra, product="ATORCH D5P V2.0.3"), (7, []))

    def test_every_write_checks_the_meter_in_the_same_command(self) -> None:
        def flash(*macs, failed_writes=0):
            return self._flash(self.T3_NEW, self.T3_STOCK, macs=macs, failed_writes=failed_writes)

        # Another meter right after the model check: nothing is written to it, and it is not reset
        self.assertEqual(flash(b"meterA", b"meterB"), (7, ["read", "check"]))
        # Every retry is checked too
        self.assertEqual(flash(b"meterA", failed_writes=1),
                         (0, ["read", "check", "failed write", "check", "write", "read", "reset"]))
        self.assertEqual(flash(b"meterA", b"meterA", b"meterB", failed_writes=1),
                         (7, ["read", "check", "failed write", "check"]))
        self.assertEqual(flash(b"meterA", b"meterA", b"meterA", b"meterB", failed_writes=2),
                         (7, ["read", "check", "failed write", "check", "failed write", "check"]))
        # The check itself fails, or the meter has no valid factory MAC: never written
        self.assertEqual(flash(b"meterA", None), (4, ["read", "check", "check", "check"]))
        self.assertEqual(flash(None), (4, ["read"]))
        self.assertEqual(flash(b"\xff" * 6), (7, ["read", "reset"]))

    def test_several_meters_need_the_device_option(self) -> None:
        self.assertEqual(self._flash(self.T3_NEW, self.T3_STOCK, meters=2), (3, []))
        self.assertEqual(self._flash(self.T3_NEW, self.T3_STOCK, "--device", "/dev/sg1", meters=2), self.FLASHED)

    def test_usb_names(self) -> None:
        for product, model in (("ATORCH T3 V2.0.4", "T3"), (self.XT_USB, "XT369P"), ("ATORCH D5P V2.0.3", "D5P"),
                               ("ATORCH D5P_369P V1.0.1", None), ("", None)):
            self.assertEqual(t3_model.detect_usb_model(product), model)

    def test_pack_check(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            app, template = pathlib.Path(td) / "app.bin", pathlib.Path(td) / "template.bin"
            template.write_bytes(b"\x00" * 0x5000 + _scrambled_slot(self.XT_STOCK, 0x133000))
            for text, rc in ((self.XT_NEW, 0), (self.T3_NEW, 1), (b"other", 1)):
                app.write_bytes(text)
                self.assertEqual(t3_model.main(["--app", str(app), "--template", str(template)]), rc)
                self.assertEqual(t3_model.main(["--app", str(app), "--model", "XT369P"]), rc)

    def test_scripts_match_firmware_names(self) -> None:
        hdr = (REPO_ROOT / "firmware/core/t3_model.h").read_text(encoding="utf-8")
        overlay = _load_script("apply_f1_overlay", "apply_f1_overlay.py")
        self.assertEqual(tuple(overlay.BLE_NAMES), t3_model.MODELS)
        for model, ble_name in overlay.BLE_NAMES.items():
            self.assertIn(f'T3_MODEL_NAME           "{model}"', hdr)
            self.assertIn(f'T3_BLE_NAME             "{ble_name}"', hdr)


# Runs the real jluboottool.py with a simulated meter in place of the USB device.
_SIM_DRIVER = """
import pathlib, sys
root, scripts, fault = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
sys.argv = ["t3_uboot_same_meter.py", *sys.argv[4:]]
sys.path[:0] = [scripts, str(pathlib.Path(scripts).parent / "third_party" / "jl-uboot-tool")]
import jltech.uboot as uboot

class Device:  # one open handle: stays on the meter it was opened on, and fails once that is unplugged
    def __init__(self, path):
        with open(root / "opened", "a") as f: f.write(path + "\\n")
        self.meter, self.dev = root / (root / "connected").read_text(), self
    def __enter__(self): return self
    def __exit__(self, *exc): pass
    def inquiry(self): return "BR35", "UBOOT2.00", "1.00"

class Loader:
    def __init__(self, dev): self.dev = dev
    def usb_buffer_size(self): return 512
    def chip_key(self): return 0x8D07
    def online_device(self): return {"id": 0x856015, "type": 3}
    def change(self, addr, data):
        if (root / "connected").read_text() != self.dev.meter.name: raise OSError("No such device")
        flash = bytearray(self.dev.meter.read_bytes())
        flash[addr:addr + len(data)] = data
        self.dev.meter.write_bytes(flash)
    def flash_read(self, addr, size):
        data = self.dev.meter.read_bytes()[addr:addr + size]
        if fault == "swap after check" and addr + size == 0x200000: (root / "connected").write_text("B")
        return data
    def flash_erase_sector(self, addr): self.change(addr, b"\\xff" * 0x1000)
    def flash_erase_block(self, addr): self.change(addr, b"\\xff" * 0x10000)
    def flash_write(self, addr, data): self.change(addr, data)

uboot.JL_MSCDevice, uboot.JL_UBOOT, uboot.JL_LoaderV2 = Device, Loader, Loader
import t3_uboot_same_meter
t3_uboot_same_meter.main()
"""


class TestSameMeterTool(unittest.TestCase):
    def _run(self, connected: str, fault: str = "") -> tuple[int, dict[str, bool], int]:
        """Write to meter A's address; return the exit code, which meters changed, and how often USB was opened."""
        with tempfile.TemporaryDirectory(prefix="with space ") as td:
            root = pathlib.Path(td)
            before = {}
            for name in "AB":
                before[name] = b"\x11" * 0x1FF000 + _key_mac_sector(b"meter" + name.encode())
                (root / name).write_bytes(before[name])
            (root / "connected").write_text(connected)
            (root / "driver.py").write_text(_SIM_DRIVER)
            (root / "slot.bin").write_bytes(b"\x22" * 0x2000)
            cmd = uboot_common.build_same_meter_cmd(
                uboot_common.build_uboot_base_cmd("sim"), _key_mac_sector(b"meterA")[0xF40:0xF48],
                [f"write 0x5000 {root / 'slot.bin'}", f"read 0x5000 0x2000 {root / 'back.bin'}"])
            self.assertTrue(cmd[1].endswith("t3_uboot_same_meter.py"))
            res = subprocess.run([sys.executable, str(root / "driver.py"), str(root), str(REPO_ROOT / "scripts"),
                                  fault, *cmd[2:]], capture_output=True, text=True, timeout=60)
            if res.returncode == 0:
                self.assertEqual((root / "back.bin").read_bytes(), b"\x22" * 0x2000, res.stdout + res.stderr)
            changed = {name: (root / name).read_bytes() != before[name] for name in "AB"}
            return res.returncode, changed, len((root / "opened").read_text().splitlines())

    @unittest.skipUnless(all(importlib.util.find_spec(m) for m in ("yaml", "tqdm", "crcmod", "Cryptodome")),
                         "jl-uboot-tool requirements not installed")
    def test_check_and_write_share_one_device(self) -> None:
        self.assertEqual(self._run("A"), (0, {"A": True, "B": False}, 1))
        self.assertEqual(self._run("B"), (9, {"A": False, "B": False}, 1))
        # Swapped right after the check: the write fails instead of reaching the other meter
        self.assertEqual(self._run("A", "swap after check"), (1, {"A": False, "B": False}, 1))

    def test_check_mac(self) -> None:
        tool = _load_script("t3_uboot_same_meter", "t3_uboot_same_meter.py")
        sector, shell = _key_mac_sector(b"meterA"), mock.Mock(flash_io_max=512)
        shell.dev.flash_read.side_effect = lambda addr, size: sector[addr - 0x1FF000 :][:size]
        tool.do_check_mac(shell, sector[0xF40:0xF48].hex())
        for other in (_key_mac_sector(b"meterB")[0xF40:0xF48].hex(), "", "00"):
            with self.assertRaises(SystemExit) as cm:
                tool.do_check_mac(shell, other)
            self.assertEqual(cm.exception.code, uboot_common.OTHER_METER_EXIT_CODE)
        shell.dev.flash_read.side_effect = lambda addr, size: b""
        with self.assertRaises(SystemExit) as cm:
            tool.do_check_mac(shell, sector[0xF40:0xF48].hex())
        self.assertNotIn(cm.exception.code, (0, None, uboot_common.OTHER_METER_EXIT_CODE))


class TestBackupAndFlashContracts(unittest.TestCase):
    def test_backup_dump_session_resets_in_finally_on_read_failure(self) -> None:
        """B1 invariant: failure after entering UBOOT still calls reset in finally."""
        calls: list[list[str]] = []

        def fake_run(cmd, cwd=None, **kwargs):
            calls.append(list(cmd))
            if cmd[-1] == "reset":
                return subprocess.CompletedProcess(cmd, 0)
            return subprocess.CompletedProcess(cmd, 1)  # simulate read failure

        with tempfile.TemporaryDirectory() as td:
            out1 = pathlib.Path(td) / "dump1.bin"
            with mock.patch.object(t3_backup, "ensure_uboot") as m_ens, \
                 mock.patch.object(subprocess, "run", side_effect=fake_run):
                with self.assertRaises(RuntimeError):
                    t3_backup.dump_session(
                        out_paths=[out1],
                        size=0x200000,
                        device=None,
                        skip_reboot=True,
                        no_reset=False,
                        vh_port=None,
                    )
                m_ens.assert_called_once()
        # Must have attempted read AND reset in finally
        self.assertEqual(len(calls), 2)
        self.assertTrue(calls[0][-1].startswith("read 0x0 0x200000 "))
        self.assertEqual(calls[1][-1], "reset")

    def test_backup_dual_read_identical_and_reset(self) -> None:
        """B1 invariant: single-session multi-read verifies SHA-256 and resets."""
        fake_img = bytearray(b"\xff" * 0x200000)
        fake_img[0x10:0x16] = b"AC707N"
        fake_img[0x138000:0x138004] = b"\x12\x34\x56\x78"
        raw = bytes(fake_img)
        want_sha = hashlib.sha256(raw).hexdigest()
        cmds_seen: list[list[str]] = []

        def fake_run(cmd, cwd=None, **kwargs):
            cmds_seen.append(list(cmd))
            for tok in cmd:
                if isinstance(tok, str) and tok.startswith("read 0x0 0x200000 "):
                    dst = pathlib.Path(tok.split(" ", 3)[3])
                    dst.write_bytes(raw)
            return subprocess.CompletedProcess(cmd, 0)

        with tempfile.TemporaryDirectory() as td:
            p1 = pathlib.Path(td) / "b1.bin"
            p2 = pathlib.Path(td) / "b2.bin"
            with mock.patch.object(t3_backup, "ensure_uboot"), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run):
                hashes, ok = t3_backup.dump_session(
                    out_paths=[p1, p2],
                    size=0x200000,
                    device=None,
                    skip_reboot=True,
                    no_reset=False,
                    vh_port=None,
                )
            self.assertTrue(ok)
            self.assertEqual(len(hashes), 2)
            self.assertEqual(hashes[0][1], want_sha)
            self.assertEqual(hashes[1][1], want_sha)
            self.assertTrue(pathlib.Path(f"{p1}.sha256").exists())
            self.assertEqual(len(cmds_seen), 2)  # 1 combined multi-read + 1 reset
            self.assertEqual(cmds_seen[1][-1], "reset")

    def test_flash_slot_exact_write_readback_commands_and_exit_codes(self) -> None:
        """Item 11 invariant: t3_flash_slot writes exact 0x5000 command and preserves exit codes."""
        slot_bytes = _scrambled_slot(b"ATORCH,T3,%s,%s", 4096)
        installed = _installed_slot(b"\x00T3_BLE\x00")
        cmds_seen: list[list[str]] = []

        def fake_run(cmd, cwd=None, **kwargs):
            cmds_seen.append(list(cmd))
            for tok in cmd:
                if isinstance(tok, str) and tok.startswith("read 0x5000 0x1000 "):
                    dst = pathlib.Path(tok.split(" ", 3)[3])
                    dst.write_bytes(slot_bytes)
                elif isinstance(tok, str) and tok.startswith("read 0x5000 0x133000 "):
                    pathlib.Path(tok.split(" ", 3)[3]).write_bytes(installed)
                elif isinstance(tok, str) and tok.startswith("read 0x1ff000 0x1000 "):
                    pathlib.Path(tok.split(" ", 3)[3]).write_bytes(_key_mac_sector(b"meterA"))
            return subprocess.CompletedProcess(cmd, 0)

        with tempfile.TemporaryDirectory() as td:
            slot = pathlib.Path(td) / "slot.bin"
            slot.write_bytes(slot_bytes)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot), "--skip-reboot"]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot"), _uboot_devices(1), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run):
                rc = t3_flash_slot.main()
        self.assertEqual(rc, 0)
        self.assertEqual(len(cmds_seen), 3)
        self.assertTrue(cmds_seen[0][-2].startswith("read 0x5000 0x133000 "))
        self.assertTrue(cmds_seen[0][-1].startswith("read 0x1ff000 0x1000 "))
        self.assertTrue(cmds_seen[1][1].endswith("t3_uboot_same_meter.py"))
        self.assertEqual(cmds_seen[1][-3], f"check_mac {_key_mac_sector(b'meterA')[0xF40:0xF48].hex()}")
        self.assertEqual(cmds_seen[1][-2], f"write 0x5000 {slot.resolve()}")
        self.assertTrue(cmds_seen[1][-1].startswith("read 0x5000 0x1000 "))
        self.assertEqual(cmds_seen[2][-1], "reset")

        # Probe failure exit code = 2; UBOOT timeout exit code = 3
        with tempfile.TemporaryDirectory() as td:
            slot = pathlib.Path(td) / "slot.bin"
            slot.write_bytes(slot_bytes)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot)]), \
                 mock.patch.object(t3_flash_slot, "read_app_product", return_value=""), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot", side_effect=uboot_common.UbootError("probe fail", 2)):
                self.assertEqual(t3_flash_slot.main(), 2)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot), "--skip-reboot"]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot", side_effect=uboot_common.UbootError("timeout", 3)):
                self.assertEqual(t3_flash_slot.main(), 3)

    def test_restore_stock_offline_validation_and_dry_run(self) -> None:
        raw = _build_synthetic_2mb_backup()
        with tempfile.TemporaryDirectory() as td:
            bkp = pathlib.Path(td) / "stock_ok.bin"
            bkp.write_bytes(raw)
            rc = t3_restore_stock.main(["--backup", str(bkp), "--dry-run"])
            self.assertEqual(rc, 0)

            # Wrong size rejected (exit 1)
            bad_sz = pathlib.Path(td) / "bad_sz.bin"
            bad_sz.write_bytes(bytes(raw[:-4096]))
            self.assertEqual(t3_restore_stock.main(["--backup", str(bad_sz), "--dry-run"]), 1)

            # Corrupt key_mac CRC rejected (exit 1)
            bad_km = bytearray(raw)
            bad_km[0x1FFF47] ^= 0x01
            p_km = pathlib.Path(td) / "bad_km.bin"
            p_km.write_bytes(bad_km)
            self.assertEqual(t3_restore_stock.main(["--backup", str(p_km), "--dry-run"]), 1)

            # Corrupt app.bin dcrc1 rejected (exit 1)
            bad_app = bytearray(raw)
            bad_app[0x5100] ^= 0x80
            p_app = pathlib.Path(td) / "bad_app.bin"
            p_app.write_bytes(bad_app)
            self.assertEqual(t3_restore_stock.main(["--backup", str(p_app), "--dry-run"]), 1)

    def test_restore_stock_full_and_slot_only_and_mac_mismatch_guard(self) -> None:
        mac_a = b"\x01\x00\x00\x00\x00\x02"
        mac_b = b"\x02\x00\x00\x00\x00\x02"
        raw_a = bytes(_build_synthetic_2mb_backup(mac6_le=mac_a))
        raw_b = bytes(_build_synthetic_2mb_backup(mac6_le=mac_b))

        with tempfile.TemporaryDirectory() as td:
            bkp_a = pathlib.Path(td) / "unit_a.bin"
            bkp_a.write_bytes(raw_a)

            # 1. Cross-unit MAC mismatch -> exit 7, ZERO write commands issued, reset still called!
            mismatch_cmds: list[list[str]] = []

            def fake_run_mismatch(cmd, cwd=None, **kwargs):
                mismatch_cmds.append(list(cmd))
                for tok in cmd:
                    if isinstance(tok, str) and tok.startswith("read 0x1ff000 0x1000 "):
                        dst = pathlib.Path(tok.split(" ", 3)[3])
                        dst.write_bytes(raw_b[0x1FF000:0x200000])
                return subprocess.CompletedProcess(cmd, 0)

            with mock.patch.object(t3_restore_stock, "ensure_uboot"), _uboot_devices(1), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run_mismatch):
                rc_mis = t3_restore_stock.main(["--backup", str(bkp_a), "--skip-reboot"])
            self.assertEqual(rc_mis, 7)
            self.assertFalse(any("write " in str(tok) for c in mismatch_cmds for tok in c))
            self.assertEqual(mismatch_cmds[-1][-1], "reset")

            # 2. Full 0x005000..0x1FEFFF (0x1FA000 B) restore + readback pass -> exit 0
            full_cmds: list[list[str]] = []

            def fake_run_full(cmd, cwd=None, **kwargs):
                full_cmds.append(list(cmd))
                for tok in cmd:
                    if isinstance(tok, str) and tok.startswith("read 0x1ff000 0x1000 "):
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x1FF000:0x200000])
                    elif isinstance(tok, str) and tok.startswith("read 0x5000 0x1fa000 "):
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x005000:0x1FF000])
                return subprocess.CompletedProcess(cmd, 0)

            with mock.patch.object(t3_restore_stock, "ensure_uboot"), _uboot_devices(1), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run_full):
                rc_full = t3_restore_stock.main(["--backup", str(bkp_a), "--skip-reboot"])
            self.assertEqual(rc_full, 0)
            self.assertEqual(len(full_cmds), 3)  # key_mac read + write/readback + reset
            self.assertEqual(full_cmds[1][-3], f"check_mac {raw_a[0x1FFF40:0x1FFF48].hex()}")
            self.assertTrue(full_cmds[1][-2].startswith("write 0x5000 "))
            self.assertTrue(full_cmds[1][-1].startswith("read 0x5000 0x1fa000 "))
            self.assertEqual(full_cmds[2][-1], "reset")

            # 3. --slot-only (0x005000..0x137FFF = 0x133000 B) restore -> exit 0
            slot_cmds: list[list[str]] = []

            def fake_run_slot(cmd, cwd=None, **kwargs):
                slot_cmds.append(list(cmd))
                for tok in cmd:
                    if isinstance(tok, str) and tok.startswith("read 0x1ff000 0x1000 "):
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x1FF000:0x200000])
                    elif isinstance(tok, str) and tok.startswith("read 0x5000 0x133000 "):
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x005000:0x138000])
                return subprocess.CompletedProcess(cmd, 0)

            with mock.patch.object(t3_restore_stock, "ensure_uboot"), _uboot_devices(1), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run_slot):
                rc_slot = t3_restore_stock.main(["--backup", str(bkp_a), "--slot-only", "--skip-reboot"])
            self.assertEqual(rc_slot, 0)
            self.assertTrue(slot_cmds[1][-1].startswith("read 0x5000 0x133000 "))

            # 4. Readback SHA-256 mismatch -> exit 6 and MUST NOT reset out of UBOOT!
            bad_rb_cmds: list[list[str]] = []

            def fake_run_bad_rb(cmd, cwd=None, **kwargs):
                bad_rb_cmds.append(list(cmd))
                for tok in cmd:
                    if isinstance(tok, str) and tok.startswith("read 0x1ff000 0x1000 "):
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x1FF000:0x200000])
                    elif isinstance(tok, str) and tok.startswith("read 0x5000 0x133000 "):
                        corrupt = bytearray(raw_a[0x005000:0x138000])
                        corrupt[0] ^= 0xFF
                        pathlib.Path(tok.split(" ", 3)[3]).write_bytes(corrupt)
                return subprocess.CompletedProcess(cmd, 0)

            with mock.patch.object(t3_restore_stock, "ensure_uboot"), _uboot_devices(1), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run_bad_rb):
                rc_bad = t3_restore_stock.main(
                    ["--backup", str(bkp_a), "--slot-only", "--skip-reboot", "--retries", "1"]
                )
            self.assertEqual(rc_bad, 6)
            self.assertFalse(any(c[-1] == "reset" for c in bad_rb_cmds))

            # 5. Another meter at the first write or at a retry -> exit 7, no later write, no reset
            for write_rcs in ([9], [1, 9]):
                swap_cmds: list[list[str]] = []
                rcs = list(write_rcs)

                def fake_run_swap(cmd, cwd=None, **kwargs):
                    swap_cmds.append(list(cmd))
                    if any(str(tok).startswith("write ") for tok in cmd):
                        return subprocess.CompletedProcess(cmd, rcs.pop(0))
                    for tok in cmd:
                        if str(tok).startswith("read 0x1ff000 0x1000 "):
                            pathlib.Path(tok.split(" ", 3)[3]).write_bytes(raw_a[0x1FF000:0x200000])
                    return subprocess.CompletedProcess(cmd, 0)

                with mock.patch.object(t3_restore_stock, "ensure_uboot"), _uboot_devices(1), \
                     mock.patch.object(t3_restore_stock, "wait_for_uboot_sg", return_value=True), \
                     mock.patch.object(subprocess, "run", side_effect=fake_run_swap):
                    self.assertEqual(t3_restore_stock.main(["--backup", str(bkp_a), "--skip-reboot"]), 7)
                self.assertEqual(rcs, [])
                self.assertFalse(any(c[-1] == "reset" for c in swap_cmds))

    def test_patch_slot_header_vm_32k_and_crc_integrity(self) -> None:
        import struct as st

        full_bkp = _build_synthetic_2mb_backup(app_payload=b"\xa5" * 128)
        # Extract 4 KiB-padded scrambled slot (0x100 header + 128 B app + OEM res + 0xFF pad)
        raw_slot = bytes(full_bkp[0x5000 : 0x5000 + 4096])

        with tempfile.TemporaryDirectory() as td:
            slot_p = pathlib.Path(td) / "packed_slot.bin"
            slot_p.write_bytes(raw_slot)

            # Before patch: VM length is stock 0x0BA000 (744 KiB)
            head_pre = patch_slot_header.transform_slot_prefix(slot_p.read_bytes(), 0x100)
            self.assertEqual(st.unpack_from("<I", head_pre, 64 + 8)[0], 0x000BA000)

            # Patch in-place to default 0x008000 (32 KiB)
            self.assertEqual(patch_slot_header.main(["--slot", str(slot_p)]), 0)
            patched = slot_p.read_bytes()
            self.assertEqual(len(patched), len(raw_slot))
            # Payload past 0x100 (app.bin + OEM res) must be byte-for-byte untouched
            self.assertEqual(patched[0x100:], raw_slot[0x100:])

            plain_post = patch_slot_header.transform_slot_prefix(patched, 0x100 + 128)
            app_len, dcrc0, dcrc1, vm_len = patch_slot_header.verify_plain_header_and_app(plain_post)
            self.assertEqual(app_len, 128)
            self.assertEqual(vm_len, 0x00008000)
            self.assertEqual(dcrc1, patch_slot_header.crc16_xmodem(b"\xa5" * 128))
            self.assertEqual(dcrc0, patch_slot_header.crc16_xmodem(plain_post[0x20 : 0x100 + 128]))

            # Idempotency: running patch_slot_header a second time produces identical bytes
            self.assertEqual(patch_slot_header.main(["--slot", str(slot_p)]), 0)
            self.assertEqual(slot_p.read_bytes(), patched)

            # Corrupt entry[2] name or dcrc1 must fail closed (exit 1)
            bad_plain = bytearray(plain_post)
            bad_plain[64 + 16 : 64 + 20] = b"NOPE"
            hcrc2_bad = patch_slot_header.crc16_xmodem(bad_plain[66:96])
            st.pack_into("<H", bad_plain, 64, hcrc2_bad)
            dcrc0_bad = patch_slot_header.crc16_xmodem(bad_plain[0x20 : 0x100 + 128])
            st.pack_into("<H", bad_plain, 2, dcrc0_bad)
            st.pack_into("<H", bad_plain, 0, patch_slot_header.crc16_xmodem(bad_plain[2:32]))
            bad_slot = bytearray(patched)
            bad_slot[0 : 0x100 + 128] = patch_slot_header.transform_slot_prefix(bad_plain, 0x100 + 128)
            bad_p = pathlib.Path(td) / "bad_vm_name.bin"
            bad_p.write_bytes(bad_slot)
            self.assertEqual(patch_slot_header.main(["--slot", str(bad_p)]), 1)


class TestConvertTemplateV203(unittest.TestCase):
    APP = b"\xa5" * 128
    RES = bytes(range(1, 97))  # 96 B of stand-in OEM resources
    OLD_VM = b"\x5a\x5a\x5a\xffOLD-VM-RECORD"
    MARKER = b"\x07" + b"\x00" * 15 + b"PROGRAMMER-MARK!"

    def _v204_template(self) -> bytearray:
        """0x138000 template with RES after app.bin and raw 0xFF behind it."""
        img = _build_synthetic_2mb_backup(app_payload=self.APP)[:0x138000]
        end = 0x100 + len(self.APP) + len(self.RES)
        plain = patch_slot_header.transform_slot_prefix(img[0x5000:], end)
        plain[end - len(self.RES) :] = self.RES
        img[0x5000 : 0x5000 + end] = patch_slot_header.transform_slot_prefix(plain, end)
        return img

    def _v203_template(self, vm: int = 0x133000) -> bytearray:
        img = self._v204_template()
        app_end = 0x100 + len(self.APP)
        plain = patch_slot_header.transform_slot_prefix(img[0x5000:], app_end)
        convert_v203._set_addr_len(plain, 2, vm, 0x1F2000 - vm)
        convert_v203._set_addr_len(plain, 3, 0, vm)
        dcrc0 = patch_slot_header.crc16_xmodem(plain[0x20:app_end])
        plain[2:4] = dcrc0.to_bytes(2, "little")
        plain[0:2] = patch_slot_header.crc16_xmodem(plain[2:32]).to_bytes(2, "little")
        img[0x5000 : 0x5000 + app_end] = patch_slot_header.transform_slot_prefix(plain, app_end)
        img[vm - 32 : vm] = self.MARKER
        img[vm : vm + len(self.OLD_VM)] = self.OLD_VM
        return img

    def test_good_template_converted(self) -> None:
        for vm in (0x133000, 0x136000):  # T3, XT369P
            with self.subTest(vm=hex(vm)):
                self._check_converted(vm)

    def _check_converted(self, vm: int) -> None:
        raw = bytes(self._v203_template(vm))
        out, res_len = convert_v203.convert_template(raw)
        self.assertEqual((len(out), res_len), (0x138000, len(self.RES)))
        self.assertEqual(out[:0x5000], raw[:0x5000])
        res_end = 0x5100 + len(self.APP) + len(self.RES)
        self.assertEqual(out[0x5100:res_end], raw[0x5100:res_end])

        plain = bytes(patch_slot_header.transform_slot_prefix(out[0x5000:], 0x133000))
        _app, _d0, _d1, vm_len = patch_slot_header.verify_plain_header_and_app(plain)
        self.assertEqual(vm_len, 0xBA000)
        self.assertEqual(convert_v203._entry(plain, 3)[2:4], (0, 0x138000))
        self.assertEqual(plain[0x100 : res_end - 0x5000], self.APP + self.RES)
        # Everything after the resources is blank, so no old VM bytes or marker survive in any form
        self.assertEqual(plain[res_end - 0x5000 :].strip(b"\xff"), b"")
        old_descrambled = bytes(patch_slot_header.transform_slot_prefix(raw[0x5000:], 0x133000))[vm - 0x5000 : vm - 0x5000 + 32]
        for needle in (self.OLD_VM, self.MARKER, old_descrambled):
            self.assertNotIn(needle, out)
            self.assertNotIn(needle, plain)

    def test_other_templates_refused(self) -> None:
        def refuse(img: bytes, msg: str) -> None:
            with self.assertRaisesRegex(ValueError, msg):
                convert_v203.convert_template(bytes(img))

        good = self._v203_template()
        refuse(self._v204_template(), "already at 0x138000")
        refuse(good[:-32], "expected 1277952")

        for off, msg in ((0x5000 + 70, "entry 2 checksum"), (0x5100, "dcrc1")):
            bad = bytearray(good)
            bad[off] ^= 0x01
            refuse(bad, msg)

        # Valid entry checksum but unknown VM length
        plain = patch_slot_header.transform_slot_prefix(good[0x5000:], 0x100)
        convert_v203._set_addr_len(plain, 2, 0x133000, 0xBE000)
        bad = bytearray(good)
        bad[0x5000:0x5100] = patch_slot_header.transform_slot_prefix(plain, 0x100)
        refuse(bad, "unknown layout")

        bad = bytearray(good)
        bad[0x130000] = 0x00
        refuse(bad, "unexpected data after")

        # Largest resource blob that OTA preserves is accepted, one more 32-byte block is not
        res_start = 0x5100 + len(self.APP)
        limit = convert_v203.OTA_RES_MAX_SIZE
        full = bytearray(good)
        full[res_start : res_start + limit] = b"\x11" * limit
        self.assertEqual(convert_v203.convert_template(bytes(full))[1], limit)
        full[res_start + limit : res_start + limit + 32] = b"\x11" * 32
        refuse(full, "too large")

    def test_ota_limit_matches_firmware(self) -> None:
        hdr = (pathlib.Path(convert_v203.__file__).parents[1] / "firmware/core/t3_ota.h").read_text(encoding="utf-8")
        self.assertRegex(hdr, rf"T3_OTA_RES_MAX_SIZE\s+0x0*{convert_v203.OTA_RES_MAX_SIZE:X}U")

    def test_cli_never_overwrites(self) -> None:
        raw = bytes(self._v203_template())
        with tempfile.TemporaryDirectory() as td:
            src, dst = pathlib.Path(td) / "in.bin", pathlib.Path(td) / "out.bin"
            src.write_bytes(raw)
            self.assertEqual(convert_v203.main([str(src), str(src)]), 1)
            self.assertEqual(convert_v203.main([str(src), str(dst)]), 0)
            self.assertEqual(convert_v203.main([str(src), str(dst)]), 0)  # same content: no-op
            dst.write_bytes(b"other")
            self.assertEqual(convert_v203.main([str(src), str(dst)]), 1)
            self.assertEqual(dst.read_bytes(), b"other")
            self.assertEqual(src.read_bytes(), raw)


if __name__ == "__main__":
    unittest.main()
