# WebBLE & WebSocket `ZGraph` Console (`web/`)

The **`web/`** directory provides a zero-build, zero-dependency browser console for the **ATORCH T3 Open Firmware** (`0 B` firmware Flash / `.bss` cost on the meter), powered by `z-comp/graphing` (`web/graph_canvas.min.js`, `9,956 B` raw).

It supports two transports out of the box:
1. **Direct Web Bluetooth (WebBLE)** over the T3's Nordic UART Service (`6E400001..0004`) — works directly from **GitHub Pages** (`https://`), a local HTTP server, **Desktop / Android Chrome or Edge**, and **iOS / iPadOS Bluefy**.
2. **Local or LAN WebSocket (`web/ws_bridge.py`)** forwarding newline-delimited SCPI to `t3-ble-gateway.py` (raw TCP `:5026`+) — works in **macOS / iOS Safari**, Firefox, and any browser on the LAN without Web Bluetooth.

---

## 1. Quick Start

### Option A — Local HTTP + WebSocket Bridge (`t3-ble-gateway.py`)
Start `web/ws_bridge.py` with `--http-port` so a single zero-dependency Python 3 process serves both `web/` and the RFC 6455 WebSocket bridge:

```bash
python3 web/ws_bridge.py \
  --ws-host 127.0.0.1 --ws-port 8080 \
  --http-port 8088 \
  --tcp-host <pi-gateway-host> --tcp-port 5026
```

Open **`http://127.0.0.1:8088/console.html?ws=ws://127.0.0.1:8080`** in any browser and click **Connect**.

To serve static files separately instead of `--http-port`:

```bash
python3 -m http.server 8088 --directory web --bind 127.0.0.1
python3 web/ws_bridge.py --ws-port 8080 --tcp-host <pi-gateway-host> --tcp-port 5026
```

### Option B — Direct WebBLE (Desktop/Android Chrome, Edge, or iOS Bluefy)
Serve `web/` over HTTPS (such as **GitHub Pages**, pointing at `web/index.html` → `web/console.html`) or `http://localhost:8088`:

1. Select **`WebBLE (T3 / NUS)`** (or **`WebBLE (All BLE devices)`** if your browser filters custom 128-bit UUIDs).
2. Click **Connect**. The console calls `navigator.bluetooth.requestDevice(...)` synchronously inside the click handler (zero prior `await`) for iOS Bluefy and Safari-Beacio compatibility.
3. Choose your meter (`T3_MTR`). On connect, the console queries `*IDN?` / `SYST:INF:BUILD?`, syncs the meter's UTC clock (`SYST:DATE` + `SYST:TIME`) if `SYST:TIME:SYNC?` is `0`, subscribes to `6E400003` (SCPI replies) and `6E400004` (live event notifications, falling back to `SYST:LOG:POP?` if unavailable), and begins polling `FETCh?`.

### Option C — LAN Safari / iPadOS via `ws_bridge.py`
When accessing the console from another device on a trusted LAN (for example, iOS/iPadOS Safari), bind `ws_bridge.py` to your host LAN IP and explicitly allowlist that host in the CSWSH `Origin` check:

```bash
python3 web/ws_bridge.py \
  --ws-host 192.0.2.10 --ws-port 8080 \
  --http-port 8088 \
  --allow-origin-host 192.0.2.10 \
  --tcp-host <pi-gateway-host> --tcp-port 5026
```

Then open `http://192.0.2.10:8088/console.html` in Safari (the console automatically targets `ws://192.0.2.10:8080`). Use only on a trusted LAN or WireGuard VPN; never expose `:8080` or `:5026` directly to the internet.

---

## 2. Features & 70+ Ergonomics

