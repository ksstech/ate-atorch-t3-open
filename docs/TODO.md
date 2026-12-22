# TODO & Living Backlog — ATORCH T3 Open Firmware

This file tracks planned firmware enhancements, open hardware checks, optional repository polish, and recent milestones.

---

## 1. Next Releases (`v0.6` and Later)

### Architecture, Storage & Protocol Roadmap (`v0.6+`)
- **Full-flash data partitioning, on-device calibration (`<= 128 B`) & MAC-verified stock-restore host tool (`scripts/t3_restore_stock.py`):**
  - Implement `scripts/t3_restore_stock.py --backup <2MB.bin>` first: verifies the `AC707N` header, reads live `0x1FFF40..0x1FFF47` `key_mac` in `BR35UBOOT1.00` to enforce an exact physical-unit match, and restores `0x005000..0x1FEFFF` (`506 × 4 KiB` sectors) with full SHA-256 readback while keeping `< 0x005000` (`uboot.boot` / `isd_config.ini` / `otp_cfg`) and `0x1FF000..0x1FFFFF` (`key_mac`) protected — `scripts/`, `docs/INSTALL.md` §10.1.
  - Shrink `VM` (`app_area_head[2]`) from `744 KiB` (`0x0BA000`) to `64 KiB` (`0x010000`, `0x138000..0x147FFF`, above `CONFIG_VM_LEAST_SIZE = 40 KiB`) to unlock **`680 KiB` (`0x148000..0x1F1FFF`)** of open-firmware data flash while keeping `0x1F4000..0x1FDFFF` (`DATA` OEM `KV00` factory `INA226` calibration) strictly read-only — `docs/hardware/ac707n-br35-technical-notes.md` §2.
  - Store open-firmware per-unit calibration (`T3C1` `<= 128 B` CRC-32 record: 6-pose `SC7A20` IMU cal, ripple `K_gain`/BW cal, optional user trim deltas + UTC timestamps) directly on-device in dedicated A/B ping-pong `4 KiB` sectors with typed `CALibration:*` / `CALibration:OEM?` SCPI commands (retiring Pi gateway `[imu_cal]`), and evaluate unallocated `0x1FE000..0x1FEFFF` (`4 KiB`) as an isolated crash/watchdog black-box or mirrored calibration survival vault.
- **SCPI-initiated OTA firmware update over BLE:**
  - Design wireless firmware update triggered via SCPI under the verified `2 MiB` single-bank AC707N hardware constraints: dual-bank A/B (`2 × ~950 KiB`) cannot fit in `2 MiB`, and single-bank XIP cannot overwrite `0x005000` in-place while running — requiring a two-stage reboot handoff (`EXIF` `0x1F3000` + JieLi `ota.bin` `200.3 KiB` RCSP BLE loader or dedicated RAM/flash update loader), mandatory **local touchscreen arming** (or cryptographic image authentication, since BLE NUS is unauthenticated), and mid-transfer power-loss recovery safeguards.
- **Remove legacy ATorch `0xFFE0` binary data streaming protocol:**
  - Strip legacy `0xFFE0`/`0xFFE1`/`0xFFE2` GATT service (`0x0050..0x0055`), 1 Hz 36-byte background telemetry notifications, `0xFFE0` advertising UUID, and `firmware/proto/t3_atorch_proto.{c,h}` so BLE bandwidth, GATT handles, and flash are dedicated cleanly to SCPI NUS (`6E400001..0005`).
- **On-device & SCPI protocol/syntax help (`ksstech/help`):**
  - Evaluate integrating `ksstech/help` (`help.c` single-source XIP HTML help with runtime `data-sec`/`data-gen` filtering and `vHelpAscii(true)` + `xHelpBlocks()` `0x20..0x7E` ASCII output) to drive both an on-device `240×240` touchscreen `HELP` viewer (`t3_ui` strip block renderer, zero LVGL) and `SYSTem:HELP? [<topic>]` over SCPI. *(Public-repo prerequisite: publish `ksstech/help` publicly under a compatible open-source license before adding as a git submodule.)*
