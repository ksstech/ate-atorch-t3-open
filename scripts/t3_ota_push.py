#!/usr/bin/env python3
"""Pack and push T3O1 LZMA1 OTA images to ATORCH T3 over BLE-SCPI TCP gateway.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import argparse
import base64
import lzma
import pathlib
import socket
import struct
import sys
import time
import zlib

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from t3_model import detect_image_model  # noqa: E402

T3O1_MAGIC = b"T3O1"
T3O1_VERSION = 1
T3O1_CODEC_LZMA1 = 2
T3O1_HDR_SIZE = 64
T3O1_CHIP = b"AC707N\x00\x00"
CHUNK_BYTES = 162  # 216 Base64 chars -> <= 238 B SCPI line (within 240 B BLE write)
WINDOW_LINES = 3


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


def pack_t3o1_bytes(app_bytes: bytes) -> tuple[bytes, dict[str, int]]:
    """Compress app.bin with LZMA1 (32 KiB dict) and wrap in a 64 B T3O1 container."""
    if not app_bytes:
        raise ValueError("app.bin is empty")
    pad = (-len(app_bytes)) % 32
    if pad:
        app_bytes = app_bytes + (b"\xFF" * pad)

    comp = lzma.compress(
        app_bytes,
        format=lzma.FORMAT_ALONE,
        filters=[{"id": lzma.FILTER_LZMA1, "preset": 6, "dict_size": 32768, "lc": 3, "lp": 0, "pb": 2}],
    )
    if lzma.decompress(comp, format=lzma.FORMAT_ALONE) != app_bytes:
        raise AssertionError("LZMA1 round-trip self-check failed")

    comp_crc = zlib.crc32(comp) & 0xFFFFFFFF
    app_crc = zlib.crc32(app_bytes) & 0xFFFFFFFF
    app_dcrc1 = crc16_xmodem(app_bytes)

    hdr_wo_crc = struct.pack(
        "<4sHHIIIIIHH8s20s",
        T3O1_MAGIC,
        T3O1_VERSION,
        T3O1_CODEC_LZMA1,
        0,
        len(comp),
        len(app_bytes),
        comp_crc,
        app_crc,
        app_dcrc1,
        0,
        T3O1_CHIP,
        b"\x00" * 20,
    )
    hdr_crc = zlib.crc32(hdr_wo_crc) & 0xFFFFFFFF
    image = hdr_wo_crc + struct.pack("<I", hdr_crc) + comp
    file_crc = zlib.crc32(image) & 0xFFFFFFFF
    meta = {
        "total_len": len(image),
        "file_crc32": file_crc,
        "comp_len": len(comp),
        "app_len": len(app_bytes),
        "comp_crc32": comp_crc,
        "app_crc32": app_crc,
        "app_dcrc1": app_dcrc1,
    }
    return image, meta


class ScpiClient:
    def __init__(self, host: str, port: int, timeout: float = 10.0) -> None:
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.rx_buf = b""

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass

    def send_line(self, cmd: str) -> None:
        line = cmd.rstrip("\r\n") + "\n"
        self.sock.sendall(line.encode("ascii"))

    def recv_line(self) -> str:
        while b"\n" not in self.rx_buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("SCPI connection closed")
            self.rx_buf += chunk
        line, self.rx_buf = self.rx_buf.split(b"\n", 1)
        return line.decode("ascii", errors="replace").strip()

    def query(self, cmd: str) -> str:
        self.send_line(cmd)
        return self.recv_line()


def _is_valid_idn(line: str) -> bool:
    if not line or line in ("BLE not connected", "Port already in use"):
        return False
    parts = [p.strip() for p in line.split(",")]
    return len(parts) == 4 and all(bool(p) for p in parts)


def push_ota(
    host: str,
    port: int,
    image: bytes,
    commit: bool = False,
    clear_logs: bool = False,
    window_lines: int = WINDOW_LINES,
    max_retries: int = 32,
    poll_interval_s: float = 2.0,
    commit_wait_s: float = 75.0,
    post_timeout_s: float = 180.0,
    expect_version: str | None = None,
    image_model: str | None = None,
) -> dict[str, str]:
    file_crc = zlib.crc32(image) & 0xFFFFFFFF
    total_len = len(image)
    cli = ScpiClient(host, port, timeout=15.0)
    try:
        idn = cli.query("*IDN?")
        if not _is_valid_idn(idn):
            raise RuntimeError(f"Unexpected pre-OTA *IDN? reply: {idn!r}")
        meter = idn.split(",")[1].strip()
        if image_model and meter != image_model:
            raise RuntimeError(f"Image is for {image_model}, but the meter reports {meter!r}. Nothing was sent.")
        upt_before: float | None = None
        try:
            upt_before = float(cli.query("SYST:UPT?"))
        except (ValueError, OSError, ConnectionError):
            pass
        cli.send_line("SYST:DIAG ON")
        err = cli.query("SYST:ERR?")
        if not err.startswith("0,"):
            raise RuntimeError(f"SYST:DIAG ON failed: {err}")

        cli.send_line(f"SYST:OTA:BEGin {total_len},0x{file_crc:08X},{1 if clear_logs else 0}")
        err = cli.query("SYST:ERR?")
        if not err.startswith("0,"):
            raise RuntimeError(f"SYST:OTA:BEGin failed: {err}")

        offset = 0
        retries = 0
        while offset < total_len:
            sent_any = False
            for _ in range(window_lines):
                if offset >= total_len:
                    break
                chunk = image[offset : offset + CHUNK_BYTES]
                b64 = base64.b64encode(chunk).decode("ascii")
                line = f'SYST:OTA:DATA {offset},"{b64}"'
                if len(line) + 1 > 240:
                    raise AssertionError(f"SCPI OTA line exceeds 240 B: {len(line) + 1}")
                cli.send_line(line)
                offset += len(chunk)
                sent_any = True
            if not sent_any:
                break

            pos_resp = cli.query("SYST:OTA:POS?")
            parts = pos_resp.split(",")
            if len(parts) < 5:
                raise RuntimeError(f"Unexpected SYST:OTA:POS? reply: {pos_resp!r}")
            written = int(parts[1])
            if written != offset:
                retries += 1
                if retries > max_retries:
                    raise RuntimeError(
                        f"Exceeded {max_retries} window retries (written={written}, expected={offset})"
                    )
                offset = written

        cli.sock.settimeout(95.0)
        try:
            verify_resp = cli.query("SYST:OTA:VERify?")
        except (ConnectionError, TimeoutError, OSError):
            cli.close()
            verify_deadline = time.monotonic() + 95.0
            verify_resp = ""
            while time.monotonic() < verify_deadline:
                new_cli: ScpiClient | None = None
                try:
                    new_cli = ScpiClient(host, port, timeout=10.0)
                    stat = new_cli.query("SYST:OTA:STATus?")
                    parts = stat.split(",")
                    state = int(parts[0])
                    verified = int(parts[5]) if len(parts) >= 6 else 0
                    if state == 2 and verified == 1:
                        cli = new_cli
                        new_cli = None
                        verify_resp = f"1,stat:{stat}"
                        break
                    if state in (0, 4):
                        raise RuntimeError(f"SYST:OTA:VERify? failed (STATus={stat})")
                except (ConnectionError, TimeoutError, OSError, ValueError):
                    pass
                finally:
                    if new_cli is not None:
                        new_cli.close()
                time.sleep(poll_interval_s)
            if not verify_resp:
                raise TimeoutError("Timed out waiting for SYST:OTA:STATus? VERIFIED after gateway disconnect")
        cli.sock.settimeout(10.0)
        if not verify_resp.startswith("1,"):
            raise RuntimeError(f"SYST:OTA:VERify? failed: {verify_resp}")

        result = {"idn_before": idn, "verify": verify_resp}
        if commit:
            wait_s = commit_wait_s
            if idn.rstrip().endswith("0.6.0-scpi") and wait_s >= 5.0 and wait_s < 115.0:
                wait_s = 115.0
            cli.send_line("SYST:OTA:COMMit")
            cli.close()
            time.sleep(wait_s)
            post_poll_s = min(poll_interval_s, 3.0) if commit_wait_s < 1.0 else 3.0
            deadline = time.monotonic() + post_timeout_s
            while time.monotonic() < deadline:
                try:
                    c2 = ScpiClient(host, port, timeout=5.0)
                    try:
                        idn_after = c2.query("*IDN?")
                        if not _is_valid_idn(idn_after):
                            time.sleep(post_poll_s)
                            continue
                        if expect_version and expect_version not in idn_after:
                            raise RuntimeError(
                                f"Post-OTA *IDN? {idn_after!r} missing expected {expect_version!r}"
                            )
                        if upt_before is not None and upt_before > 30.0:
                            try:
                                upt_after = float(c2.query("SYST:UPT?"))
                                if upt_after >= upt_before:
                                    raise RuntimeError(
                                        f"Target did not reboot after OTA commit "
                                        f"(upt_before={upt_before:.3f}, upt_after={upt_after:.3f})"
                                    )
                                result["uptime_after"] = f"{upt_after:.3f}"
                            except (ValueError, OSError, ConnectionError):
                                pass
                        for k, qcmd in (("build_after", "SYST:INFo:BUILD?"),
                                        ("ota_last", "DIAG:OTA:LAST?")):
                            try:
                                result[k] = c2.query(qcmd)
                            except (OSError, ConnectionError):
                                pass
                        result["idn_after"] = idn_after
                        return result
                    finally:
                        c2.close()
                except (OSError, ConnectionError):
                    time.sleep(post_poll_s)
            raise TimeoutError("Timed out waiting for target reboot + *IDN? after OTA commit")
        return result
    finally:
        cli.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack or push T3O1 LZMA1 OTA images via BLE-SCPI.")
    ap.add_argument("--pack-only", action="store_true", help="Pack app.bin into .t3ota and exit")
    ap.add_argument("--app", type=pathlib.Path, required=True, help="Input app.bin or .t3ota file")
    ap.add_argument("--out", type=pathlib.Path, help="Output .t3ota file (for --pack-only)")
    ap.add_argument("--host", help="SCPI gateway hostname/IP")
    ap.add_argument("--port", type=int, default=5027, help="SCPI gateway TCP port (default: 5027)")
    ap.add_argument("--commit", action="store_true", help="Execute SYST:OTA:COMMit after VERify?")
    ap.add_argument("--clear-logs", action="store_true", help="Delete /log/* before staging")
    ap.add_argument("--commit-wait", type=float, default=75.0, help="Silent wait after COMMit (default: 75s)")
    ap.add_argument("--post-timeout", type=float, default=180.0, help="Post-commit reconnect timeout (default: 180s)")
    ap.add_argument("--expect-version", default=None, help="Require substring in post-OTA *IDN?")
    args = ap.parse_args()

    raw = args.app.read_bytes()
    if raw[:4] == T3O1_MAGIC:
        image = raw
        meta = {
            "total_len": len(image),
            "file_crc32": zlib.crc32(image) & 0xFFFFFFFF,
            "comp_len": struct.unpack_from("<I", image, 12)[0],
            "app_len": struct.unpack_from("<I", image, 16)[0],
        }
    else:
        image, meta = pack_t3o1_bytes(raw)

    if args.pack_only:
        if not args.out:
            ap.error("--out is required with --pack-only")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(image)
        print(
            f"[t3_ota_push] Packed {args.out}: total={meta['total_len']} B "
            f"(comp={meta['comp_len']} B, app={meta['app_len']} B, "
            f"crc32=0x{meta['file_crc32']:08X})"
        )
        return 0

    if not args.host:
        ap.error("--host is required unless --pack-only is set")

    image_model = detect_image_model(raw)
    if image_model is None:
        ap.error("cannot tell which meter this image is for")

    res = push_ota(
        args.host,
        args.port,
        image,
        commit=args.commit,
        clear_logs=args.clear_logs,
        commit_wait_s=args.commit_wait,
        post_timeout_s=args.post_timeout,
        expect_version=args.expect_version,
        image_model=image_model,
    )
    print(f"[t3_ota_push] Success: {res}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
