#!/usr/bin/env python3
"""Unified ATORCH T3 BLE NUS -> Raw TCP SCPI (:5026) + RFC 5424 Syslog Gateway.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Features:
  - Raw TCP SCPI socket (TCP_NODELAY, single-client semantics: a second
    simultaneous connection receives "Port already in use\\r\\n" and is closed so
    t3-scpi-healthcheck.py treats an active ATE client as healthy).
  - BLE Nordic UART Service: RX write (6E400002), TX notify (6E400003), and
    dedicated event-log notify (6E400004).
  - Automatic GATT-cache fallback: if 6E400004 is absent or disabled in config,
    polls SYST:LOG:POP? safely under the SCPI transaction lock.
  - Automatic UTC time sync on connect + periodic re-sync (default 3600 s) with
    (anchor_uptime_ms, anchor_epoch_ms) capture for accurate pre-sync (synced=0)
    event timestamp reconstruction.
  - RFC 5424 UDP Syslog forwarding configured strictly from INI config file.
"""
from __future__ import annotations

import argparse
import asyncio
import binascii
import configparser
import datetime as dt
import logging
import math
import os
import pathlib
import random
import re
import signal
import socket
import struct
import sys
import time
import wave
from dataclasses import dataclass
from typing import List, Optional, Tuple

NUS_RX_UUID      = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
NUS_TX_UUID      = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"
NUS_LOG_UUID     = "6e400004-b5a3-f393-e0a9-e50e24dcca9e"
NUS_AUD_UUID     = "6e400005-b5a3-f393-e0a9-e50e24dcca9e"

T3A1_MAGIC               = b"T3A1"
T3A1_HDR_LEN             = 14
T3A1_FLAG_START          = 0x01
T3A1_FLAG_END            = 0x02
T3A1_FLAG_ABORT          = 0x04
T3A1_FLAG_DROPPED_BEFORE = 0x08
T3A1_FLAG_CODEC_ADPCM    = 0x80
# N5: hard per-session decoded PCM cap (300 s * 48 kHz * 2 B = 28.8 MB) so a
# misbehaving peer cannot grow memory unboundedly.
T3A1_MAX_SESSION_PCM_BYTES = 300 * 48000 * 2

_AUDIO_PREFIX_RE = re.compile(r"^[A-Za-z0-9_-]{1,32}$")
_INSTANCE_NAME_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,31}$")

_IMA_INDEX_TABLE = (
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
)
_IMA_STEP_TABLE = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
)

LOG = logging.getLogger("t3-ble-gateway")


@dataclass
class GatewayConfig:
    mac: str
    bind_host: str = "0.0.0.0"
    port: int = 5026
    client_timeout_sec: float = 60.0
    time_resync_sec: float = 3600.0
    enable_log_notify: bool = True
    fallback_poll_sec: float = 1.0
    reconnect_delay_sec: float = 2.0
    syslog_enabled: bool = False
    syslog_host: str = "127.0.0.1"
    syslog_port: int = 514
    syslog_facility: int = 16
    audio_enabled: bool = True
    audio_capture_dir: str = "/var/lib/t3-audio"
    audio_prefix: str = "t3"
    audio_max_files: int = 50
    audio_max_mb: int = 200
    audio_idle_timeout_sec: float = 2.0
    imu_cal_enabled: bool = False
    imu_cal_ox: float = 0.0
    imu_cal_oy: float = 0.0
    imu_cal_oz: float = 0.0
    imu_cal_gx: float = 1.0
    imu_cal_gy: float = 1.0
    imu_cal_gz: float = 1.0
    instance: Optional[str] = None


@dataclass
class EvLogEvent:
    ts_ms: int
    synced: int
    sev: int
    src: str
    tag: str
    v1: int
    v2: int


@dataclass
class TimeAnchor:
    uptime_ms: int
    epoch_ms: int


def validate_instance_name(instance: str) -> str:
    """Strictly validate systemd @ instance identifier against ^[a-z0-9][a-z0-9_-]{0,31}$."""
    if not _INSTANCE_NAME_RE.match(instance):
        raise ValueError(
            f"Invalid instance name {instance!r}: must match ^[a-z0-9][a-z0-9_-]{{0,31}}$"
        )
    return instance