- **LittleFS (`littlefs`) on-device filesystem for logging & buffering:**
  - Evaluate mounting `littlefs` (`BSD-3-Clause`, power-fail-safe wear-leveled `4 KiB` NOR filesystem, `~12–16 KiB` `.text`, `< 1 KiB` static RAM) across the `~672 KiB` (`0x148000..0x1EFFFF`) data partition freed from `VM` to support standalone V/I/P measurement logging, persistent event-log history, and on-device capture buffering retrievable via SCPI.

### Recent Milestone Summary (`v0.5.2`–`v0.5.3`)
*(Completed in `v0.5.3`: `D14` selectable `HERO` 6-char `4×4` / `MINMAX` 5-char `2×3` `HOME` layout with 1-tap toggle, `DISPlay:HOME[:LAYout]`, and `HhMMmSS` session timer; AGPLv3 §13 source URL on `PAGE_ABOUT` + `SYSTem:INFo:URL?`; NTC-fault history `T3_HIST_TEMP_INVALID` plot-spike guard; `-0.00` signed-zero suppression + pure-C99 formatter tests; microsecond-monotonic `session_time_ms >= active_time_ms` `t3_sess_timer_t`; 64-bit `t3_graph_map_val_to_y()` + coincident flat-trace `4 px` alternating dashes; wrap-safe `jiffies_usec2offset()` + `FMIN`/`TMIN`/`DMIN`/`SMIN` bench timing stats; midpoint-hysteretic microsecond `t3_ripple_analyze_mv()` ripple frequency estimator + live backlight `%` in `0xFFE1`; and pinned GitHub Actions SHAs, `ubuntu:22.04` digest, and compose-free `docker run` in `scripts/build_f1.sh`.)*

*(Completed in `v0.5.2` P3 & P4: OEM `KV00` `v_offset`/`i_zero` fix + stock `V2.0.4` root-cause proof, hysteretic `SENSe:CURRent:DEADband`, gated-absolute `Ah`/`Wh` with measured `jiffies_usec()` `dt`, `SENSe:AVERage:CTIMe` + period-scaled settle/zero windows, `usr_timer` `SENSe:SAMPling:RATE` up to `500 Hz` + yield guard + `SENS:SAMP:STAT?`, RAM-only 6-pos `SC7A20` cal `SENS:ACC:CAL` + Pi gateway `[imu_cal]` auto-reload, C2-isolated USB `[HID]` advisory popup, and D12 top-bar red lock dot + local touch/button lockout.)*

### Architecture & Efficiency Cleanup (Tier 2)
*(All 11 Tier-2 items completed in `v0.5.2` P1 & P2: snapshot `const` views & stack-copy reduction, sampler setter unification + bounded busy-waits + late-completion audit, SCPI guard helpers & strict error mapping, UI scratch buffer union reclaiming `3.4 KiB` `.bss`, static-page repaint caching + self-heal/safety refresh, audio ISR ping-pong double buffering reclaiming `960 B` `.bss`, event-driven `audio_task` semaphore wake, selective history channel mask, I²C `ensure_baud` / xfer deduplication, single-lock batched `SC7A20` FIFO drain with verified Silan `>6 B` erratum documented, and shared Python UBOOT/SHA module `scripts/t3_uboot_common.py`.)*

### Deferred
- **Output-port disconnected / open-load heuristic *(low priority, deferred)*:** Because the ATORCH T3 PCB lacks `CC1`/`CC2`/PD-PHY and per-port load-switch sense hardware, evaluate a low-priority software heuristic combining `|I| == 0` (at sufficient `AVG`/deadband) with optional `D+`/`D-` state to indicate likely no-load/disconnected output (Top or Bottom) — `firmware/core/t3_sampler.c`, `docs/hardware/ac707n-br35-technical-notes.md` §6.1.

