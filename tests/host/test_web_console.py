#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""Host tests for web/ (ZGraph asset, console.html invariants, ws_bridge.py RFC 6455 & CSWSH)."""

from __future__ import annotations

import asyncio
import base64
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
WEB_DIR = REPO_ROOT / "web"
GRAPH_MIN = WEB_DIR / "graph_canvas.min.js"
CONSOLE_HTML = WEB_DIR / "console.html"
INDEX_HTML = WEB_DIR / "index.html"
MANIFEST_JSON = WEB_DIR / "manifest.json"
WS_BRIDGE_PY = WEB_DIR / "ws_bridge.py"

EXPECTED_GRAPH_SHA256 = "28299028a585388a4dcc6107a51548060e5d125ae66586f4e9c144761f26bf67"


def _load_ws_bridge():
    spec = importlib.util.spec_from_file_location("t3_ws_bridge", WS_BRIDGE_PY)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


ws_bridge = _load_ws_bridge()


def _client_ws_frame(payload: bytes, opcode: int = 0x1, mask_key: bytes = b"\x12\x34\x56\x78") -> bytes:
    n = len(payload)
    first = 0x80 | (opcode & 0x0F)
    if n < 126:
        hdr = struct.pack("!BB", first, 0x80 | n)
    elif n < 65536:
        hdr = struct.pack("!BBH", first, 0x80 | 126, n)
    else:
        hdr = struct.pack("!BBQ", first, 0x80 | 127, n)
    masked = bytes(payload[i] ^ mask_key[i & 3] for i in range(n))
    return hdr + mask_key + masked


async def _read_server_ws_frame(reader: asyncio.StreamReader) -> tuple[int, bytes]:
    hdr = await asyncio.wait_for(reader.readexactly(2), timeout=2.0)
    opcode = hdr[0] & 0x0F
    length = hdr[1] & 0x7F
    if length == 126:
        length = struct.unpack("!H", await asyncio.wait_for(reader.readexactly(2), timeout=2.0))[0]
    elif length == 127:
        length = struct.unpack("!Q", await asyncio.wait_for(reader.readexactly(8), timeout=2.0))[0]
    data = await asyncio.wait_for(reader.readexactly(length), timeout=2.0)
    return opcode, data


class TestWebAssetsAndConsole(unittest.TestCase):
    def test_graph_canvas_bundle_integrity(self) -> None:
        self.assertTrue(GRAPH_MIN.is_file(), "web/graph_canvas.min.js missing")
        raw = GRAPH_MIN.read_bytes()
        self.assertLessEqual(len(raw), 16384, "graph_canvas.min.js exceeds 16 KiB budget")
        self.assertEqual(len(raw), 9956)
        digest = hashlib.sha256(raw).hexdigest()
        self.assertEqual(digest, EXPECTED_GRAPH_SHA256)
        text = raw.decode("utf-8")
        self.assertIn("ZGraph", text)
        self.assertIn("formatCsv", text)

        # Cross-check against sibling z-comp/graphing repo only when present locally (CI omits it)
        sibling = REPO_ROOT.parent.parent / "z-comp" / "graphing" / "web" / "graph_canvas.min.js"
        if sibling.is_file():
            self.assertEqual(raw, sibling.read_bytes(), "web/graph_canvas.min.js diverged from z-comp/graphing")

    def test_manifest_and_index(self) -> None:
        manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
        self.assertEqual(manifest.get("start_url"), "./console.html")
        self.assertEqual(manifest.get("display"), "standalone")
        self.assertIn("T3", manifest.get("name", ""))

        idx = INDEX_HTML.read_text(encoding="utf-8")
        self.assertIn("./console.html", idx)
        self.assertIn("./manifest.json", idx)

    def test_console_invariants_and_js_syntax(self) -> None:
        html = CONSOLE_HTML.read_text(encoding="utf-8")
        self.assertIn('<script src="./graph_canvas.min.js"></script>', html)

        # NUS UUIDs & WebBLE requestDevice synchronous ordering (zero prior await)
        for uuid in (
            "6e400001-b5a3-f393-e0a9-e50e24dcca9e",
            "6e400002-b5a3-f393-e0a9-e50e24dcca9e",
            "6e400003-b5a3-f393-e0a9-e50e24dcca9e",
            "6e400004-b5a3-f393-e0a9-e50e24dcca9e",
        ):
            self.assertIn(uuid, html)

        m = re.search(r"function connectBleSync\b[\s\S]*?navigator\.bluetooth\.requestDevice\(", html)
        self.assertIsNotNone(m, "connectBleSync must call navigator.bluetooth.requestDevice")
        assert m is not None
        self.assertNotIn("await ", m.group(0), "Zero await allowed before navigator.bluetooth.requestDevice()")

        # Listener must be attached before startNotifications()
        tx_idx = html.index("bleTx.addEventListener('characteristicvaluechanged'")
        tx_start = html.index("bleTx.startNotifications()")
        self.assertLess(tx_idx, tx_start)
        ev_idx = html.index("bleEvt.addEventListener('characteristicvaluechanged'")
        ev_start = html.index("bleEvt.startNotifications()")
        self.assertLess(ev_idx, ev_start)

        # Dual ZGraph windows, sync, NaN handling, and safety modals
        for needle in (
            "[1, 6, 12, 30, 60, 240]",
            "setExternalCursor",
            "onCursor",
            "setTrace",
            "setZoom",
            "setPaused",
            "stepCursor",
            "clearPin",
            "setChannelVisible",
            "formatCsv",
            "DATA:LOG:READ?",
            "ZERO CURRENT?",
            "Remove the load first",
            "9e36",
            "DISP:THEM",
            "DISP:UNIT",
            "BLACK",
            'id="pLock"',
            'id="bLockOn"',
            'id="bLockOff"',
            "SYST:LOCK ON",
            "SYST:LOCK OFF",
            "SYST:LOCK?",
            "SYST:LOCK:REAS?",
        ):
            self.assertIn(needle, html)

        # Extract inline script and validate syntax (via node --check when installed, plus bracket check)
        scripts = re.findall(r"<script>([\s\S]*?)</script>", html)
        self.assertEqual(len(scripts), 1, "Expected exactly one inline <script> block")
        js = scripts[0]

        node_bin = shutil.which("node")
        if node_bin:
            with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as tf:
                tf.write(js)
                tmp_path = tf.name
            try:
                res = subprocess.run([node_bin, "--check", tmp_path], capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, f"node --check failed: {res.stderr}")
                res2 = subprocess.run([node_bin, "--check", str(GRAPH_MIN)], capture_output=True, text=True)
                self.assertEqual(res2.returncode, 0, f"node --check graph_canvas.min.js failed: {res2.stderr}")
            finally:
                os.unlink(tmp_path)
        else:
            # Pure-Python sanity check: verify script closes cleanly and has no stray </script>
            self.assertIn("window.T3Console", js)
            self.assertTrue(js.strip().endswith("})();"))


