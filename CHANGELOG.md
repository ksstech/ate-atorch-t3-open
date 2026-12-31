# Changelog

All notable changes to **ATORCH T3 Open Firmware (`ate-atorch-t3-open`)** are documented in this file.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [Unreleased]

---

## [0.6.3] — 2026-12-31

### Added
- **ATORCH T3P USB-PD 2.0/3.0/3.1 & QC 2.0/3.0 Hardware & Firmware Design Specification (`docs/hardware/t3p-pd-qc-design.md`, `docs/TODO.md`, `README.md`):**
  - Added engineering specification covering stock `3.0.3` evidence, `FUSB302B` (`0x22`) register/FIFO/E-Marker capabilities, relocated Bus-0 (`PA06/PA05`) barometer architecture, 6-layer P1 high-voltage safety interlocks, `MODEL=T3|T3P` memory budget, `240×240` 70+ accessible UI layout, `USB:PD:*`/`USB:QC:*` SCPI commands, `0x178000 → 0x138000` `VM` migration, and Gate 0 bench verification checklist.
- **In-Daemon Timed BLE Handover Commands in Pi Gateway (`gateway/pi/t3-ble-gateway.py`, `tests/host/test_gateway.py`, `docs/scpi/pi-gateway.md`):**
  - Added local gateway-level commands `SYSTem:GATEway:BLE:REL [<seconds>]` (`0..7200`, default `1800`), `SYSTem:GATEway:BLE:RES`, and `SYSTem:GATEway:BLE:STAT?` (`RELEASED|CONNECTED|STANDBY,<remaining_s>`) so the Unified Bench Instrument Portal (`ate-bench-portal`) can release the Pi's BLE NUS link within `< 50 ms` for direct iPad/Mac/Bluefy WebBLE use without stopping `t3-ble-gateway@.service`, and automatically resume Pi BLE polling when the timer expires.
- **Web Console `SYSTem:LOCK` Controls & Host `test-ui` Padlock/Heal Verification (`web/console.html`, `docs/scpi/web-console.md`, `tests/host/test_web_console.py`, `tests/host/ui_render.c`):**
  - Added a top-bar **`LOCK`** status pill (`LOCK:OFF` / red `LOCK:<REASON>`) and `>= 48 px` `Lock Meter Touch` / `Unlock Meter Touch` (`SYSTem:LOCK ON|OFF`) buttons with live `SYSTem:LOCK:REASon?` readout in `web/console.html`, backed by static/JS assertions in `tests/host/test_web_console.py`.
  - Extended `tests/host/ui_render.c` across all 7 themes (`s_ui_missing_glyphs == 0`) to assert steady/flashing top-bar padlock pixel colors (`rgb565_fixed` white-on-red contrast on `LIGHT` and `BLACK`) and `safety_refresh` (`heal_begin`/`heal_gaps`) margin-noise self-healing on `PAGE_MENU`, `PAGE_SETTINGS`, `PAGE_HELP`, and `PAGE_CFG_DISP`.