---

## 2. Optional Repository & Tooling Polish

- **Social preview image:** Create and upload a `1280×640` GitHub social preview banner (e.g. T3 displaying `HOME`/`ATT`/`SPEC`) — GitHub repo settings.
- **Optional `jl-uboot-tool` reset status message cleanup:** Consider silencing the benign `host status:07` (`DID_ERROR`) print in `DasShell.do_reset()` on BR35 `RUN_APP` USB disconnect inside `ksstech/jl-uboot-tool` — `third_party/jl-uboot-tool`.

---

## 3. Open Hardware Checks

### Completed Bench Sign-Off (`v0.5.2` P4)
- [x] **Physical touch lockout & `3.0 s` emergency unlock (`D12`):** Verified on live silicon (`c711ca7`): physical taps/swipes and single `L`/`R` presses remained blocked on `HOME` while `SYST:LOCK ON`, blocked-tap `TOUCH LOCKED BY REMOTE / HOLD 3S TO UNLOCK` advisory + `5 s` cooldown verified (microscope-captured), and `>= 3.0 s` continuous screen touch hold cleared `SYST:LOCK` (`LOCK=0`, `REAS=NONE`, `REMOTE LOCK CLEARED`, event `REM_LOCK,0,2`) — `firmware/ui/t3_ui_minimal.c`.
- [x] **Physical `DISPlay:TEXT` operator ACK while locked (`D12`):** Verified on live silicon (`c711ca7`): physical tap acknowledged `LOCKED ACK TEST` (`DISP:TEXT? = 0,0,1`, `POPUP_ACK`) while `SYST:LOCK?` remained `1` (`REMOTE`) and `PAGE=HOME` unchanged — `firmware/ui/t3_ui_minimal.c`.
- [x] **Microscope visual check of red lock dot + `DG` pill (`D12`):** Verified via microscope captures on Orange T3 (`c711ca7`) across all 4 rotations (`0°/90°/180°/270°`) alongside amber `DG` pill, center arrow, `BLE:RDY`, and `REC` with zero pixel overlap and clean repaint after `SYST:LOCK OFF` / `SYST:DIAG OFF` — `firmware/ui/t3_ui_minimal.c`.
- [x] **Live USB `[HID]` hot-plug advisory, `30 s` cooldown & charger-only test (`D9`):** Verified on live silicon (`c711ca7`): boot attach (`USB_HID_ADV,0,0` at `1820 ms`), live physical attach (`USB_HID_ADV,1,0`, microscope-captured `USB HID CONNECTED` + clean `5 s` auto-dismiss repaint with `DISP:TEXT?` `ACK=1` untouched), `30 s` cooldown suppression (`+23.3 s` & `+26.1 s` suppressed, `+51.7 s` & `+121.2 s` re-triggered), and charge-only (data-less `5 V`) `[HID]` supply verified to emit zero `USB_HID_ADV` (`TCFG_OTG_MODE = OTG_SLAVE_MODE` hardware behavior; also noted that switching port power upstream of an unpowered downstream hub keeps `DM` clamped low so JieLi `otg.c` remains in `SLAVE_MODE` until physical unplug) — `firmware/core/t3_popup.c`, `firmware/core/t3_sampler.c`.
- [x] **Physical 6-pose `SC7A20` calibration survey (`P4`):** Measured 6-pose survey on Orange T3 (`ox=+23.08, oy=-2.17, oz=+81.08 mg`, `gx=1.0008, gy=1.0022, gz=1.0018`, `CFG_IMU_CAL,1,0`), reducing `|g|` error from `-82.5..+79.3 mg` (`8.2%`) to `0.0..+3.5 mg` (`<= 0.35%`, `<= 0.20°` sensor equiv.) and `0.366°` (`< 0.5°`) on flat front screen glass; documented in `docs/scpi/calibration.md` §7 — `firmware/core/t3_att.c`, `docs/scpi/calibration.md` §7.