class TestWsBridge(unittest.TestCase):
    def test_origin_allowlist(self) -> None:
        self.assertTrue(ws_bridge.is_origin_allowed("http://127.0.0.1:8088", False))
        self.assertTrue(ws_bridge.is_origin_allowed("http://localhost:8088", False))
        self.assertTrue(ws_bridge.is_origin_allowed("https://[::1]:8443", False))
        self.assertFalse(ws_bridge.is_origin_allowed("", False))
        self.assertFalse(ws_bridge.is_origin_allowed("null", False))
        self.assertTrue(ws_bridge.is_origin_allowed("null", True))
        self.assertFalse(ws_bridge.is_origin_allowed("https://evil.example", False))
        self.assertFalse(ws_bridge.is_origin_allowed("http://127.0.0.1.evil.example", False))
        self.assertFalse(ws_bridge.is_origin_allowed("file:///tmp/x.html", False))
        self.assertTrue(ws_bridge.is_origin_allowed("http://192.0.2.10:8088", False, {"192.0.2.10"}))

    def test_ws_bridge_roundtrip_cswsh_and_oversize(self) -> None:
        async def scenario() -> None:
            received_cmds: list[str] = []

            async def mock_scpi(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
                try:
                    while True:
                        line = await reader.readline()
                        if not line:
                            break
                        cmd = line.decode("utf-8").strip()
                        received_cmds.append(cmd)
                        if cmd == "*IDN?":
                            writer.write(b"ATORCH,T3,AABBCCDDEEFF,0.6.2-scpi\n")
                        elif cmd == "FETCh?":
                            writer.write(b"5.010000,0.500000,2.505000,0.010000,0.050000,0.1200,0.1300,31.5\n")
                        elif cmd == "SYST:ERR?":
                            writer.write(b'0,"No error"\n')
                        else:
                            writer.write(b"OK\n")
                        await writer.drain()
                finally:
                    writer.close()

            tcp_srv = await asyncio.start_server(mock_scpi, "127.0.0.1", 0)
            tcp_port = tcp_srv.sockets[0].getsockname()[1]
            ws_srv = await ws_bridge.run_bridge("127.0.0.1", 0, "127.0.0.1", tcp_port, False)
            ws_port = ws_srv.sockets[0].getsockname()[1]

            try:
                # 1. Disallowed Origin -> 403 Forbidden (CSWSH defense)
                r, w = await asyncio.open_connection("127.0.0.1", ws_port)
                key = base64.b64encode(b"0123456789abcdef").decode()
                w.write(
                    (
                        "GET / HTTP/1.1\r\n"
                        f"Host: 127.0.0.1:{ws_port}\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Origin: https://attacker.example\r\n"
                        f"Sec-WebSocket-Key: {key}\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n"
                    ).encode()
                )
                await w.drain()
                resp = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), timeout=2.0)
                self.assertIn(b"403 Forbidden", resp)
                w.close()

                # 2. Missing Sec-WebSocket-Key -> 400 Bad Request
                r, w = await asyncio.open_connection("127.0.0.1", ws_port)
                w.write(
                    (
                        "GET / HTTP/1.1\r\n"
                        f"Host: 127.0.0.1:{ws_port}\r\n"
                        "Origin: http://127.0.0.1:8088\r\n\r\n"
                    ).encode()
                )
                await w.drain()
                resp = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), timeout=2.0)
                self.assertIn(b"400 Bad Request", resp)
                w.close()

                # 3. Valid handshake + bidirectional SCPI round-trip + Ping/Pong
                r, w = await asyncio.open_connection("127.0.0.1", ws_port)
                w.write(
                    (
                        "GET / HTTP/1.1\r\n"
                        f"Host: 127.0.0.1:{ws_port}\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Origin: http://127.0.0.1:8088\r\n"
                        f"Sec-WebSocket-Key: {key}\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n"
                    ).encode()
                )
                await w.drain()
                resp = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), timeout=2.0)
                self.assertIn(b"101 Switching Protocols", resp)
                exp_accept = base64.b64encode(hashlib.sha1((key + ws_bridge.GUID).encode()).digest()).decode()
                self.assertIn(f"Sec-WebSocket-Accept: {exp_accept}".encode(), resp)

                # Ping -> Pong
                w.write(_client_ws_frame(b"hi", opcode=0x9))
                await w.drain()
                op, data = await _read_server_ws_frame(r)
                self.assertEqual(op, 0xA)
                self.assertEqual(data, b"hi")

                # *IDN? and FETCh?
                w.write(_client_ws_frame(b"*IDN?"))
                await w.drain()
                op, data = await _read_server_ws_frame(r)
                self.assertEqual(op, 0x1)
                self.assertEqual(data.decode(), "ATORCH,T3,AABBCCDDEEFF,0.6.2-scpi")

                w.write(_client_ws_frame(b"FETCh?"))
                await w.drain()
                op, data = await _read_server_ws_frame(r)
                self.assertEqual(op, 0x1)
                self.assertTrue(data.decode().startswith("5.010000,0.500000,"))

                # 4. Oversized frame (> 4096 B) rejected with Close 1009 and NOT forwarded to TCP
                before_cnt = len(received_cmds)
                w.write(_client_ws_frame(b"A" * (ws_bridge.MAX_WS_FRAME_BYTES + 1)))
                await w.drain()
                op, data = await _read_server_ws_frame(r)
                self.assertEqual(op, 0x8)
                self.assertEqual(struct.unpack("!H", data[:2])[0], 1009)
                await asyncio.sleep(0.05)
                self.assertEqual(len(received_cmds), before_cnt)
                w.close()
            finally:
                ws_srv.close()
                tcp_srv.close()
                await ws_srv.wait_closed()
                await tcp_srv.wait_closed()

        asyncio.run(scenario())

    def test_vendor_graphing_parity(self):
        vendor_dir = REPO_ROOT / "vendor" / "graphing"
        files = ["graph_cascade.h", "graph_cascade.c", "graph_view.h", "graph_view.c"]
        for name in files:
            vp = vendor_dir / name
            self.assertTrue(vp.is_file(), f"missing vendored {name}")
            self.assertGreater(vp.stat().st_size, 0)
        self.assertTrue((vendor_dir / "NOTICE.md").is_file())

        upstream_root = REPO_ROOT.parent.parent / "z-comp" / "graphing"
        if upstream_root.is_dir():
            for name in files:
                sub = "include" if name.endswith(".h") else "src"
                up = upstream_root / sub / name
                self.assertTrue(up.is_file(), f"missing upstream {up}")
                v_sha = hashlib.sha256((vendor_dir / name).read_bytes()).hexdigest()
                u_sha = hashlib.sha256(up.read_bytes()).hexdigest()
                self.assertEqual(v_sha, u_sha, f"SHA-256 mismatch for {name}")


if __name__ == "__main__":
    unittest.main()
