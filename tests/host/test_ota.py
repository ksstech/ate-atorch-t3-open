#!/usr/bin/env python3
"""Host unit tests for scripts/t3_ota_push.py (T3O1 packing + windowed TCP SCPI upload).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import base64
import lzma
import os
import pathlib
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock
import zlib

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import t3_ota_push  # noqa: E402


class TestOtaPush(unittest.TestCase):
    def test_pack_only_and_lzma1_roundtrip(self) -> None:
        app_raw = (b"\xAA\x55\x12\x34" * 4096) + bytes((i * 37) & 0xFF for i in range(16384))
        with tempfile.TemporaryDirectory() as td:
            app_path = pathlib.Path(td) / "app.bin"
            out_path = pathlib.Path(td) / "app.t3ota"
            app_path.write_bytes(app_raw)
            res = subprocess.run(
                [sys.executable, str(REPO_ROOT / "scripts" / "t3_ota_push.py"),
                 "--pack-only", "--app", str(app_path), "--out", str(out_path)],
                capture_output=True, text=True, check=True,
            )
            self.assertIn("Packed", res.stdout)
            img = out_path.read_bytes()
            self.assertEqual(img[:4], b"T3O1")
            ver, codec, _flags, comp_len, app_len, comp_crc, app_crc, _dcrc1, _res, chip, _r2, hdr_crc = (
                struct.unpack_from("<HHIIIIIHH8s20sI", img, 4)
            )
            self.assertEqual((ver, codec, chip), (1, 2, b"AC707N\x00\x00"))
            self.assertEqual(app_len, len(app_raw))
            self.assertEqual(hdr_crc, zlib.crc32(img[:60]) & 0xFFFFFFFF)
            payload = img[64:]
            self.assertEqual(len(payload), comp_len)
            self.assertEqual(zlib.crc32(payload) & 0xFFFFFFFF, comp_crc)
            dec = lzma.decompress(payload, format=lzma.FORMAT_ALONE)
            self.assertEqual(dec, app_raw)
            self.assertEqual(zlib.crc32(dec) & 0xFFFFFFFF, app_crc)

    def test_c99_lzma1_and_2mb_nor_interop(self) -> None:
        test_scpi_bin = REPO_ROOT / "build" / "host" / "test_scpi"
        if not test_scpi_bin.exists():
            self.skipTest("build/host/test_scpi not built")
        # 80 KiB mixed compressible + incompressible app.bin -> real Python LZMA1 preset=6
        app_raw = (b"\x01\x02\x03\x04\x05\x06\x07\x08" * 5120) + b"ATORCH,T3,".ljust(32, b"\0") + os.urandom(40960)
        img, _ = t3_ota_push.pack_t3o1_bytes(app_raw)
        with tempfile.TemporaryDirectory() as td:
            t3o1_p = pathlib.Path(td) / "test.t3ota"
            app_p = pathlib.Path(td) / "app.bin"
            t3o1_p.write_bytes(img)
            app_p.write_bytes(app_raw)
            res = subprocess.run(
                [str(test_scpi_bin), "--verify-t3o1", str(t3o1_p), str(app_p)],
                capture_output=True, text=True, check=True,
            )
            self.assertIn("--verify-t3o1 PASS", res.stdout)

    def test_meter_refuses_image_for_other_model(self) -> None:
        host = REPO_ROOT / "build" / "host"
        meters = {"T3": host / "test_scpi", "XT369P": host / "test_scpi_xt369p"}
        if not all(p.exists() for p in meters.values()):
            self.skipTest("host test programs not built")
        images = {"T3": b"AATORCH,T3,%s,%s\0", "XT369P": b"ATORATORCH,XT369P,%s,%s\0",
                  "stock T3": b"\0T3_BLE\0", "unmarked": b"ATORCH,T3"}
        with tempfile.TemporaryDirectory() as td:
            app_p, img_p = pathlib.Path(td) / "app.bin", pathlib.Path(td) / "app.t3ota"
            for name, text in images.items():
                app = bytes(8192) + text.ljust(64, b"\0") + os.urandom(8192)
                app_p.write_bytes(app)
                img_p.write_bytes(t3_ota_push.pack_t3o1_bytes(app)[0])
                for meter, binary in meters.items():
                    with self.subTest(image=name, meter=meter):
                        res = subprocess.run([str(binary), "--verify-t3o1", str(img_p), str(app_p)],
                                             capture_output=True, text=True)
                        self.assertEqual(res.returncode, 0 if name == meter else 3, res.stdout + res.stderr)
                        self.assertIn("PASS" if name == meter else "REFUSED (wrong_model)", res.stdout)

    def test_image_for_other_meter_is_not_sent(self) -> None:
        app = b"\xff" * 64 + b"ATORCH,XT369P,%s,%s\x00" + os.urandom(64)
        img, _ = t3_ota_push.pack_t3o1_bytes(app)
        self.assertEqual(t3_ota_push.detect_image_model(app), "XT369P")
        self.assertEqual(t3_ota_push.detect_image_model(img), "XT369P")

        sent: list[str] = []
        fake = mock.Mock()
        fake.query.side_effect = lambda cmd: sent.append(cmd) or "ATORCH,T3,AABBCCDDEEFF,0.6.1-scpi"
        fake.send_line.side_effect = sent.append
        with mock.patch.object(t3_ota_push, "ScpiClient", return_value=fake):
            with self.assertRaisesRegex(RuntimeError, "for XT369P"):
                t3_ota_push.push_ota("127.0.0.1", 1, img, image_model="XT369P")
        self.assertEqual(sent, ["*IDN?"])

    def test_windowed_tcp_push_with_drop_recovery(self) -> None:
        app_raw = os.urandom(2048) + (b"\x00\xFF" * 1024)
        img, meta = t3_ota_push.pack_t3o1_bytes(app_raw)

        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.bind(("127.0.0.1", 0))
        srv.listen(1)
        port = srv.getsockname()[1]

        state = {
            "buf": bytearray(),
            "total": 0,
            "expected_crc": 0,
            "seq_mm": 0,
            "dropped_once": False,
            "committed": False,
        }

        def server_loop() -> None:
            for _conn_idx in range(2):
                conn, _ = srv.accept()
                rx = b""
                with conn:
                    while True:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        rx += chunk
                        while b"\n" in rx:
                            line_b, rx = rx.split(b"\n", 1)
                            line = line_b.decode("ascii").strip()
                            if line == "*IDN?":
                                ver = "0.6.0-new" if state["committed"] else "0.6.0-old"
                                conn.sendall(f"KSS,T3,000001,{ver}\n".encode("ascii"))
                                if state["committed"]:
                                    state["post_idn_done"] = True
                            elif line == "SYST:ERR?":
                                conn.sendall(b'0,"No error"\n')
                            elif line.startswith("SYST:OTA:BEGin "):
                                args = line.split(" ", 1)[1].split(",")
                                state["total"] = int(args[0])
                                state["expected_crc"] = int(args[1], 0)
                                state["buf"] = bytearray()
                                state["seq_mm"] = 0
                            elif line.startswith("SYST:OTA:DATA "):
                                off_s, b64_q = line.split(" ", 1)[1].split(",", 1)
                                off = int(off_s)
                                data = base64.b64decode(b64_q.strip('"'))
                                if not state["dropped_once"] and off > 0:
                                    state["dropped_once"] = True
                                    continue  # simulate dropped BLE write packet
                                if off == len(state["buf"]):
                                    state["buf"].extend(data)
                                else:
                                    state["seq_mm"] += 1
                            elif line == "SYST:OTA:POS?":
                                crc = zlib.crc32(state["buf"]) & 0xFFFFFFFF
                                conn.sendall(
                                    f"1,{len(state['buf'])},{state['total']},0x{crc:08X},{state['seq_mm']}\n".encode("ascii")
                                )
                            elif line == "SYST:OTA:VERify?":
                                ok = 1 if (len(state["buf"]) == state["total"] and (zlib.crc32(state["buf"]) & 0xFFFFFFFF) == state["expected_crc"]) else 0
                                conn.sendall(f'{ok},{meta["app_len"]},0x{meta["app_crc32"]:08X},0x{meta["app_dcrc1"]:04X},1,"ok"\n'.encode("ascii"))
                            elif line == "SYST:OTA:COMMit":
                                state["committed"] = True
                                break
                if not state["committed"]:
                    break

        th = threading.Thread(target=server_loop, daemon=True)
        th.start()
        try:
            res = t3_ota_push.push_ota("127.0.0.1", port, img, commit=True, commit_wait_s=0.05)
            self.assertEqual(res["idn_before"], "KSS,T3,000001,0.6.0-old")
            self.assertEqual(res["idn_after"], "KSS,T3,000001,0.6.0-new")
            self.assertTrue(state["dropped_once"])
            self.assertGreaterEqual(state["seq_mm"], 1)
            self.assertEqual(bytes(state["buf"]), img)
        finally:
            srv.close()

    def test_verify_disconnect_recovers_via_status_poll(self) -> None:
        app_raw = os.urandom(1024) + (b"\x00\xFF" * 512)
        img, meta = t3_ota_push.pack_t3o1_bytes(app_raw)

        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.bind(("127.0.0.1", 0))
        srv.listen(4)
        port = srv.getsockname()[1]

        state = {"buf": bytearray(), "total": 0, "stat_calls": 0, "committed": False, "post_idn_done": False}

        def server_loop() -> None:
            for _ in range(8):
                try:
                    conn, _ = srv.accept()
                except OSError:
                    break
                rx = b""
                with conn:
                    while True:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        rx += chunk
                        while b"\n" in rx:
                            line_b, rx = rx.split(b"\n", 1)
                            line = line_b.decode("ascii").strip()
                            if line == "*IDN?":
                                ver = "0.6.0-new" if state["committed"] else "0.6.0-old"
                                conn.sendall(f"KSS,T3,000001,{ver}\n".encode("ascii"))
                                if state["committed"]:
                                    state["post_idn_done"] = True
                            elif line == "SYST:ERR?":
                                conn.sendall(b'0,"No error"\n')
                            elif line.startswith("SYST:OTA:BEGin "):
                                state["total"] = int(line.split(" ", 1)[1].split(",")[0])
                                state["buf"] = bytearray()
                            elif line.startswith("SYST:OTA:DATA "):
                                _off_s, b64_q = line.split(" ", 1)[1].split(",", 1)
                                state["buf"].extend(base64.b64decode(b64_q.strip('"')))
                            elif line == "SYST:OTA:POS?":
                                crc = zlib.crc32(state["buf"]) & 0xFFFFFFFF
                                conn.sendall(f"1,{len(state['buf'])},{state['total']},0x{crc:08X},0\n".encode("ascii"))
                            elif line == "SYST:OTA:VERify?":
                                conn.close()
                                break
                            elif line == "SYST:OTA:STATus?":
                                state["stat_calls"] += 1
                                crc = zlib.crc32(state["buf"]) & 0xFFFFFFFF
                                if state["stat_calls"] == 1:
                                    conn.sendall(f"1,1,{len(state['buf'])},{state['total']},0x{crc:08X},0\n".encode("ascii"))
                                else:
                                    conn.sendall(f"2,1,{len(state['buf'])},{state['total']},0x{crc:08X},1\n".encode("ascii"))
                            elif line == "SYST:OTA:COMMit":
                                state["committed"] = True
                                break
                        else:
                            continue
                        if line in ("SYST:OTA:VERify?", "SYST:OTA:COMMit"):
                            break
                if state["committed"] and state["post_idn_done"]:
                    break

        th = threading.Thread(target=server_loop, daemon=True)
        th.start()
        try:
            res = t3_ota_push.push_ota("127.0.0.1", port, img, commit=True, poll_interval_s=0.05, commit_wait_s=0.05)
            self.assertEqual(res["idn_before"], "KSS,T3,000001,0.6.0-old")
            self.assertEqual(res["idn_after"], "KSS,T3,000001,0.6.0-new")
            self.assertGreaterEqual(state["stat_calls"], 2)
            self.assertEqual(bytes(state["buf"]), img)
        finally:
            srv.close()

    def test_post_commit_ignores_transient_gateway_replies_and_checks_reboot(self) -> None:
        app_raw = os.urandom(1024)
        img, meta = t3_ota_push.pack_t3o1_bytes(app_raw)

        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.bind(("127.0.0.1", 0))
        srv.listen(8)
        port = srv.getsockname()[1]

        state = {"buf": bytearray(), "total": 0, "committed": False, "idn_polls": 0, "upt_after": 4.2, "done": False}

        def server_loop() -> None:
            for _ in range(10):
                try:
                    conn, _ = srv.accept()
                except OSError:
                    break
                rx = b""
                with conn:
                    while True:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        rx += chunk
                        while b"\n" in rx:
                            line_b, rx = rx.split(b"\n", 1)
                            line = line_b.decode("ascii").strip()
                            if line == "*IDN?":
                                if not state["committed"]:
                                    conn.sendall(b"ATORCH,T3,AABBCCDDEEFF,0.6.0-scpi\n")
                                else:
                                    state["idn_polls"] += 1
                                    if state["idn_polls"] == 1:
                                        conn.sendall(b"BLE not connected\n")
                                    elif state["idn_polls"] == 2:
                                        conn.sendall(b"Port already in use\n")
                                    else:
                                        conn.sendall(b"ATORCH,T3,AABBCCDDEEFF,0.6.1-scpi\n")
                            elif line == "SYST:UPT?":
                                val = state["upt_after"] if state["committed"] else 120.5
                                conn.sendall(f"{val:.3f}\n".encode("ascii"))
                            elif line == "SYST:INFo:BUILD?":
                                conn.sendall(b"0.6.1-scpi+abc1234\n")
                            elif line == "DIAG:OTA:LAST?":
                                conn.sendall(b"MAGIC=0x4F54,STAGE=5,RC=0,DETAIL=0x01856015,BOOTS=1\n")
                                state["done"] = True
                            elif line == "SYST:ERR?":
                                conn.sendall(b'0,"No error"\n')
                            elif line.startswith("SYST:OTA:BEGin "):
                                state["total"] = int(line.split(" ", 1)[1].split(",")[0])
                                state["buf"] = bytearray()
                            elif line.startswith("SYST:OTA:DATA "):
                                _off_s, b64_q = line.split(" ", 1)[1].split(",", 1)
                                state["buf"].extend(base64.b64decode(b64_q.strip('"')))
                            elif line == "SYST:OTA:POS?":
                                crc = zlib.crc32(state["buf"]) & 0xFFFFFFFF
                                conn.sendall(f"1,{len(state['buf'])},{state['total']},0x{crc:08X},0\n".encode("ascii"))
                            elif line == "SYST:OTA:VERify?":
                                conn.sendall(f'1,{meta["app_len"]},0x{meta["app_crc32"]:08X},0x{meta["app_dcrc1"]:04X},1,"ok"\n'.encode("ascii"))
                            elif line == "SYST:OTA:COMMit":
                                state["committed"] = True
                                break
                        else:
                            continue
                        if line == "SYST:OTA:COMMit":
                            break
                if state["done"]:
                    break

        th = threading.Thread(target=server_loop, daemon=True)
        th.start()
        try:
            res = t3_ota_push.push_ota(
                "127.0.0.1", port, img, commit=True, poll_interval_s=0.05,
                commit_wait_s=0.05, expect_version="0.6.1-scpi",
            )
            self.assertEqual(res["idn_after"], "ATORCH,T3,AABBCCDDEEFF,0.6.1-scpi")
            self.assertEqual(res["build_after"], "0.6.1-scpi+abc1234")
            self.assertEqual(state["idn_polls"], 3)
        finally:
            srv.close()


if __name__ == "__main__":
    unittest.main()