### General Hardware & Environment Checks

- [x] **Face-down `SC7A20` accelerometer gain & zero-g offset:** Measured via 6-pose static survey (`X_off ≈ +2.5 mg`, `Y_off ≈ +31.0 mg`, `Z_off ≈ +76.5 mg`, `< 0.3%` gain error) — `docs/scpi/command-reference.md` §4b.
- [x] **Running custom firmware USB PID (`lsusb`):** Confirmed `0483:5b50` on flashed `v0.5.1` Release unit (stock V2.0.4 APP and HID-IAP use `0483:5750`; `t3_uboot_probe.py` accepts both) — `docs/hardware/ac707n-br35-technical-notes.md` §1.
- [x] **Bottom-port supply self-draw check:** Verified on live silicon (with `[HID]` unplugged over BLE): bottom-port supply drops raw idle current from `~+49.6 mA` to `+0.23 mA` (`0.00 mA` at `AVG=4..64`, `0.00 mA` microphone leak, `0.03%` accuracy at `1.0 A`), confirming the internal regulator taps the Bottom side of the `5 mΩ` shunt — `docs/scpi/calibration.md` §5, `docs/hardware/ac707n-br35-technical-notes.md` §6.1.
- [x] **Automated BLE `0xFFE0`/`0xFFE1` + NUS coexistence test (`S0.2`):** Verified live over BLE (`30.28 s`): `31/31` valid `0xFFE1` 36-byte ATorch frames (`0.990 s` median cadence, `100%` valid checksum, `0.000 V` / `0.000 A` parity) ran concurrently with `99/99` NUS `FETCh?` queries (`0` drops, `SYST:ERR? = 0`); optional manual stock mobile-app screenshot check can be run anytime — `firmware/proto/t3_atorch_proto.c`, `firmware/transport/t3_ble_scpi.c`.
- [ ] **Ripple oscilloscope calibration (`MEAS:VOLT:RIPP?` & `MEAS:FREQ:RIPP?`):** Characterize and calibrate the AC-coupled `PA10` GPADC ripple channel against a bench DSO using the 5-stage bench procedure — `vendor/open-atorch-t3/src/t3_bsp.c`, `docs/scpi/calibration.md` §8, `docs/scpi/command-reference.md` §3:
  - **Bench & galvanic isolation requirements:** T3 `[HID]` port unplugged (BLE SCPI only); strict single-point grounding (floating DC source or floating load so the mains-earthed oscilloscope ground clip creates zero ground-loop current around the `5 mΩ` shunt); `>= 50 MHz` DSO AC-coupled with `20 MHz` bandwidth limit enabled and a short probe ground spring across `VBUS`–`GND` at a passive USB-C breakout (`Vpp`, `Vrms_ac`, hardware frequency counter); AC ripple injected via an AWG + capacitive bias tee (`VBUS` valleys `>= 4.3 V`, peaks `<= 20 V`) or floating EL15 pulsed CC + real switching USB-PD supplies.
  - **Stage 0 (Static Disassembly & Optional `DIAG:RIPPle?`):** Read-only disassembly of stock `V2.0.4` around GPADC `0x00100004` (`PA10`) to extract the OEM ripple multiplier / `VBG` trim; optional `0 B` `.bss` read-only `DIAG:RIPPle?` (`MIN_MV,MEAN_MV,MAX_MV,VPP_MV,FREQ_HZ,ELAPSED_US`).
  - **Stage 1 (Quiet-DC Floor & Rail Independence):** `20` captures/rail across clean `5, 9, 12, 15, 20 V` DC verifying rail-independent `PA10` bias/noise floor and `0/100` false-Hz rate (`< 35 mVpp → 0.0 Hz`).
  - **Stage 2 (`1.000 kHz` Amplitude Linearity & Clip Sweep):** Sweep `25..1000 mVpp` (`n = 15` captures/point, `>= 250 ms` spacing) to fit AFE gain `K_gain` (linear & quadrature noise-subtracted) and `PA10` saturation ceiling `Vpp_max`.
  - **Stage 3 (Frequency Response, Asymmetric Duty & Super-Nyquist Envelope):** At `200 mVpp`, sweep in-band sine (`100 Hz .. 10 kHz`), asymmetric buck pulses (`10%, 50%, 90%` duty at `1` & `2.5 kHz`), and super-Nyquist switcher frequencies (`20 .. 500 kHz`) to characterize `[f_HP, f_LP]` `-3 dB` bandwidth, statistical 256-sample envelope capture, and `> 11.35 kHz` aliasing.
  - **Stages 4 & 5 (Live USB-C Charger Validation & Target Gates):** Cross-check loaded PD chargers (`5/9/20 V` @ `0, 0.5, 1.5 A`); target `Vpp <= ±(5% + 10 mV)` (`200 Hz..5 kHz`), `<= ±(15% + 15 mV)` envelope (`5..300 kHz`), `MEAS:FREQ:RIPP? <= ±2.0%` (`200 Hz..5 kHz`) / `<= ±5.0%` (`5..9 kHz`), `+0 B` `.bss`, and zero writes `>= 0x138000`; document findings in `docs/scpi/calibration.md` §8 and `docs/scpi/command-reference.md` §3.