- **High-Contrast Legibility & Large Targets:** Dark theme (`>= 4.5:1` contrast), `36 px` tabular-monospace hero `V` / `A` / `W` cards with orientation-aware flow pill (`▲ IN→OUT`, `▼ OUT→IN`, `● ZERO`), secondary strip (`Ah`, `Wh`, `HhMMmSS` session uptime, `D+`, `D-`, `°C`, `hPa`/`m`, live `RAM0` free heap), and `>= 48 px` touch buttons with `2 px` borders.
- **Dual Crosshair-Synchronized `ZGraph` Charts:**
  - **Power Chart:** `V` (left axis), `I` (right axis), `P` (far-right axis).
  - **USB & Thermal Chart:** `D+` and `D-` (shared left axis), `Temp °C` (right axis; SCPI NaN `>= 9e36` maps cleanly to `null` breaks).
  - **Window Ladder:** `1s`, `6s`, `12s`, `30s` (default), `60s`, `240s` (`setZoom` synced across both charts).
  - **Inspection & Export:** `HOLD / LIVE`, `◀◀` / `◀` / `▶` / `▶▶` cursor stepping (`onCursor` + `setExternalCursor` keep both canvases time-locked), `UNPIN`, per-channel visibility toggles (`V`, `I`, `P`, `D+`, `D-`, `Temp`), adaptive poll cadence (`200` / `500` / `1000 ms` with automatic RTT backoff), and combined 6-channel RFC 4180 **CSV** export.
- **Standalone Flash Logger (`DATA:LOG:*`) Backfill:**
  - Displays live `DATA:LOG:STATus?` and `MMEM:STATus?` usage.
  - **`Load Flash Log`** pages `DATA:LOG:READ? <start>,3` with progress feedback, adjusts `gapThreshold_s` to `max(2.5, 2.5 × interval_s)`, loads records into both `ZGraph` canvases (`setTrace`), and provides **`Return to Live`** (`setTrace(null)`).
- **Safe Confirmation Modals (1-Second Hold):**
  - **`ZERO I` (`SENSe:CURRent:ZERO`):** Opens a prominent **`ZERO CURRENT?`** modal instructing **`Remove the load first`** and requires a continuous `1.0 s` press-and-hold (`Cancel` aborts with zero SCPI traffic).
  - **`RESET STATS`**, **`Start Flash Log`**, **`Stop Flash Log`**, and **`Clear Flash Log`** also require a `1.0 s` hold-to-confirm modal.
- **Controls, Events & Raw SCPI:** Quick settings for `INA226 AVG` (`1..128`), `SAMPling:RATE` (`10..500 Hz`), `DEADband`, `CURRent:REVerse` (`AUTO / ON / OFF` + live `BOARD?` readout), `DISPlay:ROTation`, `DISPlay:HOME` (`HERO / MINMAX / BIG`), `DISPlay:THEMe` (`CLASSIC / BLACK / DARK / LIGHT / AMBER / GREEN / VIOLET`), `DISPlay:UNITs` (`ON / OFF`), **`SYSTem:LOCK` local touch/button lock** (`Lock Meter Touch` / `Unlock Meter Touch`, live `SYST:LOCK:REASon?` readout, and top-bar `LOCK` status pill), `DISPlay:TEXT` operator popup test/clear, live Event Log (`6E400004` or `SYST:LOG:POP?`), and a raw SCPI terminal with shortcut queries (`*IDN?`, `SYST:ERR?`, `SYST:DIAG:MEM:PEAK?`, `SYST:DIAG:STACk?`, `DATA:LOG:STAT?`, `DIAG:OTA:LAST?`).

---

## 3. `ws_bridge.py` Security Hardening

- **CSWSH Defense (`Origin` Allowlist):** Rejects WebSocket upgrades with `403 Forbidden` unless the HTTP `Origin` header is an `http`/`https` loopback host (`127.0.0.1`, `localhost`, `[::1]`) or explicitly passed via `--allow-origin-host`. `Origin: null` (`file://`) is rejected by default unless `--allow-null-origin` is set.
- **Handshake & Frame Guards:** Requires a valid `Sec-WebSocket-Key` (`16..64` chars, else `400 Bad Request`) and enforces a strict **`4,096 B`** maximum WebSocket frame length (rejecting oversized frames with RFC 6455 close code `1009` without forwarding to TCP).

---

## 4. Automated Verification

Run the standalone host test suite (including `tests/host/test_web_console.py`, which validates `web/graph_canvas.min.js` integrity, `web/console.html` WebBLE/ZGraph/modal invariants, and `web/ws_bridge.py` RFC 6455 round-trips, `403` CSWSH rejection, and `> 4096 B` frame rejection):

```bash
make -C tests/host clean test-all
```
