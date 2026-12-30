#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
Zero-dependency RFC 6455 WebSocket <-> Raw TCP SCPI bridge for `web/console.html`.

Forwards newline-delimited SCPI commands between a browser WebSocket client
(default ws://127.0.0.1:8080) and a raw TCP SCPI endpoint such as
`t3-ble-gateway.py` (default tcp://127.0.0.1:5026, or e.g. --tcp-host <pi> --tcp-port 5028).

Security hardening:
  - Validates HTTP Origin against a strict loopback allowlist by default
    (blocks Cross-Site WebSocket Hijacking / CSWSH from untrusted web pages).
  - Requires a valid Sec-WebSocket-Key header before upgrading.
  - Enforces a strict 4096-byte maximum WebSocket frame payload length.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import functools
import hashlib
import http.server
import pathlib
import struct
import threading
import urllib.parse

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_WS_FRAME_BYTES = 4096
DEFAULT_ALLOWED_HOSTS = frozenset({"127.0.0.1", "localhost", "::1"})


def is_origin_allowed(
    origin: str,
    allow_null_origin: bool = False,
    extra_hosts: set[str] | frozenset[str] | None = None,
) -> bool:
    if not origin:
        return False
    if origin.lower() == "null":
        return allow_null_origin
    parsed = urllib.parse.urlparse(origin)
    if parsed.scheme not in ("http", "https"):
        return False
    host = (parsed.hostname or "").lower()
    if not host:
        return False
    allowed = DEFAULT_ALLOWED_HOSTS if not extra_hosts else (DEFAULT_ALLOWED_HOSTS | {h.lower() for h in extra_hosts})
    return host in allowed


def ws_frame(text: str, opcode: int = 0x1) -> bytes:
    data = text.encode("utf-8") if isinstance(text, str) else text
    n = len(data)
    fin_op = 0x80 | (opcode & 0x0F)
    if n < 126:
        hdr = struct.pack("!BB", fin_op, n)
    elif n < 65536:
        hdr = struct.pack("!BBH", fin_op, 126, n)
    else:
        hdr = struct.pack("!BBQ", fin_op, 127, n)
    return hdr + data


def ws_close_frame(code: int = 1000, reason: str = "") -> bytes:
    payload = struct.pack("!H", code) + reason.encode("utf-8")[:123]
    return ws_frame(payload, opcode=0x8)


async def ws_read_message(
    reader: asyncio.StreamReader,
    writer: asyncio.StreamWriter | None = None,
) -> tuple[str | None, str | None]:
    """Read next WebSocket text message.

    Returns (text, error_reason). Returns (None, None) on clean EOF/close,
    or (None, "frame_too_large") when frame length exceeds MAX_WS_FRAME_BYTES.
    """
    while True:
        try:
            hdr = await reader.readexactly(2)
        except asyncio.IncompleteReadError:
            return None, None
        opcode = hdr[0] & 0x0F
        masked = (hdr[1] & 0x80) != 0
        length = hdr[1] & 0x7F
        try:
            if length == 126:
                length = struct.unpack("!H", await reader.readexactly(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", await reader.readexactly(8))[0]
        except asyncio.IncompleteReadError:
            return None, None

        if length > MAX_WS_FRAME_BYTES:
            if writer is not None:
                try:
                    writer.write(ws_close_frame(1009, "Frame too large"))
                    await writer.drain()
                except OSError:
                    pass
            return None, "frame_too_large"

        try:
            mask = await reader.readexactly(4) if masked else b"\x00\x00\x00\x00"
            payload = bytearray(await reader.readexactly(length))
        except asyncio.IncompleteReadError:
            return None, None

        if masked:
            for i in range(length):
                payload[i] ^= mask[i & 3]

        if opcode == 0x8:  # close
            return None, None
        if opcode == 0x9:  # ping -> pong
            if writer is not None:
                try:
                    writer.write(ws_frame(bytes(payload), opcode=0xA))
                    await writer.drain()
                except OSError:
                    return None, None
            continue
        if opcode == 0xA:  # pong
            continue
        if opcode in (0x1, 0x0):  # text / continuation
            return payload.decode("utf-8", errors="replace"), None
        return None, "unsupported_opcode"


async def handle_client(
    reader: asyncio.StreamReader,
    writer: asyncio.StreamWriter,
    tcp_host: str,
    tcp_port: int,
    allow_null_origin: bool = False,
    extra_hosts: set[str] | frozenset[str] | None = None,
) -> None:
    try:
        req = await reader.readuntil(b"\r\n\r\n")
    except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, OSError):
        writer.close()
        return

    lines = req.decode("latin1").split("\r\n")
    headers: dict[str, str] = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            headers[k.strip().lower()] = v.strip()

    key = headers.get("sec-websocket-key", "")
    origin = headers.get("origin", "")
    if not key or len(key) < 16 or len(key) > 64:
        writer.write(b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n")
        await writer.drain()
        writer.close()
        return
    if not is_origin_allowed(origin, allow_null_origin, extra_hosts):
        writer.write(b"HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n")
        await writer.drain()
        writer.close()
        return

    try:
        scpi_r, scpi_w = await asyncio.wait_for(
            asyncio.open_connection(tcp_host, tcp_port),
            timeout=5.0,
        )
    except (OSError, asyncio.TimeoutError):
        writer.write(b"HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n")
        await writer.drain()
        writer.close()
        return

    accept = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
    writer.write(
        (
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
        ).encode()
    )
    await writer.drain()

    async def tcp_to_ws() -> None:
        try:
            while True:
                line = await scpi_r.readline()
                if not line:
                    break
                writer.write(ws_frame(line.decode("utf-8", errors="replace").rstrip("\r\n")))
                await writer.drain()
        except (OSError, asyncio.CancelledError):
            pass

    async def ws_to_tcp() -> None:
        try:
            while True:
                msg, _err = await ws_read_message(reader, writer)
                if msg is None:
                    break
                scpi_w.write((msg.strip() + "\n").encode("utf-8"))
                await scpi_w.drain()
        except (OSError, asyncio.CancelledError):
            pass

    t_down = asyncio.create_task(tcp_to_ws())
    t_up = asyncio.create_task(ws_to_tcp())
    try:
        _done, pending = await asyncio.wait(
            {t_down, t_up},
            return_when=asyncio.FIRST_COMPLETED,
        )
        for p in pending:
            p.cancel()
        await asyncio.gather(*pending, return_exceptions=True)
    finally:
        scpi_w.close()
        writer.close()


class _QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args) -> None:  # noqa: A002
        return


def start_static_http(bind_host: str, http_port: int, directory: pathlib.Path) -> http.server.ThreadingHTTPServer:
    handler = functools.partial(_QuietHandler, directory=str(directory))
    httpd = http.server.ThreadingHTTPServer((bind_host, http_port), handler)
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    return httpd


async def run_bridge(
    ws_host: str,
    ws_port: int,
    tcp_host: str,
    tcp_port: int,
    allow_null_origin: bool = False,
    extra_hosts: set[str] | frozenset[str] | None = None,
) -> asyncio.AbstractServer:
    return await asyncio.start_server(
        lambda r, w: handle_client(r, w, tcp_host, tcp_port, allow_null_origin, extra_hosts),
        ws_host,
        ws_port,
    )


async def main() -> None:
    ap = argparse.ArgumentParser(
        description="RFC 6455 WebSocket <-> Raw TCP SCPI bridge for ATORCH T3 web console"
    )
    ap.add_argument("--ws-host", default="127.0.0.1", help="WebSocket listen address (default: 127.0.0.1)")
    ap.add_argument("--ws-port", type=int, default=8080, help="WebSocket listen port (default: 8080)")
    ap.add_argument("--tcp-host", default="127.0.0.1", help="Target SCPI TCP host (default: 127.0.0.1)")
    ap.add_argument("--tcp-port", type=int, default=5026, help="Target SCPI TCP port (default: 5026)")
    ap.add_argument(
        "--http-port",
        type=int,
        default=0,
        help="Optional static HTTP port to serve web/ alongside the WebSocket bridge (default: 0 = disabled)",
    )
    ap.add_argument(
        "--allow-null-origin",
        action="store_true",
        help="Allow Origin: null (only if opening web/console.html directly from file://)",
    )
    ap.add_argument(
        "--allow-origin-host",
        action="append",
        default=[],
        help="Additional allowed Origin hostname/IP for LAN Safari access (repeatable)",
    )
    args = ap.parse_args()

    extra = set(args.allow_origin_host)
    if args.ws_host not in ("127.0.0.1", "0.0.0.0", "::", "::1"):
        extra.add(args.ws_host)

    httpd = None
    if args.http_port > 0:
        web_dir = pathlib.Path(__file__).resolve().parent
        httpd = start_static_http(args.ws_host, args.http_port, web_dir)
        print(f"[ws_bridge] http://{args.ws_host}:{args.http_port}/console.html -> {web_dir}")

    srv = await run_bridge(
        args.ws_host,
        args.ws_port,
        args.tcp_host,
        args.tcp_port,
        args.allow_null_origin,
        extra,
    )
    print(f"[ws_bridge] ws://{args.ws_host}:{args.ws_port} <-> tcp://{args.tcp_host}:{args.tcp_port}")
    try:
        async with srv:
            await srv.serve_forever()
    finally:
        if httpd is not None:
            httpd.shutdown()


if __name__ == "__main__":
    asyncio.run(main())