- [x] **Debian 12/13 Docker Compose package name (`S0.1`):** Verified against official Debian `bookworm` and `trixie` `amd64 main` `.deb` archives: neither suite ships `docker-compose-v2` or `docker-compose-plugin` (`bookworm` `docker-compose` `1.29.2-3` ships `/usr/bin/docker-compose` only; `trixie` `docker-compose` `2.26.1-4` ships Compose v2 CLI plugin). Updated `scripts/build_f1.sh` to invoke `docker run` directly (needing only `docker.io`) and documented exact distro packages — `scripts/build_f1.sh`, `docs/INSTALL.md` §2, `docs/BUILD-ENVIRONMENT.md` §3.

---

## 4. Done in `v0.5.1` (For Context)

- **Accelerometer-only `ATT` screen & `ORI` SCPI:** Pure-C99 strip-clipped vector rasterizer (`t3_gfx_strip`), 25 Hz attitude engine (`t3_att`) with volatile spherical tare (`REL`), 2D spirit-level with `15–75°` ring cross-markers & inward-flipping tilt tag, 3D wireframe view, and Release `MEAS:ORI?` / `SENS:ORI:ZERO` SCPI commands.
- **`HOME` `MIN / NOW / MAX` redesign + INA226 settle window:** Tall condensed `2×3` V/I/P cards, session time + `HPA`, `D+`/`D-`/`°C`, and `>= 3` samples / `>= 300 ms` cold-boot/AVG settle gate preventing sub-volt rail transients in `V MIN`.
- **`48.0 MHz` `PLL_96M` DBI LCD + ISR DMA wait + `DPI_CON` self-heal guard:** >11× faster strip transfers (`2.05 ms` vs `23–28 ms`), `45 ms` steady `HOME` frame, `55 ms` median tap latency, zero SDK edits, `0` new mic spectral lines.
- **Touch-friendly tile menus:** Unified `2×3` `MENU` & `GRAPHS` grids, new `2×2` `VIB/IMU` sub-menu (`PAGE_VIBMENU`), single-tile inverted tap feedback (`+6 ms`), and `DIAGNOSTICS` moved to `SETTINGS` in DIAGS builds.
- **Release `DISPlay:TEXT` operator popup:** Up to 4 × 24-char lines, `0..600 s` countdown → `GO`, tap/swipe ACK consumption, unlocked haptic pulse, RFC 5424 syslog events.
- **Bug fixes & reference docs:** Fixed `PAGE_SPEC` `"MIC IS OFF"` strip-boundary clipping and consolidated all AC707N/BR35 silicon findings in `docs/hardware/ac707n-br35-technical-notes.md`.