def load_config(path: str, instance: Optional[str] = None) -> GatewayConfig:
    cp = configparser.ConfigParser()
    read_ok = cp.read(path, encoding="utf-8")
    if not read_ok:
        raise FileNotFoundError(f"Config file not found or unreadable: {path}")
    if "gateway" not in cp:
        raise ValueError("Missing [gateway] section in config")
    gw = cp["gateway"]
    sl = cp["syslog"] if "syslog" in cp else {}
    au = cp["audio"] if "audio" in cp else {}

    inst_name: Optional[str] = None
    sec_name: Optional[str] = None
    if instance is not None:
        inst_name = validate_instance_name(instance.strip())
        sec_name = f"instance:{inst_name}"
        if sec_name not in cp:
            raise ValueError(f"Missing [{sec_name}] section in config")
        inst = cp[sec_name]
        mac = inst.get("mac", gw.get("mac", "")).strip()
        if not mac:
            raise ValueError(f"Missing mac in [{sec_name}]")
        bind_host = inst.get("bind_host", gw.get("bind_host", "0.0.0.0")).strip()
        port = cp.getint(sec_name, "port", fallback=gw.getint("port", fallback=5026))
        client_timeout_sec = cp.getfloat(
            sec_name, "client_timeout_sec",
            fallback=gw.getfloat("client_timeout_sec", fallback=60.0),
        )
        time_resync_sec = cp.getfloat(
            sec_name, "time_resync_sec",
            fallback=gw.getfloat("time_resync_sec", fallback=3600.0),
        )
        enable_log_notify = cp.getboolean(
            sec_name, "enable_log_notify",
            fallback=gw.getboolean("enable_log_notify", fallback=True),
        )
        fallback_poll_sec = cp.getfloat(
            sec_name, "fallback_poll_sec",
            fallback=gw.getfloat("fallback_poll_sec", fallback=1.0),
        )
        reconnect_delay_sec = cp.getfloat(
            sec_name, "reconnect_delay_sec",
            fallback=gw.getfloat("reconnect_delay_sec", fallback=2.0),
        )
        audio_enabled = cp.getboolean(
            sec_name, "audio_enabled",
            fallback=cp.getboolean("audio", "enabled", fallback=True),
        )
        if "capture_dir" in inst:
            audio_capture_dir = str(inst.get("capture_dir", "")).strip()
        else:
            audio_capture_dir = f"/var/lib/t3-audio-{inst_name}"
        if "prefix" in inst:
            audio_prefix = validate_audio_prefix(str(inst.get("prefix", "")).strip())
        else:
            audio_prefix = validate_audio_prefix(f"t3_{inst_name.replace('-', '_')}")
        if "imu_cal_enabled" in inst:
            imu_cal_enabled = cp.getboolean(sec_name, "imu_cal_enabled")
        elif "enabled" in inst:
            imu_cal_enabled = cp.getboolean(sec_name, "enabled")
        else:
            imu_cal_enabled = cp.getboolean("imu_cal", "enabled", fallback=False)
        imu_cal_ox = cp.getfloat(sec_name, "ox", fallback=cp.getfloat("imu_cal", "ox", fallback=0.0))
        imu_cal_oy = cp.getfloat(sec_name, "oy", fallback=cp.getfloat("imu_cal", "oy", fallback=0.0))
        imu_cal_oz = cp.getfloat(sec_name, "oz", fallback=cp.getfloat("imu_cal", "oz", fallback=0.0))
        imu_cal_gx = cp.getfloat(sec_name, "gx", fallback=cp.getfloat("imu_cal", "gx", fallback=1.0))
        imu_cal_gy = cp.getfloat(sec_name, "gy", fallback=cp.getfloat("imu_cal", "gy", fallback=1.0))
        imu_cal_gz = cp.getfloat(sec_name, "gz", fallback=cp.getfloat("imu_cal", "gz", fallback=1.0))
    else:
        mac = gw.get("mac", "").strip()
        if not mac:
            raise ValueError("Missing [gateway] mac in config")
        bind_host = gw.get("bind_host", "0.0.0.0").strip()
        port = gw.getint("port", fallback=5026)
        client_timeout_sec = gw.getfloat("client_timeout_sec", fallback=60.0)
        time_resync_sec = gw.getfloat("time_resync_sec", fallback=3600.0)
        enable_log_notify = gw.getboolean("enable_log_notify", fallback=True)
        fallback_poll_sec = gw.getfloat("fallback_poll_sec", fallback=1.0)
        reconnect_delay_sec = gw.getfloat("reconnect_delay_sec", fallback=2.0)
        audio_enabled = cp.getboolean("audio", "enabled", fallback=True)
        audio_capture_dir = str(au.get("capture_dir", "/var/lib/t3-audio")).strip()
        audio_prefix = validate_audio_prefix(str(au.get("prefix", "t3")).strip())
        imu_cal_enabled = cp.getboolean("imu_cal", "enabled", fallback=False)
        imu_cal_ox = cp.getfloat("imu_cal", "ox", fallback=0.0)
        imu_cal_oy = cp.getfloat("imu_cal", "oy", fallback=0.0)
        imu_cal_oz = cp.getfloat("imu_cal", "oz", fallback=0.0)
        imu_cal_gx = cp.getfloat("imu_cal", "gx", fallback=1.0)
        imu_cal_gy = cp.getfloat("imu_cal", "gy", fallback=1.0)
        imu_cal_gz = cp.getfloat("imu_cal", "gz", fallback=1.0)

    audio_max_files = max(1, cp.getint(sec_name or "audio", "max_files",
                                       fallback=cp.getint("audio", "max_files", fallback=50)))
    audio_max_mb = max(1, cp.getint(sec_name or "audio", "max_mb",
                                    fallback=cp.getint("audio", "max_mb", fallback=200)))
    audio_idle_timeout_sec = max(
        0.2,
        cp.getfloat(sec_name or "audio", "idle_timeout_sec",
                    fallback=cp.getfloat("audio", "idle_timeout_sec", fallback=2.0)),
    )
    if imu_cal_enabled:
        validate_imu_cal(
            imu_cal_ox, imu_cal_oy, imu_cal_oz,
            imu_cal_gx, imu_cal_gy, imu_cal_gz,
        )
    return GatewayConfig(
        mac=mac,
        bind_host=bind_host,
        port=port,
        client_timeout_sec=client_timeout_sec,
        time_resync_sec=time_resync_sec,
        enable_log_notify=enable_log_notify,
        fallback_poll_sec=fallback_poll_sec,
        reconnect_delay_sec=reconnect_delay_sec,
        syslog_enabled=cp.getboolean("syslog", "enabled", fallback=False),
        syslog_host=str(sl.get("host", "127.0.0.1")).strip(),
        syslog_port=cp.getint("syslog", "port", fallback=514),
        syslog_facility=cp.getint("syslog", "facility", fallback=16),
        audio_enabled=audio_enabled,
        audio_capture_dir=audio_capture_dir,
        audio_prefix=audio_prefix,
        audio_max_files=audio_max_files,
        audio_max_mb=audio_max_mb,
        audio_idle_timeout_sec=audio_idle_timeout_sec,
        imu_cal_enabled=imu_cal_enabled,
        imu_cal_ox=imu_cal_ox,
        imu_cal_oy=imu_cal_oy,
        imu_cal_oz=imu_cal_oz,
        imu_cal_gx=imu_cal_gx,
        imu_cal_gy=imu_cal_gy,
        imu_cal_gz=imu_cal_gz,
        instance=inst_name,
    )


def validate_imu_cal(ox: float, oy: float, oz: float,
                     gx: float, gy: float, gz: float) -> None:
    """Validate 6-position SC7A20 calibration parameters against firmware bounds."""
    for name, val in (("ox", ox), ("oy", oy), ("oz", oz)):
        if not math.isfinite(val) or val < -250.0 or val > 250.0:
            raise ValueError(f"Invalid [imu_cal] {name}={val}: must be in [-250.0, 250.0] mg")
    for name, val in (("gx", gx), ("gy", gy), ("gz", gz)):
        if not math.isfinite(val) or val < 0.850 or val > 1.150:
            raise ValueError(f"Invalid [imu_cal] {name}={val}: must be in [0.850, 1.150]")


def format_imu_cal_cmd(cfg: GatewayConfig) -> Optional[str]:
    """Return SCPI SENS:ACC:CAL command if [imu_cal] is enabled, else None."""
    if not cfg.imu_cal_enabled:
        return None
    validate_imu_cal(
        cfg.imu_cal_ox, cfg.imu_cal_oy, cfg.imu_cal_oz,
        cfg.imu_cal_gx, cfg.imu_cal_gy, cfg.imu_cal_gz,
    )
    return (
        f"SENS:ACC:CAL {cfg.imu_cal_ox:.2f},{cfg.imu_cal_oy:.2f},{cfg.imu_cal_oz:.2f},"
        f"{cfg.imu_cal_gx:.4f},{cfg.imu_cal_gy:.4f},{cfg.imu_cal_gz:.4f}"
    )


def validate_audio_prefix(prefix: str) -> str:
    """C8 path hygiene: strictly enforce [A-Za-z0-9_-]{1,32} for config-only filename prefix."""
    if not _AUDIO_PREFIX_RE.match(prefix):
        raise ValueError(
            f"Invalid [audio] prefix {prefix!r}: must match ^[A-Za-z0-9_-]{{1,32}}$"
        )
    return prefix


def _build_ima_tables() -> Tuple[Tuple[Tuple[int, ...], ...], Tuple[Tuple[int, ...], ...]]:
    diff_tbl = []
    nidx_tbl = []
    for idx in range(89):
        step = _IMA_STEP_TABLE[idx]
        d_row = []
        n_row = []
        for code in range(16):
            vpdiff = step >> 3
            if code & 4:
                vpdiff += step
            if code & 2:
                vpdiff += step >> 1
            if code & 1:
                vpdiff += step >> 2
            d_row.append(-vpdiff if (code & 8) else vpdiff)
            nidx = idx + _IMA_INDEX_TABLE[code]
            if nidx < 0:
                nidx = 0
            elif nidx > 88:
                nidx = 88
            n_row.append(nidx)
        diff_tbl.append(tuple(d_row))
        nidx_tbl.append(tuple(n_row))
    return tuple(diff_tbl), tuple(nidx_tbl)


