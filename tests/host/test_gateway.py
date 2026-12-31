#!/usr/bin/env python3
"""Host unit tests for gateway/pi/t3-ble-gateway.py + strict RFC 5424 ABNF parser.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import asyncio
import datetime as dt
import importlib.util
import math
import os
import pathlib
import stat
import struct
import sys
import tempfile
import time
import unittest
import wave

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
GW_PATH = REPO_ROOT / "gateway" / "pi" / "t3-ble-gateway.py"
HC_PATH = REPO_ROOT / "gateway" / "pi" / "t3-scpi-healthcheck.py"

spec = importlib.util.spec_from_file_location("t3_ble_gateway", str(GW_PATH))
gw_mod = importlib.util.module_from_spec(spec)
assert spec and spec.loader
sys.modules["t3_ble_gateway"] = gw_mod
spec.loader.exec_module(gw_mod)

hc_spec = importlib.util.spec_from_file_location("t3_scpi_healthcheck", str(HC_PATH))
hc_mod = importlib.util.module_from_spec(hc_spec)
assert hc_spec and hc_spec.loader
sys.modules["t3_scpi_healthcheck"] = hc_mod
hc_spec.loader.exec_module(hc_mod)


# ---------------------------------------------------------------------------
# Strict RFC 5424 ABNF Parser (RFC 5424 Section 6 — tokenizer/grammar, NO regex)
# ---------------------------------------------------------------------------
def _is_printusascii(s: str) -> bool:
    return bool(s) and all(33 <= ord(ch) <= 126 for ch in s)


def _parse_rfc3339_utc(ts: str) -> dt.datetime:
    """Parse RFC 5424 FULL-DATE 'T' FULL-TIME strictly without regex."""
    if ts == "-":
        raise ValueError("NILVALUE timestamp not expected here")
    if "T" not in ts:
        raise ValueError(f"Missing 'T' in timestamp: {ts!r}")
    date_part, time_part = ts.split("T", 1)
    d_parts = date_part.split("-")
    if len(d_parts) != 3 or len(d_parts[0]) != 4 or len(d_parts[1]) != 2 or len(d_parts[2]) != 2:
        raise ValueError(f"Bad FULL-DATE: {date_part!r}")
    year, month, day = int(d_parts[0]), int(d_parts[1]), int(d_parts[2])

    if not time_part.endswith("Z"):
        raise ValueError(f"Expected UTC 'Z' suffix: {time_part!r}")
    core = time_part[:-1]
    if "." in core:
        hms, frac = core.split(".", 1)
        if not (1 <= len(frac) <= 6) or not frac.isdigit():
            raise ValueError(f"Bad TIME-SECFRAC: {frac!r}")
        microsecond = int(frac.ljust(6, "0"))
    else:
        hms = core
        microsecond = 0
    t_parts = hms.split(":")
    if len(t_parts) != 3 or any(len(p) != 2 or not p.isdigit() for p in t_parts):
        raise ValueError(f"Bad PARTIAL-TIME: {hms!r}")
    hour, minute, second = int(t_parts[0]), int(t_parts[1]), int(t_parts[2])
    return dt.datetime(year, month, day, hour, minute, second, microsecond, tzinfo=dt.timezone.utc)


def parse_rfc5424(datagram: str) -> dict:
    """Parse an RFC 5424 SYSLOG-MSG strictly per RFC 5424 Section 6 ABNF."""
    if not datagram.startswith("<"):
        raise ValueError("Missing leading '<'")
    gt = datagram.find(">", 1)
    if gt < 2 or gt > 4:
        raise ValueError("Malformed PRI")
    prival_str = datagram[1:gt]
    if not prival_str.isdigit() or (len(prival_str) > 1 and prival_str.startswith("0")):
        raise ValueError(f"Invalid PRIVAL: {prival_str!r}")
    prival = int(prival_str)
    if prival < 0 or prival > 191:
        raise ValueError(f"PRIVAL out of range 0..191: {prival}")

    rest = datagram[gt + 1 :]
    sp = rest.find(" ")
    if sp < 1:
        raise ValueError("Missing SP after VERSION")
    ver_str = rest[:sp]
    if not ver_str.isdigit() or ver_str.startswith("0") or len(ver_str) > 3:
        raise ValueError(f"Invalid VERSION: {ver_str!r}")
    version = int(ver_str)
    rest = rest[sp + 1 :]

    # HEADER remaining fixed SP-delimited fields: TIMESTAMP HOSTNAME APP-NAME PROCID MSGID
    fields = []
    for name in ("TIMESTAMP", "HOSTNAME", "APP-NAME", "PROCID", "MSGID"):
        idx = rest.find(" ")
        if idx < 1:
            raise ValueError(f"Missing SP after {name}")
        fields.append(rest[:idx])
        rest = rest[idx + 1 :]
    ts_str, hostname, app_name, procid, msgid = fields

    ts_dt = None if ts_str == "-" else _parse_rfc3339_utc(ts_str)
    if not (_is_printusascii(hostname) and len(hostname) <= 255):
        raise ValueError(f"Invalid HOSTNAME: {hostname!r}")
    if not (_is_printusascii(app_name) and len(app_name) <= 48):
        raise ValueError(f"Invalid APP-NAME: {app_name!r}")
    if not (_is_printusascii(procid) and len(procid) <= 128):
        raise ValueError(f"Invalid PROCID: {procid!r}")
    if not (_is_printusascii(msgid) and len(msgid) <= 32):
        raise ValueError(f"Invalid MSGID: {msgid!r}")

    # STRUCTURED-DATA: either NILVALUE "-" or 1*SD-ELEMENT ("[...]")
    if rest.startswith("-"):
        sd = "-"
        if len(rest) == 1:
            msg = ""
        elif rest[1] == " ":
            msg = rest[2:]
        else:
            raise ValueError(f"Invalid STRUCTURED-DATA after '-': {rest!r}")
    elif rest.startswith("["):
        # Parse one or more bracketed SD-ELEMENTs with escaped ']'
        i = 0
        n = len(rest)
        while i < n and rest[i] == "[":
            i += 1
            while i < n and rest[i] != "]":
                if rest[i] == "\\" and i + 1 < n:
                    i += 2
                else:
                    i += 1
            if i >= n or rest[i] != "]":
                raise ValueError("Unterminated SD-ELEMENT")
            i += 1
        sd = rest[:i]
        if i == n:
            msg = ""
        elif rest[i] == " ":
            msg = rest[i + 1 :]
        else:
            raise ValueError("Expected SP after STRUCTURED-DATA")
    else:
        raise ValueError(f"Invalid STRUCTURED-DATA: {rest!r}")

    return {
        "pri": prival,
        "facility": prival // 8,
        "severity": prival % 8,
        "version": version,
        "timestamp_str": ts_str,
        "timestamp": ts_dt,
        "hostname": hostname,
        "app_name": app_name,
        "procid": procid,
        "msgid": msgid,
        "structured_data": sd,
        "msg": msg,
    }


class TestGatewayAndRfc5424(unittest.TestCase):
    def test_rfc5424_strict_parse_and_fields(self):
        ev = gw_mod.parse_evlog_line("1797423836983,1,5,PWR,CURR_ZERO,25000,0")
        self.assertIsNotNone(ev)
        wall = gw_mod.map_event_wall_ms(ev, None)
        self.assertEqual(wall, 1797423836983)
        dgram = gw_mod.format_rfc5424(ev, gw_mod.sanitize_hostname("AA:BB:CC:DD:EE:FF"), wall, 16)
        parsed = parse_rfc5424(dgram)
        self.assertEqual(parsed["pri"], 16 * 8 + 5)
        self.assertEqual(parsed["facility"], 16)
        self.assertEqual(parsed["severity"], 5)
        self.assertEqual(parsed["version"], 1)
        self.assertEqual(parsed["hostname"], "t3-AABBCCDDEEFF")
        self.assertEqual(parsed["app_name"], "t3-fw")
        self.assertEqual(parsed["procid"], "-")
        self.assertEqual(parsed["msgid"], "-")
        self.assertEqual(parsed["structured_data"], "-")
        self.assertEqual(parsed["msg"], "src=PWR tag=CURR_ZERO v1=25000 v2=0 synced=1")

    def test_presync_uptime_anchor_mapping(self):
        # Device booted at epoch 1797420000000; ZERO happened at uptime 5000 ms (before sync);
        # Gateway synced at uptime 12500 ms -> epoch 1797420012500.
        anchor = gw_mod.TimeAnchor(uptime_ms=12500, epoch_ms=1797420012500)
        ev = gw_mod.parse_evlog_line("5000,0,5,PWR,CURR_ZERO,-120,0")
        self.assertIsNotNone(ev)
        wall = gw_mod.map_event_wall_ms(ev, anchor)
        self.assertEqual(wall, 1797420005000)  # Exact boot + 5 s via uptime anchor
        dgram = gw_mod.format_rfc5424(ev, "t3-010203040506", wall, 16)
        parsed = parse_rfc5424(dgram)
        self.assertEqual(parsed["timestamp_str"], "2026-12-16T11:20:05.000Z")

    def test_config_file_loading(self):
        with tempfile.NamedTemporaryFile("w", suffix=".conf", delete=False) as f:
            f.write(
                "[gateway]\nmac = 11:22:33:44:55:66\nport = 5099\nenable_log_notify = false\n"
                "[syslog]\nenabled = true\nhost = 127.0.0.1\nport = 5514\nfacility = 17\n"
            )
            p = f.name
        cfg = gw_mod.load_config(p)
        self.assertEqual(cfg.mac, "11:22:33:44:55:66")
        self.assertEqual(cfg.port, 5099)
        self.assertFalse(cfg.enable_log_notify)
        self.assertTrue(cfg.syslog_enabled)
        self.assertEqual(cfg.syslog_port, 5514)
        self.assertEqual(cfg.syslog_facility, 17)

    def test_tcp_single_client_port_already_in_use(self):
        async def _run():
            cfg = gw_mod.GatewayConfig(mac="00:11:22:33:44:55", bind_host="127.0.0.1", port=0)
            gw = gw_mod.T3BleGateway(cfg)
            gw._ble_connected = True

            class FakeBle:
                async def write_gatt_char(self, _uuid, data, response=False):
                    if b"*IDN?" in data:
                        gw._on_nus_tx(None, bytearray(b"ATORCH,T3,001122334455,0.3.0-scpi\n"))

            gw._ble_client = FakeBle()
            srv = await asyncio.start_server(gw.handle_tcp_client, "127.0.0.1", 0)
            port = srv.sockets[0].getsockname()[1]
            try:
                r1, w1 = await asyncio.open_connection("127.0.0.1", port)
                w1.write(b"*IDN?\n")
                await w1.drain()
                line1 = (await asyncio.wait_for(r1.readline(), 2.0)).decode().strip()
                self.assertEqual(line1, "ATORCH,T3,001122334455,0.3.0-scpi")

                # Second simultaneous client MUST receive "Port already in use" and close
                r2, w2 = await asyncio.open_connection("127.0.0.1", port)
                line2 = (await asyncio.wait_for(r2.readline(), 2.0)).decode().strip()
                self.assertEqual(line2, "Port already in use")
                eof = await asyncio.wait_for(r2.read(16), 2.0)
                self.assertEqual(eof, b"")
                w2.close()
                await w2.wait_closed()

                # First client stays healthy
                w1.write(b"*IDN?\n")
                await w1.drain()
                line3 = (await asyncio.wait_for(r1.readline(), 2.0)).decode().strip()
                self.assertEqual(line3, "ATORCH,T3,001122334455,0.3.0-scpi")
                w1.close()
                await w1.wait_closed()
            finally:
                srv.close()
                await srv.wait_closed()
                gw.sink.close()

        asyncio.run(_run())

    def test_rejected_log_line_counted_and_logged(self):
        cfg = gw_mod.GatewayConfig(mac="00:11:22:33:44:55")
        gw = gw_mod.T3BleGateway(cfg)
        try:
            with self.assertLogs("t3-ble-gateway", level="WARNING") as cm:
                gw._handle_evlog_line("TRUNCATED_FRAGMENT_NO_COMMAS", via="6E400004")
            self.assertEqual(gw.rejected_log_lines, 1)
            self.assertTrue(any("rejected malformed line (#1)" in m for m in cm.output))
            # EMPTY and blank lines do not increment rejected count
            gw._handle_evlog_line("EMPTY", via="SYST:LOG:POP?")
            gw._handle_evlog_line("   ", via="6E400004")
            self.assertEqual(gw.rejected_log_lines, 1)
        finally:
            gw.sink.close()

    def test_late_reply_resync_via_idn(self):
        async def _run():
            cfg = gw_mod.GatewayConfig(mac="00:11:22:33:44:55")
            gw = gw_mod.T3BleGateway(cfg)
            gw._ble_connected = True
            sent = []

            class LateFakeBle:
                async def write_gatt_char(self, _uuid, data, response=False):
                    cmd = data.decode().strip()
                    sent.append(cmd)
                    if cmd == "MEAS:VOLT?":
                        # Deliver reply LATE (after caller's 0.05s timeout!)
                        async def _late():
                            await asyncio.sleep(0.10)
                            gw._on_nus_tx(None, bytearray(b"5.000000\n"))
                        asyncio.create_task(_late())
                    elif cmd == "*IDN?":
                        # Even a stale "1" (e.g. late SYST:TIME:SYNC?) must be discarded!
                        gw._on_nus_tx(
                            None,
                            bytearray(b"1\nSTALE_LATE_REPLY\nATORCH,T3,001122334455,0.3.0-scpi\n"),
                        )
                    elif cmd == "SYST:VERS?":
                        gw._on_nus_tx(None, bytearray(b"1999.0\n"))

            gw._ble_client = LateFakeBle()
            try:
                # 1. First query times out -> sets _desync=True
                with self.assertRaises(asyncio.TimeoutError):
                    async with gw._scpi_lock:
                        await gw._scpi_transact_locked("MEAS:VOLT?", expect_reply=True, timeout=0.05)
                self.assertTrue(gw._desync)
                await asyncio.sleep(0.15)  # allow late "5.000000" to arrive in rx_line_q

                # 2. Next query MUST resync via *IDN?, discard "1" + stale replies, and return true SYST:VERS?
                async with gw._scpi_lock:
                    reply = await gw._scpi_transact_locked("SYST:VERS?", expect_reply=True, timeout=1.0)
                self.assertEqual(reply, "1999.0")
                self.assertFalse(gw._desync)
                self.assertEqual(sent, ["MEAS:VOLT?", "*IDN?", "SYST:VERS?"])
            finally:
                gw.sink.close()

        asyncio.run(_run())


def _ima_encode_block_py(samples):
    """Reference IMA-ADPCM encoder matching firmware/core/t3_audio_cap.c."""
    step_tbl = gw_mod._IMA_STEP_TABLE
    idx_tbl = gw_mod._IMA_INDEX_TABLE
    pred = samples[0]
    idx = 0
    if len(samples) > 1:
        d0 = abs(samples[1] - pred)
        while idx < 88 and step_tbl[idx] < d0:
            idx += 1
        if idx > 0:
            idx -= 1
    out = bytearray(struct.pack("<hBB", pred, idx, 0))
    nibbles = []
    for s in samples[1:]:
        step = step_tbl[idx]
        diff = s - pred
        code = 0
        if diff < 0:
            code = 8
            diff = -diff
        vp = step >> 3
        if diff >= step:
            code |= 4
            diff -= step
            vp += step
        step >>= 1
        if diff >= step:
            code |= 2
            diff -= step
            vp += step
        step >>= 1
        if diff >= step:
            code |= 1
            vp += step
        pred = max(-32768, min(32767, pred - vp if (code & 8) else pred + vp))
        idx = max(0, min(88, idx + idx_tbl[code]))
        nibbles.append(code)
    for i in range(0, len(nibbles), 2):
        lo = nibbles[i]
        hi = nibbles[i + 1] if (i + 1) < len(nibbles) else 0
        out.append((lo & 0x0F) | ((hi & 0x0F) << 4))
    return bytes(out)


def _pack_t3a1(seq: int, session: int, flags: int, srate: int, payload: bytes) -> bytes:
    hdr12 = struct.pack("<4sHBBHH", b"T3A1", seq & 0xFFFF, session & 0xFF, flags & 0xFF, srate, len(payload))
    crc = gw_mod.crc16_ccitt_false(hdr12, 0xFFFF)
    crc = gw_mod.crc16_ccitt_false(payload, crc)
    return hdr12 + struct.pack("<H", crc) + payload


class TestAudioCaptureGateway(unittest.TestCase):
    def test_crc16_check_vector_and_corrupt_packet(self):
        # Cross-check C header T3_AUD_FLAG_* bits against Python T3A1_FLAG_* constants
        hdr_txt = (REPO_ROOT / "firmware" / "core" / "t3_audio_cap.h").read_text(encoding="utf-8")
        self.assertIn("#define T3_AUD_FLAG_START            (1U << 0)", hdr_txt)
        self.assertIn("#define T3_AUD_FLAG_END              (1U << 1)", hdr_txt)
        self.assertIn("#define T3_AUD_FLAG_ABORT            (1U << 2)", hdr_txt)
        self.assertIn("#define T3_AUD_FLAG_DROPPED_BEFORE   (1U << 3)", hdr_txt)
        self.assertIn("#define T3_AUD_FLAG_CODEC_ADPCM      (1U << 7)", hdr_txt)
        self.assertEqual(gw_mod.T3A1_FLAG_START, 1 << 0)
        self.assertEqual(gw_mod.T3A1_FLAG_END, 1 << 1)
        self.assertEqual(gw_mod.T3A1_FLAG_ABORT, 1 << 2)
        self.assertEqual(gw_mod.T3A1_FLAG_DROPPED_BEFORE, 1 << 3)
        self.assertEqual(gw_mod.T3A1_FLAG_CODEC_ADPCM, 1 << 7)

        self.assertEqual(gw_mod.crc16_ccitt_false(b"123456789"), 0x29B1)
        pkt = _pack_t3a1(0, 1, gw_mod.T3A1_FLAG_START, 16000, b"\x00\x00\x01\x00")
        parsed = gw_mod.parse_t3a1_packet(pkt)
        self.assertIsNotNone(parsed)
        self.assertEqual(parsed.seq, 0)
        self.assertEqual(parsed.sample_rate, 16000)
        # Flip one bit in payload -> rejected
        bad = bytearray(pkt)
        bad[-1] ^= 0x01
        self.assertIsNone(gw_mod.parse_t3a1_packet(bytes(bad)))

    def test_adpcm_roundtrip_snr_and_odd_sample_trim(self):
        with tempfile.TemporaryDirectory() as td:
            mgr = gw_mod.AudioCaptureManager(td, prefix="t3")
            mgr.startup()
            # 441 + 440 = 881 samples (odd second block -> trailing 1-sample ADPCM nibble pad)
            s_all = [int(24000 * math.sin(2.0 * math.pi * 1000.0 * i / 44100.0)) for i in range(881)]
            b0 = _ima_encode_block_py(s_all[:441])
            b1 = _ima_encode_block_py(s_all[441:])  # 440 samples -> 4 + 220 B (decodes to 441, trimmed to 881!)
            self.assertIsNone(mgr.feed_packet(_pack_t3a1(0, 1, gw_mod.T3A1_FLAG_START | gw_mod.T3A1_FLAG_CODEC_ADPCM, 44100, b0)))
            self.assertIsNone(mgr.feed_packet(_pack_t3a1(1, 1, gw_mod.T3A1_FLAG_CODEC_ADPCM, 44100, b1)))
            # END trailer WITH CODEC_ADPCM bit set -> MUST check END before codec!
            end_pkt = _pack_t3a1(2, 1, gw_mod.T3A1_FLAG_END | gw_mod.T3A1_FLAG_CODEC_ADPCM, 44100, struct.pack("<I", 881))
            out_path = mgr.feed_packet(end_pkt)
            self.assertIsNotNone(out_path)
            self.assertFalse(out_path.name.endswith("_partial.wav"))
            self.assertTrue((pathlib.Path(td) / "latest.wav").is_symlink())
            with wave.open(str(out_path), "rb") as wf:
                self.assertEqual(wf.getnchannels(), 1)
                self.assertEqual(wf.getsampwidth(), 2)
                self.assertEqual(wf.getframerate(), 44100)
                self.assertEqual(wf.getnframes(), 881)
                dec = struct.unpack(f"<{881}h", wf.readframes(881))
            sig_p = sum(x * x for x in s_all)
            err_p = sum((a - b) ** 2 for a, b in zip(s_all, dec))
            snr_db = 10.0 * math.log10(sig_p / (err_p + 1e-9))
            self.assertGreater(snr_db, 35.0)

    def test_u16_seq_wrap_complete_wav(self):
        with tempfile.TemporaryDirectory() as td:
            mgr = gw_mod.AudioCaptureManager(td)
            mgr.startup()
            pcm = struct.pack("<4h", 100, 200, -100, -200)
            mgr.feed_packet(_pack_t3a1(65534, 7, gw_mod.T3A1_FLAG_START, 16000, pcm))
            mgr.feed_packet(_pack_t3a1(65535, 7, 0, 16000, pcm))
            mgr.feed_packet(_pack_t3a1(0, 7, 0, 16000, pcm))
            mgr.feed_packet(_pack_t3a1(1, 7, 0, 16000, pcm))
            out = mgr.feed_packet(_pack_t3a1(2, 7, gw_mod.T3A1_FLAG_END, 16000, struct.pack("<I", 16)))
            self.assertIsNotNone(out)
            self.assertFalse(out.name.endswith("_partial.wav"))
            with wave.open(str(out), "rb") as wf:
                self.assertEqual(wf.getnframes(), 16)

    def test_dropped_packet_independent_adpcm_and_partial(self):
        with tempfile.TemporaryDirectory() as td:
            mgr = gw_mod.AudioCaptureManager(td)
            mgr.startup()
            s0 = [int(12000 * math.sin(2.0 * math.pi * 440.0 * i / 16000.0)) for i in range(441)]
            s2 = [int(15000 * math.sin(2.0 * math.pi * 880.0 * i / 16000.0)) for i in range(441)]
            mgr.feed_packet(_pack_t3a1(0, 2, gw_mod.T3A1_FLAG_START | gw_mod.T3A1_FLAG_CODEC_ADPCM, 16000, _ima_encode_block_py(s0)))
            # Drop seq=1; deliver seq=2 with DROPPED_BEFORE
            mgr.feed_packet(_pack_t3a1(2, 2, gw_mod.T3A1_FLAG_DROPPED_BEFORE | gw_mod.T3A1_FLAG_CODEC_ADPCM, 16000, _ima_encode_block_py(s2)))
            out = mgr.feed_packet(_pack_t3a1(3, 2, gw_mod.T3A1_FLAG_END | gw_mod.T3A1_FLAG_CODEC_ADPCM, 16000, struct.pack("<I", 1323)))
            self.assertIsNotNone(out)
            self.assertTrue(out.name.endswith("_partial.wav"))
            self.assertFalse((pathlib.Path(td) / "latest.wav").exists())
            with wave.open(str(out), "rb") as wf:
                self.assertEqual(wf.getnframes(), 882)
                dec = struct.unpack("<882h", wf.readframes(882))
            self.assertEqual(dec[0], s0[0])
            self.assertEqual(dec[441], s2[0])  # Per-packet independent decode preserved exact predictor!

    def test_session_change_mid_capture_and_abort_flag(self):
        with tempfile.TemporaryDirectory() as td:
            mgr = gw_mod.AudioCaptureManager(td)
            mgr.startup()
            pcm = struct.pack("<4h", 10, 20, 30, 40)
            mgr.feed_packet(_pack_t3a1(0, 3, gw_mod.T3A1_FLAG_START, 16000, pcm))
            # Session jumps to 4 without END for session 3 -> session 3 closed as *_partial.wav
            p_old = mgr.feed_packet(_pack_t3a1(0, 4, gw_mod.T3A1_FLAG_START, 16000, pcm))
            self.assertIsNotNone(p_old)
            self.assertTrue(p_old.name.endswith("_partial.wav"))
            # Session 4 aborted with ABORT | END | CODEC_ADPCM -> *_partial.wav, payload never ADPCM-decoded
            p_ab = mgr.feed_packet(_pack_t3a1(1, 4, gw_mod.T3A1_FLAG_END | gw_mod.T3A1_FLAG_ABORT | gw_mod.T3A1_FLAG_CODEC_ADPCM, 16000, struct.pack("<I", 4)))
            self.assertIsNotNone(p_ab)
            self.assertTrue(p_ab.name.endswith("_partial.wav"))
            self.assertFalse((pathlib.Path(td) / "latest.wav").exists())

    def test_startup_cleanup_0700_and_retention(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td) / "aud"
            d.mkdir(mode=0o755)
            stale = d / ".stale.wav.tmp"
            stale.write_bytes(b"leftover")
            mgr = gw_mod.AudioCaptureManager(str(d), prefix="lab_01", max_files=3, max_mb=1)
            mgr.startup()
            self.assertFalse(stale.exists())
            if os.name != "nt":
                self.assertEqual(stat.S_IMODE(d.stat().st_mode), 0o700)

            pcm = struct.pack("<4h", 1, 2, 3, 4)
            written = []
            for sess in range(1, 6):
                mgr.feed_packet(_pack_t3a1(0, sess, gw_mod.T3A1_FLAG_START, 16000, pcm))
                if sess % 2 == 0:
                    p = mgr.on_disconnect()  # *_partial.wav counted toward retention
                else:
                    p = mgr.feed_packet(_pack_t3a1(1, sess, gw_mod.T3A1_FLAG_END, 16000, struct.pack("<I", 4)))
                self.assertIsNotNone(p)
                written.append(p)
                # Ensure strictly monotonic mtime for deterministic retention ordering
                os.utime(p, (1700000000 + sess, 1700000000 + sess))
                mgr.enforce_retention(keep=p)

            wavs = [p for p in d.glob("*.wav") if not p.is_symlink()]
            self.assertEqual(len(wavs), 3)
            # Latest symlink points to the newest complete file (sess=5)
            self.assertEqual((d / "latest.wav").resolve(), written[-1].resolve())

    def test_prefix_hygiene_and_config_loading(self):
        for bad in ("", "../etc", "a/b", "a\\b", "has space", "a" * 33, "foo.wav"):
            with self.assertRaises(ValueError):
                gw_mod.validate_audio_prefix(bad)
        self.assertEqual(gw_mod.validate_audio_prefix("t3_lab-01"), "t3_lab-01")

        with tempfile.NamedTemporaryFile("w", suffix=".conf", delete=False) as f:
            f.write(
                "[gateway]\nmac = 11:22:33:44:55:66\n"
                "[audio]\nenabled = true\ncapture_dir = /tmp/t3-test-aud\nprefix = bench-1\n"
                "max_files = 12\nmax_mb = 50\nidle_timeout_sec = 2.5\n"
            )
            p = f.name
        try:
            cfg = gw_mod.load_config(p)
            self.assertTrue(cfg.audio_enabled)
            self.assertEqual(cfg.audio_capture_dir, "/tmp/t3-test-aud")
            self.assertEqual(cfg.audio_prefix, "bench-1")
            self.assertEqual(cfg.audio_max_files, 12)
            self.assertEqual(cfg.audio_max_mb, 50)
            self.assertAlmostEqual(cfg.audio_idle_timeout_sec, 2.5)
        finally:
            os.unlink(p)

    def test_oneshot_delayed_start_idle_timeout_disconnect_reconnect_nonblocking(self):
        async def _run():
            with tempfile.TemporaryDirectory() as td:
                cfg = gw_mod.GatewayConfig(
                    mac="00:11:22:33:44:55",
                    audio_enabled=True,
                    audio_capture_dir=td,
                    audio_prefix="t3",
                    audio_idle_timeout_sec=0.25,
                )
                gw = gw_mod.T3BleGateway(cfg)
                await asyncio.to_thread(gw.audio.startup)
                worker = asyncio.create_task(gw._audio_worker())
                try:
                    # 1. ONESHOT delayed start (R3-1): wait 0.45s > 0.25s idle_timeout BEFORE first packet
                    await asyncio.sleep(0.45)
                    self.assertFalse(gw.audio.has_active_session)
                    self.assertEqual(gw.audio.total_partials, 0)

                    # Now SENDING arrives and finishes cleanly (session=1)
                    pcm = struct.pack("<8h", 100, 200, 300, 400, -100, -200, -300, -400)
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(0, 1, gw_mod.T3A1_FLAG_START, 16000, pcm)))
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(1, 1, gw_mod.T3A1_FLAG_END, 16000, struct.pack("<I", 8))))
                    # Concurrent event-loop heartbeat proves worker uses asyncio.to_thread and doesn't starve loop
                    t0 = time.monotonic()
                    await asyncio.sleep(0.02)
                    self.assertLess(time.monotonic() - t0, 0.2)

                    for _ in range(40):
                        if gw.audio.total_completed == 1:
                            break
                        await asyncio.sleep(0.02)
                    self.assertEqual(gw.audio.total_completed, 1)

                    # 2. Missing END -> 0.25s idle timeout closes as *_partial.wav
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(0, 2, gw_mod.T3A1_FLAG_START, 16000, pcm)))
                    for _ in range(40):
                        if gw.audio.total_partials == 1:
                            break
                        await asyncio.sleep(0.03)
                    self.assertEqual(gw.audio.total_partials, 1)
                    self.assertTrue(gw.audio.last_written_path.name.endswith("_partial.wav"))

                    # 3. Disconnect mid-capture -> *_partial.wav; reconnect resets so T3 reboot session=1 works!
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(0, 3, gw_mod.T3A1_FLAG_START, 16000, pcm)))
                    await gw._aud_q.put(("disc", None))
                    for _ in range(40):
                        if gw.audio.total_partials == 2:
                            break
                        await asyncio.sleep(0.02)
                    self.assertEqual(gw.audio.total_partials, 2)

                    await gw._aud_q.put(("reconn", None))
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(0, 1, gw_mod.T3A1_FLAG_START, 16000, pcm)))
                    gw._on_aud_tx(None, bytearray(_pack_t3a1(1, 1, gw_mod.T3A1_FLAG_END, 16000, struct.pack("<I", 8))))
                    for _ in range(40):
                        if gw.audio.total_completed == 2:
                            break
                        await asyncio.sleep(0.02)
                    self.assertEqual(gw.audio.total_completed, 2)
                finally:
                    gw.request_stop()
                    await asyncio.wait_for(worker, timeout=2.0)
                    gw.sink.close()

        asyncio.run(_run())

    def test_max_session_pcm_bytes_cap_closes_partial(self):
        # N5: misbehaving peer exceeding per-session PCM cap (default 28.8 MB) is finalized as _partial.wav
        self.assertEqual(gw_mod.T3A1_MAX_SESSION_PCM_BYTES, 300 * 48000 * 2)
        with tempfile.TemporaryDirectory() as td:
            mgr = gw_mod.AudioCaptureManager(td, max_session_pcm_bytes=32)
            mgr.startup()
            pcm = struct.pack("<8h", 1, 2, 3, 4, 5, 6, 7, 8)  # 16 B per packet
            self.assertIsNone(mgr.feed_packet(_pack_t3a1(0, 9, gw_mod.T3A1_FLAG_START, 16000, pcm)))
            self.assertTrue(mgr.has_active_session)
            # Second packet hits 32 B cap -> finalized immediately as *_partial.wav
            out = mgr.feed_packet(_pack_t3a1(1, 9, 0, 16000, pcm))
            self.assertIsNotNone(out)
            self.assertTrue(out.name.endswith("_partial.wav"))
            self.assertFalse(mgr.has_active_session)
            self.assertFalse((pathlib.Path(td) / "latest.wav").exists())
            with wave.open(str(out), "rb") as wf:
                self.assertEqual(wf.getnframes(), 16)


class TestSongIdCli(unittest.TestCase):
    def test_song_id_dry_run_and_help_privacy_disclosure(self):
        song_path = REPO_ROOT / "gateway" / "pi" / "t3-song-id.py"
        spec_s = importlib.util.spec_from_file_location("t3_song_id", str(song_path))
        mod = importlib.util.module_from_spec(spec_s)
        assert spec_s and spec_s.loader
        spec_s.loader.exec_module(mod)

        # Help text MUST state verified shazamio==0.9.0 local fingerprint / no raw PCM behavior
        help_txt = mod.build_parser().format_help()
        self.assertIn("shazamio==0.9.0", help_txt)
        self.assertIn("shazamio-core", help_txt)
        self.assertIn("no raw .wav/PCM", help_txt)

        # Match formatter handles match + no-match cleanly
        self.assertFalse(mod.format_match({})["matched"])
        m = mod.format_match({"track": {"title": "Test Song", "subtitle": "Test Artist", "key": "123", "url": "https://example.invalid"}})
        self.assertTrue(m["matched"])
        self.assertEqual(m["title"], "Test Song")
        self.assertEqual(m["artist"], "Test Artist")

        # WAV inspection works on a real generated RIFF .wav
        with tempfile.TemporaryDirectory() as td:
            wav_p = pathlib.Path(td) / "clip.wav"
            with wave.open(str(wav_p), "wb") as wf:
                wf.setnchannels(1)
                wf.setsampwidth(2)
                wf.setframerate(16000)
                wf.writeframes(struct.pack("<1600h", *([0] * 1600)))
            meta = mod.inspect_wav(wav_p)
            self.assertEqual(meta["sample_rate_hz"], 16000)
            self.assertEqual(meta["frames"], 1600)
            self.assertAlmostEqual(meta["duration_sec"], 0.1)

    def test_sync_backoff_and_shutdown_with_active_client(self):
        # Pure backoff helper: 30, 60, 120, ..., capped at max_sec
        self.assertEqual(gw_mod.compute_sync_backoff_sec(1, 3600), 30.0)
        self.assertEqual(gw_mod.compute_sync_backoff_sec(2, 3600), 60.0)
        self.assertEqual(gw_mod.compute_sync_backoff_sec(3, 3600), 120.0)
        self.assertEqual(gw_mod.compute_sync_backoff_sec(10, 3600), 3600.0)
        self.assertEqual(gw_mod.compute_sync_backoff_sec(1, 20), 20.0)

        async def _scenario():
            cfg = gw_mod.GatewayConfig(
                mac="00:00:00:00:00:01",
                port=0,
                bind_host="127.0.0.1",
                time_resync_sec=300.0,
                client_timeout_sec=30.0,
                audio_enabled=False,
            )
            gw = gw_mod.T3BleGateway(cfg)
            gw._ble_connected = True

            # Simulate two failed sync attempts -> exponential backoff 30 s then 60 s
            async def _fail_tx(cmd, expect_reply=True, timeout=4.0):
                raise RuntimeError("ble timeout")

            gw._scpi_transact_locked = _fail_tx
            t0 = time.monotonic()
            self.assertFalse(await gw.sync_time_and_anchor())
            self.assertEqual(gw._sync_fail_count, 1)
            self.assertGreaterEqual(gw._next_sync_mono - t0, 29.0)
            self.assertLessEqual(gw._next_sync_mono - t0, 35.0)

            t1 = time.monotonic()
            self.assertFalse(await gw.sync_time_and_anchor())
            self.assertEqual(gw._sync_fail_count, 2)
            self.assertGreaterEqual(gw._next_sync_mono - t1, 59.0)
            self.assertLessEqual(gw._next_sync_mono - t1, 65.0)

            # Successful sync resets fail count and sets next sync to time_resync_sec
            async def _ok_tx(cmd, expect_reply=True, timeout=4.0):
                if cmd == "SYST:UPTime?":
                    return "12.500"
                if cmd == "SYST:TIME:EPOCH?":
                    return "1797420012.500"
                return None

            gw._scpi_transact_locked = _ok_tx
            t2 = time.monotonic()
            self.assertTrue(await gw.sync_time_and_anchor())
            self.assertEqual(gw._sync_fail_count, 0)
            self.assertGreaterEqual(gw._next_sync_mono - t2, 299.0)

            # Verify shutdown closes an active connected TCP client immediately (no 30 s stall)
            gw._ble_connected = False
            srv = await asyncio.start_server(gw.handle_tcp_client, "127.0.0.1", 0)
            gw._server = srv
            port = srv.sockets[0].getsockname()[1]
            r, w = await asyncio.open_connection("127.0.0.1", port)
            await asyncio.sleep(0.05)
            self.assertTrue(gw._client_active)
            t_stop = time.monotonic()
            gw.request_stop()
            srv.close()
            await asyncio.wait_for(srv.wait_closed(), timeout=2.0)
            self.assertLess(time.monotonic() - t_stop, 1.5)
            w.close()
            await w.wait_closed()

        asyncio.run(_scenario())

    def test_crc_hqx_and_table_adpcm_bit_exact_equivalence(self):
        # Reference bitwise CRC-16/CCITT-FALSE
        def ref_crc16(data: bytes, crc: int = 0xFFFF) -> int:
            for b in data:
                crc ^= (b << 8)
                for _ in range(8):
                    crc = (((crc << 1) ^ 0x1021) if (crc & 0x8000) else (crc << 1)) & 0xFFFF
            return crc

        # Reference branch-based IMA-ADPCM decoder
        def ref_decode_adpcm(payload: bytes) -> bytes:
            if len(payload) < 4:
                return b""
            pred = struct.unpack_from("<h", payload, 0)[0]
            idx = min(88, payload[2])
            out = [pred]
            for byte in payload[4:]:
                for code in (byte & 0x0F, (byte >> 4) & 0x0F):
                    step = gw_mod._IMA_STEP_TABLE[idx]
                    vpdiff = step >> 3
                    if code & 4:
                        vpdiff += step
                    if code & 2:
                        vpdiff += step >> 1
                    if code & 1:
                        vpdiff += step >> 2
                    pred = pred - vpdiff if (code & 8) else pred + vpdiff
                    pred = max(-32768, min(32767, pred))
                    idx = max(0, min(88, idx + gw_mod._IMA_INDEX_TABLE[code]))
                    out.append(pred)
            return struct.pack(f"<{len(out)}h", *out)

        # Verify CRC across standard check vector, empty, and pseudo-random buffers + chaining
        for buf in [b"", b"123456789", bytes(range(256)), bytes((i * 73 + 19) & 0xFF for i in range(512))]:
            self.assertEqual(gw_mod.crc16_ccitt_false(buf), ref_crc16(buf))
            if len(buf) >= 12:
                c_fast = gw_mod.crc16_ccitt_false(buf[12:], gw_mod.crc16_ccitt_false(buf[:12], 0xFFFF))
                c_ref = ref_crc16(buf[12:], ref_crc16(buf[:12], 0xFFFF))
                self.assertEqual(c_fast, c_ref)

        # Verify table-driven ADPCM across all 89 initial indices and full nibble sweeps + extremes
        all_nibbles = bytes(((i & 0x0F) | (((15 - i) & 0x0F) << 4)) for i in range(220))
        for init_idx in (0, 1, 17, 44, 87, 88, 99):
            for init_pred in (-32768, -12345, 0, 12345, 32767):
                payload = struct.pack("<hBB", init_pred, init_idx, 0) + all_nibbles
                self.assertEqual(
                    gw_mod.decode_ima_adpcm_block(payload),
                    ref_decode_adpcm(payload),
                )

    def test_imu_cal_config_validation_and_push(self):
        with tempfile.TemporaryDirectory() as td:
            # 1. Default absent [imu_cal] -> disabled
            p0 = pathlib.Path(td) / "no_imu.conf"
            p0.write_text("[gateway]\nmac = AA:BB:CC:DD:EE:FF\n", encoding="utf-8")
            c0 = gw_mod.load_config(str(p0))
            self.assertFalse(c0.imu_cal_enabled)
            self.assertIsNone(gw_mod.format_imu_cal_cmd(c0))

            # 2. Valid enabled [imu_cal] -> exact SENS:ACC:CAL command formatting
            p1 = pathlib.Path(td) / "ok_imu.conf"
            p1.write_text(
                "[gateway]\nmac = AA:BB:CC:DD:EE:FF\n"
                "[imu_cal]\nenabled = true\n"
                "ox = 2.5\noy = -31.0\noz = 76.5\n"
                "gx = 0.995\ngy = 1.005\ngz = 0.998\n",
                encoding="utf-8",
            )
            c1 = gw_mod.load_config(str(p1))
            self.assertTrue(c1.imu_cal_enabled)
            self.assertEqual(
                gw_mod.format_imu_cal_cmd(c1),
                "SENS:ACC:CAL 2.50,-31.00,76.50,0.9950,1.0050,0.9980",
            )

            # 3. Out-of-range offset or gain rejected when enabled
            p_bad_o = pathlib.Path(td) / "bad_off.conf"
            p_bad_o.write_text(
                "[gateway]\nmac = AA:BB:CC:DD:EE:FF\n"
                "[imu_cal]\nenabled = true\nox = 251.0\n",
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                gw_mod.load_config(str(p_bad_o))

            p_bad_g = pathlib.Path(td) / "bad_gain.conf"
            p_bad_g.write_text(
                "[gateway]\nmac = AA:BB:CC:DD:EE:FF\n"
                "[imu_cal]\nenabled = true\ngz = 1.20\n",
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                gw_mod.load_config(str(p_bad_g))

            # 4. Async push_imu_cal pushes command and verifies SYST:ERR? == 0
            async def _push_scenario():
                gw = gw_mod.T3BleGateway(c1)
                gw._ble_connected = True
                sent = []

                async def _mock_tx(cmd, expect_reply=True, timeout=4.0):
                    sent.append((cmd, expect_reply))
                    if cmd == "SYST:ERR?":
                        return '0,"No error"'
                    return None

                gw._scpi_transact_locked = _mock_tx
                ok = await gw.push_imu_cal()
                self.assertTrue(ok)
                self.assertEqual(
                    sent,
                    [
                        ("SENS:ACC:CAL 2.50,-31.00,76.50,0.9950,1.0050,0.9980", False),
                        ("SYST:ERR?", True),
                    ],
                )

            asyncio.run(_push_scenario())

    def test_multi_instance_shared_config_loading(self):
        with tempfile.TemporaryDirectory() as td:
            conf = pathlib.Path(td) / "shared.conf"
            conf.write_text(
                "[gateway]\n"
                "bind_host = 0.0.0.0\n"
                "port = 5026\n"
                "reconnect_delay_sec = 5.0\n"
                "[syslog]\n"
                "enabled = true\n"
                "host = 127.0.0.1\n"
                "port = 5514\n"
                "[audio]\n"
                "enabled = true\n"
                "max_files = 40\n"
                "max_mb = 150\n"
                "[imu_cal]\n"
                "enabled = false\n"
                "[instance:unit-a]\n"
                "mac = AA:BB:CC:DD:EE:01\n"
                "port = 5027\n"
                "[instance:unit-b]\n"
                "mac = AA:BB:CC:DD:EE:02\n"
                "port = 5028\n"
                "imu_cal_enabled = true\n"
                "ox = 23.08\n"
                "oy = -2.17\n"
                "oz = 81.08\n"
                "gx = 1.0008\n"
                "gy = 1.0022\n"
                "gz = 1.0018\n",
                encoding="utf-8",
            )
            ca = gw_mod.load_config(str(conf), instance="unit-a")
            self.assertEqual(ca.instance, "unit-a")
            self.assertEqual(ca.mac, "AA:BB:CC:DD:EE:01")
            self.assertEqual(ca.port, 5027)
            self.assertEqual(ca.reconnect_delay_sec, 5.0)
            self.assertEqual(ca.audio_capture_dir, "/var/lib/t3-audio-unit-a")
            self.assertEqual(ca.audio_prefix, "t3_unit_a")
            self.assertEqual(ca.audio_max_files, 40)
            self.assertFalse(ca.imu_cal_enabled)

            cb = gw_mod.load_config(str(conf), instance="unit-b")
            self.assertEqual(cb.instance, "unit-b")
            self.assertEqual(cb.mac, "AA:BB:CC:DD:EE:02")
            self.assertEqual(cb.port, 5028)
            self.assertEqual(cb.audio_capture_dir, "/var/lib/t3-audio-unit-b")
            self.assertEqual(cb.audio_prefix, "t3_unit_b")
            self.assertTrue(cb.imu_cal_enabled)
            self.assertEqual(
                gw_mod.format_imu_cal_cmd(cb),
                "SENS:ACC:CAL 23.08,-2.17,81.08,1.0008,1.0022,1.0018",
            )

            self.assertEqual(
                hc_mod.resolve_target_from_config(str(conf), "unit-a"),
                ("127.0.0.1", 5027, "t3-ble-gateway@unit-a.service"),
            )
            self.assertEqual(
                hc_mod.resolve_target_from_config(str(conf), "unit-b"),
                ("127.0.0.1", 5028, "t3-ble-gateway@unit-b.service"),
            )

            for bad_inst in ("", "../etc", "UPPER", "unknown"):
                with self.assertRaises(ValueError):
                    gw_mod.load_config(str(conf), instance=bad_inst)

    def test_ble_state_transition_single_log_and_zero_standby_errors(self):
        import logging as pylog

        class CapturingHandler(pylog.Handler):
            def __init__(self):
                super().__init__(level=pylog.INFO)
                self.records = []

            def emit(self, record):
                self.records.append((record.levelname, record.getMessage()))

        async def _scenario():
            cfg = gw_mod.GatewayConfig(
                mac="AA:BB:CC:DD:EE:01",
                port=0,
                bind_host="127.0.0.1",
                reconnect_delay_sec=0.0,
                imu_cal_enabled=True,
                imu_cal_ox=1.0,
                instance="unit-a",
            )
            gw = gw_mod.T3BleGateway(cfg)
            handler = CapturingHandler()
            old_level = gw_mod.LOG.level
            gw_mod.LOG.setLevel(pylog.INFO)
            gw_mod.LOG.addHandler(handler)
            mode = {"state": "absent"}

            class FakeServices:
                def get_characteristic(self, uuid):
                    return object()

            class FakeBleClient:
                def __init__(self, mac, disconnected_callback=None, timeout=15.0):
                    self.mac = mac
                    self._disc_cb = disconnected_callback
                    self.mtu_size = 517
                    self.services = FakeServices()

                async def __aenter__(self):
                    if mode["state"] != "present":
                        raise RuntimeError("Device AA:BB:CC:DD:EE:01 was not found")
                    return self

                async def __aexit__(self, exc_type, exc, tb):
                    if mode["state"] == "present_then_drop_exc":
                        raise RuntimeError("GATT link lost during teardown")
                    return False

                async def start_notify(self, uuid, cb):
                    if uuid == gw_mod.NUS_AUD_UUID:
                        # Trigger disconnect callback AND teardown exception on same drop
                        async def _drop_soon():
                            await asyncio.sleep(0.02)
                            mode["state"] = "present_then_drop_exc"
                            if self._disc_cb:
                                self._disc_cb(self)
                        asyncio.create_task(_drop_soon())

                async def write_gatt_char(self, _uuid, data, response=False):
                    cmd = data.decode().strip()
                    if cmd == "SYST:UPTime?":
                        gw._on_nus_tx(None, bytearray(b"10.000\n"))
                    elif cmd == "SYST:TIME:EPOCH?":
                        gw._on_nus_tx(None, bytearray(b"1797890000.000\n"))
                    elif cmd == "SYST:ERR?":
                        gw._on_nus_tx(None, bytearray(b'0,"No error"\n'))

            try:
                # 1. Three consecutive failed polls while absent -> 1 INFO on first, 0 on rest, 0 WARN/ERR
                await gw._ble_connect_once(FakeBleClient)
                await gw._ble_connect_once(FakeBleClient)
                await gw._ble_connect_once(FakeBleClient)
                self.assertEqual(
                    handler.records,
                    [("INFO", "BLE target AA:BB:CC:DD:EE:01 [unit-a] not present — standing by")],
                )
                handler.records.clear()

                # 2. Connect -> sync/imu/notify -> drop (both callback + __aexit__ exception)
                mode["state"] = "present"
                await gw._ble_connect_once(FakeBleClient)
                self.assertEqual(
                    handler.records,
                    [
                        ("WARNING", "BLE connected to AA:BB:CC:DD:EE:01 [unit-a] (MTU=517)"),
                        ("WARNING", "BLE disconnected from AA:BB:CC:DD:EE:01 [unit-a] — standing by"),
                    ],
                )
                handler.records.clear()

                # 3. Subsequent failed reconnect polls while disconnected -> 0 INFO/WARN/ERR
                mode["state"] = "absent"
                await gw._ble_connect_once(FakeBleClient)
                await gw._ble_connect_once(FakeBleClient)
                self.assertEqual(handler.records, [])
            finally:
                gw_mod.LOG.removeHandler(handler)
                gw_mod.LOG.setLevel(old_level)
                gw.sink.close()

        asyncio.run(_scenario())

    def test_tcp_standby_ble_not_connected_and_healthcheck_quiet(self):
        import io
        import logging as pylog
        from contextlib import redirect_stderr, redirect_stdout

        class WarnCapture(pylog.Handler):
            def __init__(self):
                super().__init__(level=pylog.WARNING)
                self.records = []

            def emit(self, record):
                self.records.append((record.levelname, record.getMessage()))

        async def _scenario():
            with tempfile.TemporaryDirectory() as td:
                cfg = gw_mod.GatewayConfig(
                    mac="AA:BB:CC:DD:EE:01",
                    bind_host="127.0.0.1",
                    port=0,
                    audio_enabled=False,
                    instance="unit-a",
                )
                gw = gw_mod.T3BleGateway(cfg)
                gw._ble_connected = False
                srv = await asyncio.start_server(gw.handle_tcp_client, "127.0.0.1", 0)
                port = srv.sockets[0].getsockname()[1]

                conf = pathlib.Path(td) / "gw.conf"
                conf.write_text(
                    "[gateway]\nbind_host = 127.0.0.1\n"
                    f"[instance:unit-a]\nmac = AA:BB:CC:DD:EE:01\nport = {port}\n",
                    encoding="utf-8",
                )

                wh = WarnCapture()
                gw_mod.LOG.addHandler(wh)
                try:
                    # Raw TCP query while BLE disconnected -> "BLE not connected" with 0 warnings
                    r, w = await asyncio.open_connection("127.0.0.1", port)
                    w.write(b"*IDN?\n")
                    await w.drain()
                    line = (await asyncio.wait_for(r.readline(), 2.0)).decode().strip()
                    self.assertEqual(line, "BLE not connected")
                    w.close()
                    await w.wait_closed()
                    self.assertEqual(wh.records, [])

                    # Healthcheck default standby (ok=True, exit 0, 0 stdout/stderr with --quiet)
                    ok, msg = await asyncio.to_thread(hc_mod.check_once, "127.0.0.1", port, 2.0, False)
                    self.assertTrue(ok)
                    self.assertEqual(msg, "standby (BLE not connected)")

                    out_buf, err_buf = io.StringIO(), io.StringIO()
                    with redirect_stdout(out_buf), redirect_stderr(err_buf):
                        rc = await asyncio.to_thread(
                            hc_mod.main,
                            ["--config", str(conf), "--instance", "unit-a", "--quiet", "--no-restart"],
                        )
                    self.assertEqual(rc, 0)
                    self.assertEqual(out_buf.getvalue(), "")
                    self.assertEqual(err_buf.getvalue(), "")

                    # With --require-ble, standby returns exit 1
                    err_req = io.StringIO()
                    with redirect_stderr(err_req):
                        rc_req = await asyncio.to_thread(
                            hc_mod.main,
                            ["--config", str(conf), "--instance", "unit-a", "--require-ble", "--no-restart"],
                        )
                    self.assertEqual(rc_req, 1)
                    self.assertIn("BLE not connected", err_req.getvalue())
                    self.assertEqual(wh.records, [])
                finally:
                    gw_mod.LOG.removeHandler(wh)
                    srv.close()
                    await srv.wait_closed()
                    gw.sink.close()

        asyncio.run(_scenario())

    def test_scpi_query_timeout_ota_verify(self):
        self.assertEqual(gw_mod._scpi_query_timeout_sec("SYST:OTA:VER?"), 90.0)
        self.assertEqual(gw_mod._scpi_query_timeout_sec("SYSTem:OTA:VERify?"), 90.0)
        self.assertEqual(gw_mod._scpi_query_timeout_sec(":syst:ota:ver?"), 90.0)
        self.assertEqual(gw_mod._scpi_query_timeout_sec("*IDN?"), 4.5)
        self.assertEqual(gw_mod._scpi_query_timeout_sec("SYST:OTA:STAT?"), 4.5)

    def test_ble_connect_ignores_stale_disconnect_from_retry(self):
        class FakeServices:
            def get_characteristic(self, _uuid):
                return None

        class RetryingBleClient:
            def __init__(self, _mac, disconnected_callback=None, timeout=15.0):
                self._on_disc = disconnected_callback
                self.services = FakeServices()
                self.mtu_size = 247

            async def __aenter__(self):
                if self._on_disc is not None:
                    self._on_disc(self)
                return self

            async def __aexit__(self, exc_type, exc, tb):
                return False

            async def start_notify(self, _uuid, _cb):
                return None

        async def _scenario():
            cfg = gw_mod.GatewayConfig(
                mac="AA:BB:CC:DD:EE:02",
                bind_host="127.0.0.1",
                port=0,
                audio_enabled=False,
                enable_log_notify=False,
                imu_cal_enabled=False,
                instance="unit-retry",
            )
            gw = gw_mod.T3BleGateway(cfg)

            async def _noop_sync():
                return True

            gw.sync_time_and_anchor = _noop_sync
            task = asyncio.create_task(gw._ble_connect_once(RetryingBleClient))
            try:
                await asyncio.sleep(0.05)
                self.assertFalse(task.done(), "gateway disconnected immediately after connect retry")
                self.assertEqual(gw._link_state, "connected")
                self.assertTrue(gw._ble_connected)
                gw._stop.set()
                await asyncio.wait_for(task, timeout=1.0)
            finally:
                if not task.done():
                    gw._stop.set()
                    task.cancel()
                    try:
                        await task
                    except asyncio.CancelledError:
                        pass
                gw.sink.close()

        asyncio.run(_scenario())

    def test_gateway_ble_timed_release_and_resume(self):
        async def _scenario():
            cfg = gw_mod.GatewayConfig(
                mac="AA:BB:CC:DD:EE:09",
                bind_host="127.0.0.1",
                port=0,
                audio_enabled=False,
                enable_log_notify=False,
                imu_cal_enabled=False,
                instance="unit-rel",
            )
            gw = gw_mod.T3BleGateway(cfg)
            gw._ble_connected = True
            srv = await asyncio.start_server(gw.handle_tcp_client, "127.0.0.1", 0)
            port = srv.sockets[0].getsockname()[1]
            try:
                r, w = await asyncio.open_connection("127.0.0.1", port)
                w.write(b"SYST:GATE:BLE:STAT?\n")
                await w.drain()
                st0 = (await asyncio.wait_for(r.readline(), 2.0)).decode().strip()
                self.assertEqual(st0, "CONNECTED,0")

                w.write(b"SYST:GATE:BLE:REL 1800\n")
                await w.drain()
                rel_ans = (await asyncio.wait_for(r.readline(), 2.0)).decode().strip()
                self.assertEqual(rel_ans, "OK,1800")
                self.assertTrue(gw._ble_release_ev.is_set())

                w.write(b"SYST:GATE:BLE:STAT?\n")
                await w.drain()
                st1 = (await asyncio.wait_for(r.readline(), 2.0)).decode().strip()
                self.assertTrue(st1.startswith("RELEASED,"))
                rem = int(st1.split(",", 1)[1])
                self.assertGreater(rem, 1790)

                w.write(b"SYST:GATE:BLE:RES\n")
                await w.drain()
                res_ans = (await asyncio.wait_for(r.readline(), 2.0)).decode().strip()
                self.assertEqual(res_ans, "OK,0")
                self.assertFalse(gw._ble_release_ev.is_set())
                w.close()
                await w.wait_closed()
            finally:
                srv.close()
                await srv.wait_closed()
                gw.sink.close()

        asyncio.run(_scenario())


if __name__ == "__main__":
    unittest.main()
