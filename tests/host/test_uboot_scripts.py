#!/usr/bin/env python3
"""Host unit tests for scripts/t3_uboot_common.py, t3_backup.py, and t3_flash_slot.py.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import hashlib
import importlib.util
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
        slot_bytes = b"\x42" * 4096
        cmds_seen: list[list[str]] = []

        def fake_run(cmd, cwd=None, **kwargs):
            cmds_seen.append(list(cmd))
            for tok in cmd:
                if isinstance(tok, str) and tok.startswith("read 0x5000 0x1000 "):
                    dst = pathlib.Path(tok.split(" ", 3)[3])
                    dst.write_bytes(slot_bytes)
            return subprocess.CompletedProcess(cmd, 0)

        with tempfile.TemporaryDirectory() as td:
            slot = pathlib.Path(td) / "slot.bin"
            slot.write_bytes(slot_bytes)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot), "--skip-reboot"]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot"), \
                 mock.patch.object(subprocess, "run", side_effect=fake_run):
                rc = t3_flash_slot.main()
        self.assertEqual(rc, 0)
        self.assertEqual(len(cmds_seen), 2)
        self.assertEqual(cmds_seen[0][-2], f"write 0x5000 {slot.resolve()}")
        self.assertTrue(cmds_seen[0][-1].startswith("read 0x5000 0x1000 "))
        self.assertEqual(cmds_seen[1][-1], "reset")

        # Probe failure exit code = 2; UBOOT timeout exit code = 3
        with tempfile.TemporaryDirectory() as td:
            slot = pathlib.Path(td) / "slot.bin"
            slot.write_bytes(slot_bytes)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot)]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot", side_effect=uboot_common.UbootError("probe fail", 2)):
                self.assertEqual(t3_flash_slot.main(), 2)
            with mock.patch.object(sys, "argv", ["t3_flash_slot.py", "--slot", str(slot), "--skip-reboot"]), \
                 mock.patch.object(t3_flash_slot, "ensure_uboot", side_effect=uboot_common.UbootError("timeout", 3)):
                self.assertEqual(t3_flash_slot.main(), 3)


if __name__ == "__main__":
    unittest.main()