_IMA_DIFF_TABLE, _IMA_NIDX_TABLE = _build_ima_tables()


def crc16_ccitt_false(data: bytes, crc: int = 0xFFFF) -> int:
    """CRC-16/CCITT-FALSE (poly=0x1021, init=0xFFFF, xorout=0x0000); b'123456789' -> 0x29B1."""
    return binascii.crc_hqx(data, crc)


def decode_ima_adpcm_block(payload: bytes) -> bytes:
    """Decode one self-contained IMA-ADPCM packet (4 B hdr + packed nibbles) -> int16 LE bytes."""
    if len(payload) < 4:
        return b""
    pred = struct.unpack_from("<h", payload, 0)[0]
    idx = payload[2]
    if idx > 88:
        idx = 88
    diff_tbl = _IMA_DIFF_TABLE
    nidx_tbl = _IMA_NIDX_TABLE
    out_samples: List[int] = [pred]
    append = out_samples.append
    for byte in payload[4:]:
        c0 = byte & 0x0F
        pred += diff_tbl[idx][c0]
        if pred > 32767:
            pred = 32767
        elif pred < -32768:
            pred = -32768
        idx = nidx_tbl[idx][c0]
        append(pred)

        c1 = byte >> 4
        pred += diff_tbl[idx][c1]
        if pred > 32767:
            pred = 32767
        elif pred < -32768:
            pred = -32768
        idx = nidx_tbl[idx][c1]
        append(pred)
    return struct.pack(f"<{len(out_samples)}h", *out_samples)


@dataclass
class T3A1Packet:
    seq: int
    session: int
    flags: int
    sample_rate: int
    payload: bytes


def parse_t3a1_packet(raw: bytes) -> Optional[T3A1Packet]:
    """Validate and parse one T3A1 packet (14 B header + payload). Returns None on framing/CRC error."""
    if len(raw) < T3A1_HDR_LEN or raw[:4] != T3A1_MAGIC:
        return None
    seq, session, flags, sample_rate, payload_len, rx_crc = struct.unpack_from("<HBBHHH", raw, 4)
    if len(raw) != T3A1_HDR_LEN + payload_len:
        return None
    payload = raw[T3A1_HDR_LEN:]
    calc_crc = crc16_ccitt_false(raw[:12], 0xFFFF)
    calc_crc = crc16_ccitt_false(payload, calc_crc)
    if calc_crc != rx_crc:
        return None
    return T3A1Packet(
        seq=seq,
        session=session,
        flags=flags,
        sample_rate=sample_rate,
        payload=payload,
    )


@dataclass
class _ActiveAudioSession:
    session_id: int
    sample_rate: int
    codec_name: str
    started_utc: dt.datetime
    last_seq: Optional[int]
    packets_rx: int
    missing_packets: int
    dropped_before_count: int
    crc_errors: int
    samples_written: int
    pcm_chunks: List[bytes]