- **Colour Themes (incl. Pure `BLACK`), Nibble-RLE Smooth Font, `BIG` `HOME` Layout, Unit Letters & PC UI Renderer (`firmware/ui/t3_ui_style.{h,c}`, `firmware/ui/t3_font_smooth.{h,c}`, `firmware/ui/t3_ui_minimal.c`, `tests/host/ui_render.c`, `web/console.html`; PR #7, thanks to Radek Sipka `@rsipka`):**
  - **7 Colour Themes (`SETTINGS` → `DISPLAY`, `DISPlay:THEMe`):** `CLASSIC` (default, unchanged navy colours), `BLACK` (pure `#000000` page, cards, and graph canvas with crisp slate borders and vivid `CLASSIC` accents), `DARK`, `LIGHT`, `AMBER`, `GREEN`, and `VIOLET`, applied across every page (and selectable alongside `Home Units` in `web/console.html`).
  - **Always-On 2-Bit (4-Level AA) Variable-Nibble RLE Smooth Font (`Azeret Mono SemiBold`, `OFL-1.1`, `vendor/fonts/azeret-mono/`):** Replaced the legacy `5×7` / `7×10` 1-bit pixel font tables and `DISPlay:FONT` toggle with an always-on 2-bit (4-level AA) anti-aliased font using verified call-site glyph subsetting (`322` glyphs across 8 sizes, full `1x1`/`med` sets, zero missing glyphs verified across every page/state) and variable-nibble RLE (`1` nibble for runs `1..3`, `2` nibbles for runs `4..19`; `s_cov = 13,533 B`, `16,109 B` total Flash vs `39,525 B` in 4-bit RLE and `49,894 B` uncompressed), with hoisted division-free SWAR blend constants (`fw1 = f*11`, `fw2 = f*21`) and O(1) strip-bounds / transparent-run / opaque-fill fast paths in `t3_smooth_draw_rle()`.
  - **`BIG` Layout for `HOME` (`DISPlay:HOME BIG`):** Shows only voltage, current and power in `56 px` high digits. Tapping `HOME`, or `SETTINGS` → `DISPLAY` → `HOME LAYOUT`, steps through `HERO`, `MINMAX`, and `BIG`.
  - **Unit Letters on `HOME` (`SETTINGS` → `DISPLAY` → `HOME UNITS`, `DISPlay:UNITs ON|OFF`):** Shows or hides `V` / `A` / `W` in every layout. On by default, so `HERO` now has them too.
  - **Saved Display Settings (`/cfg/ui.bin`) & 3-Card `CFG_DISP`:** Theme, `HOME` layout, and unit letters survive `*RST` and power cycles (with exponential retry backoff on failed writes and backward-compatible `/cfg/ui.bin` byte-6 bit-0 loading). `SETTINGS` → `DISPLAY` lays out the 3 controls as spacious `48 px` touch cards above the live `V/A/W` colour sample.
  - **UI Rendering on a PC (`make -C tests/host test-ui`):** Runs the real UI task against a fake LCD across all 7 themes (including `ZERO CURRENT?`, `GRAPH_VI` `HOLD`, `NO BARO`, `NO IMU`, `MIC IS OFF`, and popups) and asserts zero missing glyphs.
- **500 Hz `10 s` Raw Tier-1 Cascading History, `N = 240` Touch Graphs, `TRACe:*` SCPI & `t3_ui` Stack Trim (`vendor/graphing/`, `firmware/core/t3_sampler.{h,c}`, `firmware/ui/t3_ui_minimal.c`, `firmware/proto/t3_scpi.c`, `firmware/core/t3_ota.c`, `tests/host/`):**
  - Vendored `z-comp/graphing` Layer-1 `graph_cascade.{h,c}` and Layer-2 `graph_view.{h,c}` (`-DGRAPH_VIEW_NO_RING -DGRAPH_CASCADE_CFG_I32=0 -DGRAPH_CASCADE_CFG_AVG=0`, zero heap, zero 64-bit division, zero soft-FP64) into `vendor/graphing/` with automated SHA-256 parity verification (`tests/host/test_web_console.py`).
  - Replaced legacy `s_hfast`/`s_hslow` arrays (`9,052 B`) with four static `graph_cascade_t` instances (`35,600 B` gross buffers, protected by dedicated `s_graph_mutex` with strict lock order `s_cfg_mutex → s_snap_mutex → s_graph_mutex` and 16-column lock slicing `vGraphCascadeQuerySlice`):
    - **Power (`28,640 B`):** `5,000`-sample Raw Tier 1 (`10 s` at `500 Hz` / `50 s` at `100 Hz`, `u16 v_mv` + `i16 i_ma`, tunable `T3_PWR_T1_SPAN_S = 10`), derived power (`0 B` Raw T1, `10 mW` envelope scale), and `30/60/240 s` `240`-bucket min/max envelope tiers (`125/250/1000 ms`) fed on every valid `INA226` sample (`10..500 Hz`). `REVERSE` direction flips negate signed current in-place across Raw T1, open accumulators, and all tiers (`vGraphCascadeNegateCh`).
    - **USB/Temp (`3,600 B`):** `10 Hz` `120`-sample Raw T1 + `60/240 s` min/max tiers with `-32768` (`T3_HIST_TEMP_INVALID`) sentinel gap handling.
    - **VIB (`2,400 B`):** `100 Hz` pure-envelope `12/60/240 s` `MAX_ONLY` tiers (`50/500/1000 ms`).
    - **MIC (`960 B`):** `20 Hz` `240`-sample `u8` Raw T1 + `60/240 s` min/max tiers.
  - Added read-only Release SCPI queries `TRACe:STATus?` (`<count>,<cap>,<rate_hz>,<span_ms>`) and `TRACe:DATA? [<start>[,<count>]]` (`<ret_n>,<total>[;<v_mv>,<i_ma>]...`, `1..12` samples, `< 240 B` reply).
  - Upgraded on-device time-series graphs (`V+I`, `V+P`, `I+P`, `USB/TEMP`, `VIB`, `MIC`) to full `N = 240` min/max envelope rendering (`x = 0..239`, precomputed Q16 Y-mapping), `1/6/12/30/60/240 s` (`30 s` default) window ladder with round vertical grid divisions (`4` divs on `1 s`/`4 m`, `6` divs on `6/12/30/60 s`), widened `<`/`>` controls, and zero-copy `HOLD` + touch cursor (tap center stats panel or top-bar badge to freeze/resume; tap canvas or `<`/`>` to position/step cursor with live time-offset and channel readouts; auto-exits on page switch or reset). Reclaimed `3,540 B` `.bss` by replacing `t3_hist_snapshot_t` (`7,288 B`) in `s_ui_scratch` with the `3,256 B` value column cache fitting inside `s_ui_scratch.help` (`3,748 B`).
  - Trimmed `t3_ui` peak stack from `3,524 / 4,096 B` (`13.96%` free) to **`2,664 / 4,096 B` (`35.0%` free, `sat = 0`)** at `0 B` `.bss` by extracting `ui_run_lcd_probe()`/`ui_paint_ota_committing()` and marking page/overlay renderers `noinline` (`ui_task` base frame `2,168 B → 444 B`), and tightened `t3_ota.c` raw-NOR CRC WDT yield from `32 KiB` to `16 KiB`.
  - Verified live on `T3-Orange` (`app.bin = 1,047,968 B`, `.bss = 92,064 B`, `_MALLOC_SIZE = 93,856 B`, `.t3ota = 629,557 B`): G4-to-G4 wireless BLE OTA commit `HEAP_FLOOR = 9,472 B` (`>= 8,192 B` gate), active multi-subsystem stress `MEM:PEAK FLOOR = 58,624 B`, `500 Hz` 6-window sweep `LMAX = 3..6 ms` (`LOOP_MAX_US = 5,791 µs`, `REAL = 428 Hz`), `100 Hz` `GRAPH_VI` `FRM = 49.9–53.1 ms`, `t3_ui_autotest.py` `21/21` PASS, and `1,746/1,746` C99 + ASan/UBSan host assertions (Apple Clang & Linux GCC 13.3.0).
- **On-Device Confirmation Before Zeroing Current (`firmware/ui/t3_ui_minimal.c`, `firmware/core/t3_popup.{h,c}`; PR #8, thanks to Radek Sipka `@rsipka`):** `ZERO` on `HOME`, `SETTINGS` → `ZERO I`, and the right button now open a `ZERO CURRENT?` dialog instead of zeroing at once. Hold its `ZERO` button or the right button for `1 s` to confirm; the button fills up meanwhile, and letting go early starts over. Cancel with `CANCEL`, the left button, a tap elsewhere, or a swipe. The dialog closes without zeroing `10 s` after the last input or when a `DISPlay:TEXT` popup, a touch lock, or a page change arrives. `SENSe:CURRent:ZERO`, the `BARO` altitude zero, and the `ATT` tare still act immediately.
- **Zero-Build WebBLE & WebSocket `ZGraph` Console (`web/{console.html,index.html,manifest.json,graph_canvas.min.js,ws_bridge.py}`, `tests/host/test_web_console.py`, `docs/scpi/web-console.md`):**
  - Added standalone zero-build browser SCPI console (`0 B` firmware Flash/`.bss` cost) bundling verbatim `z-comp/graphing` `graph_canvas.min.js` (`9,956 B`, `09ce6c2`) with 70+ ergonomics (`>= 48 px` touch targets, `36 px` tabular-monospace hero `V`/`A`/`W` cards, orientation-aware flow indicator, `Ah`/`Wh`/session/`D+`/`D-`/`°C`/`hPa`/`m`/`RAM0` readout).
  - Supports direct WebBLE (`navigator.bluetooth`, synchronous `requestDevice` first in click handler for iOS Bluefy / Safari-Beacio, NUS `6E400001..0004` with UTC clock sync on unsynced meters) and zero-dependency RFC 6455 `web/ws_bridge.py` (loopback CSWSH `Origin` allowlist, `--allow-origin-host` for LAN Safari, `Sec-WebSocket-Key` validation, `4096 B` max frame rejection with close `1009`, optional `--http-port` static server).
  - Added dual crosshair-synchronized `ZGraph` charts (`V`/`I`/`P` and `D+`/`D-`/`Temp °C` mapping SCPI NaN `>= 9e36` to `null`) with `1/6/12/30/60/240 s` window ladder, `HOLD`/`LIVE`, `◀◀`/`◀`/`▶`/`▶▶` synchronized cursor stepping, `UNPIN`, per-channel toggles, combined 6-channel CSV export, `DATA:LOG:READ?` flash-log backfill (`setTrace` / `Return to Live`), `1 s` hold-to-confirm safety modals (`ZERO I` with `"Remove the load first"`, `RESET STATS`, `DATA:LOG` start/stop/clear), quick instrument/display controls, live event log, and raw SCPI terminal.
  - Added `tests/host/test_web_console.py` to `tests/host/Makefile` (`test-py`) and verified end-to-end in live headless Chrome against `T3-Orange` (`0.6.2-scpi+a5ab045`) via `ws_bridge.py`.
- **Peak Heap & Per-Task Stack High-Water-Mark Diagnostics (`firmware/core/t3_mem_diag.{h,c}`, `firmware/core/t3_sampler.c`, `firmware/core/t3_ota.c`, `firmware/core/t3_audio.c`, `firmware/transport/t3_ble_scpi.c`, `firmware/ui/t3_ui_minimal.c`, `firmware/proto/t3_scpi.c`, `vendor/open-atorch-t3/src/t3_bsp.c`, `docs/hardware/ac707n-br35-technical-notes.md`):**
  - Added read-only Release query `SYSTem:DIAGnostic:MEMory:PEAK?` (`FREE, FLOOR, PEAK_USED, TOTAL, PORT_FREE, PORT_MIN, PORT_PEAK, SAME, PROBES`) tracking a boot-lifetime heap floor (never reset by `*RST` or `SENS:ACC:RES`) via 1 Hz samples plus event probes (`t3_mem_probe()`) after OTA verify, OTA commit, and audio ONESHOT/STREAM allocations, alongside `xPortGetFreeHeapSize()` / `xPortGetMinimumEverFreeHeapSize()` back-to-back comparison (`SAME=1`). Existing `SYSTem:DIAGnostic:MEMory?` format is unchanged.
  - Saved pre-commit `HEAP_FLOOR` and `PORT_MIN` into retained `RAM0` (`0x136600`) before `t3_bsp_ota_commit_enter()` and exposed them in `DIAGnostic:OTA:LAST?` so OTA commit peak heap survives the commit reboot.
  - Added BR35 MMU-safe unified per-task stack HWM diagnostics (`32 B` static RAM on 32-bit target, zero heap, zero extra stack allocation) across all four tasks (`t3_sampler`, `t3_audio`, `t3_scpi`, `t3_ui`) combining kernel context-switch HWM (`task_info` max depth + TCB saved SP, avoiding cross-task reads of unmapped virtual stack pages under `OSCtxSw2`) with zero-allocation intra-task leaf `SP` watermarks, migrated `t3_audio` to the shared tracker while keeping `DIAG:MIC:BENCh?` `STK` compatible, and exposed read-only Release query `SYSTem:DIAGnostic:STACk?` (`SAMPLER=u/f/s/sat,AUDIO=...,SCPI=...,UI=...`).
  - Improved `DIAGnostic:CRASh?` exception snippet extraction (`t3_bsp_diag_crash_status`, `224 B` SCPI buffer) to skip the leading `"Exception Info"` banner and surface `RETI` + `emu err`/`EMU_MSG` directly over BLE.

### Changed
- **Top-Bar Red Padlock With Blink Feedback (`firmware/ui/t3_ui_minimal.c`, `docs/USER-GUIDE.md`, `docs/scpi/command-reference.md`; PR #12, thanks to Radek Sipka `@rsipka`):** Replaced the top-bar red lock dot with an `11 × 14 px` red padlock (`rgb565_fixed` safety colors so steady and inverted blink states remain high-contrast across all 7 themes including `LIGHT` and `BLACK`) that blinks on blocked taps, swipes, or single-key presses while locked.
- `SETTINGS` → `ROTATION` now takes the left half of its row; the right half opens the new `CFG_DISP` page (`PR #7`, `@rsipka`).

### Fixed
- **Popup/Advisory Timeout Leak While Locked (`firmware/ui/t3_ui_minimal.c`; PR #12, thanks to Radek Sipka `@rsipka`):** A tap released on a locked screen just after a popup or advisory expired can no longer leak through to the underlying page; it now only acknowledges/dismisses the overlay.
- **Protected OTA Package & Fast Non-Blocking Verify (`firmware/core/t3_fs.{h,c}`, `firmware/core/t3_ota.{h,c}`, `firmware/core/t3_sampler.c`, `scripts/apply_f1_overlay.py`; PR #11 core, thanks to Radek Sipka `@rsipka`):**
  - From `SYSTem:OTA:BEGin` until `ABORt`, the next `BEGin`, or reboot, `MMEMory:DELete "/ota/stage.bin"` and `MMEMory:FORMat` return `-221`. A `BEGin` that fails clears any previously verified state; a package that fails a repeated `VERify?` is demoted and cannot be committed; and `COMMit` re-verifies the raw NOR package CRC right before the first erase (`"package_changed"`, `0` sectors erased on mismatch).
  - Accelerated `SYSTem:OTA:VERify?` with XIP-only 16-entry nibble-table `fast_crc32()`/`fast_crc16()` and `lfs_file_seek()` extent scanning, and moved verification to a low-priority `t3_ota` task (`TASK_PRIO_BASE - 2`, `640` words = `2,560 B`, torn down via `task_kill("t3_ota")` before `COMMit` and on `ABORt`/`*RST` so `0 B` of stack remains allocated during RAM0-tight commit) so display and touch stay responsive; `ABORt`, `*RST`, and BLE disconnect cancel a running verify cleanly.
- **Bluetooth Update Refused After an Earlier One (`firmware/core/t3_ota.{h,c}`, `firmware/core/t3_sampler.c`; PR #10, thanks to Radek Sipka `@rsipka`):** The installed package stayed in `/ota/stage.bin` and took up most of the storage, so an app that checks the free space refused the next update. It is now deleted at start-up.
- **Blinking Static Pages (`firmware/ui/t3_ui_minimal.c`; PR #10, thanks to Radek Sipka `@rsipka`):** `SETTINGS`, `MENU`, `GRAPHS`, `VIB/IMU`, `ABOUT`, `HELP` and the `CFG` pages (including `CFG_DISP`) went black for a moment about every `5 s`, because the periodic safety repaint cleared the whole screen first. It now draws over the page and repaints only the unpainted gaps around it using a stack-local heal context (`0 B` permanent `.bss`), so damaged pixels are still repaired without blinking.
- **Pi BLE Gateway Retry Self-Disconnect (`gateway/pi/t3-ble-gateway.py`, `tests/host/test_gateway.py`):** Cleared `disconnected` immediately after entering `async with client_cls(...) as client:` in `_ble_connect_once()` so a `disconnected_callback` fired during an internal Bleak `le-connection-abort-by-local` retry does not immediately drop the newly established link.
- **Current Direction Status (`SENSe:CURRent:REVerse:BOARD?`, `firmware/core/t3_meas.h`, `firmware/core/t3_sampler.c`; PR #6, thanks to Radek Sipka `@rsipka`):** `MEASure:CURRent?` and `FETCh?` could return signed current for one more sample after switching to `AUTO` on a board that is still being detected, and `PENDING` ended before the last detection attempt was finished. The status now changes together with the mode, the loaded calibration, and the detected board.

### Verification
- **Host tests:** `1,800/1,800` C99 plain & ASan/UBSan (`-Wall -Wextra -Werror`, GCC 13.3.0 & Apple Clang), `test-ui` (`ui_render`, 7 themes, `0` missing glyphs, steady/flashing padlock contrast & static-page gap self-heal), `25/25` `test_gateway.py`, `13/13` `test_uboot_scripts.py`, `6/6` `test_web_console.py`, `5/5` `test_ota.py`, `1/1` `test_cal_race.py`.
- **Live `T3-Orange` verification:** Two-stage wireless BLE OTA (`STAGE=5, RC=0, HEAP_FLOOR = 9,472 B >= 8,192 B` commit reserve, automatic boot `/ota/stage.bin` cleanup `FREE_B = 688,128 B`, `-221` staged protection, `53.2 s` non-blocking background `SYST:OTA:VERify?` on `PAGE_HOME`), `500 Hz` 6-window graph sweep (`LMAX = 3..6 ms`), `UI` stack `2,744 / 4,096 B` (`33.0%` free, `sat = 0`), `t3_ui_autotest.py --no-camera` `22/22` PASS, and 14 `1920×1080` microscope comparisons across `BLACK` and `CLASSIC` themes.

---

## [0.6.2] — 2026-12-30

### Added
- **Automatic Current Direction With Persistent Override (`SENSe:CURRent:REVerse ON|OFF`, `SENSe:CURRent:REVerse:AUTO ON|OFF`, `SETTINGS` → `REVERSE`, default `AUTO`; PR #5, thanks to Radek Sipka `@rsipka`):**
  - Some units (seen on a `T3/P/L` shipped with stock `V2.0.3`) read Bottom → Top flow as `-A`, with meter self-draw appearing on Bottom-port supply instead of Top. Reversing negates the zero-corrected shunt current, so the reading, arrow, graphs, and logs all follow the `Bottom → Top = +A` convention.
  - `AUTO` picks the direction from the barometer: reversed for `BMP280`, normal for `ENS220`. An unconfirmed barometer is retried, then the normal direction is used with a warning (`BOARD NOT DETECTED`, `AUTO: UNKNOWN`, `BOARD_UNK` in the event log). Until detection is settled, `MEAS:CURR?` and `FETCh?` return `-200` and `DATA:LOG` waits (`SENSe:CURRent:REVerse:BOARD?`). Graph history is re-signed whenever the direction changes. Disassembled stock `V2.0.3` and `V2.0.4` firmware separates the two board types the same way.
  - Stored as two flags in a previously reserved `T3C1` byte (`+92`, with `MASK` `0x04`; bit 0 = fixed `ON`, bit 1 = fixed `OFF`), so existing records load as `AUTO` and `<= v0.6.1` firmware still accepts new records. The on-device card saves immediately without persisting other unsaved calibration; over SCPI use `CALibration:STORe`.
- **Rootless Podman Support (`scripts/build_f1.sh`, `docs/BUILD-ENVIRONMENT.md`, `docs/INSTALL.md` §5; PR #4, thanks to Radek Sipka `@rsipka`):** `CONTAINER_ENGINE=docker|podman` selects the container engine. The default is still Docker, with Podman used when `docker` is not installed.
- **Stock `V2.0.3` Template Converter (`scripts/convert_template_v203.py`, `docs/INSTALL.md` §6; PR #3, thanks to Radek Sipka `@rsipka`):** Rewrites a local `V2.0.3` OEM slot template (`VM` at `0x133000`) to the `V2.0.4` layout (`VM` at `0x138000`) so `patch_slot_header.py` accepts the packed slot. Keeps `app.bin` and OEM resources byte-identical, drops old `VM` bytes, and refuses any other layout. Tested on one `V2.0.3` unit over USB; BLE OTA is untested.
- **Hardware & Flash-Layout Revision Documentation (`docs/hardware/ac707n-br35-technical-notes.md` §2.6 & §6.1, `docs/USER-GUIDE.md` §9, `docs/INSTALL.md` §6):** Documented `ENS220`/`V2.0.4` vs `BMP280`/`GXCAS I340U`/`V2.0.3` differences, the `0x133000` vs `0x138000` `VM` layout and BLE OTA `0x12A000..0x137FFF` collision risk, and the self-draw-free Top/Bottom input port recommendations for each board revision.

### Fixed
- **Boot `0x77` I²C NACK on `ENS220` Boards (`firmware/core/t3_meas.h`):** Updated `t3_board_identify()` to probe `0x77` (`is_probe = 1`) before reading register `0xD0` (`is_probe = 0`), preventing an expected `BUS1` `NACK` and `consec_err++` during `ENS220` startup.
- **`CALibration:LOAD` vs `REVERSE` Mutex Race (`firmware/core/t3_sampler.c`, `tests/host/test_cal_race.py`; PR #5):** Held `s_cfg_mutex` until loaded calibration values are applied to RAM.

### Verification
- **Host tests:** `1697/1697` C99 plain & ASan/UBSan/LSan (`-Wall -Wextra -Werror`, GCC 13.3.0 & Apple Clang), `23/23` `test_gateway.py`, `13/13` `test_uboot_scripts.py`, `5/5` `test_ota.py`, `1/1` `test_cal_race.py`.
- **Live `ENS220` (`V2.0.4`) verification (`T3-Orange`):** Wireless BLE OTA of PR #5 (`93645c0`, zero power drop to RPi 5 load), `BOARD? = ENS220,OK`, `AUTO? = 1`, `REV? = 0`, `Bottom → Top = +A` parity, `*RST`/`CAL:STOR`/`CAL:LOAD`/`SYST:REBoot` persistence, 3-tap `SETTINGS → REVERSE` cycle, `t3_ui_autotest.py --no-camera` `21/21`, and `301.1 s` BLE soak (`LMAX = 12 ms`, `0` errors, `0` reboots, `0` new I²C faults).

---

## [0.6.1] — 2026-12-28

### Added
- **Remote Soft-Reboot & BLE Post-Mortem Diagnostics (`firmware/core/t3_version.h`, `firmware/proto/t3_scpi.c`, `firmware/core/t3_sampler.c`, `vendor/open-atorch-t3/include/t3_bsp.h`, `vendor/open-atorch-t3/src/t3_bsp.c`, `scripts/apply_f1_overlay.py`):**
  - Bumped `T3_FW_VERSION` to `0.6.1-scpi` and stamped `T3_BUILD_SHA` at overlay time; exposed `SYSTem:INFo:BUILD?` (`<version>+<sha>`) so automated OTA checks can distinguish builds unambiguously.
  - Added `SYSTem:REBoot` (`DIAG_CMD_REBOOT = 28`, gated by `SYST:DIAG ON` or local `OTA ARM`) to flush LittleFS, stop capture/mic, cleanly disconnect BLE (`t3_ble_scpi_quiesce_disconnect()`), and execute `p33_soft_reset()`.
  - Added retained `RAM0` (`0x136600`) OTA stage/error tracking (`ota_status`, `ota_detail`) and read-only BLE queries `DIAGnostic:OTA:LAST?` and `DIAGnostic:CRASh?`, plus gated `DIAGnostic:CRASh:CLEar` (`DIAG_CMD_CRASH_CLEAR = 29`) and `SR3` (`0x15`) in `DIAGnostic:OTA:SPIProbe?`.
- **VirtualHere USB Claiming, Coexistence & Remote-Access Security Documentation (`docs/scpi/pi-gateway.md` §8, `docs/INSTALL.md` §13, `docs/TODO.md`):**
  - Documented how `vhusbd` (`:7575`) claims ATORCH T3 USB identities (`0483:5750`, `0483:5b50`, `4c4a:2942`) via `usbfs`, why local Pi flashing (`EBUSY` / missing `/dev/sg*`), remote `--vh-port` APP → UBOOT re-enumeration, multi-T3 `usb.core.find()` ambiguity, and non-isolated `[HID]` ground loops occur.
  - Compared four coexistence options (`IgnoredDevices` exclusion, client `Auto-Use` off, remote Linux `--vh-port`, and wireless BLE SCPI OTA), analyzed WireGuard VPN vs. WAN firewall port-NAT security risks for `:7575` and SCPI ports (`:5026`+), and added a medium-priority hardening item (including multi-T3 `--bus`/`--address` targeting) to `docs/TODO.md`.
- **Release Workflow `.t3ota` Binary & Automated Changelog Notes (`.github/workflows/release.yml`, `tests/host/test_ota.py`):**
  - Extended `.github/workflows/release.yml` to package and attach `${PREFIX}.t3ota` (`T3O1` + `LZMA1` wireless BLE OTA binary) alongside `${PREFIX}-app.bin` and `${PREFIX}-src.tar.gz`, include it in `SHA256SUMS`, and auto-populate GitHub Release notes from the matching `CHANGELOG.md` section.
  - Replaced the unit MAC string in `tests/host/test_ota.py` mock fixtures with synthetic `AABBCCDDEEFF`.

### Fixed
- **OTA Commit Screen `dbi_spi.c:726` LCD Bounds Assert (`firmware/ui/t3_ui_minimal.c`):**
  - Clamped the `s_ota_committing_ui` bottom-fill loop (`y = 132..DISP_H` step `22`) so the final strip (`y = 220`) uses `h = 20` instead of `22` (`yend = 241 >= lcd_height 240`, which tripped SDK `dbi_spi.c:726 ASSERT-FAILD: yend < __this->lcd_height` and triggered a watchdog reset before `t3_bsp_ota_commit_enter()` could run), and added defensive `DISP_W`/`DISP_H` bounds clamping in `flush_rect_packed()`.

### Changed
- **BLE OTA-While-In-Use Reliability (`vendor/open-atorch-t3/src/t3_bsp.c`, `firmware/core/t3_ota.{h,c}`, `scripts/t3_ota_push.py`):**
  - `t3_bsp_ota_commit_enter()` now runs `t3_ble_scpi_quiesce_disconnect(300)` and `ble_busy_wait_idle(0)` in XIP before entering `AT(.volatile_ram_code)` `ota_commit_ram_enter()`, and `t3_bsp_ota_spiprobe()` calls `ble_busy_wait_idle(0)` before probing `SPI0`.
  - Cached `dcrc0` during `t3_ota_verify()` when `0x005000` has a valid `app_area_head` (cutting `SYST:OTA:COMMit` prep from ~49 s to ~1.5 s) and added `10 ms` RTOS yields during Step 3 `res_backup`.
  - Hardened `scripts/t3_ota_push.py` with a silent post-`COMMit` wait (`--commit-wait`, auto-extending to `115 s` when upgrading from `0.6.0-scpi`), rejection of transient `"BLE not connected"` / `"Port already in use"` replies, `SYST:UPT?` reboot verification, and `--expect-version`.
- **Native `INA226` Shunt Polarity (`Bottom/Female IN → Top/Male OUT = +A`), Dead-Band-Aligned Arrow & `PAGE_ATT` `IN`/`OUT` Swap (`firmware/core/t3_sampler.c`, `firmware/core/t3_meas.h`, `firmware/ui/t3_ui_minimal.c`, `firmware/core/t3_att.{h,c}`, `firmware/core/t3_help.c`, `tests/host/test_scpi.c`, `docs/`):**
  - Removed the unary negation of `m.raw_shunt` in `firmware/core/t3_sampler.c` so normal charging/load flow from the self-draw-free **Bottom USB-C (female, `IN`) → Top USB-C (male, `OUT`)** reads positive **`+A`** (matching native `INA226` shunt polarity and preserving the 4th decimal digit in `HERO` 6-character layout).
  - Extracted pure-C99 `t3_meas_curr_arrow_deg()` in `firmware/core/t3_meas.h` and updated `draw_top_bar_col()` / `ui_top_sig()` in `firmware/ui/t3_ui_minimal.c`:
    - Aligns the idle grey bar strictly to the active hysteretic `SENSe:CURRent:DEADband` (`ibus_ua == 0`) instead of a hardcoded `±2 mA` threshold.
    - Displays bright green forward (`Bottom → Top`, `UP` at `0°`) for `+A` and amber reverse (`Top → Bottom`, `DOWN` at `0°`) for `-A`.
    - Fixed a pre-existing landscape rotation bug (`(base + 360U - rot_deg) % 360U` instead of `+ s_rot_active`) so the arrow points in the true physical port-to-port direction at `90°` (`LEFT` for `+A`) and `270°` (`RIGHT` for `+A`) as well as `0°`/`180°`.
  - Swapped `PAGE_ATT` 2D reticle (`render_att_2d_reticle_strip()`) and 3D wireframe (`t3_att_project_box3d()`) `IN`/`OUT` labels so green `IN` marks the Bottom (female) port and cyan `OUT` marks the Top (male) port across all 4 rotations, and updated `t3_help.c`, `USER-GUIDE.md`, `command-reference.md`, `calibration.md`, and `ac707n-br35-technical-notes.md`.
- **Mobile & Cross-Platform Companion Client Options (`docs/TODO.md`):**
  - Documented the deferred BLE NUS (`6E400001..0005`) mobile/web companion client options and iOS distribution constraints in `docs/TODO.md`: clarified why EU DMA and Japan MSCA alternative iOS distribution still require a paid `$99/€99/yr` Apple Developer Program membership for Apple Notarization, and recorded the three `$0/yr` paths (static GitHub Pages Web Bluetooth PWA for Android/Desktop Chrome + iOS Bluefy, `t3-ble-gateway` LAN HTTP/WebSocket Safari PWA, and open-source `CoreBluetooth` `.ipa` free Personal Team sideloading via SideStore / AltStore Classic) alongside marking the `1280×640` GitHub social preview banner complete.

---

## [0.6.0] — 2026-12-22

Release `0.6.0-scpi` (`app.bin = 1,031,680 B`, packed slot `1,089,536 B` / `0x10a000`, `86.4%` of `0x133000`; `.bss = 67,360 B`, `.data = 6,976 B`, `.data_code = 22,912 B`; `.t3ota = 618,823 B` / `60.0%`).

### Added
- **Persistent BLE Central Peer-MAC Allowlist (`firmware/core/t3_ble_acl.{h,c}`, `firmware/transport/t3_ble_scpi.{h,c}`, `firmware/core/t3_sampler.c`, `firmware/proto/t3_scpi.c`, `firmware/ui/t3_ui_minimal.c`, `scripts/apply_f1_overlay.py`):**
  - Added default-open, LittleFS-persisted (`36 B` IEEE CRC-32 `/cfg/ble_acl.bin`) `4`-entry central MAC allowlist (`t3_ble_acl_t`) surviving `*RST` and power-cycles.
  - Enforces allowlist on `HCI_SUBEVENT_LE_CONNECTION_COMPLETE` (`t3_ble_scpi_on_connect_ex()` + `app_ble_disconnect()` + immediate `s_acl_denied` GATT drop), prevents self-lockout (`-221` if enabling with `COUNT == 0` or active peer missing), exposes `SYSTem:COMMunicate:BLE:{PEER?,ACL?,ACL:ADD,ACL:STATe,ACL:CLEar}` (`DIAG_CMD_BLE_ACL = 27`), and provides a local `PAGE_SETTINGS` anti-lockout tap-clear (`BLE_ACL_CLR,0,1`) when BLE is disconnected.
- **Stage-Verify-Then-RAM-Commit BLE SCPI OTA Engine (`T3O1` + `LZMA1`, `firmware/core/t3_ota.{h,c}`, `vendor/open-atorch-t3/src/t3_bsp.c`, `firmware/proto/t3_scpi.c`, `firmware/ui/t3_ui_minimal.c`, `scripts/t3_ota_push.py`):**
  - Implemented `T3O1` (`64 B` LE header + `LZMA1` `FORMAT_ALONE` `preset=6` `32 KiB`-dict payload, compressing `1,026,912 B` `app.bin` to `616,285 B` = `60.0%`, leaving `> 104 KiB` free inside `704 KiB` LittleFS `/ota/stage.bin`) and raised BLE SCPI `RX_RING_SIZE` to `1024U` (`240 B`-safe `<= 238 B` Base64 `DATA` lines).
  - Added pre-flight `VERify?` using temporary `RAM0` `malloc()` workspace (`0 B` permanent `.bss`): validates `T3O1` CRCs, extracts raw LittleFS NOR `extents[]`, re-reads raw NOR via `extents[]`, and dry-runs the pure-C99 `AT(.data_code)` `LZMA1` decompressor (`app_len`, `app_crc32`, `app_dcrc1`, `dcrc0`).
  - Added `COMMit`: preserves running unit's `54,048 B` OEM `res` (stopping on any raw unscrambled `0xFF` `32 B` block for exact retail flash & `pack_t3_slot.py` parity) into `0x12A000..0x137FFF`, builds scrambled `256 B` `app_area_head` (`VM = 0x8000`), synchronizes `"OTA COMMITTING / DO NOT UNPLUG"` to `ui_task`, and enters an XIP-free `AT(.volatile_ram_code)` `JL_SPI0` (`0x00FE0700`) RAM commit routine (inside `[data_code_pc_limit_begin .. data_code_pc_limit_end]`, mode-matched `SFC0` CRM exit + `0x0008` 1-wire RX + `1 µs` `tSHSL`, non-destructive `0x9F` JEDEC + `16 B` `0x005000` pre-erase gate, `SR2`-preserving WP clear + Puya `0x98` `GBULK` global block unlock, inlined P33 WDT pet `0x00F2C818`, `app_area_head` programmed last, `0x12A000..0x137FFF` erased clean, and `p33_soft_reset()`), verified end-to-end over live wireless BLE SCPI OTA on `T3-Black`.
  - Added SCPI commands `SYSTem:OTA:{BEGin,DATA,POS?,VERify?,COMMit,ABORt,STATus?}` (gated by `SYST:DIAG ON` or `PAGE_SETTINGS` local `OTA ARM` `5 min` toggle, `DIAG_CMD_OTA_BEGIN = 25`), `DIAGnostic:OTA:SPIProbe?` (`DIAG_CMD_OTA_SPIPROBE = 26`, read-only `AT(.volatile_ram_code)` SPI0 JEDEC/`SR1`/`SR2`/`0x005000` check), `90 s` gateway `SYST:OTA:VERify?` timeout + `scripts/t3_ota_push.py` (`--pack-only`, `3`-line windowed TCP SCPI upload with `POS?` rewind/retry, and `SYST:OTA:STATus?` reconnect fallback), `2 MiB` `1 → 0` NOR round-trip tests in `tests/host/test_scpi.c` (`1,639/1,639` C99 + ASan/UBSan assertions), and `tests/host/test_ota.py`.
- **On-Device `3×3` SCPI Help UI (`PAGE_HELP` / `PAGE_HELP_TOPIC`) & `SYSTem:HELP?` (`vendor/help/`, `firmware/core/t3_help.{h,c}`, `firmware/ui/t3_ui_minimal.c`, `firmware/proto/t3_scpi.c`, `firmware/core/t3_sampler.c`):**
  - Vendored `ksstech/help` (`help.{h,c}`) with `#ifndef` embedded bounds (`helpMAX_TOPICS=16`, `helpMAX_OVERRIDE=4`, `helpBLOCK_TEXT=512`, `helpBLOCK_RUNS=24`) and `-DHELP_NO_MALLOC` (`0 B` heap), serialized across `t3_ui` and `t3_scpi` via `s_help_mutex`.
  - Added `9`-topic XIP HTML SCPI help document and 37-column word-wrapper (`t3_help.{h,c}`) with live `SYSTem:DIAGnostic` `data-sec="diag"` filtering, `PAGE_HELP` `3×3` touch matrix (single-DMA `76×62 px` tiles, reachable from `ABOUT` → `HELP` and `DIAG:UI:PAGE HELP`), and scrollable color-coded `5×7` `PAGE_HELP_TOPIC` viewer (reusing `t3_ui_scratch_t` union, `+0 B` union `.bss`).
  - Added single-line PyVISA-safe SCPI commands `SYSTem:HELP:TOPics?` and `SYSTem:HELP? ["<topic>"[,<start_line>]]`, verified in `tests/host/test_scpi.c`.
- **On-Device `704 KiB` LittleFS (`v2.11.3`) & Zero-Jitter Standalone Measurement / Event Logger (`vendor/littlefs/`, `firmware/core/t3_fs.{h,c}`, `firmware/core/t3_sampler.c`, `firmware/transport/t3_ble_scpi.c`, `firmware/proto/t3_scpi.c`, `vendor/open-atorch-t3/src/t3_bsp.c`):**
  - Vendored upstream `littlefs-project/littlefs` `v2.11.3` (`6cb4e86540ec`, `BSD-3-Clause`) compiled with `-DLFS_NO_MALLOC` (`0 B` dynamic heap) over hard-bounded `[0x140000..0x1EFFFF]` (`176 × 4 KiB = 704 KiB`) BSP NOR hooks (`t3_bsp_lfs_{read,prog,erase_4k}` with task-context check, `ble_busy_wait_idle(0)`, and `tzflash_origin_read`).
  - Added safe boot mounting (`t3_fs_boot_mount()`): auto-formats and creates `/log` only when superblock sectors `0` and `1` (`0x140000..0x141FFF`) are `100%` blank `0xFF`, and refuses to wipe flash (`MOUNTED=0`, `FS_ERR`) on corrupted non-`0xFF` superblocks until an explicit `SYSTem:DIAGnostic ON`-gated `MMEMory:FORMat` (`DIAG_LOCKED` ID `24`).
  - Added zero-jitter standalone measurement logging (`24 B` CRC-8 `t3_log_rec_t` staged in a `32`-slot RAM ring in `t3_sampler` with zero flash I/O and flushed asynchronously by `scpi_task` Priority 4 even when BLE is disconnected, pausing automatically during active `AUDio:CAPture` or `DIAG:AUDio:BENCh`) with `CIRCular` `/log/meas.bin` → `/log/meas.old` rotation or `STOP` ceiling at `DATA:LOG:MAXSize`, plus optional non-stealing `16`-slot event mirroring to `/log/events.csv` (`64 KiB` cap).
  - Added single-line PyVISA-safe SCPI commands `MMEMory:{STATus?,CATalog?,DATA:HEX?,DELete,FORMat}` and `DATA:LOG:{INTerval,MODE,MAXSize,EVENts,STARt,STOP,CLEar,STATus?,READ?}`, verified across a `704 KiB` `1 → 0` NOR simulator in `tests/host/test_scpi.c` (`1,066/1,066` assertions).
- **On-Device `T3C1` (`128 B`) NOR Flash Calibration Engine, `CALibration:*` SCPI & `32 KiB` `VM` Slot Header Patcher (`firmware/core/t3_nvcal.{h,c}`, `firmware/core/t3_sampler.c`, `firmware/proto/t3_scpi.c`, `vendor/open-atorch-t3/src/t3_bsp.c`, `scripts/patch_slot_header.py`, `scripts/{pack_slot,build_f1}.sh`):**
  - Added `scripts/patch_slot_header.py` (invoked automatically by `pack_slot.sh` and `build_f1.sh` when `PACK != 0`) to shrink `app_area_head[2]` (`VM` @ `0x138000`) length from `0x0BA000` (`744 KiB`) to `0x008000` (`32 KiB`, matching `TCFG_VM_SIZE = 32`) with full `hcrc2`/`dcrc0`/`hcrc0` self-verification, unlocking `0x140000..0x1F1FFF` (`712 KiB`).
  - Added pure-C99 power-fail-atomic `128 B` `T3C1` IEEE CRC-32 calibration storage across `0x1F0000..0x1F0FFF` (Sector A), `0x1F1000..0x1F1FFF` (Sector B), and `0x1FE000..0x1FEFFF` (Survival Vault) — `32` append-only saves per `4 KiB` sector before alternate-sector ping-pong erase, two-phase payload-then-CRC write, uncached `tzflash_origin_read` `128 B` readback verification, `ble_busy_wait_idle(0)` pre-erase wait, and strict task-context + `[0x1F0000..0x1F1FFF] ∪ [0x1FE000..0x1FEFFF]` address enforcement.
  - Added SCPI commands `CALibration:STORe`, `CALibration:LOAD`, `CALibration:STATus?`, `CALibration:OEM?` (read-only factory `KV00` `INA226` calibration query), and `SENSe:RIPPle:CALibration[:CLEar]`, plus a `1 → 0` NOR flash simulator test suite in `tests/host/test_scpi.c`.
- **MAC-Verified Stock Flash Restore Host Tool (`scripts/t3_restore_stock.py`, `tests/host/test_uboot_scripts.py`, `docs/INSTALL.md`):**
  - Added `scripts/t3_restore_stock.py --backup <2MB.bin>` (`--slot-only`, `--dry-run`, `--verify-live-mac`) with fail-closed offline validation (`root[0..5]` `0xFFFF` LFSR + `CRC-16/XMODEM`, `0x005000` `dcrc0`/`dcrc1`, and `0x1FFF40..0x1FFF47` `key_mac` `>H` `CRC-16/XMODEM`), live `0x1FF000..0x1FFFFF` `key_mac` physical-unit identity enforcement (`exit 7` with zero writes on cross-unit mismatch), hard `< 0x005000` / `>= 0x1FF000` boundary protection, and full readback SHA-256 verification across `0x005000..0x1FEFFF` (`506 × 4 KiB`) or `0x005000..0x137FFF` (`307 × 4 KiB`).
- **Multi-Unit Systemd `@` Templates & Shared `[instance:<name>]` Gateway Config (`gateway/pi/t3-ble-gateway.py`, `gateway/pi/t3-scpi-healthcheck.py`, `gateway/pi/t3-ble-gateway@.service`, `gateway/pi/t3-scpi-healthcheck@.{service,timer}`, `gateway/pi/install-gateway.sh`):**
  - Added `--instance <name>` (`[instance:<name>]` sections inside a single shared `/etc/t3-ble-gateway.conf` with auto-derived `/var/lib/t3-audio-<name>` and `t3_<name>` prefixes) and MAC-agnostic systemd `@%i` template units so multi-meter Pi gateways require zero duplicated unit, timer, or config files.
  - Added `--config`, `--instance`, `--quiet`, and `--require-ble` flags to `t3-scpi-healthcheck.py`.

### Changed
- **Zero-Error Disconnected Bench Standby & Single-Line `[Dis]Connect` Transition Logging (`gateway/pi/t3-ble-gateway.py`, `gateway/pi/t3-scpi-healthcheck.py`):**
  - Eliminated repeated `WARNING` / `ERROR` log spam and 60 s daemon restart thrash when bench T3 meters are powered off: `t3-ble-gateway.py` now logs one startup standby `INFO` line, emits zero warnings/errors during disconnected BLE polls or TCP standby queries (`BLE not connected\r\n`), jitters BLE reconnect intervals across instances, and logs strictly one `WARNING` transition message on each BLE connect or disconnect event; `t3-scpi-healthcheck.py` treats `BLE not connected` as healthy daemon standby (`exit 0`) unless `--require-ble` is passed.
- **Complete `0x000000..0x1FFFFF` `SDFILE` Flash Map, Stock-Restore Regions & `v0.6+` Roadmap (`docs/hardware/ac707n-br35-technical-notes.md`, `docs/INSTALL.md`, `docs/TODO.md`):**
  - Documented the byte-verified `2 MiB` Puya `P25Q16H` `SDFILE` partition table (`root`, `app_area_head`, `res`, `VM` `TCFG_VM_SIZE = 32` `32 KiB` runtime cap unlocking `712 KiB`, `BTIF`, `EXIF`, `DATA` `KV00`, unallocated `0x1FE000`, and `0x1FFF40..0x1FFF47` `key_mac` `6 B` LE MAC + `>H` `CRC-16/XMODEM`), programmatic `1 B` write vs. `4 KiB` erase granularity (`tzflash_write` / `IOCTL_ERASE_SECTOR`), region-by-region UBOOT stock-restore rules and quiet-standby troubleshooting in `docs/INSTALL.md` §10.1 / §13, and the `v0.6+` storage (`704 KiB` `littlefs` + `8 KiB` `128 B` `T3C1` A/B calibration + `4 KiB` `0x1FE000` vault), `DEFLATE`/`LZMA` Stage-Verify-Then-RAM-Commit OTA, `0xFFE0` removal, `ksstech/help` tile-matrix UI, and lowest-priority BLE peer-MAC allowlist roadmap in `docs/TODO.md`.

### Removed
- **Legacy ATorch `0xFFE0` Binary GATT Service & 1 Hz `36 B` Telemetry (`firmware/proto/t3_atorch_proto.{c,h}`, `firmware/transport/t3_ble_scpi.{h,c}`, `scripts/apply_f1_overlay.py`, `vendor/open-atorch-t3/include/t3_bsp.h`):**
  - Removed the legacy ATorch `0xFFE0`/`0xFFE1`/`0xFFE2` GATT attributes (`0x0050..0x0055`), `0xFFE0` 16-bit advertising UUID, 1 Hz `36 B` `0xFFE1` background telemetry sender, unauthenticated `10 B` `0xFFE2` RX reset/zero handler, and `firmware/proto/t3_atorch_proto.{c,h}`, leaving a clean 128-bit BLE Nordic UART Service (`0x0060..0x006B`: `6E400001..0005`, `ADV_IND` Flags `0x06` + `"T3_MTR"`, `SCAN_RSP` 128-bit NUS UUID + `"T3_MTR"`) and adding `apply_f1_overlay.py --restore`.

---

## [0.5.3] — 2026-12-21

Pre-launch polish and supply-chain hardening release (`0.5.3-scpi`) preserving **`+0 B` `.bss` / `.data` / `.data_code` growth** (`_MALLOC_SIZE = 130,240 B`, `93,440–94,208 B` live idle free heap; `app.bin = 970,336 B`, packed slot `1,028,096 B` / `0xfb000`, `81.8%` padded / `81.5%` unpadded of `0x133000`, `224.0 KiB` free slot headroom). Adds a selectable `HERO` `4×4` 6-character extra-decimal `HOME` layout alongside `MINMAX` (`HhMMmSS` session timer, 1-tap body toggle, and `DISPlay:HOME[:LAYout]`), AGPLv3 §13 source URL display/query, microsecond midpoint-hysteretic ripple frequency estimation, NTC-fault history spike protection, coincident flat-trace color dashing, wrap-safe `jiffies_usec2offset()` UI/audio/BSP timing with `min` jitter metrics, and full SHA/digest supply-chain pinning with compose-free Docker builds.

### Added
- **Selectable `HERO` & `MINMAX` `PAGE_HOME` Layouts + `HhMMmSS` Session Timer (`firmware/core/t3_time.{h,c}`, `firmware/ui/t3_ui.{h,_minimal.c}`, `firmware/proto/t3_scpi.c`, `scripts/t3_ui_autotest.py`):**
  - Added pure-C99 6-character extra-decimal value formatter `t3_fmt_val6()` (`0.1 mV / 0.1 mA / 0.1 mW` resolution below `10`, decade rounding promotions, and signed-zero suppression across all positive and negative decades).
  - Added boot-default `HERO` `PAGE_HOME` layout (`HOME=1`: three `36 px` V/I/P cards at `y = 24, 63, 102` without unit letters, rendering giant `4×4` `20×28 px` 6-character `NOW` on the left and stacked `2×2` `10×14 px` dimmed 6-character `MAX`/`MIN` on the right, above three `22 px` `2×` lower cards at `y = 142, 167, 192`).
  - Added 1-tap `PAGE_HOME` body toggle (`y = 22..213`), SCPI `DISPlay:HOME[:LAYout] <HERO|MINMax|1|0>` / `?` (preserved across `*RST`, logging `CFG_HOME` with `v1=0|1`, `v2=0` SCPI / `1` UI), `,HOME=<0|1>` in `DIAG:UI:STATe?`, and `21/21` automated steps in `scripts/t3_ui_autotest.py`.
  - Updated `PAGE_HOME` session timer (`t3_fmt_home_time_baro()`) from `DdHHhMMmSSs` to `HhMMmSS` (`0h00m00`, `0h05m09`, `26h03m04`, clamped at `99999h59m59`, no leading zero on hours).
- **AGPLv3 §13 Source Repository URL on `PAGE_ABOUT` & SCPI (`firmware/core/t3_version.h`, `firmware/ui/t3_ui_minimal.c`, `firmware/proto/t3_scpi.c`):**
  - Added read-only SCPI query `SYSTem:INFo:URL?` returning `https://github.com/ksstech/ate-atorch-t3-open` (`0 B` RAM, always available regardless of `SYST:DIAG` or `SYST:LOCK`) and rendered all-uppercase `GITHUB.COM/KSSTECH/ATE-ATORCH-T3-OPEN` (`222 px` @ `x = 9` in `5×7` font, avoiding `> 240 px` clipping and `s_font5x7_lc` unit-glyph substitution) above `OPEN-ATORCH-T3 INSPIRED` on `PAGE_ABOUT`.
- **Minimum-of-N UI & LCD Timing Diagnostics (`firmware/ui/t3_ui_minimal.c`, `firmware/core/t3_meas.h`):**
  - Added `FMIN=<us>` and `TMIN=<us>` minimum frame/tap latency reporting to `DIAG:UI:STATe?` (`FMIN=<us>` also in `DIAG:LCD:INFO?`; reset on page change, `SENS:ACC:RES`, and `*RST`) and upgraded `DIAG:LCD:BENCh?` to a 5-strip `DMA`/`SEM` benchmark appending `DMIN=<us>,DMAX=<us>,SMIN=<us>,SMAX=<us>` (`t3_stats5_u32()`).

### Changed
- **Supply-Chain Pinning & Compose-Free Docker Build (`docker/Dockerfile.builder`, `.github/workflows/{ci,release}.yml`, `scripts/build_f1.sh`, `scripts/build_ref_meter.sh`, `.gitmodules`):**
  - Pinned all third-party GitHub Actions in `ci.yml` and `release.yml` to immutable 40-char commit SHAs, pinned `ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f` in `Dockerfile.builder`, and pointed `third_party/jl-uboot-tool` in `.gitmodules` (`D16`) at `https://github.com/ksstech/jl-uboot-tool.git` (`add-br35-ac707n` @ `dc8894642d8e65e11f5629d3cbd9b425c9a696bb`) so `--recursive` clones do not depend on an external personal fork.
  - Replaced `docker compose` in `scripts/build_f1.sh` with direct `docker run --ulimit nofile=65536:65536` (preserving the file-descriptor limit required by JieLi's `pi32v2` Gold LTO linker on Docker 29+ while ensuring Ubuntu 24.04, Debian 12 `bookworm`, and Debian 13 `trixie` require only `docker.io`) and added a `docker compose` / `docker-compose` fallback in `scripts/build_ref_meter.sh`.
- **Coincident Multi-Trace Graph Dashing & 64-Bit Y-Mapper (`firmware/ui/t3_gfx_strip.{h,c}`, `firmware/ui/t3_ui_minimal.c`):**
  - Upgraded `t3_graph_map_val_to_y()` to `int64_t` arithmetic (overflow-free across `[INT32_MIN, INT32_MAX]`) and added `t3_graph_dash_visible()` alternating `4 px` color dashes when 2–3 flat traces overlap within `±1 px` (`0 B` `.bss`, ignoring invalid NTC columns).
- **Public-Launch Documentation & UI Asset Polish (`README.md`, `docs/TODO.md`, `docs/BUILD-ENVIRONMENT.md`, `docs/images/ui/home.jpg`, `docs/history/`):**
  - Added the GitHub Actions CI badge to `README.md`, updated `docs/images/ui/home.jpg` (`360×360`, EXIF-free) to the `v0.5.3` `HERO` `HOME` microscope capture, documented the 5-stage bench ripple calibration requirements and procedure in `docs/TODO.md`, and trimmed `docs/history/` to the core architecture records (`design.md` and `investigation.md`).

### Fixed
- **Microsecond Midpoint-Hysteretic Ripple Frequency Estimator (`firmware/core/t3_meas.h`, `vendor/open-atorch-t3/src/t3_bsp.c`):**
  - Replaced `10 ms`-tick `t3_bsp_now_ms()` timing and un-gated mean crossings in `t3_bsp_capture_ripple()` (which reported `7.2–8.4 kHz` false ripple on `25–29 mVpp` quiet-DC GPADC noise) with `jiffies_usec2offset()` microsecond timing and pure-C99 `t3_ripple_analyze_mv()` (`< 40 mVpp → 0 Hz` noise gate, peak-to-peak midpoint hysteresis `[vmin + Vpp/4, vmax - Vpp/4]` supporting asymmetric `5%..95%`-duty buck spikes, and `half_cycles >= 2` single-step rejection). Also passed live `t3_bsp_backlight_get()` (`100%`) instead of hardcoded `85%` into `0xFFE1` ATorch frames.
- **NTC-Fault History `0 °C` Plot Spike (`firmware/core/t3_meas.h`, `firmware/core/t3_sampler.c`, `firmware/ui/t3_ui_minimal.c`):**
  - Stored `T3_HIST_TEMP_INVALID` (`INT16_MIN`, `0 B` `.bss`) on open/short NTC faults, excluded invalid samples from the 5-sample `1 Hz` decimator and `temp_stat` (`--C` / `--` when all samples in window are invalid), and broke plotted line segments cleanly across faulted intervals.
- **Signed-Zero (`-0.00`) Suppression (`firmware/core/t3_time.{h,c}`, `firmware/proto/t3_scpi.c`, `firmware/ui/t3_ui_minimal.c`):**
  - Extracted pure-C99 `t3_fmt_milli2()` and `t3_fmt_deci1()` with unsigned magnitude extraction (suppressing `"-0.00"` for `m ∈ [-9, -1]` and avoiding `INT32_MIN` UB) and normalized float zero in `SENSe:ACCel:CALibration?`.
- **Sub-Tick `session_time_ms >= active_time_ms` Monotonicity (`firmware/core/t3_meas.h`, `firmware/core/t3_sampler.c`):**
  - Replaced `10 ms`-quantized `jiffies_msec()` session elapsed time with `t3_sess_timer_t` driven by the same `dt_us` carry as `t3_acc_integ_t`, preventing `1..9 ms` inversions at `200..500 Hz`.
- **BR35 `jiffies_usec()` Non-`2^32` Wrap Underflow (`firmware/ui/t3_ui_minimal.c`, `firmware/core/t3_audio.c`, `vendor/open-atorch-t3/src/t3_bsp.c`):**
  - Replaced raw `(uint32_t)jiffies_usec()` subtractions (which spiked `s_frame_max_us` to `~2.98 × 10^9 µs` across timer wraps) with RAM-resident (`.data_code` @ `0x00112314`) `jiffies_usec2offset()` across UI, audio, and BSP timing probes.

### Removed
- **Untracked Vendor AC7076A PDFs (`D15`, `docs/hardware/JieLi_AC7076A_*.pdf`):**
  - Moved `JieLi_AC7076A_datasheet.pdf` (`7,978,833 B`) and `JieLi_AC7076A_reference_schematic.pdf` (`381,269 B`) out of tracked git storage into git-ignored local `.ref/` and retained their distributor download URLs, byte sizes, and SHA-256 verification table in `docs/hardware/ac707n-br35-technical-notes.md` §11.

### Verification

#### Firmware Size Comparison (`0.5.3-scpi` vs `v0.5.2`)

| Metric | `v0.5.2` (`0.5.2-scpi`) | `v0.5.3` (`0.5.3-scpi`) | Delta vs `v0.5.2` |
|---|---:|---:|---:|
| `.bss` | `59,776 B` (`0xe980`) | **`59,776 B` (`0xe980`)** | **`0 B`** |
| `.data` | `6,912 B` (`0x1b00`) | **`6,912 B` (`0x1b00`)** | **`0 B`** |
| `.data_code` | `19,008 B` (`0x4a40`) | **`19,008 B` (`0x4a40`)** | **`0 B`** |
| `.dcache_ram_bss` | `24,576 B` (`0x6000`) | **`24,576 B` (`0x6000`)** | **`0 B`** |
| `.text` | `941,088 B` (`0xe5c20`) | `944,416 B` (`0xe6920`) | `+3,328 B` |
| `app.bin` | `967,008 B` | `970,336 B` (`0xece60`) | `+3,328 B` |
| Packed slot | `1,024,000 B` (`81.4%` of `0x133000`; `81.2%` unpadded `1,021,312 B`) | `1,028,096 B` (`81.8%` of `0x133000`; `81.5%` unpadded `1,024,640 B`) | `+4,096 B` (`+0.4 pp`) |
| `HEAP_TOT` (`_MALLOC_SIZE`) | `130,240 B` (`0x1fcc0`) | **`130,240 B` (`0x1fcc0`)** | **`0 B`** |
| `HEAP_FREE` idle (live silicon) | `93,184–94,208 B` | **`93,440–94,208 B`** | **`0 B` leak** |

#### Host & Live Hardware Verification
- **Host test suites:** C99 unified suite **`939/939`** plain + **`939/939`** ASan/UBSan across Apple Clang 21.0.0, Ubuntu 24.04 GCC 13.3.0, and Debian 13 GCC 14.2.0 (`-Wall -Wextra -Werror`, `0` warnings); Python gateway suite `19/19` (`test_gateway.py`); UBOOT helper suite `6/6` (`test_uboot_scripts.py`). Pristine SDK hashes (`7/7`) and pinned `ubuntu:22.04` SHA-256 digest `Dockerfile.builder` build verified.
- **Live silicon & microscope verification (`0.5.3-scpi`):**
  - Microscope visual inspection of `PAGE_HOME` `HERO` (`4×4` 6-char `5.0032` + stacked `2×2` `MAX`/`MIN`, `HhMMmSS`) and `MINMAX` (`1`-tap toggle + `DISPlay:HOME[:LAYout]`, `CFG_HOME`), `PAGE_ABOUT` (`GITHUB.COM/KSSTECH/ATE-ATORCH-T3-OPEN` uniform uppercase `222 px`), and `PAGE_GRAPH_VI` / `PAGE_GRAPH_IP` alternating `4 px` color dashes on coincident flat traces.
  - `20/20` quiet-DC `MEAS:FREQ:RIPP? == 0.0 Hz` (`Vpp = 22–28 mV`), `11/11` `0xFFE1` frames with `bl = 100` alongside concurrent NUS `FETCh?`, `50/50` `500 Hz` `session >= active` monotonicity (`0` inversions), 5-strip `DIAG:LCD:BENCh?` (`DMIN <= DMA <= DMAX`, `SMIN <= SEM <= SMAX`), and **`> 82.7 min` (`4,961 s > 2^32 µs`) live BR35 timer-wrap survival** (`FRM = 62,121 / 121,919 µs`, zero `2.98 × 10^9 µs` underflow).
  - `scripts/t3_ui_autotest.py`: **`21/21` PASS** (`SYST:DIAG? = 0` afterward); locked-mode `DIAG:*` gate: **`8/8`** read-only queries + **`23/23`** `-221` locked rejections PASS.
  - **5-min (`305.08 s`) P3 pre-release BLE soak:** `958` `FETCh?` queries, `0` SCPI/protocol errors, `0` reboots, `LMAX = 5 ms` (`<= 20 ms`), `HOME` `HERO` frame `FMIN = 47.9 ms` (`59.8 ms` last / `79.8 ms` max), `I2C BUS1 OK = 64,114` (`0` NACK/TMO/LOCK/REC/BUSOFF), and `HEAP_FREE` `93,440 → 94,208 B` (`MIN_SAMPLED = 93,440 B`, **`0 B` leak**).

---

## [0.5.2] — 2026-12-21

Single unified firmware build (`0.5.2-scpi`) retiring the Release/DIAGS build split behind a volatile runtime `SYSTem:DIAGnostic` unlock (`DG` amber pill) and `SYSTem:DEBug:LEVel` control, reclaiming **`+2,400 B` more total heap (`-2,496 B` `.bss`)** than `v0.5.1` Release via internal efficiency cleanups (ping-pong lock-free audio DMA handoff, event-driven `0 wake/s` idle audio task, unioned UI scratch buffers, lossless state-signature repaint cache, selective graph history masks, batched `SC7A20` FIFO drain, and bounded sampler handoffs). Adds precision INA226 metering (stock-verified 4-field `KV00` OEM parser, hysteretic current dead-band, gated-absolute `Ah`/`Wh`, configurable `CTIMe`, and tickless `1 ms` `usr_timer` sampling up to `500 Hz`), RAM-only 6-position `SC7A20` accelerometer calibration with Pi gateway `[imu_cal]` auto-reload, C2-isolated USB `[HID]` measurement-impact advisory popup, and top-bar red-dot remote touch/button lockout with `>= 3.0 s` emergency screen-hold unlock.

### Added
- **6-Position `SC7A20` Calibration, USB `[HID]` Advisory & Top-Bar Red-Dot Touch Lockout (Phase P4):**
  - Added RAM-only 6-position `SC7A20` accelerometer calibration `SENSe:ACCel:CALibration <ox>,<oy>,<oz>,<gx>,<gy>,<gz>` / `?` and `SENSe:ACCel:CALibration:CLEar` (`t3_att_cal_t`, `ox/oy/oz ∈ [-250, +250] mg`, `gx/gy/gz ∈ [0.850, 1.150]`, applied before attitude/auto-rotation/`MEAS:VIB:ACC?`, survives `*RST`, logs `CFG_IMU_CAL`, zero writes to flash `>= 0x138000`) plus automatic Pi gateway `[imu_cal]` reload on BLE connect (`gateway/pi/t3-ble-gateway.py`, `gateway/pi/t3-ble-gateway.conf.example`).
  - Added C2-isolated USB `[HID]` measurement-impact advisory popup (`t3_hid_adv_t`, `T3_HID_ADV_AUTO_MS = 5000 ms`, `T3_HID_ADV_COOLDOWN_MS = 30000 ms`, `T3_HID_ADV_BOOT_MS = 1500 ms`, triggered on `usb_otg_online(0) == SLAVE_MODE` at boot and live attach, logs `USB_HID_ADV`; charger-only data-less `[HID]` power limitation documented).
  - Added top-bar red lock dot (`r = 4 px` with `1 px` dark border next to amber `DG`, tracked in `top_sig` bit 16) and local touch/button lockout (`t3_lock_eval()`, `SYSTem:LOCK[:STATe]`, `SYSTem:LOCK:REASon?`, `LOCK=<0|1>` in `DIAG:UI:STATe?`, automatic lockout during `DIAG:I2C:STRess`, `AUDio:CAPture`, and `DIAG:AUDio:BENCh`, auto-clear of `REMOTE` on `*RST`, BLE disconnect, or `>= 3.0 s` continuous screen touch hold, rate-limited `5 s` C2-safe blocked-tap advisory, and `REM_LOCK` audit events).
- **Standalone Slot-Packing Helper (`scripts/pack_slot.sh`) & Build `PACK=0` Mode (`scripts/build_f1.sh`):** Supports building unpacked `app.bin` in CI (`PACK=0`) and packing CI-published Release `app.bin` locally with a user's own device template (`docs/INSTALL.md` §6a).
- **CI & Automated Release Publishing (`.github/workflows/ci.yml`, `.github/workflows/release.yml`, `docker/Dockerfile.builder`):** Added SHA-256-pinned JieLi toolchain Dockerfile and two-job (`build` read-only + `publish` `contents: write`) tag-release workflow publishing unpacked Release `app.bin`, complete source tarball (including submodules), and `SHA256SUMS`.
- **Documentation & Hygiene Suite:** Added `docs/INSTALL.md`, `docs/USER-GUIDE.md` (with UI photos), `docs/TODO.md`, `docs/hardware/JieLi_AC7076A_datasheet.pdf`, `docs/hardware/JieLi_AC7076A_reference_schematic.pdf` (indexed in `docs/hardware/ac707n-br35-technical-notes.md` §11), `SECURITY.md`, `CONTRIBUTING.md`, issue templates, `.gitattributes` (including binary rules for `.pdf`/`.jpg`), and MIT licensing on `third_party/scpi` (`ksstech/scpi@fd386a8`).

### Changed
- **Internal Architecture & Efficiency Cleanup (Phase P1 — zero behaviour change):**
  - Added lock-paired `t3_sampler_snap_acquire()`/`t3_sampler_snap_release()` and narrow snapshot getters (`t3_sampler_get_avg_count()`, `t3_sampler_get_ui_diag()`, `t3_audio_peek_fft_seq()`) to eliminate redundant `184 B` snapshot and `80 B` FFT stack copies across `t3_ui`, `t3_scpi`, and `t3_ble_scpi`.
  - Unified all 6 VIB/MIC sampler-handoff setters into a single `sampler_handoff_t` table backed by pure-C99 `t3_handoff_wait()`, replacing all unbounded `while (s_busy_*)` loops with a `500 ms` (`50`-tick) hard timeout bound and `-240` hardware error reporting.
  - Extracted shared SCPI ops null-check and reply/return-code helpers in `firmware/proto/t3_scpi.c` (`-1,248 B` DIAGS `.text`).
  - Unioned mutually exclusive page-local UI scratch buffers (`hist`, `ripple`, and `spec`) in `firmware/ui/t3_ui_minimal.c`, reclaiming **`3.4 KiB` of static `.bss`** straight into free heap (`PAGE_SPEC` now starts blank on re-entry while the FFT is invalid instead of displaying the prior session's spectrum).
  - Added pure-C99 lossless state-signature repaint caching (`t3_ui_cache_eval()` / `t3_ui_cache_invalidate()`) for static and config pages (`MENU`, `GRAPHS`, `VIBMENU`, `SETTINGS`, `ABOUT`, `CFG_VIB`, `CFG_MIC`, `CFG_AUD`) with invalidation on page change, popup open/close, rotation, settings/config changes, BLE status, time sync, tile tap feedback, DBI clock self-heal, and a `4.8 s` (`160`-tick) periodic safety refresh.
- **INA226 Metering Precision & `usr_timer` Pacing (Phase P3):**
  - Added pure-C99 `KV00` OEM calibration parser (`t3_oem_cal_parse_kv00()`, `t3_meas_apply_vbus_uv()`) mapping all four factory fields at their stock `V2.0.4` offsets (`+32 v_gain`, `+36 i_gain`, `+40 v_offset_v`, `+44 i_zero_a`; rejecting `0x1F` `FDB_KV_PRE_DELETE` and `0x0F` `FDB_KV_DELETED`), starting `s_i_zero_ua = 0` at boot (eliminating the false `+10 mA` bottom-port reading at fresh boot), keeping `s_v_offset_uv = 0` on `VBUS` (confirmed by stock `V2.0.4` vs. EL15/KM003C comparison showing stock itself reads `~+10 mV` high from this factory `KV00` bias), and logging raw `OEM_CAL` (`v1 = v_offset_uv`, `v2 = i_zero_ua`).
  - Added configurable hysteretic current dead-band `SENSe:CURRent:DEADband <mA>` / `?` (`0.00..10.00 mA`, `DEF 1.00 mA`, exit `>= db`, re-enter `< 0.75 * db`, `0.00` disables; note the `0.75*db..db` band is sticky once non-zero and `~498 µA/LSB` steps with `i_gain ≈ 0.996` stay zero at `2 LSB = 996 µA` on entry; `SENS:CURR:ZERO` and `SENS:ACC:RES` re-enter zero; logs `CFG_I_DB` on change, resets on `*RST`) and gated-absolute `Ah`/`Wh`/64-bit `active_time_ms` integration (`t3_acc_integ_t`) driven by measured `jiffies_usec()` `dt` with microsecond remainder carry.
  - Added `SENSe:AVERage:CTIMe <vbus_us>[,<vshunt_us>]` / `?` (`140..8244 µs`, `DEF 1100,1100`, logs `CFG_AVG_CT`, resets on `*RST`), `CFG_AVG` audit logging on `SENSe:AVERage:COUNt` / UI `AVG` changes, and conversion-period-scaled min/max settle (`max(300, 3 * conv_ms)` ms & `>= 3` samples) and non-blocking `SENSe:CURRent:ZERO` (`clamp(max(320, 4 * conv_ms), 320, 2000)` ms, completing on exact `32` samples at default `100 Hz / 320 ms`) windows while keeping default `AVG = 4`.
  - Added sub-10 ms hardware-timer pacing `SENSe:SAMPling:RATE <hz>` / `?` (`10, 20, 25, 50, 100, 125, 200, 250, 333, 500 Hz`, `DEF 100`, logs `CFG_SAMP_RT`, resets on `*RST`) and `SENSe:SAMPling:STATus?` (`CFG,REAL,PER_US,LOOP_MAX_US,YIELD`): `<= 100 Hz` keeps a `10 ms` sampler loop wake for `VIB`/`ATT`/`HIST` and gates INA226 separately so slow rates never overflow the 400 Hz `SC7A20` FIFO; `> 100 Hz` uses tickless `1 ms` `usr_timer` `timer_isr` → `os_sem_post()` (reverts to `100 Hz` + `SAMP_TMR_ERR` on allocation failure) with forced `10 ms` yield guard whenever `loop_us >= period/2` or after 4 consecutive non-blocking waits, coupled `rate <= min(500, f_conv)` `-221` enforcement across `RATE`/`AVG`/`CTIMe`, C2-safe advisory on `SETTINGS` `AVG` tap while `RATE > 100 Hz`, and `SETTINGS` `ROTATION` routed through `t3_sampler_set_rotation()` so manual rotation clears temporary `DIAG:ROT` overrides.
- **Single Unified Firmware Build (`0.5.2-scpi`, Phase P2b / D10):**
  - Removed the compile-time `T3_BUILD_DIAGS` / `BUILD_DIAGS` split across firmware, BSP, build scripts (`scripts/apply_f1_overlay.py`, `scripts/build_f1.sh`), CI/release workflows, and `tests/host/Makefile` (`v0.5.2` ships one unified `0.5.2-scpi` image; `BUILD_DIAGS` emits a deprecation warning and is ignored).
  - Kept all 8 read-only `DIAG:*` queries (`DIAG:UI:STATe?`, `DIAG:ROTate?`, `DIAG:I2C:MODE?`, `DIAG:I2C:STATs?`, `DIAG:MEMory?`, `DIAG:MIC:REGS?`, `DIAG:AUDio:BENCh?`, and refactored zero-draw `DIAG:LCD:INFO?`) plus `PAGE_DIAG` always available without unlock (user-visible UI changes: `PAGE_DIAG` is now included in the `L`-key / `NEXT` page ring for all users, and `SETTINGS` uses the 5-card layout with `ZERO CURRENT OFFSET` at `y=98..136`, `RESET STATS` at `y=136..174`, and `DIAGNOSTICS` at `y=174..216`).
  - Put all 23 disruptive `DIAG:*` commands (including split `DIAG:LCD:BENCh?`) behind a volatile runtime unlock `SYSTem:DIAGnostic[:STATe] ON|OFF|1|0` / `?` (boots locked `0`; locked calls return `-221,"Settings conflict"` and log `DIAG_LOCKED`; clears on boot and `*RST`, aborting any active I²C stress, audio throughput bench, or wake probe and restoring persistent DIAG side effects: backlight `100%`, `DIAG:MIC:PREG 0`, I²C defaults `BUS0=SOFT/100` & `BUS1=HW0/400`, and `DIAG:ROT` back to configured `DISPlay:ROTation`; logs `DIAG_MODE`, shows a C2-isolated 3 s advisory popup `t3_adv_state_t` that never touches `DISPlay:TEXT` / `ACK`, and displays a persistent amber `DG` top-bar pill tracked in `top_sig`). Guarded `DIAG:DCAChe:FILL?`/`CHECk?` under `s_cfg_mutex` so MIC must be OFF and capture IDLE (`-221` otherwise).
  - Added runtime serial debug verbosity control `SYSTem:DEBug:LEVel 0..3|OFF|ERR|INFO|VERB` / `?` (`t3_dbg.h`, default `0` quiet, logs `CFG_DBG_LVL`, resets to `0` on boot/`*RST`), gating all diagnostic `printf()` paths in `t3_app_main.c` and `t3_bsp.c`.
  - Updated `scripts/t3_ui_autotest.py` to unlock via `SYST:DIAG ON`, dismiss the unlock advisory, and always re-lock via `SYST:DIAG OFF` in `finally:`.
- **Internal Architecture & Efficiency Cleanup (Phase P2 — zero behaviour change):**
  - Replaced `s_mic_snap[512]` ISR `memmove`/`memcpy` with a 16-bank lock-free ping-pong block handoff (`t3_aud_pp_t` backed by `8,192 B` CPU-written locked D-cache SRAM `.dcache_bss`, `-960 B` main `.bss`, `-4,096 B` `.dcache_bss` by reusing the former capture ring), reducing `audio_irq_hook()` to a zero-copy sequence-tagged pointer push plus `os_sem_post()` with deterministic overrun/tear rejection and contiguous partial-block snapshot parity.
  - Converted `audio_task()` to event-driven semaphore waits (`t3_audio_pend_ticks()`): `IDLE` changed from `10` ticks (`100 ms`) to `0` (infinite wait per SDK `os_api.h:273-278`, yielding `0` idle polling wake-ups/s vs `10/s` previously), and `REC`/`SENDING` safety-guard fallback changed from `2` ticks (`20 ms`) to `20` ticks (`200 ms`) for arm-expiry / 300 s ceiling / 2 s stop-deadline checks.
  - Added selective history channel masks (`T3_HIST_CH_*`, `t3_sampler_get_history_masked()`) so graph pages copy and compute stats only for their displayed traces (`1–3` of `9` channels) while all channels keep recording continuously in the background rings.
  - Deduplicated `HW_IIC_0` clock-scaling baud refresh (`t3_i2c_prepare_hw_locked()`) and register read/write transfer scaffolding (`t3_i2c_xfer_reg()`) in `vendor/open-atorch-t3/src/t3_bsp.c`.
  - Optimized `t3_bsp_sc7a20_drain_fifo()` into a single-lock, single-baud-check batched Bus 1 FIFO drain across `0x2F` + `fss × 6 B` (`0xA8`) reads, documenting the verified Silan `SC7A20` silicon erratum (no `0x2D → 0x28` wrap on reads `> 6 B`, matching SDK `sc7a20.c:128-129`).
  - Factored shared BR35 UBOOT discovery, USB backend, SCSI wait, slot validation, and SHA-256 helpers into `scripts/t3_uboot_common.py` (used by `t3_uboot_probe.py`, `t3_backup.py`, and `t3_flash_slot.py`) with host unit tests in `tests/host/test_uboot_scripts.py`.

### Fixed
- **Single-Session UBOOT Multi-Read Backup (`scripts/t3_backup.py`):** Reworked dual-read backup to capture all `--count` passes inside one halted `BR35UBOOT1.00` session (preventing stock `V2.0.4` boot-time FlashDB NVRAM appends in `>= 0x138000` from causing false SHA-256 mismatches), resolve relative `--out-dir` paths before invoking `jluboottool.py`, and wrap the final `reset` in a `finally` block so failed reads still return the meter to APP mode.

### Verification

#### Firmware Size Comparison (`0.5.2-scpi` Single Unified Build vs `v0.5.1`)

| Metric | `v0.5.2` (`0.5.2-scpi`) | Delta vs `v0.5.1` Release | Delta vs `v0.5.1` DIAGS |
|---|---:|---:|---:|
| `.bss` | `59,776 B` (`0xe980`) | **`-2,496 B`** | **`-4,096 B`** |
| `.data` | `6,912 B` (`0x1b00`) | `+96 B` | `+32 B` |
| `.data_code` | `19,008 B` (`0x4a40`) | `0 B` | `0 B` |
| `.text` | `941,088 B` (`0xe5c20`) | `+28,416 B` | `+13,440 B` |
| `app.bin` | `967,008 B` | `+28,512 B` | `+13,472 B` |
| Packed slot | `1,024,000 B` (`81.4%` of `0x133000`; `81.2%` unpadded `1,021,312 B`) | `+28,672 B` (`+2.3 pp`) | `+12,288 B` (`+1.0 pp`) |
| `HEAP_TOT` (`_MALLOC_SIZE`) | `130,240 B` (`0x1fcc0`) | **`+2,400 B`** | **`+4,064 B`** |
| `HEAP_FREE` idle (live silicon) | `93,184–94,208 B` | `+768..+1,792 B` | **`+3,328..+4,352 B`** |

#### Host & Live Hardware Verification
- **Host test suites:** C99 unified suite **`899/899`** plain + **`899/899`** ASan/UBSan/LSan on both Apple Clang and Ubuntu GCC 13.3.0 (`-Wall -Wextra -Werror`); Python gateway suite `19/19` (`test_gateway.py`); UBOOT helper suite `6/6` (`test_uboot_scripts.py`). Pristine SDK hashes verified (`7/7`).
- **Live silicon automation & soak (`0.5.2-scpi`):**
  - `scripts/t3_ui_autotest.py`: `19/19` passed with `SYST:DIAG ON` / `OFF` cleanup.
  - `5-min` BLE soak: `LMAX = 3 ms` (`<= 20 ms`), `0` SCPI/protocol errors, `0` I²C faults, `HEAP_FREE` `93,184 → 94,208 B` (`0 B` leak).
  - Isolated EL15 sweep (`5/9/12/20 V`, `0..2 A`), stock `V2.0.4` `v_offset` root-cause proof, gated-absolute `Ah`/`Wh` (`<= 0.027%` error, `0.000` idle drift), and `usr_timer` `500 Hz` yield-guard stress all passed (`docs/scpi/calibration.md` §6).
- **Physical bench sign-off (`D9`, `D12`, 6-pose `SC7A20`):**
  - **D12 visual + physical lockout:** Microscope-verified red lock dot + amber `DG` pill + `REC` across all 4 rotations (`0°/90°/180°/270°`); physical locked `DISPlay:TEXT` tap ACK (`DISP:TEXT? = 0,0,1`, `POPUP_ACK`) kept `SYST:LOCK = 1` (`REMOTE`); physical taps/swipes/buttons stayed blocked on `HOME` with `5 s` rate-limited `TOUCH LOCKED BY REMOTE` advisory; `>= 3.0 s` continuous screen touch hold unlocked (`LOCK=0`, `REAS=NONE`, `REMOTE LOCK CLEARED`, `REM_LOCK,0,2`).
  - **D9 USB `[HID]` advisory:** Boot attach (`USB_HID_ADV,0,0` at `1820 ms`), live physical attach (`USB_HID_ADV,1,0`, microscope-captured `USB HID CONNECTED` + `5 s` auto-dismiss repaint with `DISP:TEXT?` `ACK=1` untouched), `30 s` cooldown suppression (`+23.3 s` / `+26.1 s` suppressed, `+51.7 s` / `+121.2 s` re-fired), and charge-only (data-less `5 V`) `[HID]` supply verified to emit zero `USB_HID_ADV`.
  - **6-pose `SC7A20` calibration:** Orange unit survey (`23.08,-2.17,81.08,1.0008,1.0022,1.0018`, `CFG_IMU_CAL,1,0`) cut `|g|` error from `-82.5..+79.3 mg` (`8.2%`) to `0.0..+3.5 mg` (`<= 0.35%`, `<= 0.20°` sensor equiv.) and `0.366°` (`< 0.5°`) on flat front screen glass (`docs/scpi/calibration.md` §7); Pi gateway `[imu_cal]` auto-reload verified live.

---

## [0.5.1] — 2026-12-17

Accelerometer-only `ATT` (2D Spirit-Level with ring cross-markers & inward-flipping tilt tag + 3D Wireframe Attitude) UI screen with Release `ORIentation` SCPI commands, Release `DISPlay:TEXT` operator popup overlay, redesigned `HOME` screen with `MIN NOW MAX` tall condensed V/I/P cards and INA226 cold-boot/averaging min/max settle window, **>11× faster LCD strip transfers** (`48.0 MHz` `PLL_96M` DBI clock + ISR-driven semaphore wait + `DPI_CON` self-heal guard), touch-friendly `MENU` / `GRAPHS` / `VIB/IMU` tile grids with inverted-tile tap feedback, consolidated AC707N/BR35 technical notes, and a strip-boundary text-clipping fix on `PAGE_SPEC`.

### Added
- **Pure-C99 Strip-Clipped Vector Rasterizer (`firmware/ui/t3_gfx_strip.{h,c}`):**
  - Added `t3_strip_circle` (solid/dashed/filled row spans), `t3_strip_line` (Bresenham with horizontal row-span fast path and phase-locked dashing), and `t3_strip_poly_fill` (scanline fill with canonical translation-invariant rounding), verified with `0` pixel mismatches against independent `240×240` full-frame reference rasterizers across strip heights `1, 7, 21, 24`.
- **Pure-C99 Attitude Engine & 25 Hz Sampler Path (`firmware/core/t3_att.{h,c}`, `t3_sampler.{h,c}`):**
  - Added `36 B` `t3_att_state_t` (including `6 B` Q14 unit gravity vector `g0`) implementing one-pole IIR filtering (`α = 0.30` @ 25 Hz on `PAGE_ATT`, `α = 0.80` @ 5 Hz off-page; reuses 400 Hz FIFO batch mean when `VIB` is enabled), right-handed `0°/90°/180°/270°` screen-frame transforms (`+X = screen RIGHT`, `+Y = USB-IN / TOP`, `+Z = OUT of LCD`), `0.05°` display hysteresis, `|pitch| > 80°` gimbal-lock roll masking, unfiltered `|g|` motion detection (`200 ms` trip / `280 ms` cap / `dt` decay clearing in `280 ms` at rest), volatile tare with exact spherical relative tilt `atan2(|g × g0|, g · g0)`, 2D low-side pip mapping, and 3D orthographic `52×64×14` box projection using a `140 B` range-reduced polynomial `sin/cos` (`atan2f` kept at `732 B`).
- **Release `ORIentation` SCPI Commands (`firmware/proto/t3_scpi.c`, `docs/scpi/command-reference.md`):**
  - Added `MEASure:ORIentation?` (emits displayed `pitch,roll,tilt` at `0.1°` resolution, `9.91E37` SCPI NAN for roll when absolute `|pitch| > 80°`, and `-241` if IMU absent), `MEASure:ORIentation:STATe?` (`<NOIMU|MOTION|LEVEL|TRACK>,REL<0|1>`), `SENSe:ORIentation:ZERO` (volatile tare, cleared on boot, `*RST`, and rotation change), and `SENSe:ORIentation:ZERO:CLEar`.
  - Documented measured 6-pose `SC7A20` zero-g offset vs gain accuracy limits across `0°..90°` in `docs/scpi/command-reference.md`.
- **`PAGE_ATT` 2D Spirit-Level & 3D Wireframe UI (`firmware/ui/t3_ui_minimal.c`, `firmware/core/t3_att.{h,c}`):**
  - Added `PAGE_ATT` (in `cycle_page()` after `PAGE_GRAPH_VIB`, `DIAG:UI:PAGE ATT` in DIAGS, `MENU` `VIB/IMU` tile hint `GRAPH LVL ATT`), `°` (`0xB0`) glyphs in both `5×7` & `7×10` fonts, `|` (`0x7C`) glyph in `7×10`, `flush_rect_packed()` (`160 px` reticle / `80 px` right column SPI sub-windows), auto-rotation lock while on `PAGE_ATT` with immediate restore on exit, and `ZERO` tap / `>= 600 ms` long-press tare clear.
  - 2D view (`50.1 Hz` draw / `33.4 Hz` dirty-strip pip at `48.0 MHz` DBI): `15/30/45/60/75°` rings with `+` cross-markers and right-aligned 2-digit numbers (`45` highlighted), `IN`/`OUT` physical port labels, low-side pip (green `< 1.0°`, hollow in `MOTION`, clamped at `75°`), framed live tilt tag (`1 px` pip-colour border, hidden in `LEVEL`/`NOIMU`, amber in `MOTION`, automatically flipping inward when outward center exceeds `58 px` from reticle center, clamped `x=17..147, y=48..188`, `0 B` extra static RAM), and right-column `PITCH`/`ROLL`/`TILT`, `X/Y/Z` mg bars, and `|G|`.
  - 3D view (`45.8 Hz` draw / `22.9 Hz` alternating 7-strip viewport & 2-strip readout): orthographically projected wireframe with filled front face, green `IN` edge, dashed horizon ring, gravity vector `G`, and `X/Y/Z` triad.
- **Release Operator Popup Overlay (`DISPlay:TEXT`, `firmware/core/t3_popup.{h,c}`, `t3_sampler.{h,c}`, `t3_scpi.c`, `t3_ui_minimal.c`):**
  - Added `DISPlay:TEXT[:DATA] "<text>"[,<seconds>[,<vib_ms>]]` (up to 4 `|`-separated lines, `<= 24` printable ASCII chars per line, `seconds 0..600`, `vib_ms 0..500`; `seconds=0` shows `GO` immediately), `DISPlay:TEXT?` (`<ACTIVE 0|1>,<REM_S>,<ACK 0|1>`), and `DISPlay:TEXT:CLEar`.
  - Uses `112 B` static RAM (`0 B` heap), renders as a flicker-free `216×184` cyan-bordered strip overlay with scale-4 amber countdown → green `GO` and `TAP TO ACK`, consumes any touch tap or swipe so it never leaks to the page underneath, suppresses `PAGE_ATT` long-press while active, dispatches blanked haptic buzz unlocked on the UI task, logs `POPUP_SHOW` (`v1=seconds`, `v2=vib_ms`), `POPUP_GO` (`v1=vib_ms`), `POPUP_ACK`, and `POPUP_CLR` via RFC 5424 syslog, clears on `*RST`, and survives BLE disconnect.
- **Touch-Friendly Tile Menus & `VIB/IMU` Sub-Menu (`firmware/ui/t3_gfx_strip.{h,c}`, `t3_ui_minimal.c`, `docs/scpi/command-reference.md`):**
  - Replaced cramped list cards on `MENU` and `GRAPHS` with a unified `2×3` tile grid (`118×62 px` tiles, 4 px coloured accent bar, scale-2 title, dim `7×10` hint, zero dead gaps via pure-C99 `t3_menu_hit_2x3()`), keeping `MENU` at 6 tiles in both Release and DIAGS and moving `DIAGNOSTICS` to a 5th compact card on `PAGE_SETTINGS` in DIAGS builds.
  - Added new `PAGE_VIBMENU` `2×2` sub-menu (`118×94 px` tiles, `2×3` tall condensed titles, zero dead gaps via `t3_menu_hit_2x2()`) with direct tiles for `VIB` (`PAGE_GRAPH_VIB`), `VIB SET` (`PAGE_CFG_VIB`), `LEVEL` (`PAGE_ATT` 2D), and `ATTITUDE` (`PAGE_ATT` 3D), plus `"VIBMENU"` support in gated `DIAG:UI:PAGE`.
  - Added single-tile inverted tap feedback (`flash_tile_feedback()`, `+6.07 ms` median redraw) across `MENU`, `GRAPHS`, and `VIBMENU`.
- **Consolidated AC707N / BR35 MCU Technical Reference (`docs/hardware/ac707n-br35-technical-notes.md`):**
  - Documented all verified silicon, flash-map, `RAM0`/`.dcache_ram_bss`, clock-scaling, `JL_VDOCOM->DPI_CON` / `dbi_spi_isr`, I²C, audio ADC, BLE, GPIO, and SDK libc discoveries in a single reference document, plus added gated `DIAG:LCD:INFO?` in DIAGS builds.

### Changed
- **BR35 LCD DBI Speed-Up (`48.0 MHz` `PLL_96M` + ISR-Driven Semaphore Wait, `firmware/ui/t3_ui_minimal.c`):**
  - Diagnosed why steady-state `240×24` strips took `23–28 ms` (`~3.3 Mbit/s`): (1) SDK `dbi_clock_init()` picked `DPI_CON = 0x0621` (`src=1 ÷5`), whose clock collapses `12×` from `288 MHz` to `24 MHz` once `clock_manager` lowers `sys_clk` to `24 MHz` (dropping LCD SPI to `4.80 MHz` / `19.3 ms` DMA), and (2) `lcd_wait_busy()` polled `dbi_var.dbi_busy` with `os_time_dly(1)` (`10 ms` OS tick).
  - Routed `JL_VDOCOM->DPI_CON` from fixed `PLL_96M` (`src=4, ÷2` → `0x0644` = `48.0 MHz`, `20.8 ns` cycle vs ST7789V `16 ns` min, `sys_clk` untouched at `24 MHz`, zero SDK file edits, zero extra strip buffer), registered `dbi_var.dbi_callback` to post an `OS_SEM` directly from `dbi_spi_isr`, and added a pre-draw `DPI_CON` self-heal check in `flush_rect_packed()` (with DIAGS re-apply counter `CLK_RE` on `PAGE_DIAG` and `RE=` in `DIAG:LCD:INFO?`).
  - Per-strip `240×24` transfer dropped from `23–28 ms` (`~3.3 Mbit/s`) to **`2.05 ms` (`44.9 Mbit/s` effective, >11× faster)**; steady `HOME` frame time dropped **`229.9 ms → 44.8 ms` (`-80.5%` vs `v0.5.0`)**; phase-swept 10-tap `HOME` `ZERO` latency dropped **`266.8 / 486.3 ms → 54.7 / 114.8 ms` (`-79.5%` med / `-76.4%` max)**.
- **Redesigned `HOME` Live Meter Layout (`firmware/ui/t3_ui_minimal.c`, `t3_time.{h,c}`, `t3_meas.h`, `t3_sampler.c`):**
  - Added `strip_draw_str_xy()` (`2×3` tall condensed `10×21 px` digits from existing `5×7` font, zero new font data) and replaced the legacy `HOME` screen with three `28 px` `MIN NOW MAX` V/I/P cards (`y = 24..51`, `56..83`, `88..115`, dimmed ~60% MIN/MAX, bright NOW and `V`/`A`/`W` unit, exact 5-character decade formatting `t3_fmt_val5()`).
  - Added signed session `ibus_min_ua` / `ibus_smax_ua` and `power_min_uw` tracking (falling back to `NOW` before the first sample after reset, while preserving SCPI absolute `ibus_max_ua` and `power_max_uw`).
  - Updated lower rows to scale-2 `Ah`/`Wh` (`y = 122..145`), session time + right-aligned uppercase `HPA` (`y = 150..173`, `--HPA` on barometer fault), and `D+x.xx D-x.xx xx.xC` (`y = 178..201`, `--C` on NTC fault, `<= 19` chars guaranteed); removed legacy min/max summary row.

### Fixed
- **INA226 Cold-Boot & Averaging Min/Max Settle Window (`firmware/core/t3_meas.h`, `t3_sampler.c`):**
  - Added `t3_minmax_settle_t` gating min/max latching until both `>= 3` valid INA226 conversions and `>= 300 ms` have elapsed after boot or `SENSe:AVERage:COUNt` change (leaving `NOW` and `Ah`/`Wh` accumulators unaffected), preventing sub-volt cold-boot rail transients from sticking in `V MIN` (verified on 5 V cold boot: `4.960 / 5.037 / 5.069 V`).
- **`PAGE_SPEC` `"MIC IS OFF"` Strip-Boundary Clipping (`firmware/ui/t3_ui_minimal.c`):**
  - Fixed pre-existing `v0.5.0` horizontal clipping of the bottom rows of `"MIC IS OFF"` (and adjacent status lines) when `MIC` is disabled by changing `sy <= Y && sy + sh > Y` to proper interval overlap (`sy < Y + H && sy + sh > Y`).

### Verification

#### Firmware Size Comparison (`v0.5.1` vs `v0.5.0`)

| Metric | Release (`BUILD_DIAGS=0`) | Delta vs `v0.5.0` | DIAGS (`BUILD_DIAGS=1`) | Delta vs `v0.5.0` |
|---|---:|---:|---:|---:|
| `.bss` | `62,272 B` | `+224 B` | `63,872 B` | `+384 B` |
| `.data` | `6,816 B` | `0 B` | `6,880 B` | `0 B` |
| `.data_code` | `19,008 B` | `+32 B` | `19,008 B` | `+32 B` |
| `.text` | `912,672 B` | `+17,856 B` | `927,648 B` | `+18,272 B` |
| `app.bin` | `938,496 B` | `+17,888 B` | `953,536 B` | `+18,304 B` |
| Packed slot | `995,328 B` (`79.2%` of `0x133000`) | `+16,384 B` | `1,011,712 B` (`80.5%` of `0x133000`) | `+20,480 B` |
| `HEAP_TOT` (`_MALLOC_SIZE`) | `127,840 B` | `-256 B` | `126,176 B` | `-416 B` |
| `HEAP_FREE` idle (live silicon) | `92,416–93,952 B` | `0 B` dynamic delta | `89,856 B` | `0 B` dynamic delta |

#### Host & Live Hardware Verification
- **Host test suite (`make -C tests/host clean all test-all`):** C99 Release `486/486`, C99 ASan+UBSan `486/486`, C99 DIAGS `513/513`, C99 DIAGS ASan+UBSan `513/513` (including exhaustive `244×244` zero-gap/zero-overlap sweep of `t3_menu_hit_2x3` & `t3_menu_hit_2x2`), Python gateway unit tests `18/18` — all passing with `-Wall -Wextra -Werror`. Pristine SDK hashes verified (`scripts/fetch_sdk.py --verify-only`: 7/7 match `d0167685d032`).
- **DIAGS (`BUILD_DIAGS=1`) live silicon & microscope verification (`48.0 MHz` DBI):**
  - Per-strip (`240×24`): `DPI=0x00000644`, `AREA=111 µs`, `KICK=57 µs`, `DMA=1,950 µs`, `SEM=2,048 µs` (`44.9 Mbit/s` effective), `RE=0` (`CLK_RE:0` on `PAGE_DIAG`).
  - Tile menus (`17/17` tiles verified via `DIAG:TOUC:TAP`): all 6 `MENU` tiles, 6 `GRAPHS` tiles, 4 `VIBMENU` tiles (including `LEVEL` → 2D and `ATTITUDE` → 3D), and `SETTINGS` 5th compact `DIAGNOSTICS` card → `PAGE_DIAG`; live MJPG burst confirmed single-tile amber inversion on `MENU[1]` (`FB = 6.07 ms` med / `6.68 ms` max); phase-swept menu TAP latency `99.81 ms` med / `149.91 ms` max with feedback vs `91.02 ms` med / `146.68 ms` max without feedback; `LMAX = 12 ms <= 20 ms`.
  - Steady `HOME` frame: `44.78 ms` median / `47.28 ms` max; phase-swept 10-tap `HOME` `ZERO` latency: `54.72 ms` median / `114.75 ms` max; `0°/90°/180°/270°` rotations verified pixel-clean.
  - `ATT` 2D `50.12 Hz` draw (`33.4 Hz` pip), `ATT` 3D `45.83 Hz` draw (`22.9 Hz` viewport), `LMAX = 2–3 ms`; 2D ring markers & tilt tag microscope-verified at `15.7°` (outward), `24.4°` (outward), `56.4°` (flipped inward), and `REL` (`2.4°`).
  - `DISPlay:TEXT` verified on microscope (countdown → `GO`), tap over `MENU` consumed without opening `MENU`, all 4 RFC 5424 syslog events (`POPUP_SHOW`, `POPUP_GO`, `POPUP_ACK`, `POPUP_CLR`) captured live.
  - **48 kHz covered-mic FFT 512 A/B (`4.8 MHz` vs `48.0 MHz` DBI):** `PAGE_SPEC` median `38.0 → 37.0 dBrel`, `PAGE_ATT` median `38.0 → 38.0 dBrel`, `0` new spectral lines across all 32 bands (`0..24 kHz`).
  - **10-minute `48.0 MHz` page-cycling soak (`600.3 s`, `601` page transitions across all 19 pre-`VIBMENU` DIAGS pages + `0°/90°/180°/270°` rotations, `1,264` cmds):** `errs = 0`, `reboots = 0`, `LMAX = 15 ms`, `DPI=0x00000644` steady at end, all 4 end-of-soak microscope photos verified pixel-clean.
- **Release (`BUILD_DIAGS=0`) live silicon verification & 300 s detached soak (`v0.5.1` / `0.5.1-scpi`):**
  - `*IDN?` = `ATORCH,T3,<BT_MAC>,0.5.1-scpi`; all `DIAG:*` commands return `-113,"Undefined header"`; Release `MENU`, `GRAPHS`, and `VIB/IMU` tile menus verified on microscope; `ORI` + `ZERO` + `ZERO:CLE`, `DISPlay:TEXT` (`1,2,0 → 1,0,0 → 0,0,0`), and cold-boot 5 V idle `HOME` (`4.960 / 5.037 / 5.069 V`) all passed.
  - Release **`ONESHOT` RAM-cap (`6,500 ms`, `16 kHz ADPCM`):** `7,000 ms` rejected (`-222`), `6,500 ms` → `104,000` samples (`208,044 B` WAV, `236` pkts, `miss=0, drop=0, crc=0`, `1,402 ms` xfer); Release **`60 s STREAM` (`16 kHz ADPCM`):** `60.10 s`, `961,536` samples (`1,923,116 B` WAV, `2,181` pkts, `miss=0, drop=0, crc=0`).
  - **300 s detached Release soak (`300.5 s`, `311` laps, `2,488` SCPI commands):** `errs = 0`, `reboots = 0`, `lmax_peak = 5 ms` (`<= 20 ms`), `heap_start = 92,416 B`, `heap_min = 91,648 B`, `heap_end = 92,160 B` (`92,416 B` settled post-soak, `0 B` leak), `err_end = 0,"No error"`.

---

## [0.5.0] — 2026-12-17

Configurable BR35 hardware microphone ADC (`8–48 kHz`, `DCC 0..15`), pure-C Radix-2 FFT + live `SPEC` thermal spectrum/waterfall UI, locally armed BLE audio capture (`6E400005` / `T3A1` / per-packet IMA-ADPCM & PCM16) with Pi `.wav` writer, manual standalone `t3-song-id.py` CLI, larger `7×10` UI body typography, gated `PAGE_DIAG` diagnostics screen, and comprehensive dead-code/efficiency/reliability hardening.

> **Privacy note:** No raw audio leaves the device unless capture is armed locally on the device (`CFG_AUD` → `REC ARM`) and started.

### Added
- **Configurable Hardware Audio ADC & Pure-C Radix-2 FFT (`t3_fft.{h,c}`, `t3_audio.{h,c}`):**
  - Added SCPI configuration for BR35 hardware audio ADC sample rate (`SENSe:MICrophone:SRATe` `8000..48000` Hz), hardware DC-blocker high-pass (`SENSe:MICrophone:DCC` `0..15` via `ADC_CON1[19:16]`), FFT window length (`SENSe:MICrophone:FFT:SIZE` `64|128|256|512`), window function (`SENSe:MICrophone:FFT:WINDow` `RECT|HANN`), plus `MEASure:MICrophone:FREQuency?` (parabolic `0.1 Hz` interpolation) and `MEASure:MICrophone:SPECtrum?` (32-band CSV).
  - Un-decimated full-band 256-sample RMS in `t3_mic` scale-matched to `v0.4` (`+0.03 dB` pink noise, `+0.80 dB` 1 kHz sine on two-build silicon A/B).
- **Direct-ST7789V `SPEC` Waterfall, `CFG_AUD`, `7×10` Typography & Gated `PAGE_DIAG` (`t3_ui_minimal.c`):**
  - Added `SPEC` page with 64-bar thermal spectrum, white peak-hold caps, and 64×45 thermal waterfall (`2,880 B` BSS, canvas tap toggles split ↔ full-height, `5.58 Hz` measured at `48 kHz / FFT 512`), plus `CFG_AUD` (local-only `REC ARM` toggle, rate, FFT size/window, DCC, live capture status).
  - Added a crisp `7×10` mid-size `const` bitmap font (`640 B` flash, `0 B` RAM, `8 px` pitch / 30 chars per line) replacing scale-1 `5×7` text across all normal pages, and moved developer/debug telemetry (`MTU`/`RX`/`TX`, chip die IDs, raw accel, `SEQ`/`LMAX`, `VIB OVR`, `MIC TR`, `LOAD:<d>d<hh>h<mm>m<ss>s`) onto a dedicated `T3_BUILD_DIAGS`-only `PAGE_DIAG` screen (zero bytes in Release builds).
  - Updated the `HOME` screen with label-free full-resolution `Ah`/`Wh` on a single scale-2 row (`0.000Ah` left / `0.000Wh` right, 3 decimals up to `99.999Ah`/`999.999Wh`) and a dedicated continuous session-time row (`<d>d<hh>h<mm>m<ss>s`) backed by wrap-free 64-bit `session_time_ms` and `SENSe:TIME:SESSion?` (runs regardless of load, reset by accumulator reset/`*RST`, preserved by `SENSe:CURRent:ZERO`; 4 lowercase `5×7` unit glyphs `d`/`h`/`m`/`s` = `20 B` flash).
  - Placed the `4,096`-sample SPSC capture ring and encoder scratch buffers (`10,292 B`) in BR35 `.dcache_bss` (3 unlocked D-cache ways, `5,572 B` free) and tuned `scpiCHAN_MAX=1` (`-5,028 B` `.bss`), keeping zero `RAM0` ring bloat.
- **Locally Armed BLE Audio Capture (`6E400005`, `T3A1`, `t3_audio_cap.{h,c}`):**
  - Added dedicated BLE Notify characteristic `6E400005-B5A3-F393-E0A9-E50E24DCCA9E` carrying `T3A1` binary packets (14 B header, CRC-16/CCITT-FALSE, per-packet self-contained IMA-ADPCM or PCM16 payload, reserved `END`/`ABORT` 4 B `total_samples` trailer).
  - Added `AUDio:CAPture:{MODE,FORMat,DURation,STARt,STOP,STATus?}` commands supporting `ONESHOT` (delayed-start, `<= 53,248 B` RAM cap, `>= 32 KiB` free-heap floor) and `STREAM` (`<= 14,000 B/s` admission ceiling covering `8..24 kHz ADPCM`, `300 s` safety ceiling).
  - Enforced local-only `REC ARM` gate (volatile, auto-disarms in btstack disconnect callback, on `*RST`, and on 30-minute timeout with mid-capture `END|ABORT`), active-capture config lock (`s_cfg_mutex -> s_cap_mutex`), bright red `REC` top-bar badge, 150 ms blanked haptic pulse (dispatched unlocked), and `REC_ARM`/`REC_DISARM`/`AUDCAP_STRT`/`AUDCAP_STOP` Syslog audit events.
- **Pi Gateway `.wav` Writer & Manual Song-ID CLI (`gateway/pi/`):**
  - Extended `gateway/pi/t3-ble-gateway.py` and `t3-ble-gateway.service` (`StateDirectory=t3-audio`, `0700`) with `binascii.crc_hqx` CRC verification, precomputed `89×16` table-driven IMA-ADPCM decoding, atomic `*.tmp` → `fsync` → `.wav` writes, `latest.wav` symlink (complete captures only), config-only filename prefix hygiene, `28.8 MB` per-session PCM cap, `2.0 s` idle/disconnect `*_partial.wav` handling, exponential time-sync retry backoff, clean SIGTERM shutdown, and `max_files`/`max_mb` retention pruning.
  - Added standalone manual `gateway/pi/t3-song-id.py` CLI and pinned `gateway/pi/requirements-songid.txt` (`shazamio==0.9.0`, `shazamio-core==2.0.0`, source-verified local acoustic fingerprinting; never imported or called by the gateway daemon).

### Changed
- **LCD Backlight Driven at `100%` Pure DC (Higher Backlight Current Draw):**
  - Switched default ST7789V backlight drive from `85%` (`10 kHz` MCPWM) to `100%` pure DC (`firmware/ui/t3_ui_minimal.c`) to eliminate `10 kHz` and `20 kHz` PWM rail-coupling tones in the onboard microphone spectrum and recorded `.wav` audio. Because the backlight LED now runs continuously at full duty rather than `85%`, meter self-draw is slightly higher (re-run `SENSe:CURRent:ZERO` at the operating rail voltage to null self-draw as usual).
- **Pre-Release Hardening, Gating & Efficiency Cleanup:**
  - Packed `t3_meas_snapshot_t` (`208 → 152 B`), shared barometer driver state in a `4 B` union (`s_baro`, allocating `24 B` BMP280 calibration only when BMP280 is probed; both BMP280 + ENS220 combined take `980 B` flash and `0 B` wasted static RAM), switched altitude calculation to `powf()`, hoisted graph/SPEC per-frame coordinate and palette-index tables, reduced `t3_vib` to a single `isqrt64` per window, and converted unused return values to `void`.
  - Gated all remaining diagnostic modules, counters, audio ISR/srate timing, and boot/OEM `printf` calls under `T3_BUILD_DIAGS` and removed `putchar('E')` from the BLE `can_send_now_wakeup` hook.
  - Normalized JieLi `app_ble_att_send_data()` negative `BLE_BUFFER_FULL` (`-97`) / `BLE_CMD_RET_BUSY` (`-100`) return codes across all three NUS notify characteristics (`6E400003`/`0004`/`0005`) and added WDT-safe 4-packet burst pacing on `6E400005`.
  - Retired the legacy T3 `ble-serial` install path (`gateway/pi/install.sh`, `gateway/pi/t3-ble-serial.service`); `install-gateway.sh` + `t3-ble-gateway.service` is now the sole install path for the T3 (`ser2net` remains untouched for other serial bench instruments).
  - Fixed `scripts/fetch_sdk.py` and `scripts/sdk_manifest.sha256` to verify pristine upstream `e_badge_707_sdk_200` (`d0167685`) hashes (reading `.t3orig` when overlays are already applied), and unified `scpi.h` patching via `scripts/patch_scpi_h.py`.

### Fixed
- **NTC Fault Reporting:** Open/short thermistor faults now mark `temp_valid = 0`, return `-241` (`Hardware missing`) on `MEAS:TEMP?` and `FETCh?`, and render `--` on the UI instead of reporting `-30.0 °C`.
- **Checked Sensor Init Sequences & Hardware Error Propagation:** `SC7A20`, `BMP280`, and `ENS220` now set `inited` only when every register write succeeds (`t3_sensor_run_init_seq`); failed mic sample-rate restart + fallback now clears `enabled` and logs `MIC_HW_ERR`; `SC7A20` `set_range` and `set_fifo_mode(0)` keep software state consistent with hardware; USB debug log ring wraps cleanly at `T3_DBG_LOG_CAP` (`992`).
- **Haptic Motor Lock Hygiene:** Moved blocking `t3_bsp_motor_buzz_ex(150, ...)` in `t3_audio_cap_start()` outside `s_cap_mutex` and `s_cfg_mutex`.

### Verification

#### Firmware Size Comparison (`v0.5.0`)

| Metric | Release (`BUILD_DIAGS=0`) | DIAGS (`BUILD_DIAGS=1`) |
|---|---:|---:|
| `.bss` | `62,048 B` | `63,488 B` |
| `.data` | `6,816 B` | `6,880 B` |
| `.data_code` | `18,976 B` | `18,976 B` |
| `.text` | `894,816 B` | `909,376 B` |
| `app.bin` | `920,608 B` | `935,232 B` |
| Packed slot | `978,944 B` (`77.8%` of `0x133000`) | `991,232 B` (`78.6%` of `0x133000`) |
| `HEAP_TOT` (`_MALLOC_SIZE`) | `128,096 B` | `126,592 B` |
| `HEAP_FREE` idle (live silicon) | `94,976 B` | `93,696 B` |

#### Host & Live Hardware Verification
- **Host test suite (`make -C tests/host clean all test-all`):** C99 Release `416/416`, C99 ASan+UBSan `416/416`, C99 DIAGS `443/443`, C99 DIAGS ASan+UBSan `443/443`, Python gateway unit tests `18/18` — all passing with `-Wall -Wextra -Werror`.
- **Release (`BUILD_DIAGS=0`) live silicon verification:**
  - `*IDN?` = `ATORCH,T3,<BT_MAC>,0.5.0-scpi`; all `DIAG:*` commands return `-113,"Undefined header"`; idle `SYST:DIAG:MEM?` = `94,976 B` free / `128,096 B` total.
  - **RAM-cap `ONESHOT` (`6,500 ms`, `16 kHz ADPCM`):** `104,000` samples (`6.50 s`, `52,826 B` wire / `208,044 B` WAV, `236` pkts), `XFER_MS = 1,424 ms`, `MIN_SAMPLED = 39,168 B` (`38.25 KiB >= 32 KiB`), heap before/after = `92,928 B` / `92,928 B` (`0 B` leak), `miss=0, drop=0, crc=0`, `SYST:ERR? = 0`.
  - **`60 s STREAM` (`24 kHz ADPCM` + 1 Hz SCPI):** `1,454,592` samples (`60.61 s`, `785,029 B` wire / `2,909,228 B` WAV, `3,299` packets), `XFER_MS = 60,616 ms`, `miss=0, drop=0, crc=0`, ring overruns `0`, SCPI RTT p50 `39.9 ms` / p99 `42.5 ms`, `LMAX = 6 ms`, heap before/after `92,928 B` / `92,928 B` (`0 B` leak), `SYST:ERR? = 0`.
  - **Detached 300 s Release soak (VIB ON `2 g / 80 mg` + MIC/FFT ON `16 kHz / 256 HANN / 40–70 dBrel` + `6E400004` Syslog + 1 Hz `EPOCH?` + `FETCh?`):** `300.9 s`, `616` SCPI queries, RTT p50 `59.7 ms` / p99 `61.7 ms` (max `90.6 ms`), `LMAX = 4 ms`, `HEAP_MIN = 92,160 B` (`92,928 B` end, `0 B` leak), `SYST:ERR? = 0`, `reboots = 0`.
- **DIAGS (`BUILD_DIAGS=1`) live silicon verification:**
  - `6E400005` sustained notify throughput: `54.7 kB/s` (`238 B`, `FULL=0`) and `75.7 kB/s` (`494 B`, `FULL=22`) with concurrent 1 Hz SCPI; 3× `ONESHOT` + `60 s 24 kHz STREAM + SPEC 512` (`0` drops, `HWM=512/0`, `STK=1,172 B`, `TRC=0/0/0/0`); all 17 normal UI pages + `PAGE_DIAG` (`LOAD:`) + full 45-row `SPEC` waterfall + stepped `GRAPH_VI` + 0 A continuous `HOME` session timer & `RESET STATS` visually verified under microscope.

---

## [0.4.0] — 2026-12-16

Hardware I²C migration, UTC wall-clock synchronization, component memory diagnostics, overwrite-oldest RFC 5424 Syslog over BLE (`6E400004`), 400 Hz `SC7A20` hardware-FIFO vibration sentinel, opt-in 3-zone microphone acoustic sentinel, and direct-ST7789V sensor graphing & on-device threshold/scale configuration screens.

### Added
- **Hardware I²C (`HW_IIC_0` @ 400 kHz) & DIAGS Bus Stress:**
  - Migrated `BUS1` (`INA226`, `SC7A20`, `ENS220`/`BMP280`) to BR35 `HW_IIC_0` crossbar at 400 kHz with `LSB_CRITICAL_HANDLE_REG` clock-scaling baud refresh, per-bus `OS_MUTEX`, 9-clock SDA-low bus recovery, and 3-failure → 1000 ms stuck-bus backoff (`BUSOFF`).
  - Added gated `DIAG:I2C:SCAN?`, `DIAG:I2C:MODE`, `DIAG:I2C:STRess`, `DIAG:I2C:STATs?`, `DIAG:I2C:STATs:RESet` commands (`T3_BUILD_DIAGS=1`).
- **UTC Wall-Clock Synchronization & Event Timestamps:**
  - Added `SYSTem:DATE`, `SYSTem:TIME`, `SYSTem:TIME:EPOCH`, `SYSTem:TIME:SYNCed?`, plus timestamped peak/zero queries (`SENSe:CURRent:ZERO:TIME?`, `SENSe:PEAK:VOLTage:TIME?`, `SENSe:PEAK:CURRent:TIME?`) backed by wrap-free 64-bit `jiffies_msec()`.
- **Heap & Component Memory Diagnostics:**
  - Added release `SYSTem:DIAGnostic:MEMory?` (`<free>,<min_sampled>,<total>`) and gated `DIAG:MEMory?` component RAM breakdown (`BSS`, `DATA`, `DCODE`, `HEAP_*`, `SAMPLER`, `UI`, `BLE`, `SCPI`, `EVLOG`, `STACKS`).
- **Overwrite-Oldest Circular Event Log & Unified RFC 5424 BLE→UDP Syslog Gateway:**
  - Added third BLE NUS characteristic `6E400004-B5A3-F393-E0A9-E50E24DCCA9E` (Notify, rate-limited `≤ 10 Hz`) backed by a 64-slot overwrite-oldest circular MPSC ring (`firmware/core/t3_evlog.{h,c}`) retaining newest events, emitting `EVLOG_DROP,<n>,0` with the evicted slot's timestamp, plus `SYSTem:LOG:COUNt?`, `SYSTem:LOG:POP?`, `SYSTem:LOG:CLEar`, and gated `DIAG:LOG:BURSt`.
  - Replaced legacy T3 `ble-serial` + `ser2net` bridging with unified `gateway/pi/t3-ble-gateway.py` (single BLE connection serving `:5026` SCPI TCP + RFC 5424 UDP Syslog forwarding + automatic UTC time sync + `*IDN?` resync; `ser2net` remains available for serial bench instruments). Tuned BLE connection interval `{12, 24, 0, 600}` (`15–30 ms`), cutting RTT max `1262 → 121 ms`.
- **400 Hz `SC7A20` Hardware-FIFO Vibration Sentinel & Full-Scale Ranges:**
  - Added 400 Hz Stream-mode FIFO drain (`t3_vib.{h,c}`), Q8 fixed-point high-pass filter (`<= 1 mg` residual post-tilt at `THR=10`), haptic motor-buzz blanking, `±2/4/8/16 g` binary full-scale range selection (`1024/512/256/128 LSB/g`, FIFO flush, post-settle LPF re-seed, automatic `THR` clamping), and SCPI commands `SENSe:VIBration:STATe`, `RANGe`, `THReshold`, `STATus?`, `MEASure:VIBration:RMS?`, `PEAK?`, `ACCel?`.
- **Opt-In 3-Zone Microphone Acoustic Sentinel & BR35 PGA Gain:**
  - Added opt-in (default `OFF`, never persisted, `*RST → OFF`, zero raw audio transmitted) 3-zone (`LOW`/`MID`/`HIGH`) sentinel (`t3_mic.{h,c}`) with symmetric hysteresis, dwell timer, 400 ms analog settle re-seed, BR35 analog PGA control `0..5` (`ADA_CON1[26:24]`, `~4 dB/step`), and SCPI commands `SENSe:MICrophone:STATe`, `GAIN`, `LIMit:LOW`, `LIMit:HIGH`, `HYSTeresis`, `DWELl`, `STATus?`, `MEASure:MICrophone:LEVel?`, `ZONE?` (plus gated `DIAG:MIC:REGS?`).
- **Direct-ST7789V Sensor Graphing & Threshold Config UI:**
  - Added dual-tier 5 Hz / 1 Hz sensor history (`vib_rms`, `vib_peak`, `mic_db`) and four new touch pages (`GRAPH_VIB`, `GRAPH_MIC`, `CFG_VIB`, `CFG_MIC`) plus 5-item `MENU`.
  - Serialized all SCPI and touch UI sensor writes under `s_cfg_mutex` with atomic sampler handoff, actual SW+HW readback confirmation, and `CFG_*` Syslog audit events (`v2=0` SCPI / `v2=1` UI).

---

## [0.3.0] — 2026-12-16

Internal software quality review (against ISO/IEC 25010 characteristics: Functional Suitability, Reliability, Performance Efficiency, Compatibility, Security, Maintainability, Documentation) plus live AC707N hardware verification.

### Critical Bug Fixes
- **Non-blocking 32-sample `SENS:CURR:ZERO` averaging:**
  - *Problem:* Single-sample zeroing snapped to a single INA226 LSB (`1.25 mA`), leaving up to `±1.25 mA` residual offset across long no-load runs.
  - *Fix:* Armed a 32-sample (`~320 ms`) valid-read accumulator inside `t3_sampler` with symmetric rounding and single commit to `s_i_zero_ua`. Verified over a 15-minute isolated zero-drift run over BLE (`Top 5 V`, `[HID]` unplugged, `Bottom` open): `|mean| = 0.354 mA`, `SENS:CHAR?` delta `0.014 mAh`, `0` missed, `0` errors.
- **AC707N 6× clock-scaling timebase drift:**
  - *Problem:* SDK `perf_counter` `timer_get_ms()` divides `sys_clk` cycles by boot-time `SystemCoreClock`; once JieLi dynamic clock management lowered `sys_clk` during idle/BLE operation, `timer_get_ms()` ran ~6× slow (`0.166×` wall clock), causing `SYST:UPT?`, `SENS:TIME?`/Ah/Wh integration, `0xFFE1` 1 Hz telemetry, and graph time windows to drift 6× slow.
  - *Fix:* Replaced `timer_get_ms()` with clock-scaling-invariant `jiffies_msec()` (`SDK/interface/system/generic/jiffies.h:17`) in `firmware/core/t3_sampler.c`, `firmware/transport/t3_ble_scpi.c`, and `vendor/open-atorch-t3/src/t3_bsp.c` (with GPLv3 §5a notice). Verified live on hardware: 1-hour `SYST:UPT?` ratio `0.99991` (`90 ppm`) and `0xFFE1` frames arriving every `1.000 s`.
- **Legacy `0xFFE1` 36-byte telemetry regression & frame layout:**
  - *Problem:* 1 Hz `t3_ble_send_atorch_frame()` had no caller; frame layout used `u8` hours at `[23]` instead of `u16` at `[23..24]` and omitted reference constants; `0xFFE2` RX handler did not validate checksums and mapped unverified command `0x05`.
  - *Fix:* Extracted pure C99 host-testable `firmware/proto/t3_atorch_proto.{h,c}` matching the stock/reference 36-byte frame byte-for-byte (`u16` hours `[23..24]`, mins `[25]`, secs `[26]`, backlight `[27]`, `0x13 0x88`, `0x02 0x8A`, checksum `[35]`), restored 1 Hz TX in `scpi_task`, validated 10-byte `0xFFE2` RX checksums (`0x01/0x02/0x03` reset, `0x11` zero current, removed `0x05`). Verified live on hardware alongside simultaneous `FETCh?`.
- **Lock-free BLE RX ring overflow & connect-reset races:**
  - *Problem:* Original RX ring dropped bytes mid-line on overflow without queueing `-363` (risking spliced commands), and connect-reset could drop post-connect bytes.
  - *Fix:* Extracted pure C99 lock-free SPSC `firmware/transport/t3_rx_ring.{h,c}` with free-running `uint32_t head/tail`, 8-entry `{pos, reset_seq}` overflow marker queue, `gap_pending`/`gap_need_lf` backpressure, and `reset_seq`/`reset_ack` tracking. Verified by unit tests + 2,000-seed randomized ASan/UBSan fuzzing (85,684 lines, 77,783 overflows, 59,242 resets → **0 spliced or corrupted lines**).
- **OEM FlashDB calibration record validation:**
  - *Problem:* `t3_bsp_read_oem_cal()` ignored `tzflash_read()` errors and accepted any matching `KV00` record without checking deletion status or integrity.
  - *Fix:* Verified live FlashDB layout (`status_table[0] == 0x3F` for `FDB_KV_WRITE` at `pos-4`, IEEE 802.3 CRC32 at `pos+8` over 68 B `pos+12..pos+79`) and updated `vendor/open-atorch-t3/src/t3_bsp.c` (with GPLv3 §5a header notice) to check read status, `0x3F` write state, `name_len == 12`, and CRC32 before loading gains.
- **HOME VBUS rounding carry & sub-zero temperature sign:**
  - *Problem:* Rounding the fractional part separately could display `5.10000 V` near `5.99996 V`; temperatures in `-0.1..-0.9 °C` dropped the minus sign.
  - *Fix:* Round full microvolt value `(vbus_uv + 50) / 100` before integer/fraction split and format negative temperatures explicitly from absolute tenths in `firmware/ui/t3_ui_minimal.c`.
- **Flasher safety & mid-write recovery:**
  - *Problem:* `scripts/t3_flash_slot.py` issued `reset` inside the same `jluboottool` command before verifying readback SHA-256 and had no retry on transient USB drops.
  - *Fix:* Split into `write`+`read` (staying in `BR35UBOOT1.00`), SHA-256 verify, then `reset` only on exact match; added `--skip-reboot` and `--retries 3` with automatic UBOOT re-wait, and documented mid-write & HID-IAP recovery in `docs/INSTALL.md`.
- **Security hardening:**
  - *Problem:* In lab-only `T3_BUILD_DIAGS=1` builds, `DIAG:KEY LR` could trigger UBOOT over unauthenticated BLE; the legacy gateway installer applied unvalidated env vars and ran a global `sed` across `/etc/ser2net.yaml`.
  - *Fix:* Blocked `DIAG:KEY LR` at both SCPI (`kDiagKeys[]`) and UI (`t3_ui_diag_key()`) layers; added strict regex/range validation for `T3_MAC`, `GW_USER`, `T3_PORT`; added Security & Threat Model documentation across README and guides.
- **SCPI compliance & parameter validation:**
  - Enforced exact keyword matching on `DISPlay:ROTation` (`AUTO|0|90|180|270`; rejects `AUX` with `-224`).
  - Set power-on `*ESE` to `0` per IEEE 488.2 (`vScpiEseSet(chan_id, 0)` in `t3_scpi_chan_init()`).
  - Created `t3_ui_init()` so `s_diag_mutex` exists before `t3_ble_scpi_start()`, and propagated `-200` on DIAG queue full.

### Performance & Reliability Enhancements
- **Drift-free elapsed-ms scheduling:** Replaced loop-count `% N` triggers with `last += period` (resync only if behind by `>= period`) in `firmware/core/t3_sampler.c` and `firmware/transport/t3_ble_scpi.c`.
- **Zero-bias accumulator integration:** Added sub-`1000 µA·s`/`µW·s` remainder carry in `firmware/core/t3_sampler.c`.
- **Release-build loop-time diagnostics:** Tracked `max_loop_ms`, exposed via new release SCPI query `SYSTem:DIAGnostic:LOOP?` (plus About page & `DIAG:UI:STATe?`), reset on `*RST` and `SENS:ACC:RES`. Verified live on hardware: `15 ms` over 60 s HOME, `17 ms` over 60 s at 4 Hz ripple capture (`+2 ms`).
- **Unique per-unit `*IDN?` serial:** Derived 12-hex uppercase BT MAC serial from SDK `bt_get_mac_addr()` in `firmware/app/t3_app_main.c`.
- **Reproducible builds & CI:**
  - Single-source `firmware/core/t3_version.h`.
  - Pinned `.ref/Open-Atorch-T3` to `b60c326` (fail-closed if `.git` missing unless `ALLOW_UNPINNED_REF=1`) and JieLi SDK to `d0167685d032d745d88fe50233302edd46941622` with `scripts/sdk_manifest.sha256` verification.
  - Expanded host unit tests from **70** to **122** assertions (release + ASan/UBSan) and **133** assertions (`T3_BUILD_DIAGS=1` + ASan/UBSan), plus `.github/workflows/ci.yml`.
- **Documentation accuracy:** Disclosed `21–50 mA` low-side shunt meter self-draw (`0.022%` is gain slope after `SENS:CURR:ZERO`), renamed ripple "FFT" to zero-crossing frequency estimate (scale marked `UNVERIFIED`), documented 49.7-day `uint32_t` ms wrap, aligned `DIAG:UI:STATe?` field order, and fixed `INSTALL.md` backup glob.

---

## [0.2.3-scpi] — 2026-12-16
- **Current sign convention:** Inverted INA226 shunt sign so forward flow (**Top USB-C IN → Bottom USB-C OUT**) reports positive `+A` and points the top-bar arrow toward Bottom OUT.
- **Documentation & release preparation:** Added `docs/INSTALL.md`, `docs/scpi/calibration.md`, `docs/scpi/command-reference.md`, and `README.md` with AGPLv3 §7 SDK linking exception.

## [0.2.2-scpi] — 2026-12-15
- **Multilevel UI & Live Oscilloscope Graphs:**
  - 4-way orientation-aware current direction arrow + `SC7A20` accelerometer auto-rotation (`0°/90°/180°/270°` via hardware `0°`/`90°` MADCTL + in-RAM strip reverse for `180°`/`270°` + inverse `CST816D` touch remapping).
  - 5 live graph screens (`V+I`, `V+P`, `I+P`, `USB`, `RIPP`) with `240×160` plot canvas, corner Y-axis range pills, dual-tier `5/15/60/300 s` history rings, Baro/Alt, About, and Settings screens.
  - Gated `T3_BUILD_DIAGS` automated UI test commands + `scripts/t3_ui_autotest.py`.
  - Galvanically isolated `5 / 9 / 15 / 20 V` calibration verified against ALIENTEK EL15 (`<= 0.101%` V, `1.00022` current gain slope, `0.12–1.05 mA` max residual).

## [0.1.0-scpi] — 2026-12-15
- **Initial F1 Firmware & Pi Gateway:**
  - Modular F1 architecture on JieLi AC707N (`BR35`, uC/OS-II) with zero-LVGL direct ST7789V RGB565 UI, 100 Hz `INA226` sampler, native IEEE 488.2 / SCPI-99 over BLE NUS (`ksstech/scpi`, 517 B MTU), readback-verified `t3_flash_slot.py`, and initial Raspberry Pi `ble-serial` + `ser2net` (`:5026`) systemd gateway (`gateway/pi/`).
