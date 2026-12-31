# ATORCH T3 Open Firmware — Native SCPI over BLE & LAN VISA Gateway

[![CI](https://github.com/ksstech/ate-atorch-t3-open/actions/workflows/ci.yml/badge.svg)](https://github.com/ksstech/ate-atorch-t3-open/actions/workflows/ci.yml)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL_v3-blue.svg)](LICENSE)
[![Protocol: IEEE 488.2 / SCPI-99](https://img.shields.io/badge/Protocol-SCPI--99%20%2F%20IEEE%20488.2-brightgreen.svg)](docs/scpi/command-reference.md)
[![Transport: BLE NUS + TCP VISA](https://img.shields.io/badge/Transport-BLE%20NUS%20%2B%20TCP%20VISA-orange.svg)](docs/scpi/pi-gateway.md)
[![MCU: JieLi AC707N / BR35](https://img.shields.io/badge/MCU-JieLi%20AC707N%20(BR35)-informational.svg)](docs/hardware/ac707n-br35-technical-notes.md)

Open-source, modular, zero-LVGL firmware for the **ATORCH T3 USB-C power meter** (tested on stock `V2.0.4`, JieLi AC707N / BR35 + TI `INA226` + `SC7A20` + `ENS220`/`BMP280` + `CST816D` touch + `ST7789V` 240×240 IPS LCD).

Turns an inexpensive USB-C power meter into a **bench-grade, SCPI-99 / IEEE 488.2 programmable instrument** over **Bluetooth Low Energy (Nordic UART Service, 517-byte MTU)** and **LAN raw TCP VISA (`TCPIP::<host>::5026::SOCKET`)** — compatible with **PyVISA**, **LabVIEW**, **MATLAB**, and automated test equipment (**ATE**) pipelines.

---

## Key Features
- **Native IEEE 488.2 / SCPI-99 over BLE (NUS):** Powered by [`ksstech/scpi`](https://github.com/ksstech/scpi) (`*IDN?`, `*RST`, `*TST?`, `MEAS:VOLT?`, `MEAS:CURR?`, `MEAS:POW?`, `MEAS:RES?`, `MEAS:VOLT:RIPP?`, `MEAS:FREQ:RIPP?`, `MEAS:PRES?`, `MEAS:ALT?`, `MEAS:ORI?`, `MEAS:VIB:*`, `MEAS:MIC:*`, `FETCh?`, `SENS:CURR:ZERO`, `SENS:CURR:DEAD`, `SENS:AVER:COUN`, `SENS:AVER:CTIM`, `SENS:SAMP:RATE`, `SENS:ACC:CAL`, `SENS:RIPP:CAL`, `CAL:STOR`, `CAL:LOAD`, `CAL:STAT?`, `CAL:OEM?`, `MMEM:STAT?`, `MMEM:CAT?`, `MMEM:DATA:HEX?`, `MMEM:DEL`, `MMEM:FORM`, `DATA:LOG:*`, `SYST:INF:URL?`, `SYST:INF:BUILD?`, `SYST:REBoot`, `SYST:LOCK`, `SYST:DIAG`, `SYST:DEB:LEV`, `DIAG:OTA:LAST?`, `DIAG:CRASh?`, `DIAG:CRASh:CLEar`, `DISP:HOME`, `DISP:ROT`, `DISP:TEXT`, etc.).
- **On-Device `704 KiB` LittleFS & Standalone Data Logger (`0x140000..0x1EFFFF`):** Zero-heap (`-DLFS_NO_MALLOC`) wear-leveled LittleFS (`v2.11.3`) partition with zero-jitter `24 B` CRC-8 binary measurement logging (`> 8 hours` at `1 Hz`, `CIRCular` `/log/meas.old` rotation or `STOP` ceiling, survives BLE disconnects) and non-stealing `/log/events.csv` audit mirroring.
- **On-Device `3×3` SCPI Help UI & `SYSTem:HELP?` (`ksstech/help`):** Vendored zero-heap `ksstech/help` XIP HTML engine (`vendor/help/`, `firmware/core/t3_help.{h,c}`) with dynamic `SYST:DIAG` `data-sec` filtering, driving a `3×3` subsystem touch matrix (`PAGE_HELP` via `ABOUT` → `HELP`) → color-coded scrollable `5×7` leaf (`PAGE_HELP_TOPIC`) and single-line PyVISA-safe `SYSTem:HELP:TOPics?` / `SYSTem:HELP?` queries.
- **Stage-Verify-Then-RAM-Commit BLE SCPI OTA (`T3O1` + `LZMA1`):** Stages `LZMA1`-compressed (`32 KiB` dict, `~60%` ratio) `T3O1` images into `/ota/stage.bin` via `SYSTem:OTA:{BEGin,DATA,POS?,VERify?,COMMit,ABORt,STATus?}` and `scripts/t3_ota_push.py` for live in-service wireless upgrades without disconnecting load power, dry-runs raw NOR `extents[]` + `LZMA1` verification, preserves `54,048 B` OEM `res`, and flashes `0x005000..` from an XIP-free `AT(.volatile_ram_code)` SPI0 RAM commit routine.
- **Clean BLE NUS Radio & Persistent Peer-MAC Allowlist:** Exposes solely the 128-bit BLE Nordic UART Service (`6E400001..0005`, legacy unauthenticated ATorch `0xFFE0` binary GATT service removed in `v0.6.0`) with an optional default-open, LittleFS-persisted (`4`-entry `/cfg/ble_acl.bin`) central peer-MAC allowlist (`SYST:COMM:BLE:PEER?|ACL*` + local `PAGE_SETTINGS` anti-lockout clear), while keeping the USB EP0 live-log / UBOOT hook (`0483:5B50` on running custom firmware — base `0x5750` + SDK HID class offset in `user_setup.c`; stock APP / HID-IAP uses `0483:5750`), MAC-verified full stock restore (`scripts/t3_restore_stock.py`), and UBOOT / HID-IAP recovery paths intact.
- **10–500 Hz Dedicated Sensor Sampler (`100 Hz` Default):** Built-in uC/OS-II `t3_sampler` task polls `INA226` over `HW_IIC_0` @ 400 kHz at `10..500 Hz` (`SENS:SAMP:RATE`, tickless `1 ms` `usr_timer` pacing above `100 Hz`, default `100 Hz` / `CONFIG=0x4327` / `AVG=4` / `CTIM=1100 µs`; native `Bottom/Female IN → Top/Male OUT = +A` shunt polarity, configurable hysteretic current dead-band `SENS:CURR:DEAD`, and gated-absolute `Ah`/`Wh` integration using `jiffies_usec()` `dt`) with read-only OEM factory `KV00` calibration (`<= 0.10%` V, `0.022%` I gain slope after zeroing across `5–20 V` vs ALIENTEK EL15; run `SENS:CURR:ZERO` at the operating rail to null the T3's self-draw — `~21–50 mA` across `20–5 V` at `85%` backlight, `~35–60 mA` @ `5 V` at `v0.5.0+` `100%` DC backlight; see [technical notes](docs/hardware/ac707n-br35-technical-notes.md) §6.1).
- **Direct ST7789V Multilevel Instrument UI (Zero LVGL, 48 MHz DBI):**
  - Leaves **`~91–92 KiB` live free `ram0` heap** (`93,440–94,208 B` live idle free of `130,240 B` total `ram0` heap in unified `v0.5.3` / `0.5.3-scpi` via `SYST:DIAG:MEM?`) and `~13.4%` free app slot (`v0.6.1` packed slot `1,089,536 B`, `86.6%` of `0x133000`); UI is isolated behind `firmware/ui/t3_ui.h` so LVGL can be plugged in later.
  - **48.0 MHz `PLL_96M` DBI + ISR DMA wait** (`~45 ms` steady `HOME` frame) with **dead-band-aligned orientation-aware 4-way current-flow arrow**, `SC7A20` accelerometer auto-rotation (`0° / 90° / 180° / 270°`), and inverse `CST816D` touch coordinate remapping.
  - **Touch UI:** Selectable `HOME` (`HERO` 6-char `4×4` extra-decimal `NOW` + stacked `MAX`/`MIN`, 1-tap `MINMAX` 3-column cards, or `BIG` with only V/A/W; `Ah`/`Wh`, `HhMMmSS` session time, `HPA`, `D+`/`D−`/`°C`); seven colour themes (`CLASSIC`, `BLACK`, `DARK`, `LIGHT`, `AMBER`, `GREEN`, `VIOLET`) and built-in anti-aliased Azeret Mono font (`SETTINGS` → `DISPLAY`); `2×3` tile `MENU` → `GRAPHS` (`2×3`: `V+I`, `V+P`, `I+P`, `USB/TEMP`, `RIPPLE`, `BACK`), `VIB/IMU` (`2×2`: `VIB` graph, `VIB SET`, `LEVEL` = ATT 2D spirit-level, `ATTITUDE` = ATT 3D wireframe), `MIC`, `SPECTRUM`, `BARO`, `SETTINGS`; on-device `CFG_VIB` / `CFG_MIC` / `CFG_AUD` pages; `DISPlay:TEXT` operator popup; `ABOUT` from `MENU` footer.
  - **Live Graph Screens:** `V+I`, `V+P`, `I+P`, `USB/TEMP` (`D+`/`D-`/`NTC`), `RIPPLE` (256-pt + Hz estimate), `VIB` (400 Hz RMS/peak + threshold), `MIC` (`dBrel` + `LOW`/`HIGH` lines), and `SPEC` (64-band FFT + `64×45` thermal waterfall). `240×160` plot canvas; `5 / 15 / 60 / 300 s` windows on all time-series graphs (not `RIPPLE`/`SPEC`).
- **Built-In Diagnostics with Volatile Runtime Unlock:** Read-only `DIAG:*` telemetry queries (`DIAG:UI:STATe?`, `DIAG:ROTate?`, `DIAG:I2C:MODE?`, `DIAG:I2C:STATs?`, `DIAG:MEMory?`, `DIAG:MIC:REGS?`, `DIAG:AUDio:BENCh?`, `DIAG:LCD:INFO?`, `DIAG:OTA:LAST?`, `DIAG:CRASh?`) and `PAGE_DIAG` (via `SETTINGS` 5th card) are always available in the single unified firmware image. All 29 disruptive actions (`28` `DIAG:*`/control actions + `MMEMory:FORMat`) boot locked (`-221` + `DIAG_LOCKED`) and require explicit runtime unlock via `SYSTem:DIAGnostic ON` (shows an on-screen 3 s advisory and persistent amber `DG` top-bar pill; clears on boot or `*RST`; `DIAG:KEY LR` / UBOOT entry remains permanently blocked). Serial debug logs default to quiet (`0`) and are runtime-configurable via `SYSTem:DEBug:LEVel 0..3`.
- **Audio Spectrum, Waterfall & Armed Capture:** Configurable BR35 hardware audio ADC (`8–48 kHz`, `DCC 0..15`, PGA `0..5`), pure-C Radix-2 FFT (`64..512`, `RECT`/`HANN`), live on-device **`SPEC`** spectrum/waterfall UI, and opt-in BLE audio capture (`6E400005`, `T3A1` + CRC-16 + per-packet IMA-ADPCM/PCM16) to Pi `.wav` storage plus manual standalone `gateway/pi/t3-song-id.py`.
- **Turnkey Raspberry Pi / Linux LAN VISA + Syslog + Audio Gateway:** Unified `gateway/pi/t3-ble-gateway.py` systemd service (`:5026` single-client raw TCP SCPI + UTC clock sync + `6E400004` RFC 5424 Syslog + `6E400005` `.wav` writer + 60 s `*IDN?` health check; Syslog is off by default — set `[syslog] enabled = true` and `host` in `/etc/t3-ble-gateway.conf`). Replaces both `ble-serial` and `ser2net` for the T3 (`ser2net` remains a good fit for serial bench instruments alongside the T3 gateway).
- **Zero-Build WebBLE & WebSocket `ZGraph` Console (`web/`):** Browser-based SCPI console (`web/console.html`, `web/ws_bridge.py`, `web/graph_canvas.min.js`; `0 B` firmware Flash/`.bss` cost) with direct WebBLE (`6E400001..0004` for Chrome/Edge and iOS Bluefy), CSWSH-hardened RFC 6455 WebSocket bridge (`ws_bridge.py` for Safari/LAN), dual crosshair-synchronized `ZGraph` charts (`V/I/P` + `D+/D-/Temp`, `1/6/12/30/60/240 s` window ladder, CSV export, `DATA:LOG:READ?` flash-log backfill), and `1 s` hold-to-confirm safety modals — see [docs/scpi/web-console.md](docs/scpi/web-console.md).

---

## Architecture

```
  PyVISA / LabVIEW / Python (LAN)
          │  TCPIP::<pi-host>::5026::SOCKET  (raw SCPI-99, \n terminated)
          ▼
  Raspberry Pi / Linux Gateway  (t3-ble-gateway.py + systemd healthcheck)
          │  BLE Nordic UART Service (6E400001.., MTU 517, no pairing needed)
          ▼
  ATORCH T3 (JieLi AC707N / BR35, uC/OS-II)
    ├── transport/t3_ble_scpi.c  ── BLE NUS SCPI, 6E400004 event log, 6E400005 audio TX & logger flush
    ├── proto/t3_scpi.c          ── IEEE 488.2 / SCPI-99 engine (ksstech/scpi)
    ├── core/t3_sampler.c        ── 100 Hz INA226, 400 Hz SC7A20 FIFO, 25 Hz ATT, baro, ripple, T3C1 cal
    ├── core/t3_fs.c             ── 704 KiB zero-heap LittleFS (0x140000..0x1EFFFF) & standalone logger
    ├── core/t3_audio.c          ── 8–48 kHz ADC, Radix-2 FFT, 3-zone MIC, armed T3A1 capture
    └── ui/t3_ui_minimal.c       ── Direct ST7789V 48 MHz UI + CST816D touch (LVGL-ready)
```

---

## Documentation
- **[Installation & Getting Started Guide](docs/INSTALL.md)** — End-to-end backup, Docker build, readback-verified flash, Pi gateway, recovery, and troubleshooting
- **[On-Device UI User Guide](docs/USER-GUIDE.md)** — Tile menus (`MENU`, `GRAPHS`, `VIB/IMU`), `HOME`, `ATT` 2D/3D, `SPEC`, `CFG_*` / `REC ARM`, gestures, and `DISPlay:TEXT` popup
- **[SCPI Command Reference](docs/scpi/command-reference.md)** — Full command table, event-log tags, and Python / PyVISA examples
- **[Build & Environment Guide](docs/BUILD-ENVIRONMENT.md)** — Linux x86_64 single-host setup, split build+Pi setup, udev rules, and binary policy
- **[AC707N / BR35 Hardware & MCU Technical Notes](docs/hardware/ac707n-br35-technical-notes.md)** — Flash map, `RAM0`/`.dcache_ram_bss`, clock scaling, `DPI_CON` 48 MHz DBI, I²C, audio ADC, and BLE notes
- **[ATORCH T3P (PD 2.0/3.0/3.1 EPR & QC 2.0/3.0) Design Specification](docs/hardware/t3p-pd-qc-design.md)** — `FUSB302B` (`0x22`) register/FIFO architecture, Bus-0 barometer map, 6-layer P1 high-voltage safety interlocks, 70+ UI, `USB:PD:*`/`USB:QC:*` SCPI, memory budget, and Gate 0 arrival checklist
- **[Calibration Mechanism & 5–20 V Test Report](docs/scpi/calibration.md)** — Verified accuracy, OEM FlashDB cal, and galvanic isolation guide
- **[Raspberry Pi Gateway Guide](docs/scpi/pi-gateway.md)** — Unified `t3-ble-gateway.py` systemd packaging, INI config reference, Syslog, `.wav` capture, and song-ID CLI
- **[WebBLE & WebSocket `ZGraph` Console](docs/scpi/web-console.md)** — Zero-build browser console (`web/console.html`, `web/ws_bridge.py`), direct WebBLE / iOS Bluefy / LAN Safari setup, dual `ZGraph` oscilloscope, and flash-log backfill
- **[I²C Hardware & Bus Architecture](docs/scpi/i2c-architecture.md)** — AC707N `HW_IIC_0` / `HW_P11_IIC_0` silicon map, devices, and 400 kHz utilization analysis
- **[TODO & Backlog](docs/TODO.md)** — Planned enhancements, open hardware checks, and optional polish
- **[Changelog](CHANGELOG.md)** — Release history and verification records

**Historical Design Records** *(archived in `docs/history/`; may not match current code):*
[design.md](docs/history/design.md) · [investigation.md](docs/history/investigation.md)

---

## Quick Start
```bash
git clone --recursive https://github.com/ksstech/ate-atorch-t3-open.git
cd ate-atorch-t3-open
make -C tests/host test   # 1658 C assertions + 37 Python tests (gateway, UBOOT, OTA; test-all: + ASan/UBSan)
# Firmware build needs .ref clone, SDK fetch and a template from your own backup — follow docs/INSTALL.md
```
See **[docs/INSTALL.md](docs/INSTALL.md)** for full backup, SDK fetch, flashing, and Pi gateway setup.

---

## Security & Threat Model
- **Unauthenticated BLE NUS by design:** Like standard bench instruments, BLE NUS (`6E400001..0005`) requires no pairing so headless ATE gateways can reconnect automatically. Any BLE peer in radio range can send SCPI commands (`*RST`, `SENS:CURR:ZERO`, `SENS:ACC:RES`, `SENS:AVER:COUN`). Use only in trusted lab/bench environments.
- **Audio Capture Privacy & Local Physical Arm Gate:** **No raw audio leaves the device unless capture is armed on the device and started.** There is **no** direct SCPI command to arm audio capture — a human normally taps **`REC ARM`** on the T3's `CFG_AUD` screen before `AUDio:CAPture:STARt` is accepted. Arm state is volatile (RAM-only), auto-disarms on boot, BLE disconnect, `*RST`, and after 30 minutes (aborting any active capture with `END|ABORT`). Active capture displays a persistent bright red `REC` badge, fires a 150 ms haptic pulse, and emits `AUDCAP_STRT` / `AUDCAP_STOP` audit events. The Pi gateway writes captures into a `0700` directory with config-only filename prefixes and never uploads audio; optional song identification (`gateway/pi/t3-song-id.py`) is strictly a manual standalone CLI in a separate venv (verified against `shazamio==0.9.0` source to compute acoustic fingerprints locally and POST only the signature JSON, never raw PCM).
- **Runtime Diagnostics Lock (`SYSTem:DIAGnostic ON|OFF`):** Disruptive `DIAG:*` commands (including `DIAG:TOUCh:TAP`, which can tap `REC ARM` for headless bench automation) boot **locked** (`-221` + `DIAG_LOCKED` audit event) and automatically re-lock on boot or `*RST`. Unlocking via `SYSTem:DIAGnostic ON` logs `DIAG_MODE`, displays a 3-second on-screen warning advisory, and illuminates a persistent amber **`DG`** pill in the top bar. Because BLE NUS is unauthenticated, any BLE peer in RF range can unlock diagnostics — use only in trusted lab/bench environments. `DIAG:KEY LR` remains permanently blocked at both SCPI and UI layers so a BLE peer can never trigger `BR35UBOOT1.00`.
- **LAN gateway exposure:** By default the gateway binds `0.0.0.0:5026`. On untrusted networks, set `bind_host = <lan-ip>` in `/etc/t3-ble-gateway.conf` or restrict TCP `:5026` with `ufw`/`nftables`.

---

## Credits & Related Projects
- **[ThomasSebastianLE/Open-Atorch-T3](https://github.com/ThomasSebastianLE/Open-Atorch-T3)** — Pioneering ATORCH T3 hardware reverse-engineering, AC707N SDK bring-up, and low-level BSP drivers (credited in `vendor/open-atorch-t3/NOTICE.md`).
- **[ksstech/scpi](https://github.com/ksstech/scpi)** — Lightweight, zero-heap table-driven SCPI-99 / IEEE 488.2 parser (`MIT`).
- **[ksstech/help](vendor/help/NOTICE.md)** — Embedded XIP HTML help & runtime `data-sec` filter engine (`-DHELP_NO_MALLOC`, zero heap).
- **[littlefs-project/littlefs](https://github.com/littlefs-project/littlefs)** — Power-fail-resilient, wear-leveled microcontroller filesystem (`v2.11.3`, `BSD-3-Clause`, credited in `vendor/littlefs/NOTICE.md`).
- **[Azeret Mono](https://github.com/displaay/azeret)** — Typeface behind the smooth UI font (`OFL-1.1`, credited in `vendor/fonts/azeret-mono/NOTICE.md`).
- **[kagaimiq/jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool)** (Andrey Grigoryev, MIT) and the **[HeikkiRadu/jl-uboot-tool](https://github.com/HeikkiRadu/jl-uboot-tool)** BR35 / AC707N fork (pinned submodule mirror: **[ksstech/jl-uboot-tool](https://github.com/ksstech/jl-uboot-tool)**) — JieLi UBOOT flash/backup tool.

---

## Trademark & Non-Affiliation Disclaimer
ATORCH and JUWEI are trademarks of their respective owners. This project is an independent, community firmware for the ATORCH T3 meter. It is not affiliated with, endorsed by, or supported by ATORCH, JUWEI, or Zhuhai JieLi Technology. Flashing it replaces the vendor firmware and may void any warranty; you do so at your own risk. Keep the two flash backups the install guide requires.

---

## License & Linking Exception
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.  
Licensed under the **GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`)** — see [LICENSE](LICENSE).

**Additional Permission under AGPLv3 Section 7 (JieLi AC707N SDK Linking Exception):**  
As a special exception to the terms of the GNU Affero General Public License v3.0, you are permitted to link this firmware with the proprietary Zhuhai JieLi AC707N (`e_badge_707_sdk_200`) precompiled static libraries and SDK components required to build executable images for the AC707N MCU, and to distribute the resulting linked firmware images, provided that all non-SDK source code of this project remains licensed under `AGPL-3.0-or-later` (`third_party/scpi` is licensed under `MIT`, `third_party/jl-uboot-tool` is `MIT`, `vendor/littlefs/` is `BSD-3-Clause`, `vendor/fonts/azeret-mono/` and the glyph data in `firmware/ui/t3_font_smooth.c` are `OFL-1.1`, and isolated `GPL-3.0-only` components with upstream's JieLi SDK exception in `vendor/open-atorch-t3/` retain their original notices per AGPLv3 §13).

**Binary provenance & publication policy:** Each tagged GitHub Release publishes the single unified unpacked **`app.bin`** and wireless BLE OTA **`.t3ota`** (`T3O1` + `LZMA1`) image built automatically by GitHub Actions from that exact tag (using the pinned JieLi toolchain archives and SDK), accompanied by `SHA256SUMS` and the complete corresponding-source tarball (including submodules). Verify `SHA256SUMS` before packing `app.bin` locally with `scripts/pack_slot.sh` and your own device template ([docs/INSTALL.md](docs/INSTALL.md)) or pushing `.t3ota` wirelessly to `v0.6.0+` meters via `scripts/t3_ota_push.py`. **Packed slot images** (which embed copyrighted OEM resources from your own device backup), OEM templates, and flash backups are **never** published.

---
*Keywords: ATORCH T3, USB-C power meter, open-source firmware, native SCPI, IEEE 488.2, SCPI-99, PyVISA, VISA TCPIP SOCKET, Bluetooth Low Energy, BLE Nordic UART Service, INA226, JieLi AC707N, BR35, ST7789V, CST816D, SC7A20, ENS220, Raspberry Pi ATE, bench test equipment.*