class AudioCaptureManager:
    """Receives T3A1 packets on 6E400005, decodes per-packet ADPCM/PCM16, writes atomic .wav files."""

    def __init__(
        self,
        capture_dir: str,
        prefix: str = "t3",
        max_files: int = 50,
        max_mb: int = 200,
        max_session_pcm_bytes: int = T3A1_MAX_SESSION_PCM_BYTES,
    ) -> None:
        self.capture_dir = pathlib.Path(capture_dir)
        self.prefix = validate_audio_prefix(prefix)
        self.max_files = max(1, int(max_files))
        self.max_bytes = max(1, int(max_mb)) * 1024 * 1024
        self.max_session_pcm_bytes = max(2, int(max_session_pcm_bytes))
        self._cur: Optional[_ActiveAudioSession] = None
        self.total_crc_errors = 0
        self.total_bad_frames = 0
        self.total_seq_gaps = 0
        self.total_completed = 0
        self.total_partials = 0
        self.last_written_path: Optional[pathlib.Path] = None

    @property
    def has_active_session(self) -> bool:
        return self._cur is not None

    def startup(self) -> None:
        """Create 0700 capture_dir and clean any stale *.tmp files left from a prior crash."""
        self.capture_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
        try:
            os.chmod(self.capture_dir, 0o700)
        except OSError as exc:
            LOG.warning("Could not chmod 0700 on %s: %s", self.capture_dir, exc)
        removed = 0
        for p in self.capture_dir.glob("*.tmp"):
            try:
                p.unlink()
                removed += 1
            except OSError as exc:
                LOG.warning("Failed to remove stale tmp %s: %s", p, exc)
        if removed:
            LOG.info("Audio startup cleanup removed %d stale *.tmp file(s) from %s",
                     removed, self.capture_dir)

    def on_disconnect(self, reason: str = "ble_disconnect") -> Optional[pathlib.Path]:
        """BLE link dropped or reconnected mid-capture: close any open session as *_partial.wav."""
        if self._cur is not None:
            return self._finalize_current(partial=True, reason=reason, expected_samples=None)
        return None

    def on_idle_timeout(self) -> Optional[pathlib.Path]:
        """2.0 s idle timeout fired with an open session: close as *_partial.wav."""
        if self._cur is not None:
            return self._finalize_current(partial=True, reason="idle_timeout", expected_samples=None)
        return None

    def ingest_packet(
        self, raw: bytes
    ) -> Optional[Tuple[_ActiveAudioSession, bool, str, Optional[int]]]:
        """Fast in-memory T3A1 parse + decode (no disk I/O).
        Returns a (sess, partial, reason, expected_samples) finalize job if a session
        must now be flushed to disk via finalize_session(), else None."""
        if len(raw) < T3A1_HDR_LEN or raw[:4] != T3A1_MAGIC:
            self.total_bad_frames += 1
            if self.total_bad_frames <= 3 or (self.total_bad_frames % 250) == 0:
                LOG.warning("AUD[6E400005] invalid frame header/len=%d (total=%d)",
                            len(raw), self.total_bad_frames)
            return None
        pkt = parse_t3a1_packet(raw)
        if pkt is None:
            self.total_crc_errors += 1
            if self._cur is not None:
                self._cur.crc_errors += 1
            if self.total_crc_errors <= 3 or (self.total_crc_errors % 250) == 0:
                LOG.warning("AUD[6E400005] CRC-16 mismatch (total=%d)", self.total_crc_errors)
            return None

        is_trailer = bool(pkt.flags & (T3A1_FLAG_END | T3A1_FLAG_ABORT))
        if is_trailer:
            # Check END/ABORT BEFORE codec bit: trailer payload is always uint32 LE total_samples
            expected_samples: Optional[int] = None
            if len(pkt.payload) == 4:
                expected_samples = struct.unpack_from("<I", pkt.payload, 0)[0]
            if self._cur is None or self._cur.session_id != pkt.session:
                LOG.warning("AUD[6E400005] stray END/ABORT trailer for session=%d (active=%s)",
                            pkt.session, self._cur.session_id if self._cur else None)
                return None
            # Check sequence gap up to the trailer packet itself
            if self._cur.last_seq is not None:
                expected_seq = (self._cur.last_seq + 1) & 0xFFFF
                if pkt.seq != expected_seq:
                    gap = (pkt.seq - expected_seq) & 0xFFFF
                    self._cur.missing_packets += gap
                    self.total_seq_gaps += 1
                    if self.total_seq_gaps <= 3 or (self.total_seq_gaps % 250) == 0:
                        LOG.warning("AUD[6E400005] seq gap before trailer: exp=%d got=%d (gap=%d)",
                                    expected_seq, pkt.seq, gap)
            if pkt.flags & T3A1_FLAG_DROPPED_BEFORE:
                self._cur.dropped_before_count += 1
            is_abort = bool(pkt.flags & T3A1_FLAG_ABORT)
            sess = self._cur
            self._cur = None
            return (
                sess,
                is_abort,
                "abort_flag" if is_abort else "end_trailer",
                expected_samples,
            )

        # Data packet
        finalize_job: Optional[Tuple[_ActiveAudioSession, bool, str, Optional[int]]] = None
        codec_name = "adpcm" if (pkt.flags & T3A1_FLAG_CODEC_ADPCM) else "pcm16"
        if self._cur is not None and self._cur.session_id != pkt.session:
            prev_sess = self._cur
            self._cur = None
            finalize_job = (prev_sess, True, "session_change", None)

        if self._cur is None:
            if pkt.sample_rate <= 0:
                self.total_bad_frames += 1
                return finalize_job
            self._cur = _ActiveAudioSession(
                session_id=pkt.session,
                sample_rate=pkt.sample_rate,
                codec_name=codec_name,
                started_utc=dt.datetime.now(dt.timezone.utc),
                last_seq=None,
                packets_rx=0,
                missing_packets=0,
                dropped_before_count=0,
                crc_errors=0,
                samples_written=0,
                pcm_chunks=[],
            )
            LOG.info("AUD[6E400005] session=%d start rate=%dHz codec=%s",
                     pkt.session, pkt.sample_rate, codec_name)

        cur = self._cur
        if cur.last_seq is not None:
            expected_seq = (cur.last_seq + 1) & 0xFFFF
            if pkt.seq != expected_seq:
                gap = (pkt.seq - expected_seq) & 0xFFFF
                cur.missing_packets += gap
                self.total_seq_gaps += 1
                if self.total_seq_gaps <= 3 or (self.total_seq_gaps % 250) == 0:
                    LOG.warning("AUD[6E400005] session=%d seq gap: exp=%d got=%d (gap=%d)",
                                cur.session_id, expected_seq, pkt.seq, gap)
        cur.last_seq = pkt.seq
        cur.packets_rx += 1
        if pkt.flags & T3A1_FLAG_DROPPED_BEFORE:
            cur.dropped_before_count += 1

        if pkt.flags & T3A1_FLAG_CODEC_ADPCM:
            pcm_bytes = decode_ima_adpcm_block(pkt.payload)
        else:
            if len(pkt.payload) % 2 != 0:
                pcm_bytes = pkt.payload[:-1]
            else:
                pcm_bytes = pkt.payload

        if pcm_bytes:
            cur_bytes = cur.samples_written * 2
            rem_bytes = self.max_session_pcm_bytes - cur_bytes
            if rem_bytes <= 0:
                sess = self._cur
                self._cur = None
                return (sess, True, "max_session_bytes", None)
            if len(pcm_bytes) >= rem_bytes:
                take = rem_bytes - (rem_bytes % 2)
                if take > 0:
                    cur.pcm_chunks.append(pcm_bytes[:take])
                    cur.samples_written += take // 2
                sess = self._cur
                self._cur = None
                return (sess, True, "max_session_bytes", None)
            cur.pcm_chunks.append(pcm_bytes)
            cur.samples_written += len(pcm_bytes) // 2
        return finalize_job

    def feed_packet(self, raw: bytes) -> Optional[pathlib.Path]:
        """Process one raw 6E400005 notification. Returns finalized WAV path if a session closed."""
        job = self.ingest_packet(raw)
        if job is not None:
            return self.finalize_session(*job)
        return None

    def _choose_final_path(self, sess: _ActiveAudioSession, partial: bool) -> pathlib.Path:
        ts = sess.started_utc.strftime("%Y%m%d-%H%M%SZ")
        suffix = "_partial.wav" if partial else ".wav"
        base = f"{self.prefix}_{ts}_{sess.sample_rate}Hz_{sess.codec_name}"
        cand = self.capture_dir / f"{base}{suffix}"
        idx = 1
        while cand.exists():
            cand = self.capture_dir / f"{base}_{idx:02d}{suffix}"
            idx += 1
        return cand

    def _finalize_current(
        self,
        partial: bool,
        reason: str,
        expected_samples: Optional[int],
    ) -> Optional[pathlib.Path]:
        sess = self._cur
        self._cur = None
        if sess is None:
            return None
        return self.finalize_session(sess, partial, reason, expected_samples)

    def finalize_session(
        self,
        sess: _ActiveAudioSession,
        partial: bool,
        reason: str,
        expected_samples: Optional[int],
    ) -> Optional[pathlib.Path]:
        pcm = b"".join(sess.pcm_chunks)
        total_samples = len(pcm) // 2

        if not partial:
            # Trim 1-sample trailing ADPCM nibble padding if exact match
            if (
                expected_samples is not None
                and expected_samples > 0
                and sess.codec_name == "adpcm"
                and total_samples == expected_samples + 1
            ):
                pcm = pcm[: expected_samples * 2]
                total_samples = expected_samples

            if sess.missing_packets > 0 or sess.crc_errors > 0 or sess.dropped_before_count > 0:
                partial = True
                reason = f"{reason}_drops"
            elif expected_samples is not None and expected_samples > 0 and total_samples != expected_samples:
                partial = True
                reason = f"{reason}_sample_mismatch({total_samples}!={expected_samples})"

        self.capture_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
        final_path = self._choose_final_path(sess, partial=partial)
        tmp_path = self.capture_dir / f".{final_path.name}.tmp"

        fd = os.open(str(tmp_path), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        try:
            with os.fdopen(fd, "wb") as raw_f:
                with wave.open(raw_f, "wb") as wf:
                    wf.setnchannels(1)
                    wf.setsampwidth(2)
                    wf.setframerate(sess.sample_rate)
                    wf.writeframes(pcm)
                raw_f.flush()
                os.fsync(raw_f.fileno())
            os.replace(tmp_path, final_path)
        except Exception:
            try:
                tmp_path.unlink()
            except OSError:
                pass
            raise

        if not partial:
            self.total_completed += 1
            self._update_latest_symlink(final_path)
        else:
            self.total_partials += 1

        self.last_written_path = final_path
        dur_s = total_samples / float(sess.sample_rate) if sess.sample_rate > 0 else 0.0
        LOG.info(
            "AUD[6E400005] session=%d finalized %s (%s, %.2fs, %d smp, pkts=%d, miss=%d, drop=%d, crc=%d)",
            sess.session_id, final_path.name, reason, dur_s, total_samples,
            sess.packets_rx, sess.missing_packets, sess.dropped_before_count, sess.crc_errors,
        )
        self.enforce_retention(keep=final_path)
        return final_path

    def _update_latest_symlink(self, target: pathlib.Path) -> None:
        latest = self.capture_dir / "latest.wav"
        tmp_link = self.capture_dir / ".latest.wav.tmp"
        try:
            if tmp_link.exists() or tmp_link.is_symlink():
                tmp_link.unlink()
            os.symlink(target.name, tmp_link)
            os.replace(tmp_link, latest)
        except OSError as exc:
            LOG.warning("Failed to update latest.wav symlink -> %s: %s", target.name, exc)

    def enforce_retention(self, keep: Optional[pathlib.Path] = None) -> int:
        """Prune oldest *.wav files (including *_partial.wav) to honor max_files and max_mb."""
        wavs: List[Tuple[float, str, int, pathlib.Path]] = []
        for p in self.capture_dir.glob("*.wav"):
            if p.name == "latest.wav" or p.is_symlink():
                continue
            try:
                st = p.stat()
            except OSError:
                continue
            wavs.append((st.st_mtime, p.name, st.st_size, p))

        wavs.sort(key=lambda item: (item[0], item[1]))
        total_bytes = sum(item[2] for item in wavs)
        pruned = 0
        while len(wavs) > 1 and (len(wavs) > self.max_files or total_bytes > self.max_bytes):
            # Pick oldest entry that isn't the freshly-written keep file
            idx = 0
            if keep is not None and wavs[0][3] == keep:
                idx = 1
            _, _, sz, old_path = wavs.pop(idx)
            try:
                old_path.unlink()
                total_bytes -= sz
                pruned += 1
            except OSError as exc:
                LOG.warning("Retention failed to delete %s: %s", old_path, exc)
                break

        # Clean dangling latest.wav if its target was pruned
        latest = self.capture_dir / "latest.wav"
        if latest.is_symlink() and not latest.exists():
            try:
                latest.unlink()
            except OSError:
                pass
        return pruned


def sanitize_hostname(mac: str) -> str:
    hex_only = "".join(ch for ch in mac.upper() if ch in "0123456789ABCDEF")
    if not hex_only:
        return "t3-unknown"
    return f"t3-{hex_only}"


def parse_evlog_line(line: str) -> Optional[EvLogEvent]:
    """Parse '<ts_ms>,<synced>,<sev>,<src>,<tag>,<v1>,<v2>'."""
    s = line.strip()
    if not s or s == "EMPTY":
        return None
    parts = s.split(",")
    if len(parts) != 7:
        return None
    try:
        ts_ms = int(parts[0])
        synced = 1 if int(parts[1]) != 0 else 0
        sev = int(parts[2])
        if sev < 0 or sev > 7:
            sev = 6
        src = parts[3].strip() or "SYS"
        tag = parts[4].strip() or "EVENT"
        v1 = int(parts[5])
        v2 = int(parts[6])
    except ValueError:
        return None
    return EvLogEvent(ts_ms=ts_ms, synced=synced, sev=sev, src=src, tag=tag, v1=v1, v2=v2)


def map_event_wall_ms(ev: EvLogEvent, anchor: Optional[TimeAnchor]) -> int:
    """Map an event timestamp to UTC epoch ms using synced flag or uptime anchor."""
    if ev.synced == 1:
        return ev.ts_ms
    if anchor is not None:
        return anchor.epoch_ms + (ev.ts_ms - anchor.uptime_ms)
    return int(round(time.time() * 1000.0))


def format_rfc5424_timestamp(wall_ms: int) -> str:
    sec, ms = divmod(wall_ms, 1000)
    t = dt.datetime.fromtimestamp(sec, tz=dt.timezone.utc)
    return f"{t.strftime('%Y-%m-%dT%H:%M:%S')}.{ms:03d}Z"


def _clean_token(tok: str) -> str:
    out = []
    for ch in tok:
        o = ord(ch)
        if 33 <= o <= 126:
            out.append(ch)
        else:
            out.append("_")
    return "".join(out) or "-"


def format_rfc5424(ev: EvLogEvent, hostname: str, wall_ms: int,
                   facility: int = 16) -> str:
    """Format RFC 5424 datagram with NILVALUE '-' for STRUCTURED-DATA (V04-10)."""
    fac = max(0, min(23, int(facility)))
    sev = max(0, min(7, int(ev.sev)))
    pri = fac * 8 + sev
    ts_str = format_rfc5424_timestamp(wall_ms)
    host = _clean_token(hostname)[:255]
    src = _clean_token(ev.src)
    tag = _clean_token(ev.tag)
    msg = f"src={src} tag={tag} v1={ev.v1} v2={ev.v2} synced={ev.synced}"
    return f"<{pri}>1 {ts_str} {host} t3-fw - - - {msg}"


def _is_scpi_query(line: str) -> bool:
    in_quote = False
    for ch in line:
        if ch == '"':
            in_quote = not in_quote
        elif ch == '?' and not in_quote:
            return True
    return False


_OTA_VERIFY_RE = re.compile(r"^:?SYST(?:EM)?:OTA:VER(?:IFY)?\?$", re.IGNORECASE)


def _scpi_query_timeout_sec(line: str) -> float:
    """Return per-query BLE reply timeout; SYST:OTA:VERify? runs ~45 s at 24 MHz."""
    hdr = line.strip().split(None, 1)[0] if line.strip() else ""
    if _OTA_VERIFY_RE.match(hdr):
        return 90.0
    return 4.5


class UdpSyslogSink:
    def __init__(self, host: str, port: int, enabled: bool) -> None:
        self.host = host
        self.port = port
        self.enabled = enabled
        self._sock: Optional[socket.socket] = None
        if self.enabled:
            self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def send(self, datagram: str) -> None:
        if not self.enabled or self._sock is None:
            return
        try:
            self._sock.sendto(datagram.encode("utf-8"), (self.host, self.port))
        except OSError as exc:
            LOG.warning("Syslog UDP send failed (%s:%d): %s", self.host, self.port, exc)

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None


def compute_sync_backoff_sec(fail_count: int, max_sec: float) -> float:
    """Exponential time-sync retry backoff: 30 s, 60 s, 120 s, ..., capped at max_sec."""
    if fail_count <= 0:
        return max(1.0, float(max_sec))
    delay = 30.0 * (2 ** (fail_count - 1))
    return min(float(max_sec), delay)


class T3BleGateway:
    def __init__(self, cfg: GatewayConfig, sink: Optional[UdpSyslogSink] = None) -> None:
        self.cfg = cfg
        self.hostname = sanitize_hostname(cfg.mac)
        self.sink = sink if sink is not None else UdpSyslogSink(
            cfg.syslog_host, cfg.syslog_port, cfg.syslog_enabled
        )
        self._stop = asyncio.Event()
        self._ble_client = None
        self._ble_connected = False
        self._link_state = "init"
        self._has_log_notify = False
        self._scpi_lock = asyncio.Lock()
        self._rx_buf = bytearray()
        self._rx_line_q: asyncio.Queue[str] = asyncio.Queue()
        self._log_buf = bytearray()
        self._aud_q: asyncio.Queue[Tuple[str, Optional[bytes]]] = asyncio.Queue(maxsize=512)
        self.audio = AudioCaptureManager(
            capture_dir=cfg.audio_capture_dir,
            prefix=cfg.audio_prefix,
            max_files=cfg.audio_max_files,
            max_mb=cfg.audio_max_mb,
        )
        self.audio_queue_drops = 0
        self._anchor: Optional[TimeAnchor] = None
        self._last_sync_mono = 0.0
        self._next_sync_mono = 0.0
        self._sync_fail_count = 0
        self._client_active = False
        self._active_writer: Optional[asyncio.StreamWriter] = None
        self._server: Optional[asyncio.AbstractServer] = None
        self._desync = False
        self.rejected_log_lines = 0
        self._ble_holdoff_until_mono = 0.0
        self._ble_release_ev = asyncio.Event()

    def request_stop(self) -> None:
        self._stop.set()
        w = self._active_writer
        if w is not None:
            try:
                w.close()
            except Exception:
                pass
        try:
            self._aud_q.put_nowait(("stop", None))
        except asyncio.QueueFull:
            pass

    def _on_nus_tx(self, _sender, data: bytearray) -> None:
        self._rx_buf.extend(data)
        while True:
            nl = self._rx_buf.find(b"\n")
            if nl < 0:
                break
            raw = bytes(self._rx_buf[:nl])
            del self._rx_buf[: nl + 1]
            self._rx_line_q.put_nowait(raw.decode("ascii", errors="replace").rstrip("\r"))

    def _on_log_tx(self, _sender, data: bytearray) -> None:
        self._log_buf.extend(data)
        while True:
            nl = self._log_buf.find(b"\n")
            if nl < 0:
                break
            raw = bytes(self._log_buf[:nl])
            del self._log_buf[: nl + 1]
            self._handle_evlog_line(raw.decode("ascii", errors="replace").strip(), via="6E400004")

    def _on_aud_tx(self, _sender, data: bytearray) -> None:
        try:
            self._aud_q.put_nowait(("pkt", bytes(data)))
        except asyncio.QueueFull:
            self.audio_queue_drops += 1
            LOG.warning("AUD[6E400005] worker queue full; dropped packet (#%d)",
                        self.audio_queue_drops)

    async def _audio_worker(self) -> None:
        """Single serialized worker offloading all T3A1 decode/WAV/fsync/prune via asyncio.to_thread."""
        while not self._stop.is_set():
            try:
                if self.audio.has_active_session:
                    kind, payload = await asyncio.wait_for(
                        self._aud_q.get(), timeout=self.cfg.audio_idle_timeout_sec
                    )
                else:
                    kind, payload = await self._aud_q.get()
            except asyncio.TimeoutError:
                try:
                    await asyncio.to_thread(self.audio.on_idle_timeout)
                except Exception as exc:
                    LOG.warning("Audio idle finalize failed: %s", exc)
                continue
            except asyncio.CancelledError:
                break

            try:
                if kind == "pkt" and payload is not None:
                    job = self.audio.ingest_packet(payload)
                    if job is not None:
                        await asyncio.to_thread(self.audio.finalize_session, *job)
                elif kind == "disc":
                    await asyncio.to_thread(self.audio.on_disconnect, "ble_disconnect")
                elif kind == "reconn":
                    await asyncio.to_thread(self.audio.on_disconnect, "ble_reconnect")
                elif kind == "stop":
                    break
            except Exception as exc:
                LOG.warning("Audio worker error (%s): %s", kind, exc)
        # Flush any open session cleanly on shutdown
        if self.audio.has_active_session:
            try:
                await asyncio.to_thread(self.audio.on_disconnect)
            except Exception:
                pass

    def _handle_evlog_line(self, line: str, via: str) -> None:
        s = line.strip()
        if not s or s == "EMPTY":
            return
        ev = parse_evlog_line(s)
        if ev is None:
            self.rejected_log_lines += 1
            LOG.warning("EVLOG[%s] rejected malformed line (#%d): %r",
                        via, self.rejected_log_lines, s)
            return
        wall_ms = map_event_wall_ms(ev, self._anchor)
        dgram = format_rfc5424(ev, self.hostname, wall_ms, self.cfg.syslog_facility)
        LOG.debug("EVLOG[%s] %s -> %s", via, s, dgram)
        self.sink.send(dgram)

    def _drain_rx_queue(self) -> None:
        while not self._rx_line_q.empty():
            try:
                self._rx_line_q.get_nowait()
            except asyncio.QueueEmpty:
                break

    async def _ble_write_line(self, line: str) -> None:
        if not self._ble_connected or self._ble_client is None:
            raise ConnectionError("BLE not connected")
        payload = (line.rstrip("\r\n") + "\n").encode("ascii")
        mtu_raw = getattr(self._ble_client, "mtu_size", 243)
        chunk_sz = min(240, max(20, int(mtu_raw) - 3)) if isinstance(mtu_raw, int) else 240
        for off in range(0, len(payload), chunk_sz):
            await self._ble_client.write_gatt_char(
                NUS_RX_UUID, payload[off : off + chunk_sz], response=False
            )

    async def _resync_locked(self, timeout: float = 2.0) -> None:
        """P3-04 / P4-04: After a reply timeout, resync framing via *IDN? and wait for
        an unambiguous ATORCH,T3, prefix so a late '1' reply cannot end resync early."""
        self._drain_rx_queue()
        await self._ble_write_line("*IDN?")
        deadline = time.monotonic() + timeout
        for _ in range(16):
            rem = deadline - time.monotonic()
            if rem <= 0.0:
                break
            line = await asyncio.wait_for(self._rx_line_q.get(), timeout=rem)
            if line.strip().startswith("ATORCH,T3,"):
                self._desync = False
                LOG.info("SCPI stream resynced via *IDN?")
                return
            LOG.warning("Discarded stale late SCPI reply during resync: %r", line)
        raise asyncio.TimeoutError("SCPI *IDN? resync failed")

    async def _scpi_transact_locked(self, line: str, expect_reply: bool,
                                    timeout: float = 4.0) -> Optional[str]:
        if self._desync:
            await self._resync_locked()
        if expect_reply:
            self._drain_rx_queue()
        await self._ble_write_line(line)
        if not expect_reply:
            return None
        try:
            return await asyncio.wait_for(self._rx_line_q.get(), timeout=timeout)
        except asyncio.TimeoutError:
            self._desync = True
            raise

    async def sync_time_and_anchor(self) -> bool:
        """Send SYST:TIME:EPOCH and immediately capture (uptime_ms, epoch_ms) anchor."""
        async with self._scpi_lock:
            if not self._ble_connected:
                return False
            try:
                now_s = time.time()
                await self._scpi_transact_locked(f"SYST:TIME:EPOCH {now_s:.3f}", expect_reply=False)
                await asyncio.sleep(0.05)
                up_s = await self._scpi_transact_locked("SYST:UPTime?", expect_reply=True)
                ep_s = await self._scpi_transact_locked("SYST:TIME:EPOCH?", expect_reply=True)
                if up_s and ep_s:
                    up_ms = int(round(float(up_s) * 1000.0))
                    ep_ms = int(round(float(ep_s) * 1000.0))
                    if ep_ms > 946684800000:
                        now_m = time.monotonic()
                        self._anchor = TimeAnchor(uptime_ms=up_ms, epoch_ms=ep_ms)
                        self._last_sync_mono = now_m
                        self._sync_fail_count = 0
                        self._next_sync_mono = now_m + self.cfg.time_resync_sec
                        LOG.debug("Time synced: EPOCH=%s UPTIME=%ss anchor=(%d,%d)",
                                  ep_s, up_s, up_ms, ep_ms)
                        return True
            except Exception as exc:
                if self._ble_connected:
                    LOG.warning("Time sync failed: %s", exc)
            self._sync_fail_count += 1
            backoff = compute_sync_backoff_sec(self._sync_fail_count, self.cfg.time_resync_sec)
            self._next_sync_mono = time.monotonic() + backoff
            if self._ble_connected:
                LOG.warning("Time sync retry #%d backed off for %.0fs", self._sync_fail_count, backoff)
            return False

    async def push_imu_cal(self) -> bool:
        """Reload RAM-only SC7A20 6-pos calibration on BLE connect if [imu_cal] enabled."""
        cmd = format_imu_cal_cmd(self.cfg)
        if not cmd:
            return False
        async with self._scpi_lock:
            if not self._ble_connected:
                return False
            try:
                await self._scpi_transact_locked(cmd, expect_reply=False)
                await asyncio.sleep(0.05)
                err = await self._scpi_transact_locked("SYST:ERR?", expect_reply=True)
                if err and err.startswith("0,"):
                    LOG.debug("IMU cal reloaded: %s", cmd)
                    return True
                if self._ble_connected:
                    LOG.warning("IMU cal reload returned error: %s", err)
            except Exception as exc:
                if self._ble_connected:
                    LOG.warning("IMU cal reload failed: %s", exc)
            return False

    def _target_label(self) -> str:
        if self.cfg.instance:
            return f"{self.cfg.mac} [{self.cfg.instance}]"
        return self.cfg.mac

    def _mark_ble_disconnected(self) -> None:
        self._ble_connected = False
        self._has_log_notify = False
        if self._link_state == "connected":
            self._link_state = "disconnected"
            LOG.warning("BLE disconnected from %s — standing by", self._target_label())

    async def handle_tcp_client(self, reader: asyncio.StreamReader,
                                writer: asyncio.StreamWriter) -> None:
        peer = writer.get_extra_info("peername")
        sock = writer.get_extra_info("socket")
        if sock is not None:
            try:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:
                pass

        # Single-client raw TCP SCPI semantics for t3-scpi-healthcheck.py compatibility
        if self._client_active:
            try:
                writer.write(b"Port already in use\r\n")
                await writer.drain()
            except OSError:
                pass
            writer.close()
            try:
                await writer.wait_closed()
            except OSError:
                pass
            return

        self._client_active = True
        self._active_writer = writer
        LOG.debug("TCP client connected: %s", peer)
        try:
            while not self._stop.is_set():
                try:
                    raw = await asyncio.wait_for(
                        reader.readline(), timeout=self.cfg.client_timeout_sec
                    )
                except asyncio.TimeoutError:
                    LOG.debug("TCP client idle timeout (%ss): %s", self.cfg.client_timeout_sec, peer)
                    break
                if not raw:
                    break
                line = raw.decode("ascii", errors="replace").strip()
                if not line:
                    continue
                up_line = line.upper()
                if up_line.startswith(("SYST:GATE:BLE:", "SYSTEM:GATEWAY:BLE:")):
                    tail_cmd = up_line.split(":BLE:", 1)[1]
                    if tail_cmd.startswith(("REL", "RELEASE")):
                        parts_rel = tail_cmd.split()
                        sec = min(max(int(float(parts_rel[1])) if len(parts_rel) > 1 else 1800, 0), 7200)
                        if sec > 0:
                            self._ble_holdoff_until_mono = time.monotonic() + sec
                            self._ble_release_ev.set()
                            LOG.warning("BLE link released for %ds by local gateway command", sec)
                        else:
                            self._ble_holdoff_until_mono = 0.0
                            self._ble_release_ev.clear()
                        writer.write(f"OK,{sec}\n".encode("ascii"))
                        await writer.drain()
                        continue
                    if tail_cmd.startswith(("RES", "RESUME")):
                        self._ble_holdoff_until_mono = 0.0
                        self._ble_release_ev.clear()
                        LOG.warning("BLE link holdoff cleared by local gateway command")
                        writer.write(b"OK,0\n")
                        await writer.drain()
                        continue
                    if tail_cmd.startswith(("STAT?", "STATUS?")):
                        rem = max(0, int(round(self._ble_holdoff_until_mono - time.monotonic())))
                        st_lbl = "RELEASED" if rem > 0 else ("CONNECTED" if self._ble_connected else "STANDBY")
                        writer.write(f"{st_lbl},{rem}\n".encode("ascii"))
                        await writer.drain()
                        continue
                if not self._ble_connected:
                    writer.write(b"BLE not connected\r\n")
                    await writer.drain()
                    break
                is_q = _is_scpi_query(line)
                try:
                    async with self._scpi_lock:
                        if not self._ble_connected:
                            writer.write(b"BLE not connected\r\n")
                            await writer.drain()
                            break
                        reply = await self._scpi_transact_locked(
                            line, expect_reply=is_q, timeout=_scpi_query_timeout_sec(line)
                        )
                except Exception as exc:
                    if not self._ble_connected:
                        writer.write(b"BLE not connected\r\n")
                        await writer.drain()
                        break
                    LOG.warning("SCPI forward error for %r: %s", line, exc)
                    break
                if is_q and reply is not None:
                    writer.write((reply + "\n").encode("ascii"))
                    await writer.drain()
        except (ConnectionResetError, BrokenPipeError, OSError):
            pass
        finally:
            self._active_writer = None
            self._client_active = False
            writer.close()
            try:
                await writer.wait_closed()
            except OSError:
                pass
            LOG.debug("TCP client disconnected: %s", peer)

    async def _periodic_housekeeping(self) -> None:
        """Hourly time re-sync and fallback SYST:LOG:POP? polling when 6E400004 absent."""
        while not self._stop.is_set():
            await asyncio.sleep(self.cfg.fallback_poll_sec)
            if not self._ble_connected:
                continue
            now_m = time.monotonic()
            if now_m >= self._next_sync_mono:
                await self.sync_time_and_anchor()
            if not self._has_log_notify:
                # Poll up to 8 buffered events per tick without blocking active queries
                for _ in range(8):
                    if not self._ble_connected or self._stop.is_set():
                        break
                    async with self._scpi_lock:
                        if not self._ble_connected:
                            break
                        try:
                            reply = await self._scpi_transact_locked(
                                "SYST:LOG:POP?", expect_reply=True, timeout=3.0
                            )
                        except Exception as exc:
                            LOG.debug("Fallback SYST:LOG:POP? failed: %s", exc)
                            break
                    if not reply or reply == "EMPTY":
                        break
                    self._handle_evlog_line(reply, via="SYST:LOG:POP?")

    async def _ble_connect_once(self, client_cls) -> None:
        disconnected = asyncio.Event()

        def _on_disc(_client):
            self._mark_ble_disconnected()
            disconnected.set()

        LOG.debug("BLE connecting to %s ...", self._target_label())
        try:
            async with client_cls(
                self.cfg.mac, disconnected_callback=_on_disc, timeout=15.0
            ) as client:
                # Ignore disconnected callbacks fired during internal Bleak connect retries
                disconnected.clear()
                self._ble_client = client
                self._rx_buf.clear()
                self._log_buf.clear()
                self._drain_rx_queue()
                self._desync = False

                backend = getattr(client, "_backend", None)
                acq_mtu = getattr(backend, "_acquire_mtu", None)
                if callable(acq_mtu):
                    try:
                        await acq_mtu()
                    except Exception:
                        pass

                await client.start_notify(NUS_TX_UUID, self._on_nus_tx)
                self._ble_connected = True
                self._sync_fail_count = 0
                self._next_sync_mono = 0.0

                # Sync wall clock & capture uptime anchor BEFORE draining pre-sync events
                await self.sync_time_and_anchor()
                if self.cfg.imu_cal_enabled:
                    await self.push_imu_cal()

                log_char = client.services.get_characteristic(NUS_LOG_UUID)
                if log_char is not None and self.cfg.enable_log_notify:
                    await client.start_notify(NUS_LOG_UUID, self._on_log_tx)
                    self._has_log_notify = True
                    LOG.debug("Subscribed to 6E400004 event log notifications")
                else:
                    self._has_log_notify = False
                    if not self.cfg.enable_log_notify:
                        LOG.debug("6E400004 notify disabled by config; using SYST:LOG:POP? fallback")
                    else:
                        LOG.warning("6E400004 notify inactive (UUID absent / GATT cache?); using SYST:LOG:POP? fallback")

                aud_char = client.services.get_characteristic(NUS_AUD_UUID)
                if aud_char is not None and self.cfg.audio_enabled:
                    await self._aud_q.put(("reconn", None))
                    await client.start_notify(NUS_AUD_UUID, self._on_aud_tx)
                    LOG.debug("Subscribed to 6E400005 audio capture notifications (dir=%s)",
                              self.cfg.audio_capture_dir)
                else:
                    reason = "disabled by config" if not self.cfg.audio_enabled else "UUID absent (GATT cache?)"
                    LOG.debug("6E400005 audio notify inactive (%s)", reason)

                if self._ble_connected and not disconnected.is_set():
                    self._link_state = "connected"
                    LOG.warning("BLE connected to %s (MTU=%s)",
                                self._target_label(), getattr(client, "mtu_size", "?"))

                stop_task = asyncio.create_task(self._stop.wait())
                disc_task = asyncio.create_task(disconnected.wait())
                rel_task = asyncio.create_task(self._ble_release_ev.wait())
                _, pending = await asyncio.wait(
                    {stop_task, disc_task, rel_task}, return_when=asyncio.FIRST_COMPLETED
                )
                for t in pending:
                    t.cancel()
        except Exception as exc:
            if self._link_state == "connected":
                self._mark_ble_disconnected()
            elif self._link_state == "init":
                self._link_state = "absent"
                LOG.info("BLE target %s not present — standing by", self._target_label())
            else:
                LOG.debug("BLE standby poll (%s): %s", self._target_label(), exc)
        finally:
            if self._link_state == "connected" and not self._stop.is_set():
                self._mark_ble_disconnected()
            self._ble_connected = False
            self._has_log_notify = False
            self._ble_client = None
            try:
                self._aud_q.put_nowait(("disc", None))
            except asyncio.QueueFull:
                pass

    async def _ble_loop(self, client_cls=None) -> None:
        if client_cls is None:
            from bleak import BleakClient
            client_cls = BleakClient

        while not self._stop.is_set():
            if time.monotonic() < self._ble_holdoff_until_mono:
                try:
                    await asyncio.wait_for(self._stop.wait(), timeout=0.5)
                except asyncio.TimeoutError:
                    pass
                continue
            self._ble_release_ev.clear()
            await self._ble_connect_once(client_cls)
            if not self._stop.is_set():
                base = max(0.0, self.cfg.reconnect_delay_sec)
                jitter = random.uniform(0.0, min(1.5, base * 0.5)) if base > 0.0 else 0.0
                try:
                    await asyncio.wait_for(self._stop.wait(), timeout=base + jitter)
                except asyncio.TimeoutError:
                    pass

    async def run(self) -> None:
        if self.cfg.audio_enabled:
            await asyncio.to_thread(self.audio.startup)
        self._server = await asyncio.start_server(
            self.handle_tcp_client, host=self.cfg.bind_host, port=self.cfg.port
        )
        LOG.info("Listening on %s:%d (target=%s, single-client TCP SCPI, syslog=%s -> %s:%d, audio=%s -> %s)",
                 self.cfg.bind_host, self.cfg.port, self._target_label(),
                 self.cfg.syslog_enabled, self.cfg.syslog_host, self.cfg.syslog_port,
                 self.cfg.audio_enabled, self.cfg.audio_capture_dir)

        ble_task = asyncio.create_task(self._ble_loop())
        hk_task = asyncio.create_task(self._periodic_housekeeping())
        aud_task = asyncio.create_task(self._audio_worker())
        try:
            await self._stop.wait()
        finally:
            w = self._active_writer
            if w is not None:
                try:
                    w.close()
                except Exception:
                    pass
            hk_task.cancel()
            ble_task.cancel()
            aud_task.cancel()
            await asyncio.gather(hk_task, ble_task, aud_task, return_exceptions=True)
            if self._server is not None:
                self._server.close()
                await self._server.wait_closed()
            self.sink.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="ATORCH T3 BLE NUS -> TCP SCPI + RFC 5424 Syslog gateway")
    ap.add_argument("--config", default="/etc/t3-ble-gateway.conf", help="Path to INI config file")
    ap.add_argument("--instance", default=None, help="Optional [instance:<name>] section for @ template units")
    ap.add_argument("--log-level", default="INFO")
    args = ap.parse_args()

    logging.basicConfig(
        level=getattr(logging, args.log_level.upper(), logging.INFO),
        format="%(asctime)s.%(msecs)03d | %(levelname)s | %(message)s",
        datefmt="%Y-%m-%d %H:%M:%S",
    )
    cfg = load_config(args.config, instance=args.instance)
    gw = T3BleGateway(cfg)

    loop = asyncio.new_event_loop()
    asyncio.set_event_loop(loop)
    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            loop.add_signal_handler(sig, gw.request_stop)
        except NotImplementedError:
            pass
    try:
        loop.run_until_complete(gw.run())
    finally:
        loop.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
