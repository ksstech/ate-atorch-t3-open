# SCPI Command Reference — ATORCH T3 Open Firmware

**Transport:** BLE Nordic UART Service (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`, RX `...0002`, TX `...0003`, Event Log Notify `...0004`, Audio Capture Notify `...0005`, MTU `23..517 B`, BLE local name `T3_MTR`; legacy ATorch `0xFFE0` binary GATT service removed in `v0.6.0`) bridged to LAN raw TCP **`<pi-host>:5026`** (`TCPIP::<pi-host>::5026::SOCKET`). Reply notifications are chunked to `min(MTU - 3, 244) B`; a peer stalled `> 500 ms` drops the remainder of the reply.  
**Line termination & limits:** `LF` (`\n`), `CR` (`\r`), or `CR LF` (`\r\n`) end a line (`\n` emitted on output); empty lines are ignored and backspace (`0x08`/`0x7F`) edits the line. Max `256` characters per line (longer lines or a `512 B` BLE RX ring overflow queue `-363`, run nothing, and emit no reply line); other control characters reject the line with `-102` and emit no reply line. After a `512 B` RX ring overflow, the ring drops incoming bytes until it sees an `LF` (`\n`), so a client using `CR`-only line termination loses subsequent lines until an `LF` arrives. Multiple commands on one line are separated by `;` (not inside quotes; note that either `"` or `'` toggles quote state). Dispatched queries normally return one line (empty line on error, error queued) with a `255`-character reply cap (longer output is truncated); the exception is `SYSTem:HELP:HEADers?`, which streams all registered headers with no `255`-character cap. Error queue depth is `16` (overflow replaces the last entry with `-350`).  
**Engine:** `third_party/scpi` (`ksstech/scpi`, `MIT`, commit `fd386a8`), registered in [t3_scpi.c](../../firmware/proto/t3_scpi.c).

---

## 1. IEEE 488.2 Mandatory Commands

| Command | Response / Action |
|---|---|
| `*IDN?` | `ATORCH,T3,<SERIAL>,0.5.3-scpi` — `<SERIAL>` is the Bluetooth MAC as 12 uppercase hex digits, or `000001` if the MAC is all-zero/all-FF. Single unified firmware build (`0.5.3-scpi`). |
| `*RST` | Device reset (error queue, ESR, ESE, SRE, and STATus enables unchanged). Sets INA226 AVG to `4`, `CTIMe` to `1100,1100`, `DEADband` to `1.00 mA`, and `SAMPling:RATE` to `100 Hz`; performs `SENS:ACC:RES` (Ah, Wh, load runtime, session time, session extrema and peak timestamps, graph history, loop watermark, sampled heap floor; logs `ACC_RESET`); hard-aborts any audio capture and disarms local `REC ARM` (`REC_DISARM`, `v2=2`); sets `SENS:MIC:STAT OFF`; resets `SENS:MIC:SRAT`/`DCC`/`FFT:SIZE`/`FFT:WIND` to `16000`/`8`/`256`/`HANN` (each change logs `CFG_MIC_*`, `v2=0`); clears the orientation tare (`REL0`); closes any `DISPlay:TEXT` popup and resets `ACK=0` (logs `POPUP_CLR`, `v1=1`, only if a popup was open); aborts any active I²C stress, audio bench, or wake probe; re-locks `SYSTem:DIAGnostic` to `0` (`DIAG_MODE`, `v1=0,v2=1` if previously unlocked), clears explicit `SYSTem:LOCK` (`REM_LOCK`, `v1=0,v2=1` if previously locked), clears any advisory popup, resets `SYSTem:DEBug:LEVel` to `0` (`CFG_DBG_LVL`, `v1=0,v2=1` if non-zero), stops any active `DATA:LOG` session (flushing staged records and logging `LOG_STOP`, `v2=2`), and resets `DATA:LOG:EVENts OFF` (`CFG_LOG_EVT`, `v1=0,v2=1` if previously `ON`). Unchanged: `SENS:VIB:STAT`/`RANG`/`THR`, `SENS:MIC:GAIN`/`LIM`/`HYST`/`DWEL`, `AUD:CAP:MODE`/`FORM`/`DUR`, `DATA:LOG:INTerval`/`MODE`/`MAXSize` and saved `/log/*` files on LittleFS, `SENS:ACC:CAL` & `SENS:RIPP:CAL` (active RAM + persisted `T3C1` flash), current-zero offset, QNH reference, display rotation, `HOME` layout, colour theme and font, wall clock, event log. Failures log `RST_CAP_ERR` / `RST_MIC_ERR`. |
| `*CLS` | Clear error queue, ESR, and OPER/QUES event registers of this channel; ESE/SRE unchanged |
| `*ESE <n>` / `*ESE?` | Standard Event Status Enable register (`0..255`, `-222` outside; power-on `0` on the BLE channel) |
| `*ESR?` | Standard Event Status Register (read & clear) |
| `*OPC` / `*OPC?` | `*OPC` sets ESR bit 0; `*OPC?` returns `1` (device has no pending-operation hook) |
| `*SRE <n>` / `*SRE?` | Service Request Enable register (`0..255`, `-222` outside; bit 6 ignored) |
| `*STB?` | Status Byte |
| `*TST?` | Self-test (`0` = INA226 online & valid, `1` = fault) |
| `*WAI` | No-op (no pending operations) |

---

## 1b. SCPI-99 Status & Help Commands (Library Kernel)

| Command | Form | Reply / Effect |
|---|---|---|
| `SYSTem:ERRor:COUNt?` | query | Number of queued errors (`%d`) |
| `SYSTem:HELP:HEADers?` | query | All registered command headers (set form, then `?` form) on one comma-separated line |
| `STATus:OPERation[:EVENt]?` | query | OPER event register, read and clear (always `0`) |
| `STATus:OPERation:CONDition?` | query | OPER condition register (`0`) |
| `STATus:OPERation:ENABle <0..65535>` / `?` | set / query | OPER enable register (bit 15 dropped) |
| `STATus:QUEStionable[:EVENt]?` | query | QUES event register, read and clear (always `0`) |
| `STATus:QUEStionable:CONDition?` | query | QUES condition register (`0`) |
| `STATus:QUEStionable:ENABle <0..65535>` / `?` | set / query | QUES enable register (bit 15 dropped) |
| `STATus:PRESet` | set | Reset OPER and QUES enable registers to `0` |

---

## 2. System & Display Commands

| Command | Response / Action | Error Codes |
|---|---|---|
| `SYSTem:ERRor[:NEXT]?` | Next queued error, e.g. `0,"No error"` | — |
| `SYSTem:VERSion?` | `1999.0` | — |
| `SYSTem:UPTime?` | Wrap-free 64-bit monotonic uptime in seconds (`%s.%03u`, seeded from boot `jiffies_msec()`, shared with pre-sync event timestamps) | `-200` |
| `SYSTem:INFo:URL?` | Canonical source repository URL: `https://github.com/ksstech/ate-atorch-t3-open` (AGPLv3 §13; always available regardless of `SYST:DIAG` or `SYST:LOCK`) | — |
| `SYSTem:INFo:BUILD?` | Firmware version + git short-SHA build identifier (`<version>+<sha>`) | — |
| `SYSTem:REBoot` | Flushes LittleFS logger, stops capture/mic, disconnects BLE cleanly, and soft-resets the device (requires `SYST:DIAG ON` or local `OTA ARM`) | `-200` (`DIAG_LOCKED,28`) |
| `SYSTem:HELP:TOPics?` | `<count>,"<id>:<title>",...` — single-line index of all `9` built-in SCPI help topics (`ieee`, `syst`, `disp`, `meas`, `sens`, `vib`, `mic`, `cal`, `syn`) | `-200` |
| `SYSTem:HELP? ["<topic>"[,<start_line>]]` | With no argument, returns the same `9`-topic index as `SYSTem:HELP:TOPics?`. With `"<topic>"` (ID or title, case-insensitive) and optional `<start_line>` (`>= 0`, default `0`), returns one PyVISA-safe line (`<= 245` chars) `<id>,<start_line>,<ret_lines>,<total_lines>[|<line_0>|...]` formatted with live `SYSTem:DIAGnostic` `data-sec` filtering (`<id>,<start_line>,0,<total_lines>` past end). | `-224` unknown topic, `-222` negative `start_line` |
| `SYSTem:OTA:BEGin <len>,<crc32>[,<clr>]` | Start `T3O1` OTA staging into `/ota/stage.bin` (`clr=1` deletes `/log/*` first); requires `SYST:DIAG ON` or local `OTA ARM` (`PAGE_SETTINGS`, `5 min` timeout); auto-stops `DATA:LOG`, capture & mic | `-200` (`DIAG_LOCKED,25`), `-257` media full, `-222` range |
| `SYSTem:OTA:DATA <offset>,"<base64>"` | Append `<= 162 B` (`<= 216` Base64 chars, `<= 238 B` SCPI line) at `offset == written_bytes`; out-of-order packets increment `seq_mismatches` without advancing `written_bytes` | `-200` not staging, `-222` bad Base64/bounds |
| `SYSTem:OTA:POS?` | `<state>,<written_bytes>,<total_len>,0x<running_crc32>,<seq_mismatches>` — fast window-sync query | `-200` |
| `SYSTem:OTA:VERify?` | `<ok 0\|1>,<app_len>,0x<app_crc32>,0x<dcrc1>,<extents>,"<detail>"` — validates `T3O1` header, raw NOR `extents[]` `comp_crc32`, and full `LZMA1` decompression dry-run in a low-priority background task (`t3_ota`, `RAM0` heap, `0 B` permanent `.bss`) so UI and touch stay responsive. A package that fails a repeated check can no longer be committed. While running, `BEGin`, `DATA`, and `COMMit` return `-200`; `ABORt`, `*RST`, and BLE disconnect cancel it promptly | `-200` |
| `SYSTem:OTA:COMMit` | Tears down `t3_ota` (`0 B` verify stack during commit), preserves `54,048 B` OEM `res` into `0x12A000..0x137FFF`, builds scrambled `app_area_head` (`VM = 0x8000`), paints LCD warning, re-verifies the staged package CRC right before the first erase, executes XIP-free `AT(.data_code)` SPI0 flasher, clears `0x12A000..0x137FFF`, and reboots | `-200` not verified or package changed since, `-257` slot overflow |
| `SYSTem:OTA:ABORt` | Closes & deletes `/ota/stage.bin`, clears local `OTA ARM`, and resets OTA state to `IDLE` | `-200` |
| `SYSTem:OTA:STATus?` | `<state>,<armed 0\|1>,<written_bytes>,<total_len>,0x<running_crc32>,<verified 0\|1>` | `-200` |
| `DIAGnostic:OTA:SPIProbe?` | Read-only `AT(.data_code)` SPI0 probe: enters RAM SPI0 mode, reads JEDEC ID (`0x9F`), `SR1` (`0x05`), `SR2` (`0x35`), `SR3` (`0x15`), and `16 B` @ `0x005000`, exits cleanly back to XIP, and compares against `tzflash_origin_read` (`JEDEC=0x...,SR1=0x...,SR2=0x...,SR3=0x...,MATCH=0\|1`, `0` flash writes) | `-221` if locked (`DIAG_CMD_OTA_SPIPROBE = 26`) |
| `DIAGnostic:OTA:LAST?` | Retained `RAM0` (`0x136600`) last OTA commit stage, return code, pre-erase JEDEC/probe detail, boot count, and pre-commit heap floor (`HEAP_FLOOR`, `PORT_MIN`; read-only) | — |
| `DIAGnostic:CRASh?` | Retained `RAM0` (`0x136600`) boot/crash summary (`VALID,BOOTS,STAGE,FLAGS,EXCPT_LEN,LOG_LEN,"<snippet>"`, read-only; skips the exception header banner to expose `RETI` and `emu err`/`EMU_MSG` when present) | — |
| `DIAGnostic:CRASh:CLEar` | Clears the retained `RAM0` crash and OTA status buffer (`DIAG_CMD_CRASH_CLEAR = 29`) | `-221` if locked |
| `SYSTem:DATE <yyyy>,<mm>,<dd>` / `SYSTem:DATE?` | Set/query UTC calendar date (`2000..2099`, leap-year validated); synced once both `DATE` and `TIME` (or `EPOCH`) are set. Logs `TIME_SYNC` when the clock becomes/stays synced. Before sync, `DATE?` reports `2000-01-01` + uptime, and setting `DATE` rebases the unsynced calendar. | `-222` invalid date |
| `SYSTem:TIME <hh>,<mm>,<ss>` / `SYSTem:TIME?` | Set/query UTC wall-clock time (`00..23,00..59,00..59`). Logs `TIME_SYNC` when the clock becomes/stays synced. Before sync, `TIME?` reports `00:00:00` + uptime, and setting `TIME` rebases the unsynced calendar. | `-222` out of range |
| `SYSTem:TIME:EPOCH <unix_s>[.mmm]` / `SYSTem:TIME:EPOCH?` | Set/query UTC Unix epoch with ms precision (`0.000` when unsynced). Every successful set logs `TIME_SYNC`. | `-222` outside `946684800..4102444799.999` or more than 3 decimals |
| `SYSTem:TIME:SYNCed?` | `1` if wall clock is synced, `0` otherwise | `-200` |
| `SYSTem:DIAGnostic[:STATe] <ON\|OFF\|1\|0>` / `?` | Volatile runtime unlock for disruptive `DIAG:*` commands (boots `0`, clears on `*RST`). Locking aborts any active I²C stress, audio throughput bench, or wake probe. State changes log `DIAG_MODE`, display a C2-safe 3 s on-screen advisory, and toggle the persistent amber `DG` top-bar pill. | `-224` invalid token |
| `SYSTem:DIAGnostic:LOOP?` | Worst-case sampler loop duration in ms (`%u`; resets on `*RST` / `SENS:ACC:RES`) | `-200` |
| `SYSTem:DIAGnostic:MEMory?` | `<free_b>,<min_free_sampled>,<total_b>` — live `ram0` free heap, 1 Hz sampled floor (resets on `*RST` / `SENS:ACC:RES`), and total heap in bytes | `-200` |
| `SYSTem:DIAGnostic:MEMory:PEAK?` | `FREE=...,FLOOR=...,PEAK_USED=...,TOTAL=...,PORT_FREE=...,PORT_MIN=...,PORT_PEAK=...,SAME=0\|1,PROBES=...` — read-only boot-lifetime heap floor (1 Hz samples + event probes after OTA verify/commit and audio allocations; **never** reset by `*RST` or `SENS:ACC:RES`), plus `xPortGetFreeHeapSize()` / `xPortGetMinimumEverFreeHeapSize()` (`SAME=1` when `PORT_FREE == FREE` back-to-back) | `-200` |
| `SYSTem:DIAGnostic:STACk?` | `SAMPLER=<used>/<free>/<size>/<sat>,AUDIO=...,SCPI=...,UI=...` — read-only per-task stack high-water mark in bytes combining kernel context-switch HWM (`task_info` max depth + TCB saved SP, zero cross-task stack reads) with zero-allocation intra-task leaf `SP` watermarks (`used` = peak used bytes, `free` = `size - used`, `size` = configured stack bytes, `sat` = `1` if `used >= size - 64`) | `-200` |
| `SYSTem:DEBug:LEVel <0..3\|OFF\|ERR\|INFO\|VERB>` / `?` | Runtime serial debug verbosity (`0`=OFF/quiet default, `1`=ERR, `2`=INFO, `3`=VERB; query returns `0..3`; logs `CFG_DBG_LVL`; resets to `0` on boot/`*RST`) | `-222` numeric out of range, `-224` bad token |
| `SYSTem:LOCK[:STATe] <ON\|OFF\|1\|0>` / `?` | Explicit remote local touch/button lockout (`1` sets `REMOTE`; `?` returns effective `0\|1` including automatic busy locks `I2C_STRESS`, `AUD_CAP`, `AUD_BENCH`). Volatile: clears on `*RST`, BLE disconnect, or local `>= 3.0 s` continuous screen hold (never blocks `DISPlay:TEXT` operator ACK, C2 advisory dismissal, `L+R` UBOOT chord, or remote `DIAG:TOUCh`/`KEY`/`UI:PAGE`). Shows a red padlock in the top bar; blocked taps/presses make it blink and show a rate-limited (`<= 1/5 s`) C2-safe advisory. Logs `REM_LOCK`. | `-224` invalid token |
| `SYSTem:LOCK:REASon?` | `NONE` or comma-separated active lockout triggers (`REMOTE`, `I2C_STRESS`, `AUD_CAP`, `AUD_BENCH`) | `-200` |
| `SYSTem:LOG:COUNt?` | `<queued>,<total_drops>` — currently buffered MPSC circular event count (incl. leading `EVLOG_DROP` when pending) and cumulative evicted count | `-200` |
| `SYSTem:LOG:POP?` | Pop next event (`<ts_ms>,<synced>,<sev>,<src>,<tag>,<v1>,<v2>`) or `EMPTY` (overwrite-oldest 64-slot ring; after evictions, `<ts_ms>,<synced>,4,SYS,EVLOG_DROP,<dropped_count>,0` is emitted first; shared consumer with `6E400004` notify) | `-200` |
| `SYSTem:LOG:CLEar` | Clear buffered events and drop counters | `-200` |
| `SYSTem:COMMunicate:BLE:STATe?` | `CONNECTED,MTU=517,NOTIFY=1` or `DISCONNECTED` | `-200` |
| `SYSTem:COMMunicate:BLE:PEER?` | `"<AA:BB:CC:DD:EE:FF>",<addr_type>` when connected, or `"NONE",-1` when disconnected | `-200` |
| `SYSTem:COMMunicate:BLE:ACL?` | `STATE=<0\|1>,COUNT=<0..4>,DENIED=<u32>,PEER="<mac\|NONE>",LIST="<mac0>[;<mac1>...]"` | `-200` |
| `SYSTem:COMMunicate:BLE:ACL:ADD "<mac>"\|"PEER"` | Add up to `4` central MACs (`AA:BB:CC:DD:EE:FF` or `"PEER"` for active central) and persist to `/cfg/ble_acl.bin` | `-221` locked (`27`), `-222` full (`4`), `-224` bad MAC/no peer |
| `SYSTem:COMMunicate:BLE:ACL:STATe <ON\|OFF\|1\|0>` | Enable/disable persistent BLE peer-MAC allowlist (refuses `ON` with `-221` if `COUNT == 0` or active peer not in list) | `-221` locked/conflict, `-224` bad token |
| `SYSTem:COMMunicate:BLE:ACL:CLEar` | Disable ACL, clear allowlist, remove `/cfg/ble_acl.bin` (also recoverable locally on `PAGE_SETTINGS` when disconnected) | `-221` locked (`27`) |

---

## 2b. Display & Operator Popup Commands (`DISPlay`)

| Command | Behavior | Errors |
|---|---|---|
| `DISPlay:ROTation <mode>` | Set screen rotation: `AUTO`, `0`, `90`, `180`, `270` | `-224` invalid |
| `DISPlay:ROTation?` | `<configured>,<active>` (e.g. `AUTO,0` or `90,90`) | `-200` |
| `DISPlay:HOME[:LAYout] <HERO\|MINMax\|BIG\|0..2>` | Select `PAGE_HOME` meter layout: `HERO` / `1` (default: giant `4×4` 6-char extra-decimal `NOW` on left + `2×2` stacked `MAX`/`MIN` on right, small unit letters), `MINMax` / `0` (3-column `2×3` `MIN \| NOW \| MAX \| V/A/W` 5-char cards), or `BIG` / `2` (only V, A and W, `56 px` high digits). Also stepped locally by tapping the `HOME` body (`y = 22..213`). Saved like the theme; logs `CFG_HOME` (`v1=0..2`, `v2=0` SCPI / `1` UI) on change. | `-224` invalid |
| `DISPlay:HOME[:LAYout]?` | `HERO`, `MINMAX`, or `BIG` | `-200` |
| `DISPlay:THEMe <name\|0..6>` | Select the colour theme by name or number: `CLASSIC` / `0` (default), `BLACK` / `1` (pure `#000000` background/cards/graphs), `DARK` / `2`, `LIGHT` / `3`, `AMBER` / `4`, `GREEN` / `5`, `VIOLET` / `6`. Also on the device under `SETTINGS` → `DISPLAY`. Saved to flash about 1 s after the last change; preserved across `*RST`. Logs `CFG_THEME` on change. | `-224` invalid |
| `DISPlay:THEMe?` | Name of the active theme | `-200` |
| `DISPlay:THEMe:CATalog?` | Comma-separated theme names, in number order (`CLASSIC,BLACK,DARK,LIGHT,AMBER,GREEN,VIOLET`) | — |
| `DISPlay:UNITs <ON\|OFF\|1\|0>` | Show (default) or hide the `V` / `A` / `W` letters on `HOME`. Saved like the theme. Logs `CFG_UNITS` on change. | `-224` invalid |
| `DISPlay:UNITs?` | `1` or `0` | `-200` |
| `DISPlay:TEXT[:DATA] "<text>"[,<seconds>[,<vib_ms>]]` | Show modal operator popup overlay. `text`: printable ASCII (`0x20..0x7E`), up to 4 lines of up to **24** chars separated by `\|` (quote the text if it contains `,` or `;`). Rendered uppercase in `7×10`; `` ` `` `{` `}` `~` render blank. `seconds`: `0..600` (default `0`): counts down in amber, then green `GO`; `0` shows `GO` at once (no `POPUP_GO`, no GO pulse). `vib_ms`: `0..500` (default `0`): motor pulse with `blank_vib=1` on show and at `GO`. Replaces any active popup and resets `ACK=0`. Logs `POPUP_SHOW` (`v1=seconds`, `v2=vib_ms`) and `POPUP_GO` (`v1=vib_ms`). Survives BLE disconnect. `*RST` closes it and resets `ACK=0`. Any tap or swipe closes it, is consumed, sets `ACK=1`, logs `POPUP_ACK`. | `-109` missing text; `-102` unbalanced quote; `-131` unit suffix on numeric arg; `-224` empty or non-printable text; `-222` more than 4 lines, line > 24 chars, `seconds` > 600, `vib_ms` > 500; `-104` if `seconds`/`vib_ms` are quoted |
| `DISPlay:TEXT?` | `<ACTIVE 0\|1>,<REM_S>,<ACK 0\|1>` | `-200` |
| `DISPlay:TEXT:CLEar` | Close active popup without setting `ACK` (logs `POPUP_CLR`, `v1=0`, only if a popup was open) | `-200` |

---

## 3. Measurement Commands (`MEASure` & `FETCh`)

Sign convention: positive current (`+A`) = **Bottom USB-C (female, IN) → Top USB-C (male, OUT)** (native `INA226` polarity; `0.2.3..0.6.0` prior to 2026-12-28 used `Top → Bottom = +A`).  
`MEAS:VOLT|CURR|POW|RES` (including `MIN`/`MAX`) and `FETCh?` return `-200` while the INA226 has no valid reading. `MEAS:CURR?` and `FETCh?` also return `-200` while the current direction is `PENDING` (`SENS:CURR:REV:BOARD?`, up to about 5 s after boot). Current below `1 mA` (after the zero offset) reads `0`.

| Command | Units | Format | Notes |
|---|---|---|---|
| `MEASure:VOLTage[:DC]?` | V | `%.6f` | Full INA226 resolution (100 Hz snapshot) |
| `MEASure:CURRent[:DC]?` | A | `%.6f` | Signed bidirectional current (includes meter self-draw until `SENS:CURR:ZERO` is run at the active voltage) |
| `MEASure:POWer?` | W | `%.6f` | `VBUS × |IBUS|` |
| `MEASure:RESistance?` | Ω | `%.4f` | `|VBUS / IBUS|`; returns `-200` if `|I| < 1 mA` |
| `MEASure:VOLTage:MINimum?` | V | `%.6f` | Session minimum VBUS |
| `MEASure:VOLTage:MAXimum?` | V | `%.6f` | Session maximum VBUS |
| `MEASure:CURRent:MAXimum?` | A | `%.6f` | Session maximum `|IBUS|` |
| `MEASure:POWer:MAXimum?` | W | `%.6f` | Session maximum power |
| `MEASure:VOLTage:RIPPle?` | V | `%.6f` | 256-sample GPADC ripple Vpp (triggers fresh capture; amplitude scale UNVERIFIED against scope) |
| `MEASure:FREQuency:RIPPle?` | Hz | `%.1f` | Midpoint-hysteretic (`[vmin + Vpp/4, vmax - Vpp/4]`, `>= 1` full cycle, `Q8` sub-sample same-polarity period span) microsecond-timed ripple frequency estimate (`0.0` when `Vpp < 40 mV`; 256-sample `~11.2 ms` @ `~22.7 kS/s` GPADC burst resolves fundamental ripple from `~180 Hz` up to `~11.3 kHz` Nyquist, with higher switching frequencies aliasing into `0..11.3 kHz`; bench oscilloscope cross-check pending) |
| `MEASure:VOLTage:DPLus?` | V | `%.4f` | USB D+ voltage |
| `MEASure:VOLTage:DMINus?` | V | `%.4f` | USB D− voltage |
| `MEASure:TEMPerature?` | °C | `%.1f` | NTC temperature (`-241` on NTC open/short fault; UI displays `--`) |
| `MEASure:PRESsure?` | hPa | `%.2f` | Barometer (`ENS220`/`BMP280`); `-241` if absent |
| `MEASure:ALTitude?` | m | `%.1f` | Barometric altitude relative to the QNH reference (default `101325 Pa`, set by `SENS:PRES:ZERO`); `-241` if absent |
| `MEASure:VIBration:RMS?` | mg | `%u` | Last 100 ms high-pass `SC7A20` vibration RMS (`-200` if `SENS:VIB:STAT` is off; no frequency reported) |
| `MEASure:VIBration:PEAK?` | mg | `%u` | Last 100 ms high-pass `SC7A20` vibration peak (`-200` if `SENS:VIB:STAT` is off) |
| `MEASure:VIBration:ACCel?` | mg | `%d,%d,%d,%u` | Latest `SC7A20` `ax,ay,az,|g|` in mg (`-241` if absent; uncalibrated — see §4b for measured zero-g offset vs gain) |
| `MEASure:ORIentation?` | ° | `pitch,roll,tilt` (`0.1°`) | Accelerometer-only attitude (no yaw); returns what the screen displays (**relative** while `REL1`, **absolute** while `REL0`). Emits `9.91E37` (SCPI NAN) for `roll` when absolute `|pitch| > 80°` (also while `REL1`), and `-241` if IMU absent |
| `MEASure:ORIentation:STATe?` | string | `<STATE>,REL<0\|1>` | `STATE` = `NOIMU\|MOTION\|LEVEL\|TRACK` (`LEVEL` = tilt `< 1.0°` at rest; `MOTION` = unfiltered `\|\|g\| − 1000\| > 100 mg` accumulator `> 200 ms`, decays to clear `<= 280 ms` at rest) |
| `MEASure:MICrophone:LEVel?` | dBrel | `%u` | Uncalibrated relative digital acoustic level (`0..105`; `-200` if `SENS:MIC:STAT` is off; full-band un-decimated 256-sample RMS at configured `SENS:MIC:SRATe`, scale-matched within `±1 dB` to `v0.4`; no raw audio leaves the device unless capture is armed on the device and started) |
| `MEASure:MICrophone:ZONE?` | string | `OFF\|LOW\|MID\|HIGH` | Confirmed 3-zone acoustic state (`OFF` when disabled and for `400 ms` after enable while seeding) |
| `MEASure:MICrophone:FREQuency?` | Hz | `%.1f` | Dominant acoustic frequency with parabolic bin interpolation (`0.1 Hz` resolution; `-221` if MIC OFF / unready, `-200` on 100 ms FFT timeout; fresh FFT per query, except while the on-device `SPEC` page is shown, when a matching result up to `250 ms` old is returned) |
| `MEASure:MICrophone:SPECtrum?` | CSV (32× `0..100`) | `%u,...,%u` | 32-band FFT spectrum summarizing `0..Fs/2` (each band = max of 2 adjacent display bins; `-221` if MIC OFF / unready, `-200` on 100 ms FFT timeout; fresh FFT per query, except while the on-device `SPEC` page is shown, when a matching result up to `250 ms` old is returned). On-device `SPEC` page renders live 64-band spectrum + 64×45 thermal waterfall (`5.58 Hz` measured at `48 kHz / FFT 512`) |
| `FETCh?` | CSV | 8 fields | `V,A,W,Ah,Wh,D+,D-,°C` (`%.6f`×5, `%.4f`×2, `%.1f`) in one snapshot (`-200` INA226 invalid, `-241` NTC open/short) |

---

## 4. Sense & Accumulator Commands (`SENSe`)

> **Short-form note (`STAT` vs `STATus`):** `STAT` is the short form of both `STATe` and `STATus`; `SENS:VIB:STAT?` and `SENS:MIC:STAT?` return the `STATe` value (`0|1`). Spell `STATus` in full (`SENS:VIB:STATUS?`, `SENS:MIC:STATUS?`). `AUD:CAP:STAT?` has no `STATe` form and returns status.

| Command | Parameter / Response | Action |
|---|---|---|
| `SENSe:CHARge?` | `%.6f` (Ah) | Active bank accumulated charge |
| `SENSe:ENERgy?` | `%.6f` (Wh) | Active bank accumulated energy |
| `SENSe:TIME?` | `<s>.<mmm>` (s) | Active load runtime in seconds (`uint64_t` ms; accumulated while outside the hysteretic dead-band) |
| `SENSe:TIME:SESSion?` | `<s>.<mmm>` (s) | Continuous session time since boot, last `SENS:ACC:RES`, or `*RST` (`uint64_t` ms; runs regardless of load; not reset by `SENS:CURR:ZERO`) |
| `SENSe:ACCumulator:RESet` | — | Reset Ah, Wh, load runtime, session time, session extrema and peak timestamps, graph history, `SYST:DIAG:LOOP?` watermark, and sampled heap floor (applied on next sampler tick; logs `ACC_RESET`) |
| `SENSe:CURRent:ZERO` | — | Capture conversion-period-scaled non-blocking averaged shunt offset (`clamp(max(320, 4 * conv_ms), 320, 2000)` ms; exactly `32` samples at default `100 Hz / 320 ms`; re-enters dead-band zero state on completion; run at operating voltage to null meter self-draw; logs `CURR_ZERO`) |
| `SENSe:CURRent:ZERO:TIME?` | `<ts_ms>,<synced>` | Timestamp (UTC epoch ms if `synced=1`, else uptime ms) of last completed `SENS:CURR:ZERO` |
| `SENSe:CURRent:DEADband <mA>` / `?` | `0.00..10.00` mA (`MIN\|MAX\|DEF` = `0.0\|10.0\|1.0`; `?` → `%.2f`) | Set/query hysteretic current dead-band (exits zero at `\|I\| >= db`, re-enters zero at `\|I\| < 0.75 * db`; `0.00` disables; note the `0.75*db..db` band — `750..999 µA` at default `1.00 mA` — is sticky once non-zero, and real units with `i_gain ≈ 0.996` have `~498 µA/LSB` steps so `2 LSB = 996 µA` stays zero until `>= 1000 µA` and stays non-zero after falling back from `>= 1000 µA`; `SENS:CURR:ZERO` and `SENS:ACC:RES` re-enter zero; while in zero state, `I = 0`, `P = 0`, and `Ah`/`Wh`/`TIME` do not integrate; logs `CFG_I_DB` on change; resets to `1.00` on `*RST`; `-222` out of range, `-104` non-numeric) |
| `SENSe:CURRent:REVerse <ON\|OFF\|1\|0>` / `?` | `0\|1` | Fix the current direction by hand and end `REVerse:AUTO`: `ON` negates the measured current, so Bottom → Top reads `+A` on boards whose shunt side is mirrored. The query returns the direction in effect, also with `AUTO`. Survives `*RST`; run `CALibration:STORe` to keep it across power cycles. Logs `CFG_I_REV` |
| `SENSe:CURRent:REVerse:AUTO <ON\|OFF\|1\|0>` / `?` | `0\|1` (default `1`) | Choose the direction from the board type, as stock firmware does: reversed with a `BMP280` barometer, normal with `ENS220`. If no barometer is confirmed after several attempts, it falls back to normal, shows a warning and logs `BOARD_UNK`. `OFF` keeps the direction in effect. Survives `*RST`; run `CALibration:STORe` to keep it across power cycles. Logs `CFG_I_REV` |
| `SENSe:CURRent:REVerse:BOARD?` | `<BMP280\|ENS220\|UNKNOWN>,<OK\|PENDING\|FALLBACK>` | Detected board and trust in the current sign. `PENDING`: `AUTO` is still retrying detection, signed current is not reported and `DATA:LOG` waits. `FALLBACK`: retries are used up and normal direction is assumed; log records carry flag bit 3 |
| `SENSe:PEAK:VOLTage:TIME?` | `<ts_ms>,<synced>` | Timestamp and sync flag when session `VBUS` maximum was latched (re-stamped on `SENS:ACC:RES`) |
| `SENSe:PEAK:CURRent:TIME?` | `<ts_ms>,<synced>` | Timestamp and sync flag when session `|IBUS|` maximum was latched (cleared to `0,0` on `SENS:ACC:RES`) |
| `SENSe:PRESsure:ZERO` | — | Set QNH reference to current pressure (`altitude = 0.0 m`) on the next sampler tick. No-op without error if the barometer is absent or reads `<= 30000 Pa`. Default `101325 Pa`; volatile; not changed by `*RST`. |
| `SENSe:AVERage:COUNt <n>` / `?` | `1 \| 4 \| 16 \| 64 \| 128` (`MIN\|MAX\|DEF` = `1\|128\|4`) | Update/query INA226 `CONFIG` AVG on next sampler tick (logs `CFG_AVG` on change; `-222` unsupported, `-221` if active `SENS:SAMP:RATE > 100 Hz` exceeds new `f_conv`). Session min/max pause for `max(300, 3 * conv_ms)` ms and `>= 3` samples after a change. |
| `SENSe:AVERage:CTIMe <vb>[,<vs>]` / `?` | `140 \| 204 \| 332 \| 588 \| 1100 \| 2116 \| 4156 \| 8244` µs (`MIN\|MAX\|DEF` = `140\|8244\|1100`; `?` → `<vb>,<vs>`) | Set/query INA226 `VBUSCT` and `VSHCT` conversion times in µs (single argument applies to both; logs `CFG_AVG_CT`; re-arms scaled min/max settle; resets to `1100,1100` on `*RST`; `-222` unsupported, `-104` non-numeric, `-221` if active `SENS:SAMP:RATE > 100 Hz` exceeds new `f_conv`) |
| `SENSe:SAMPling:RATE <hz>` / `?` | `10 \| 20 \| 25 \| 50 \| 100 \| 125 \| 200 \| 250 \| 333 \| 500` Hz (`MIN\|MAX\|DEF` = `10\|500\|100`; `?` → `<hz>`) | Set/query INA226 sampler rate using exact `1 ms` `usr_timer` / `10 ms` tick divisors (`333 Hz` = `3 ms` realized period; `<= 100 Hz` keeps a `10 ms` sampler loop wake for `VIB`/`ATT`/`HIST` and gates INA226 separately, allowing any `AVG`/`CTIMe`; `> 100 Hz` uses tickless `1 ms` `usr_timer` `timer_isr` → `os_sem_post()` with forced `10 ms` yield guard whenever `loop_us >= period/2` or after 4 consecutive non-blocking waits, requires `rate <= min(500, f_conv)` else `-221`, and reverts to `100` + `SAMP_TMR_ERR` if timer allocation fails; `Ah`/`Wh` integrate with measured `jiffies_usec()` `dt`; logs `CFG_SAMP_RT`; resets to `100` on `*RST`; `-222` unsupported step) |
| `SENSe:SAMPling:STATus?` | `CFG=<hz>,REAL=<hz>,PER_US=<us>,LOOP_MAX_US=<us>,YIELD=<cnt>` | Query configured vs. last completed 1 s window realised INA226 sample rate, nominal period (µs), worst-case loop duration (µs), and forced-yield count (watermarks reset on `SENS:ACC:RES`, `*RST`, and rate change) |
| `SENSe:VIBration:STATe <ON\|OFF\|1\|0>` / `?` | `0 \| 1` | Enable/disable 400 Hz `SC7A20` hardware FIFO rattle monitor (uses batch mean for auto-rotation; motor-buzz blanked; `-224` invalid token, `-241` if SC7A20 absent, `-240` hardware readback mismatch or `500 ms` busy-wait / handoff timeout) |
| `SENSe:VIBration:RANGe <2\|4\|8\|16>` / `?` | `2 \| 4 \| 8 \| 16` g (default `2`) | Set/query `SC7A20` full-scale range (`CTRL_REG4 FS[1:0]`, binary `1024/512/256/128 LSB/g`); flushes FIFO, resets HPF, drops first window (`0` false `VIB_*`), and clamps `THR` if above new full scale (`-222` invalid, `-241` SC7A20 absent, `-240` hardware readback mismatch or `500 ms` busy-wait / handoff timeout) |
| `SENSe:VIBration:THReshold <mg>` / `?` | `10..range*1000` (default `80`) | Set/query rattle RMS threshold in mg (`-222` if `< 10` or `> active_range_g * 1000`) |
| `SENSe:VIBration:STATus?` | `STATE=...,ACTIVE=...,RANGE=...,THR=...,RMS=...,PEAK=...,SAMPLES=...,ELAPSED_MS=...,RATE_HZ=...,OVRN=...` | Query 400 Hz FIFO vibration monitor status, full scale, sample rate, and overrun count (spell `STATUS` in full) |
| `SENSe:ORIentation:ZERO` | — | Capture current filtered attitude as volatile tare (`REL1`). Cleared on boot, `*RST`, `SENS:ORI:ZERO:CLE`, and any change of the active screen rotation. `-241` if no valid attitude (IMU absent or not yet sampled). |
| `SENSe:ORIentation:ZERO:CLEar` | — | Clear volatile orientation tare (`REL0`) and immediately restore absolute angles |
| `SENSe:ACCel:CALibration <ox>,<oy>,<oz>,<gx>,<gy>,<gz>` / `?` | `ox,oy,oz` (`-250.0..+250.0` mg, def `0.00`), `gx,gy,gz` (`0.850..1.150`, def `1.0000`); `?` → `%.2f,%.2f,%.2f,%.4f,%.4f,%.4f` | Apply 6-position `SC7A20` per-axis offset/gain calibration `(raw - o) * g` before attitude, auto-rotation, and `MEAS:VIB:ACC?`. Updates active RAM immediately (preserved across `*RST`); persist permanently to on-device `T3C1` flash via `CALibration:STORe`. Logs `CFG_IMU_CAL` (`v1=1`). Errors: `-222` out of range, `-104` non-numeric, `-109` missing params |
| `SENSe:ACCel:CALibration:CLEar` | — | Reset active RAM `SC7A20` calibration to identity `0.00,0.00,0.00,1.0000,1.0000,1.0000` (logs `CFG_IMU_CAL`, `v1=0`; run `CALibration:STORe` to persist cleared state) |
| `SENSe:RIPPle:CALibration <gain>,<off_mv>[,<f_hp>,<f_lp>]` / `?` | `gain` (`0.10..10.0`, def `1.0000`), `off_mv` (`-100.0..+100.0` mV, def `0.00`), optional `f_hp` (`0..5000` Hz, def `0.0`) & `f_lp` (`0..500000` Hz, def `0.0`); `?` → `%.4f,%.2f,%.1f,%.1f` | Apply live ripple amplitude calibration `cal_vpp_mv = clamp_nonneg(raw_vpp_mv * gain + off_mv)` (when `raw_vpp_mv > 0`) to `MEASure:VOLTage:RIPPle?` and on-device `RIPPLE` Vpp. Preserved across `*RST`; persist via `CALibration:STORe`. Logs `CFG_RIP_CAL` (`v1=1`). Errors: `-222` out of range, `-104` non-numeric, `-109` if arg count is not `2` or `4` |
| `SENSe:RIPPle:CALibration:CLEar` | — | Reset active RAM ripple calibration to identity `1.0000,0.00,0.0,0.0` (logs `CFG_RIP_CAL`, `v1=0`) |
| `CALibration:STORe` | — | Persist active RAM calibrations (`SENS:ACC:CAL`, `SENS:RIPP:CAL`, trim) as a `128 B` CRC-32 `T3C1` record in append-only ping-pong NOR flash (`0x1F0000`/`0x1F1000`, `32` saves/sector before erase) + isolated survival vault (`0x1FE000`) with full `128 B` readback check. Logs `NVCAL_SAVE` (`v1=seq`, `v2=mask`), or `NVCAL_ERR` (`-200`) on flash failure |
| `CALibration:LOAD` | — | Reload highest-`seq` valid `T3C1` calibration from on-device flash (`A`, `B`, or `VAULT`) into active RAM, or reset active RAM calibrations to identity if flash is blank `0xFF`. Logs `NVCAL_LOAD` (`v1=seq`, `v2=mask`) when found, or `NVCAL_ERR` (`-200`) on I/O failure |
| `CALibration:STATus?` | `VALID=<0\|1>,SEQ=<u32>,MASK=0x<02X>,SRC=<NONE\|A\|B\|VAULT>,IMU_TS=<u32>,RIPP_TS=<u32>,TRIM_TS=<u32>` | Query persisted on-device `T3C1` calibration state (`MASK`: `0x01`=IMU, `0x02`=RIPPLE, `0x04`=TRIM; `*_TS` = synced UTC Unix epoch seconds at calibration set time, or `0` if unsynced/unset) |
| `CALibration:OEM?` | `VALID=<0\|1>,VGAIN=<%.6f>,IGAIN=<%.6f>,VOFF_V=<%.6f>,IZERO_A=<%.6f>` | Read-only query of factory OEM FlashDB `KV00` (`0x1F4000..0x1FDFFF`) `INA226` calibration loaded at boot |
| `SENSe:MICrophone:STATe <ON\|OFF\|1\|0>` / `?` | `0 \| 1` (default `0`, never persisted) | Opt-in enable/disable of 3-zone acoustic sentinel (`*RST` resets to `0`; `-224` invalid token, `-221` OFF while capture active, `-240` hardware error or `500 ms` busy-wait / handoff timeout; no raw audio leaves the device unless capture is armed on the device and started) |
| `SENSe:MICrophone:GAIN <0..5>` / `?` | `0..5` (default `5` = max analog PGA) | Set/query BR35 analog mic PGA (`ADA_CON1[26:24]`, `0..5`, measured `~4 dB/step` / `~20 dB` total span across `0..5`); re-seeds zone after 400 ms settle with `0` `MIC_*` transition events (`-222` out of range, `-221` while capture active, `-240` hardware readback mismatch or `500 ms` busy-wait / handoff timeout) |
| `SENSe:MICrophone:SRATe <hz>` / `?` | `8000\|11025\|12000\|16000\|22050\|24000\|32000\|44100\|48000` (default `16000`) | Set/query BR35 hardware audio ADC sample rate (`-222` invalid, `-221` while capture active, `-240` hardware error or `500 ms` busy-wait / handoff timeout; a failed restart turns the MIC OFF and logs `MIC_HW_ERR`); restarts ADC cleanly when running and re-seeds zone with `0` `MIC_*` events; resets to `16000` on `*RST` |
| `SENSe:MICrophone:DCC <0..15>` / `?` | `0..15` (default `8`) | Set/query BR35 hardware DC-blocker high-pass level (`ADC_CON1[19:16]`, live-updated without restarting ADC; `-222` out of range, `-240` hardware readback mismatch or `500 ms` busy-wait / handoff timeout; resets to `8` on `*RST`) |
| `SENSe:MICrophone:FFT:SIZE <n>` / `?` | `64\|128\|256\|512` (default `256`) | Set/query pure-C Radix-2 FFT window length (`-222` invalid, `-221` while capture active; resets to `256` on `*RST`) |
| `SENSe:MICrophone:FFT:WINDow <win>` / `?` | `RECT\|RECTANGULAR\|HANN\|HANNING` (default `HANN`; query returns `RECT`/`HANN`) | Set/query FFT window function (`-224` invalid; resets to `HANN` on `*RST`) |
| `SENSe:MICrophone:LIMit:LOW <dbrel>` / `?` | `0..104` (default `40`, `< HIGH`) | Set/query `LOW`/`MID` boundary in `dBrel` (`-222` out of range, `-221` if `>= HIGH`) |
| `SENSe:MICrophone:LIMit:HIGH <dbrel>` / `?` | `1..105` (default `70`, `> LOW`) | Set/query `MID`/`HIGH` boundary in `dBrel` (`-222` out of range, `-221` if `<= LOW`) |
| `SENSe:MICrophone:HYSTeresis <dbrel>` / `?` | `0..20` (default `2`) | Set/query zone transition hysteresis in `dBrel` (`-222` out of range) |
| `SENSe:MICrophone:DWELl <ms>` / `?` | `0..10000` (default `300`) | Set/query minimum dwell time before zone event emission (`-222` out of range) |
| `SENSe:MICrophone:STATus?` | `STATE=...,ZONE=...,LEV=...,GAIN=...,LOW=...,HIGH=...,HYST=...,DWELL=...,TRANS=...,SR=...,DCC=...,FFT=...` | Query microphone sentinel state, current zone, level, PGA gain, thresholds, transitions (`TRANS` resets to `0` on each `SENS:MIC:STAT` change), sample rate, DCC, and FFT config (spell `STATUS` in full) |

### Sensor Config Audit & Persistence
- **Unified write path & audit events:** SCPI and touch UI (`CFG_VIB`, `CFG_MIC`, `CFG_AUD`) write through the same `t3_sampler_*` functions serialized under `s_cfg_mutex`. THR, FFT size/window, limits, hysteresis, and dwell update directly under `s_snap_mutex`. VIB state/range and MIC state/gain/sample-rate/DCC are handed to the `t3_sampler` task with bounded waits (`250 ms` pickup, `400 ms` for `SRATe`, plus `500 ms` max busy-drain) and confirmed by readback (state: software; range/gain/rate/DCC: software and hardware). On mismatch or handoff timeout the command returns `-240` and logs `VIB_HW_ERR`/`MIC_HW_ERR` (`v2 = actual` on mismatch, `-2` = `MIC` rate-restart failure, `-3` = `500 ms` busy-wait timeout, `-4` = cancelled while a prior timed-out op was still busy, `-6` = unstarted pickup timeout when hardware does not already hold the requested value). If pickup timed out (`CANCELLED`) while hardware already holds the requested value, the command returns `0` and logs `CFG_*`. If a timed-out op later finishes in `t3_sampler`, the sampler logs a late-completion audit event: `CFG_*` with `v2 = src | 0x80` (`128` SCPI, `129` UI) on late apply, or `VIB_HW_ERR`/`MIC_HW_ERR` with `v2 = -5` on late failure. On normal success a `SYS` event is logged — `CFG_VIB_EN`, `CFG_VIB_RNG`, `CFG_VIB_THR`, `CFG_MIC_EN`, `CFG_MIC_GN`, `CFG_MIC_SR`, `CFG_MIC_DC`, `CFG_MIC_FS`, `CFG_MIC_FW`, `CFG_MIC_LO`, `CFG_MIC_HI`, `CFG_MIC_HY`, `CFG_MIC_DW` — with `v1 = confirmed value` and `v2 = 0` (SCPI/`*RST`) or `1` (UI). A range change that clamps THR also logs `CFG_VIB_THR`.
- **Persistence:** All vibration, microphone, and audio-capture settings (`STATe`, `RANGe`, `THReshold`, `GAIN`, `SRATe`, `DCC`, `FFT:*`, `LOW`, `HIGH`, `HYST`, `DWELl`, `REC ARM`, `AUD:CAP:*`) are **RAM-only / session-volatile**. On-device flash writes are restricted strictly to `704 KiB` LittleFS (`0x140000..0x1EFFFF`, `MMEMory:*` / `DATA:LOG:*`) and `CALibration:STORe` (`T3C1` sectors `0x1F0000..0x1F1FFF` and `0x1FE000..0x1FEFFF`; OEM factory `0x1F4000..0x1FDFFF` and `0x1FF000..0x1FFFFF` `key_mac` are permanently read-only). The microphone always boots `OFF`, resets `OFF` on `*RST`, and is never persisted.

---

## 4a. Audio Capture Commands (`AUDio:CAPture`)

Audio capture streams mic audio over dedicated BLE Notify characteristic **`6E400005-B5A3-F393-E0A9-E50E24DCCA9E`** using `T3A1` binary packets (14 B header + CRC-16/CCITT-FALSE + per-packet self-contained IMA-ADPCM or PCM16 payload). **No raw audio leaves the device unless capture is armed locally on the device (`CFG_AUD` → `REC ARM`) and started.**

| Command | Parameter / Response | Action / Error Codes |
|---|---|---|
| `AUDio:CAPture:MODE <mode>` / `?` | `ONESHOT\|ONE \| STREAM\|STR` (default `ONESHOT`; query returns `ONESHOT`/`STREAM`) | Select capture mode (`-224` invalid, `-221` while capture active) |
| `AUDio:CAPture:FORMat <fmt>` / `?` | `ADPCM \| PCM16\|PCM` (default `ADPCM`; query returns `ADPCM`/`PCM16`) | Select wire codec (`-224` invalid, `-221` while capture active) |
| `AUDio:CAPture:DURation <ms>` / `?` | `500..15000` (default `5000`, capped by `53,248 B` `ONESHOT` RAM ceiling) | Set/query `ONESHOT` capture duration in ms (`-222` out of range, or — when `MODE` is `ONESHOT` — buffer `> 53,248 B` at current rate/codec; re-checked at `STARt`; `-221` while active) |
| `AUDio:CAPture:STARt` | — | Start audio capture; requires `SENS:MIC:STAT ON`, local `REC ARM` active (`CFG_AUD` touch only; auto-disarms on boot, BLE disconnect, `*RST`, or 30 min timeout), `6E400005` CCCD subscribed, `MTU - 3 >= 238`, runtime free heap `>= need + 32 KiB`, and (in `STREAM` mode) rate/codec `<= 14,000 B/s` (`8..24 kHz ADPCM`; `32–48 kHz` and `PCM16` use `ONESHOT`). Errors: `-221` not armed / MIC OFF / CCCD off / MTU too small / stream ceiling / already active, `-222` `ONESHOT` buffer `> 53,248 B` at current rate/codec/duration, `-200` low heap or allocation failure. Shows bright red `REC` badge, fires 150 ms blanked haptic pulse, logs `AUDCAP_STRT`. `STREAM` stops itself after `300 s`. Locks `SENS:MIC:SRAT`/`FFT:SIZE`/`GAIN`/`STAT OFF` and `AUD:CAP:MODE`/`FORM`/`DUR` (`-221`) until `IDLE`; `DCC`, `FFT:WIND`, limits, hysteresis, and dwell stay writable. |
| `AUDio:CAPture:STOP` | — | Stop active capture/transfer cleanly: in `REC`, finishes and sends `END`; in `ONESHOT SENDING`, cuts remaining payload and emits `END\|ABORT` (2 s hard-abort fallback deadline); in `STREAM SENDING`, flushes queued trailer (2 s deadline); logs `AUDCAP_STOP` and returns to `IDLE` |
| `AUDio:CAPture:STATus?` | CSV (10 fields) | `STATE,MODE,CODEC,RATE,ARM,ARM_REM_S,BYTES,SAMPLES,DROPS,XFER_MS` (`STATE` = `IDLE\|REC\|SENDING`) |

---

## 4a2. Mass Memory & Standalone Flash Logger Commands (`MMEMory` & `DATA:LOG`)

`v0.6.0` mounts a zero-heap (`-DLFS_NO_MALLOC`), wear-leveled **`704 KiB` LittleFS (`v2.11.3`) partition** across `0x140000..0x1EFFFF` (`176 × 4,096 B` blocks). At boot, `t3_scpi` mounts the partition automatically; if superblock sectors `0` and `1` (`0x140000..0x141FFF`) are `100%` blank `0xFF`, it auto-formats once and creates `/log` (`FS_FORMAT,0,0` + `FS_MOUNT`). If superblocks contain non-`0xFF` bytes that fail to mount, firmware **never** silently wipes user data — it leaves `MOUNTED=0` and logs `FS_ERR` until an explicit `SYSTem:DIAGnostic ON`-gated `MMEMory:FORMat` is issued.

**Zero-jitter real-time logging:** `t3_sampler` (`100–500 Hz`) performs **zero flash I/O**; it stages compact **`24-byte` little-endian binary records** (`t3_log_rec_t`: `uint64 ts_ms`, `int32 vbus_uv`, `int32 ibus_ua`, `uint32 power_uw`, `int16 temp_deci_c`, `uint8 flags` `[bit0=synced, bit1=ina_valid, bit2=temp_valid, bit3=board not detected, sign of ibus_ua is a guess]`, `uint8 crc8` `[poly 0x07, init 0x00 over bytes 0..22]`) into a `32`-slot RAM ring (`768 B`), while `t3_scpi` flushes asynchronously (every `>= 8` records or `>= 2 s`, even while BLE is disconnected; paused during active `AUDio:CAPture` or `DIAG:AUDio:BENCh`) to `/log/meas.bin` (`84.4 KiB/hr` at default `1 Hz` → `> 8 hours` in `704 KiB`).

| Command | Parameter / Response | Action / Error Codes |
|---|---|---|
| `MMEMory:STATus?` | `MOUNTED=<0\|1>,USED_BLK=<u32>,TOTAL_BLK=176,FREE_B=<u32>,TOTAL_B=720896` | Query LittleFS mount state, allocated blocks, and free/total bytes |
| `MMEMory:CATalog? ["<dir>"]` | `<used_b>,<free_b>[,"<name>,<F\|D>,<size_b>",...]` | Single-line PyVISA-safe directory listing (default `"/log"`, e.g. `MMEM:CAT? "/"` lists `"log,D,0"`; truncates cleanly on a complete entry boundary `< 250` chars). Errors: `-200` unmounted, `-256` directory not found, `-224` invalid path |
| `MMEMory:DATA:HEX? "<path>",<offset>,<len>` | `<read_len>,<eof 0\|1>,<UPPERCASE_HEX>` | Read `1..96` raw bytes from `<path>` starting at `<offset>` (`>= 0`); returns `0,1,` at/past EOF. Errors: `-200` unmounted, `-256` file not found / directory, `-222` `<offset> < 0` or `<len>` outside `1..96`, `-224` invalid path |
| `MMEMory:DELete "<path>"` | — | Delete regular file on LittleFS (`-200` unmounted, `-256` missing, `-221` directory, active log target while `DATA:LOG` / `EVENts` is active, or `/ota/stage.bin` while an OTA package is staged, `-224` invalid path) |
| `MMEMory:FORMat` | — | **Unlock-gated (`SYSTem:DIAGnostic ON`, ID `24`)**; formats `0x140000..0x1EFFFF`, recreates `/log`, mounts cleanly, and logs `FS_FORMAT` (`v1=1`). Errors: `-221` locked (`DIAG_LOCKED,24`), `DATA:LOG` active, or an OTA package staged (end it with `SYSTem:OTA:ABORt`), `-200` flash I/O error |
| `DATA:LOG:INTerval <ms>` / `?` | `100..60000` ms (`MIN\|MAX\|DEF` = `100\|60000\|1000`) | Set/query standalone measurement logging cadence (logs `CFG_LOG_INT` on change; `-222` out of range) |
| `DATA:LOG:MODE <mode>` / `?` | `CIRCular\|CIRC \| STOP` (default `CIRC`; `?` → `CIRC` or `STOP`) | Select full-file behavior at `MAXSize`: `CIRC` renames `/log/meas.bin` → `/log/meas.old` (`LOG_ROTATE`) and continues; `STOP` stops logging (`LOG_STOP`, `v2=1`). Logs `CFG_LOG_MOD` (`-224` invalid) |
| `DATA:LOG:MAXSize <bytes>` / `?` | `16384..655360` B (`MIN\|MAX\|DEF` = `16384\|655360\|524288`) | Set/query `/log/meas.bin` size cap before rotation or stop (logs `CFG_LOG_MAX`; `-222` out of range) |
| `DATA:LOG:EVENts <ON\|OFF\|1\|0>` / `?` | `0 \| 1` (default `0`; resets to `0` on `*RST`) | Mirror firmware event-log entries into `/log/events.csv` (`64 KiB` cap, rotating to `/log/events.old`) via an independent `16`-slot ring without consuming from `SYST:LOG:POP?` or `6E400004` (`-200` unmounted, `-224` invalid) |
| `DATA:LOG:STARt` | — | Start standalone flash measurement logging (`LOG_START`, `v1=interval_ms,v2=mode`); survives BLE disconnect. Errors: `-200` unmounted, `-221` already active or `/log/meas.bin` already at `MAXSize` in `STOP` mode |
| `DATA:LOG:STOP` | — | Stop active logging, flush all staged records to `/log/meas.bin`, and log `LOG_STOP` (`v1=total_recs,v2=0`) |
| `DATA:LOG:CLEar` | — | Remove `/log/meas.bin`, `/log/meas.old`, `/log/events.csv`, and `/log/events.old` (`LOG_CLEAR`, `v1=removed_count`; `-200` unmounted, `-221` while `DATA:LOG` active) |
| `DATA:LOG:STATus?` | `ACTIVE=<0\|1>,INT_MS=<u32>,MODE=<CIRC\|STOP>,RECS=<u32>,BYTES=<u32>,DROPS=<u32>,EVENTS=<0\|1>` | Flush pending staged records and return active `/log/meas.bin` record/byte counts and ring drop counter |
| `DATA:LOG:READ? <start_idx>,<count>` | `<ret_n>,<total_recs>[;<idx>,<ts_ms>,<synced>,<V %.4f>,<A %.4f>,<W %.4f>,<C %.1f>]...` | Read `1..3` CRC-8-verified records from `/log/meas.bin` in a single `< 245`-char line (`9.91E37` for `<C>` on NTC fault; `0,<total_recs>` at/past end). Errors: `-200` unmounted / CRC-8 error, `-222` `<start_idx> < 0` or `<count>` outside `1..3` |
| `TRACe:STATus?` | `<count>,<cap>,<rate_hz>,<span_ms>` | Read-only Release query for the `INA226` Raw Tier-1 circular buffer (`5,000` samples = `10,000 ms` at `500 Hz`, `50,000 ms` at `100 Hz`) |
| `TRACe:DATA? [<start>[,<count>]]` | `<ret_n>,<total>[;<v_mv>,<i_ma>]...` | Read `1..12` oldest-first Raw Tier-1 `(V_mV, I_mA)` samples starting at `<start>` (defaults `0,12`, clamped `< 240 B`; returns `0,<total>` at/past end; `-222` if `<start> < 0` or `<count>` outside `1..12`) |

---

## 4b. Accelerometer Attitude Accuracy & Calibration Limits

The `SC7A20` is an accelerometer-only sensor (**no yaw/heading**; tilt is valid only at rest, outside `MOTION`). Common-mode gain error cancels out of `atan2` ratios, but uncalibrated per-axis zero-g offsets bias absolute tilt as the device tilts away from flat.

On the reference hardware unit, a 6-pose static survey measured per-axis zero-g offsets of **`X_off ≈ +2.5 mg`**, **`Y_off ≈ +31.0 mg`**, **`Z_off ≈ +76.5 mg`** (with `< 0.3%` gain error, `~997.5–999 mg/g`). The resulting expected absolute error on an uncalibrated unit with those offsets is:

| True Angle | Pitch Tilt (`+Y` up): Measured / Error | Roll Tilt (`+X` up): Measured / Error |
|---:|---|---|
| `0°` | `1.6°` (`+1.6°`; total tilt `1.7°`) | `−0.1°` (`−0.1°`; total tilt `1.7°`) |
| `15°` | `15.5°` (`+0.5°`) | `−14.1°` (`+0.9°`; tilt `14.2°`, `−0.8°`) |
| `30°` | `29.4°` (`−0.6°`) | `−28.1°` (`+1.9°`; tilt `28.1°`, `−1.9°`) |
| `45°` | `43.3°` (`−1.7°`) | `−42.2°` (`+2.8°`; tilt `42.2°`, `−2.8°`) |
| `60°` | `57.3°` (`−2.7°`) | `−56.4°` (`+3.6°`; tilt `56.4°`, `−3.6°`) |
| `90°` | `85.8°` (`−4.2°`) | `−85.6°` (`+4.4°`; tilt `85.6°`, `−4.4°`) |

- **Relative measurements (`SENSe:ORIentation:ZERO` / `ZERO` button):** Capturing a volatile tare (`REL1`) nulls the local offset near the tared attitude and computes exact spherical relative tilt via `atan2(|g × g0|, g · g0)`. `MEASure:ORIentation?` reports relative angles while `REL1` and absolute angles while `REL0`.
- **Absolute 6-position calibration (`SENSe:ACCel:CALibration` + `CALibration:STORe`):** Per-axis offsets (`-250..+250 mg`) and gains (`0.850..1.150`) are applied via `t3_att_apply_cal()` before attitude, auto-rotation, and `MEASure:VIBration:ACCel?`. `SENSe:ACCel:CALibration` updates active RAM (surviving `*RST`), and **`CALibration:STORe` (`v0.6.0+`) persists the coefficients directly to the meter's on-device `T3C1` flash (`0x1F0000..0x1F1FFF` + `0x1FE000` survival vault)** so calibration is auto-loaded at boot without requiring `[imu_cal]` in `/etc/t3-ble-gateway.conf`.

---

## 4c. Event-Log Tag Reference

Events emitted over `SYSTem:LOG:POP?` and BLE Notify `6E400004` use the CSV format:

```text
<ts_ms>,<synced>,<sev 0..7>,<SYS|PWR|VIB|MIC>,<tag>,<v1>,<v2>
```

Tags are at most 11 characters. All 68 tags in firmware:

| Tag | Src | Sev | `v1` | `v2` |
|---|---:|---:|---|---|
| `BOOT` | `SYS` | `6` | `0` | `0` |
| `OEM_CAL` | `SYS` | `6` | raw OEM `v_offset` (µV, logged only) | raw OEM `i_zero` (µA, logged only) |
| `BLE_CONN` | `SYS` | `6` | BLE connection handle | `0` |
| `BLE_DISC` | `SYS` | `5` | `0` | `0` |
| `TIME_SYNC` | `SYS` | `6` | `0` | `0` |
| `ACC_RESET` | `PWR` | `6` | `0` | `0` |
| `CURR_ZERO` | `PWR` | `5` | offset (µA) | `0` |
| `CFG_I_DB` | `SYS` | `6` | dead-band (µA, logged on change) | `0` (SCPI/`*RST`) |
| `CFG_AVG` | `SYS` | `6` | INA226 AVG (`1..128`) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_AVG_CT` | `SYS` | `6` | `VBUSCT` (µs) | `VSHCT` (µs) |
| `CFG_SAMP_RT` | `SYS` | `6` | sampler rate (Hz) | `0` (SCPI/`*RST`) |
| `SAMP_TMR_ERR` | `SYS` | `3` | requested period (ms) | `0` (`usr_timer_add` failed; reverted to `100 Hz`) |
| `VIB_START` | `VIB` | `5` | RMS (mg) | peak (mg) |
| `VIB_SHOCK` | `VIB` | `4` | peak (mg) | RMS (mg) |
| `VIB_STOP` | `VIB` | `6` | max RMS (mg) | duration (ms) |
| `VIB_OVRN` | `VIB` | `4` | overrun count | FIFO samples |
| `VIB_HW_ERR` | `VIB` | `3` | wanted | actual (`-3` 500 ms busy tmo, `-4` cancelled while busy, `-5` late fail, `-6` pickup tmo) |
| `MIC_LOW` | `MIC` | `6` | level (dBrel) | crossed bound |
| `MIC_MID` | `MIC` | `5` | level (dBrel) | crossed bound |
| `MIC_HIGH` | `MIC` | `4` | level (dBrel) | crossed bound |
| `MIC_HW_ERR` | `MIC` | `3` | wanted | actual (`-2` rate restart fail, `-3` 500 ms busy tmo, `-4` cancelled while busy, `-5` late fail, `-6` pickup tmo) |
| `CFG_VIB_EN` | `SYS` | `6` | confirmed `0\|1` | `0` SCPI/`*RST` \| `1` UI (`+128` on late completion after caller timeout) |
| `CFG_VIB_RNG` | `SYS` | `6` | confirmed range (g) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_VIB_THR` | `SYS` | `6` | confirmed THR (mg) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_EN` | `SYS` | `6` | confirmed `0\|1` | `0` SCPI/`*RST` \| `1` UI (`+128` on late completion after caller timeout; applies to all `CFG_VIB_*`/`CFG_MIC_*` handoff tags) |
| `CFG_MIC_GN` | `SYS` | `6` | confirmed gain (`0..5`) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_SR` | `SYS` | `6` | confirmed rate (Hz) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_DC` | `SYS` | `6` | confirmed DCC (`0..15`) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_FS` | `SYS` | `6` | confirmed FFT size | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_FW` | `SYS` | `6` | `0`=RECT, `1`=HANN | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_LO` | `SYS` | `6` | confirmed LOW (dBrel) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_HI` | `SYS` | `6` | confirmed HIGH (dBrel) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_HY` | `SYS` | `6` | confirmed HYST (dBrel) | `0` SCPI/`*RST` \| `1` UI |
| `CFG_MIC_DW` | `SYS` | `6` | confirmed DWELL (ms) | `0` SCPI/`*RST` \| `1` UI |
| `POPUP_SHOW` | `SYS` | `6` | `seconds` | `vib_ms` |
| `POPUP_GO` | `SYS` | `6` | `vib_ms` | `0` |
| `POPUP_ACK` | `SYS` | `6` | `0` | `0` |
| `POPUP_CLR` | `SYS` | `6` | `0`=`CLEar`, `1`=`*RST` | `0` |
| `REC_ARM` | `SYS` | `5` | `1` | `0` (tap) |
| `REC_DISARM` | `SYS` | `5` | `0` | `0`=tap, `1`=BLE disc, `2`=`*RST`, `3`=expiry |
| `AUDCAP_STRT` | `SYS` | `5` | sample rate (Hz) | `0`=ONESHOT, `1`=STREAM |
| `AUDCAP_STOP` | `SYS` | `5` | samples done | transfer ms, or `-1` on BLE disconnect |
| `RST_CAP_ERR` | `SYS` | `3` | `1` | `0` |
| `RST_MIC_ERR` | `SYS` | `3` | error code | step `1..5` |
| `DIAG_MODE` | `SYS` | `5` | `0`=locked, `1`=unlocked | `0`=SCPI, `1`=`*RST` |
| `DIAG_LOCKED` | `SYS` | `4` | blocked command ID (`1..24`) | `0` |
| `CFG_DBG_LVL` | `SYS` | `6` | debug level (`0..3`) | `0`=SCPI, `1`=`*RST` |
| `CFG_IMU_CAL` | `SYS` | `6` | `1`=set, `0`=clear | `0` |
| `CFG_RIP_CAL` | `SYS` | `6` | `1`=set, `0`=clear | `0` |
| `NVCAL_LOAD` | `SYS` | `6` | loaded `seq` | loaded `valid_mask` |
| `NVCAL_SAVE` | `SYS` | `6` | saved `seq` | saved `valid_mask` |
| `NVCAL_ERR` | `SYS` | `3` | error code | `0`=load, `1`=store |
| `BOARD_UNK` | `SYS` | `4` | `0` | `0` (no barometer confirmed, `REVerse:AUTO` fell back to normal) |
| `BOARD_LATE` | `SYS` | `5` | `1`=`BMP280`, `2`=`ENS220` | retry count (board detected after boot) |
| `FS_MOUNT` | `SYS` | `6` | allocated blocks (`USED_BLK`) | total blocks (`176`) |
| `FS_FORMAT` | `SYS` | `5` | `0`=blank-flash auto-boot, `1`=`MMEM:FORM` | `0` |
| `FS_ERR` | `SYS` | `3` | LittleFS / I/O error code | step (`0`=mount, `1`=format, `2`=rotate, `3..4`=meas, `5`=events, `6`=CRC-8) |
| `LOG_START` | `SYS` | `5` | interval (ms) | `0`=CIRC, `1`=STOP |
| `LOG_STOP` | `SYS` | `5` | records in `/log/meas.bin` | `0`=`STOP`, `1`=`STOP`-mode full, `2`=`*RST` |
| `LOG_ROTATE` | `SYS` | `5` | session rotation count | rotated file bytes |
| `LOG_CLEAR` | `SYS` | `6` | removed file count (`0..4`) | `0` |
| `CFG_LOG_INT` | `SYS` | `6` | interval (ms) | `0`=SCPI |
| `CFG_LOG_MOD` | `SYS` | `6` | `0`=CIRC, `1`=STOP | `0`=SCPI |
| `CFG_LOG_MAX` | `SYS` | `6` | max `/log/meas.bin` bytes | `0`=SCPI |
| `CFG_LOG_EVT` | `SYS` | `6` | `0`=OFF, `1`=ON | `0`=SCPI, `1`=`*RST` |
| `CFG_HOME` | `SYS` | `6` | `0`=MINMAX, `1`=HERO, `2`=BIG | `0`=SCPI, `1`=UI |
| `CFG_THEME` | `SYS` | `6` | theme number `0..5` | `0`=SCPI, `1`=UI |
| `CFG_FONT` | `SYS` | `6` | `0`=PIXEL, `1`=SMOOTH | `0`=SCPI, `1`=UI |
| `CFG_UNITS` | `SYS` | `6` | `0`=hidden, `1`=shown | `0`=SCPI, `1`=UI |
| `CFG_UI_ERR` | `SYS` | `4` | `-1` = display settings could not be saved | failed tries: `1` = will retry, `5` = gave up until the next change |
| `USB_HID_ADV` | `SYS` | `5` | `0`=boot, `1`=live attach | `0` (`usb_otg_online(0) == SLAVE_MODE`) |
| `REM_LOCK` | `SYS` | `5` | `1`=locked, `0`=unlocked | `0`=SCPI, `1`=`*RST`, `2`=local 3 s hold, `3`=BLE disc |
| `DIAG_BURST` | `SYS` | `7` | `i` | `n` |
| `EVLOG_DROP` | `SYS` | `4` | dropped count | `0` |

---

## 5. Diagnostics Commands (Unified Build — Read-Only Always-On, Disruptive Runtime-Locked)

All `DIAG:*` commands and `PAGE_DIAG` are compiled into the single unified `0.5.3-scpi` firmware:
- **8 read-only queries** (`Read-only` below) and **`PAGE_DIAG`** are always available with zero unlock required.
- **24 disruptive commands** (`23` `DIAG:*` marked `Unlock` below plus `MMEMory:FORMat` as ID `24` in §4a2) boot **locked**, returning **`-221,"Settings conflict"`** and logging a `WARN` `DIAG_LOCKED` event (`v1 = cmd_id 1..24`). Send **`SYSTem:DIAGnostic ON`** to unlock at runtime, and **`SYSTem:DIAGnostic OFF`** (or `*RST`) to re-lock. Unlocking logs `DIAG_MODE`, displays a C2-isolated 3-second advisory popup (never clobbers an active `DISPlay:TEXT` operator popup or touches `ACK`), and illuminates a persistent amber **`DG`** pill in the top bar. Re-locking (`SYSTem:DIAGnostic OFF`) and `*RST` automatically abort active I²C stress, audio throughput bench, and wake probes, and restore persistent DIAG side effects: backlight (`DIAG:MIC:BL` → `100%`), mic `0 dB` bypass (`DIAG:MIC:PREG` → `0`), I²C backends (`DIAG:I2C:MODE` → `BUS0=SOFT,100`, `BUS1=HW0,400`), and temporary rotation (`DIAG:ROTate` → configured `DISPlay:ROTation`).
- **Soak test reset procedure:** To reset I²C statistics and `LMAX` before a soak test, run `SYST:DIAG ON` → `DIAG:I2C:STAT:RES` → `SYST:DIAG OFF` (always re-lock in a `finally:` block) → `SENS:ACC:RES` immediately before `t = 0`.

| Command | Gate | Parameter / Response | Action |
|---|---|---|---|
| `DIAG:TOUCh:TAP <x>,<y>` | Unlock (`1`) | `0..239, 0..239` | Inject logical touch tap into UI input queue (`-200` when queue is full) |
| `DIAG:TOUCh:SWIPe <x1>,<y1>,<x2>,<y2>` | Unlock (`2`) | `0..239` × 4 | Inject logical swipe gesture (`-200` when queue is full) |
| `DIAG:KEY <L\|R>` | Unlock (`3`) | `L` or `R` (`LR` permanently blocked; `-224` otherwise) | Inject single physical button event (cannot trigger UBOOT; `-200` when queue is full). `R` opens the `ZERO CURRENT?` dialog on most pages but cannot confirm it, because an injected key or tap has no duration and the dialog needs a `1 s` hold; `L` cancels it. To zero, use `SENSe:CURRent:ZERO` |
| `DIAG:UI:PAGE <name>` | Unlock (`4`) | `HOME`, `MENU`, `GRAPHS`, `VIBMENU`, `GRAPH_VI`, `GRAPH_VP`, `GRAPH_IP`, `GRAPH_USB`, `GRAPH_RIPP`, `GRAPH_VIB`, `ATT`, `GRAPH_MIC`, `SPEC`, `CFG_VIB`, `CFG_MIC`, `CFG_AUD`, `CFG_DISP`, `BARO`, `ABOUT`, `HELP`, `HELP_TOPIC`, `SETTINGS`, `DIAG` (case-insensitive; `-224` unknown or full queue) | Jump directly to UI page |
| `DIAG:UI:STATe?` | Read-only | `PAGE=...,ROT=...,TWIN=...,DRAW=...,UP=...,LMAX=...,SPEC=<mode>/<cnt>,FRM=<last>/<max>,TAP=<last>/<max>,ARM=<0\|1>,LOCK=<0\|1>,FMIN=...,TMIN=...,HOME=<0..2>,HOLD=<0\|1>,CUR=<0..239>` | Query live UI state, SPEC/frame/tap timings (`last`/`min`/`max` µs; `FMIN`/`TMIN` = `0` until first sample, reset on page change / `SENS:ACC:RES` / `*RST`), arm state, effective lockout state, max sampler loop ms, active `HOME` layout (`2`=BIG, `1`=HERO, `0`=MINMAX), and graph `HOLD`/cursor state |
| `DIAG:ROTate <mode>` / `?` | Unlock (`5`) / Read-only `?` | `AUTO \| 0 \| 90 \| 180 \| 270` | Force or query screen rotation |
| `DIAG:I2C:SCAN? <BUS0\|BUS1>` | Unlock (`6`) | `<DRV>,<KHZ>kHz,DEVS=...` (`DEVS=` is `;`-separated `0xAA:<NAME>`, or `NONE`; `-224` bad bus) | Scan active I²C addresses on `BUS0` or `BUS1` |
| `DIAG:I2C:MODE <BUS>,<DRV>,<KHZ>` / `? <BUS>` | Unlock (`7`) / Read-only `?` | `BUS0\|BUS1`, `SOFT\|HW0\|HWP11` (`HWP11` BUS1 only), `100\|400`; query → `<DRV>,<KHZ>` | Set/query I²C driver and clock (`-224` invalid bus/driver, `-222` invalid kHz, `-221` while stress active or locked) |
| `DIAG:I2C:STRess <BUS>,<COUNT>` | Unlock (`8`) | `1..50000` | Start 3 ms time-bounded I²C stress run (`-224` invalid bus, `-222` count out of range, `-221` if running or locked) |
| `DIAG:I2C:STRess:ABORt` | Unlock (`9`) | — | Abort active I²C stress run cleanly |
| `DIAG:I2C:STATs? <BUS0\|BUS1>` | Read-only | `STATE=...,DRV=...,KHZ=...,DONE=<n>/<target>,OK=...,NACK=...,TMO=...,LOCK=...,MISM=...,REC=...,ELAPSED_MS=...,AVG_US=...,MAX_US=...,INA_AVG_US=...,THRU_KHZ=...,CLK_REINIT=...,BUSOFF=...` | Query I²C stress/bus counters, elapsed/avg/max timing, throughput, and stuck-bus backoff count |
| `DIAG:I2C:STATs:RESet [<BUS>]` | Unlock (`10`) | Optional `BUS0` / `BUS1` | Reset I²C counters for one or both buses (`-221` while running or locked) |
| `DIAG:MEMory?` | Read-only | `BSS=...,DATA=...,DCODE=...,HEAP_TOT=...,HEAP_USED=...,HEAP_FREE=...,MIN_SAMPLED=...,SAMPLER=...,UI=...,BLE=...,SCPI=...,EVLOG=...,STACKS=...` | Linker section sizes, live `ram0` heap, and per-component static RAM breakdown |
| `DIAG:LOG:BURSt <n>` | Unlock (`11`) | `1..128` (`-222` out of range) | Push `n` synthetic `SYS,DIAG_BURST` events (`sev 7` DEBUG, `v1=i`, `v2=n`) to exercise 64-slot ring overflow and `EVLOG_DROP` synthesis |
| `DIAG:VIB:HOLD <ms>` | Unlock (`12`) | `10..500` (`-222` out of range) | Pause `t3_sampler` once to force a genuine `SC7A20` 32-sample FIFO overrun (`VIB_OVRN`) |
| `DIAG:VIB:MOTOR <ms>,<blank>` | Unlock (`13`) | `20..500`, `0 \| 1` | Buzz onboard haptic motor with blanking on (`1`) or off (`0`; `-222` out of range) |
| `DIAG:MIC:REGS?` | Read-only | `ADA_CON0=0x...,ADA_CON1=0x...,ADC_CON1=0x...,PGA=...,BIT24=...,DCC=...` | Read BR35 audio ADC analog gain, 24-bit flag & DCC registers |
| `DIAG:MIC:PREG <0\|1>` | Unlock (`14`) | `0 \| 1` (`-222` otherwise) | Call `audio_adc_mic_0dB_en()` directly for silicon register verification |
| `DIAG:MIC:WAKE <ON\|OFF\|1\|0>` | Unlock (`15`) | `ON \| OFF \| 1 \| 0` | Toggle `t3_audio` IRQ wake-latency probe |
| `DIAG:MIC:BENCh?` | Unlock (`16`) | `SYS=...,FFT_US=...,ISR=...,SR_US=...,WAKE=...,STK=...,HWM=<hwm>/<ovrn>,TRC=...` | Run 64/128/256/512 FFT benchmark + ISR/wake/painted-stack/capture-ring HWM & overrun stats |
| `DIAG:DCAChe:FILL?` / `DIAG:DCAChe:CHECk?` | Unlock (`17` / `18`) | `ADDR=0x...,LEN=8192` / `OK,ADDR=0x...,LEN=8192,BAD=0` or `FAIL,...` | Fill/verify 8,192 B `.dcache_bss` audio pool SRAM pattern integrity (**MIC must be OFF and capture IDLE; `-221` otherwise**) |
| `DIAG:MIC:BL <0..100>` | Unlock (`19`) | `0..100` (`-222` out of range) | Set LCD backlight PWM duty percent for acoustic coupling diagnostics |
| `DIAG:AUDio:BENCh <len>,<ms>` / `?` | Unlock (`20`) / Read-only `?` | `20..500`, `500..30000`; query → `ACT=..,MTU=..,LEN=..,PKTS=..,BYTES=..,MS=..,KBPS=<x.y>,FULL=..` | Run/query `6E400005` notify throughput benchmark (`-222` out of range, `-221` locked / disconnected / CCCD off / `len > MTU-3`) |
| `DIAG:AUDio:DROP` | Unlock (`21`) | — | Inject one forced capture drop to verify `T3A1` `DROPPED_BEFORE` recovery |
| `DIAG:AUDio:EXPIre` | Unlock (`22`) | — | Expire `REC ARM` immediately (logs `REC_DISARM` `v2=3` when armed) to verify mid-capture `END\|ABORT` trailer |
| `DIAG:LCD:INFO?` | Read-only | `DPI=0x...,RE=...,FRM=<last>/<max>,FB=...,FMIN=...` | Pure read-only inspection of BR35 `DPI_CON` register, clock re-apply count, last/max/min frame time (µs), and last tile feedback (µs); draws zero pixels |
| `DIAG:LCD:BENCh?` | Unlock (`23`) | `DPI=0x...,AREA=...,KICK=...,DMA=<med>,SEM=<med>,OLD=...,RE=...,FB=...,DMIN=...,DMAX=...,SMIN=...,SMAX=...` | Benchmark 5-strip `DMA` & `SEM` (`min`/`med`/`max` µs) + 1-strip `OLD` `240×24` LCD transfers directly on the panel |

---

## 6. Quick Python / PyVISA Examples

### Raw TCP Socket (stdlib only)
```python
import socket
with socket.create_connection(("<pi-host>", 5026), timeout=5) as s:
    s.sendall(b"*IDN?\n")
    print(s.recv(256).decode().strip())
```

### PyVISA (`pyvisa` + `pyvisa-py`)
```python
import pyvisa
rm = pyvisa.ResourceManager("@py")
t3 = rm.open_resource("TCPIP::<pi-host>::5026::SOCKET",
                      read_termination="\n", write_termination="\n", timeout=5000)
print(t3.query("*IDN?"))
print(t3.query("FETCh?"))
t3.close()
```
