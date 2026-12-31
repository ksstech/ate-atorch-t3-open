# On-Device UI User Guide — ATORCH T3 Open Firmware (`v0.5.3`)

This guide describes every on-device screen, touch gesture, footer bar, and physical button action on the **ATORCH T3** (`240×240` IPS touch display).

---

## 1. Controls, Gestures & Screen Rotation

### Physical Buttons
| Button | Action |
|---|---|
| **Left button (`PA11`)** | Cycle to the next screen (`HOME → V+I → V+P → I+P → USB/TEMP → RIPPLE → VIB → ATT → MIC → SPEC → BARO → ABOUT → DIAG`) |
| **Right button (`PB07`)** | Context zero: **BARO** = zero relative altitude (QNH); **ATT** = toggle orientation tare (`ZERO` / clear `REL`); **`HELP` topic** = scroll down; **all other pages** = current zero, after confirmation ([below](#current-zero-confirmation)) |
| **Both buttons together** | **Reboot into `BR35UBOOT1.00` bootloader** (`t3_bsp_enter_uboot()`). The display stops updating until flashed or power-cycled. |

### Current Zero Confirmation
`ZERO` on `HOME`, `ZERO I` in `SETTINGS`, and the right button open a `ZERO CURRENT?` dialog. Remove the load first, otherwise its current becomes the new zero.

| Choice | Touch | Button |
|---|---|---|
| **Zero** | Hold `ZERO` (right half of the dialog) for `1 s` | Hold the right button for `1 s` |
| **Cancel** | `CANCEL` (left half), a tap anywhere else, or a swipe | Left button |

- The `ZERO` button fills up while you hold. Current is zeroed when it is full; you do not have to let go first. Releasing early or sliding off the button starts over and leaves the dialog open.
- The press that opened the dialog does not count, even if you keep holding it. Release and press again.
- The dialog closes without zeroing `10 s` after the last input, or when a `DISPlay:TEXT` popup, a touch lock, or a page change arrives. It does not open while a popup or a touch lock is active.
- `LEFT KEY` and `RIGHT KEY` in the dialog mean the same two buttons as in the table above, also when the screen is rotated.
- `SENSe:CURRent:ZERO` over SCPI still zeroes immediately, without the dialog.

### Touch Gestures
- **Horizontal swipe left / right (`> 40 px`):** Cycle forward / backward through the screen ring.
- **Footer bar (`y >= 214`, 3 equal zones):** Context-sensitive actions listed under each screen below.
- **Top bar:** Shows page title, orientation-aware **4-way current-flow arrow** (green = forward `Bottom USB-C IN → Top USB-C OUT`, amber = reverse, grey `|` = dead-band zero), amber **`DG`** pill when runtime diagnostics are unlocked (`SYSTem:DIAGnostic ON`), **red padlock** when local touch/buttons are locked (`SYSTem:LOCK ON` or active remote bench/capture operation; blinks on blocked input), red **`REC`** badge during audio capture, and **`BLE:RDY`** / **`BLE:ADV`** / **`BLE:CON`** status.
- **Auto-rotation (`0° / 90° / 180° / 270°`):** Controlled by `SC7A20` gravity (`SETTINGS` → `ROTATION` or `DISPlay:ROTation`). Touch coordinates remap automatically. On **`PAGE_ATT`**, auto-rotation locks while viewing and restores on exit.

---

## 2. `HOME` — Live Meter (Selectable `HERO`, `MINMAX` & `BIG` Layouts)

![HOME screen](images/ui/home.jpg)

Tap anywhere in the `HOME` card area (`y = 22..213`) or send `DISPlay:HOME[:LAYout] <HERO|MINMax|BIG>` to choose the live meter layout. A tap steps `HERO` → `MINMAX` → `BIG`; `SETTINGS` → `DISPLAY` → `HOME LAYOUT` does the same. The choice survives `*RST` and power cycles:

- **`HERO` layout (default, `HOME=1`):**
  - Three `36 px` color-coded rows (**Yellow** voltage `V`, **Cyan** signed current `A` where `+` = Bottom IN → Top OUT, **Green** power `W`; small unit letters unless `HOME UNITS` is off):
    - **Left:** Giant `4×4` (`20×28 px`) **6-character extra-decimal `NOW` readout** (`0.1 mV / 0.1 mA / 0.1 mW` resolution below `10`, e.g. `5.0032`, `0.5124`, `-0.512`).
    - **Right:** Stacked `2×2` (`10×14 px`) dimmed **6-character session `MAX`** (top) and **`MIN`** (bottom).
- **`MINMAX` layout (`HOME=0`):**
  - Three `28 px` 3-column `MIN | NOW | MAX` cards in tall condensed `2×3` (`10×21 px`) 5-character digits with `V` / `A` / `W` unit letters on the right (unless `HOME UNITS` is off).
- **`BIG` layout (`HOME=2`):**
  - Only voltage, current and power, in 6-character digits `56 px` high across the whole screen. The digits are wider when `HOME UNITS` is off. Session min/max, `Ah`/`Wh`, time and the other rows are not shown.

![HOME layouts HERO, MINMAX and BIG with unit letters on and off](images/ui/home_layouts.png)

*(Pictures drawn on a PC by the firmware's UI code, `make -C tests/host test-ui`.)*

- **Settle gate:** Session `MIN`/`MAX` wait `>= 3` INA226 samples and `>= max(300, 3 * conv_ms)` ms after boot or `AVG`/`CTIMe` change so rail transients do not latch.
- **Lower telemetry rows (`2×` `10×14 px` digits, `HERO` and `MINMAX` only):**
  - Accumulated charge & energy (`Ah` left, `Wh` right)
  - Continuous session timer (`HhMMmSS`, e.g. `0h05m09`, `26h03m04`, no leading zero on hours, runs regardless of load) + right-aligned barometric pressure (`HPA`, or `--HPA` if absent)
  - USB data lines & NTC temperature (`D+x.xx D-x.xx xx.xC`, `--C` on open/short thermistor)
- **Footer:** `MENU` | `GRAPH` (`V+I`) | `ZERO` (shunt offset zero, after [confirmation](#current-zero-confirmation))

---

## 3. `MENU` — 2×3 Tile Menu

![MENU screen](images/ui/menu.jpg)

Tapping any tile briefly flashes **that tile inverted** (accent background, dark text) before opening the target page:

| Tile | Accent | Opens |
|---|---|---|
| **`GRAPHS`** (`V I P USB RIPP`) | Green | `GRAPHS` 2×3 sub-menu |
| **`VIB/IMU`** (`GRAPH LVL ATT`) | Amber | `VIB/IMU` 2×2 sub-menu |
| **`MIC`** (`DB GAIN ZONES`) | Cyan | `MIC` level & zone graph |
| **`SPECTRUM`** (`FFT WATERFALL`) | Coral | `SPEC` 64-band FFT + thermal waterfall |
| **`BARO`** (`HPA ALT QNH`) | Light blue | `BARO` pressure & altimeter |
| **`SETTINGS`** (`THEME ROT AVG`) | Pink | `SETTINGS` screen |

- **Footer:** `HOME` | `ABOUT` | `NEXT`

---

## 4. `GRAPHS` Sub-Menu & Oscilloscope Pages

![GRAPHS sub-menu](images/ui/graphs.jpg) ![V+I live graph](images/ui/graph_vi.jpg)

| Tile | Opens | Plot Contents |
|---|---|---|
| **`V + I`** | `GRAPH_VI` | Dual-trace bus voltage + current |
| **`V + P`** | `GRAPH_VP` | Dual-trace bus voltage + power |
| **`I + P`** | `GRAPH_IP` | Dual-trace current + power |
| **`USB/TEMP`** | `GRAPH_USB` | USB `D+`, `D-`, and NTC temperature |
| **`RIPPLE`** | `GRAPH_RIPP` | 256-sample GPADC ripple waveform + zero-crossing Hz estimate |
| **`BACK`** *(dark, no accent bar)* | `MENU` | Return to main `MENU` |

### Graph Controls
- **Full-width `240`-column min/max envelope canvas (`y = 22..181`):** Every valid `INA226` sample (`10..500 Hz`) is fed into a `5,000`-sample Raw Tier-1 ring (`10 s` at `500 Hz`, `50 s` at `100 Hz`) plus cascading `30/60/240 s` min/max envelope tiers (`z-comp/graphing`), preserving single-sample spikes across every zoom level.
- **Time-window `<` / `>` zones (`y = 182..215`, left/right edges of stats panel):** In `LIVE` mode, steps between **`1 s`**, **`6 s`**, **`12 s`**, **`30 s`** *(default)*, **`60 s`**, and **`4 m` (`240 s`)** on all time-series graphs (`V+I`, `V+P`, `I+P`, `USB/TEMP`, `VIB`, `MIC`; not `RIPPLE`/`SPEC`) with round vertical grid divisions (`4` divs on `1 s`/`4 m`, `6` divs on `6/12/30/60 s`).
- **Zero-copy `HOLD` & touch cursor:**
  - Tap the **center stats panel (`x = 48..191, y = 182..215`)** or the **top-bar window badge (`H:30S` amber in `HOLD`)** to toggle `HOLD ↔ LIVE` without dropping background sampling.
  - While in `HOLD`: tap anywhere on the plot canvas (`x = 0..239, y = 22..181`) to place the vertical cursor line and read exact time offset (`-12.5S`, `-250MS`) + channel values; tap amber `<` / `>` to step the cursor `±4 px`; tap center stats panel or badge to resume `LIVE`. Switching pages or running `RESET STATS` / `*RST` exits `HOLD` automatically.
- **Plot canvas tap in `LIVE` (`V+I`, `V+P`, `I+P`):** Quick-cycles `V+I → V+P → I+P → V+I`.
- **Footer:** `MENU` | `PREV` | `NEXT` (on `GRAPHS` sub-menu: `MENU` | `HOME` | `NEXT`).

---

## 5. `VIB/IMU` Sub-Menu, Vibration & Attitude (`ATT` 2D / 3D)

![VIB/IMU sub-menu](images/ui/vibmenu.jpg) ![ATT 2D Spirit-Level](images/ui/att_2d.jpg) ![ATT 3D Wireframe](images/ui/att_3d.jpg)

| Tile | Opens | Description |
|---|---|---|
| **`VIB`** (`400HZ GRAPH`) | `GRAPH_VIB` | 400 Hz `SC7A20` hardware-FIFO RMS/peak rattle graph with threshold line (`<`/`>` time windows; footer `MENU \| CFG \| NEXT`) |
| **`VIB SET`** (`RANGE, THR`) | `CFG_VIB` | On-device enable/disable, full-scale range (`2/4/8/16 g`), and RMS threshold (`mg`) |
| **`LEVEL`** (`2D, TILT`) | `ATT` (2D) | 2D spirit-level with `15/30/45/60/75°` ring cross-markers, `IN`/`OUT` port labels, low-side pip (green `< 1.0°`, hollow in `MOTION`), live framed tilt tag (flips inward near rim), right-column `PITCH`/`ROLL`/`TILT`, `X/Y/Z` mg bars, and `|G|` |
| **`ATTITUDE`** (`3D VIEW`) | `ATT` (3D) | Orthographically projected 3D wireframe with filled front face, green `IN` edge, dashed horizon ring, gravity vector `G`, and `X/Y/Z` triad (`ACCEL ONLY · NO YAW`) |

### `ATT` Controls (`ZERO` & `REL`)
- **Footer:** `MENU` | `ZERO` | `3D` *(or `2D`)*
- **Tap `ZERO`:** Toggles volatile relative tare (`REL1` badge). Captures current filtered attitude as `0.0°` reference and displays relative angles.
- **Long-press `ZERO` (`>= 600 ms`):** Immediately clears tare (`REL0`) without firing a release tap.
- **Rotation lock:** Auto-rotation is locked while on `ATT` and restored automatically when you leave the page.

---

## 6. `MIC`, `SPECTRUM` (`SPEC`) & Audio Config (`CFG_AUD` / `REC ARM`)

![SPEC FFT and waterfall](images/ui/spec.jpg)

- **`MIC` (`GRAPH_MIC`):** Live uncalibrated digital acoustic level (`dBrel`) with `LOW` / `HIGH` zone threshold lines and `<`/`>` time-window selector. Footer: `MENU` | `SPEC` | `CFG` (`CFG_MIC`).
- **`SPECTRUM` (`SPEC`):** Live 64-band thermal FFT spectrum with white peak-hold caps + `64×45` thermal waterfall (`PK:<Hz>`, sample rate, FFT size, window).
  - **Tap plot canvas:** Toggles between **Split (spectrum + waterfall)** and **Full-Height 64-band spectrum**.
  - **Footer:** `MENU` | `CFG` (`CFG_AUD`) | `NEXT`.
- **`CFG_AUD` (`REC ARM` physical privacy gate):**
  ```text
  ┌──────────────────────────┐
  │ AUD CFG         BLE:RDY  │
  │ [ REC ARM: DISARMED    ] │  <-- Tap to arm/disarm locally (30 min auto-disarm)
  │ [ - ] SAMPLE RATE  16000 │
  │ [ - ] FFT N(-) WIN(+) [+]│  <-- 256 / HANN
  │ [ - ] DC BLOCKER  DCC 8  │
  │ [ CAPTURE STATUS: IDLE ] │  <-- IDLE / REC / XFER + MIC:ON|OFF
  │  SPEC   |  MIC   |  MENU │
  └──────────────────────────┘
  ```
  - No raw audio can leave the T3 until you physically tap **`REC ARM`** on `CFG_AUD`. Arm state is RAM-only and auto-disarms on boot, BLE disconnect, `*RST`, or after 30 minutes.

---

## 7. `BARO`, `CFG_VIB`, `CFG_MIC`, `SETTINGS` & `ABOUT`

### `BARO` (Barometer / Altimeter)
```text
┌──────────────────────────┐
│ BARO            BLE:RDY  │
│  PRESSURE (HPA)  1013.25 │
│  ALTITUDE (M)      +0.0  │
│  CHIP: ENS220 QNH:1013.25│
│  BARO T:24.50C NTC:24.1C │
│  MENU   |  ZERO  |  NEXT │  <-- ZERO sets QNH = current pressure (0.0 m)
└──────────────────────────┘
```

### `CFG_VIB` & `CFG_MIC`
```text
┌──────────────────────────┐    ┌──────────────────────────┐
│ VIB CFG         BLE:RDY  │    │ MIC CFG         BLE:RDY  │
│ [ VIB SENTINEL: ON/OFF ] │    │ [ MIC SENTINEL: ON/OFF ] │
│ [ - ] IMU FULL SCALE [+] │    │ [ - ] MIC GAIN (0..5)[+] │
│ [ - ] ALERT TRIG (>MG)[+]│    │ [ - ] LOW TRIG (<DB) [+] │
│ [ LIVE STATUS: RMS/PK  ] │    │ [ - ] HIGH TRIG (>DB)[+] │
│                          │    │ [ - ] HYST(-) DWELL(+)[+]│
│  GRAPH  |  MENU  |  MIC  │    │  GRAPH  |  AUD  |  VIB   │
└──────────────────────────┘    └──────────────────────────┘
```
All changes write through the same validated path as SCPI and emit `CFG_*` audit events (`v2=1`).

### `CFG_DISP` — Colour Theme & `HOME` Style (`SETTINGS` → `DISPLAY`)

![SETTINGS page and the DISPLAY page behind it](images/ui/display_settings.png)

- **`COLOR THEME`:** `[-]` / `[+]` steps through 7 themes: `CLASSIC` (default), `BLACK` (pure `#000000` background/cards/graphs with crisp slate borders), `DARK`, `LIGHT`, `AMBER`, `GREEN`, and `VIOLET`. The bottom row shows the `V` / `A` / `W` colours of the theme. Alerts stay red in every theme; the `SPEC` waterfall keeps its own colours.
- **`HOME LAYOUT`:** tap to step through `HERO` (default), `MINMAX`, and `BIG`.
- **`HOME UNITS`:** tap to show (default) or hide the `V` / `A` / `W` letters on `HOME`.
- All three choices are saved to `/cfg/ui.bin` about one second after the last change and survive `*RST` and power cycles. If saving fails, it is retried after 5 s, 30 s, 2 min and 10 min, then again after the next change; the event log shows `CFG_UI_ERR`. SCPI: `DISPlay:THEMe`, `DISPlay:HOME`, `DISPlay:UNITs`. All UI text renders in the built-in anti-aliased Azeret Mono SemiBold font (`OFL-1.1`, 2-bit 4-level AA variable-nibble RLE).
- **Footer:** `SET` | `MENU` | `HOME`.

![HOME in all seven colour themes](images/ui/themes.png)

*(Pictures drawn on a PC by the firmware's UI code.)*

### `SETTINGS` & `ABOUT`
```text
┌──────────────────────────┐    ┌──────────────────────────┐
│ SETTINGS        BLE:RDY  │    │ ABOUT           BLE:RDY  │
│ [ ROTATION ][ DISPLAY  ] │    │ FW: 0.5.3-scpi           │
│ [ INA226 AVG: 4        ] │    │ ATORCH T3 OPEN FIRMWARE  │
│ [ ZERO I  ][ REVERSE   ] │    │ LICENSE: AGPL-3.0-OR-LAT │
│ [ RESET STATS (AH/WH)  ] │    │ BAROMETER / ROT / UPTIME │
│ [ DIAGNOSTICS          ] │    │ GITHUB.COM/KSSTECH/...   │
│  MENU   |  HOME  |  NEXT │    │  MENU   |  HOME  |  NEXT │
└──────────────────────────┘    └──────────────────────────┘
```
- `ABOUT` displays firmware version (`0.5.3-scpi`), license (`AGPL-3.0-OR-LATER`), detected barometer, active rotation mode, uptime, and the canonical source repository URL (`GITHUB.COM/KSSTECH/ATE-ATORCH-T3-OPEN`, also queryable via `SYSTem:INFo:URL?`) alongside `OPEN-ATORCH-T3 INSPIRED`.
- `SETTINGS` uses a 5-card vertical layout (`y = 22..216`):
  - `ROTATION` (left half of the first row): cycles `AUTO → 0 → 90 → 180 → 270`.
  - `DISPLAY` (right half of the first row): opens `CFG_DISP` (colour theme, `HOME` layout, and units).
  - `INA226 AVG` (`y = 60..98`): cycles `1 → 4 → 16 → 64 → 128`.
  - `ZERO I` (left half of the third card): captures shunt zero offset (`SENSe:CURRent:ZERO`) after [confirmation](#current-zero-confirmation).
  - `REVERSE` (right half of the third card): cycles the current direction through `AUTO`, `FIXED: ON`, and `FIXED: OFF`, and saves it on the device (`SENSe:CURRent:REVerse`). `AUTO` (default) detects the board type and shows the direction it chose. `AUTO: UNKNOWN` and the popup `BOARD NOT DETECTED` mean that the barometer didn't answer and the normal direction is used, which may be wrong. If saving fails, the direction does not change and `REVERSE NOT SAVED` appears. Use a `FIXED` setting only if Bottom → Top flow still shows a minus sign and an amber arrow. On boards that need `ON`, self-draw appears on Bottom-port supply instead of Top.
  - `RESET STATS (AH/WH)` (`y = 136..174`): resets accumulators and session min/max (`SENSe:ACCumulator:RESet`).
  - `DIAGNOSTICS` (`y = 174..216`, red card): opens the read-only `PAGE_DIAG` screen (always available without unlocking `SYST:DIAG`; `PAGE_DIAG` is also in the `L`-key / `NEXT` page ring).
- When disruptive diagnostics are unlocked over SCPI (`SYSTem:DIAGnostic ON`), the meter shows a brief 3-second advisory overlay (`DIAGNOSTICS UNLOCKED`) and illuminates a persistent amber **`DG`** pill in the top bar until locked (`SYSTem:DIAGnostic OFF`), `*RST`, or reboot. Tap or swipe anywhere to dismiss an advisory overlay early (it never affects `DISPlay:TEXT?` `ACK`).
- **Top-bar red padlock & local touch lockout (`SYSTem:LOCK`):** When an explicit remote lock (`SYSTem:LOCK ON`) or sensitive remote/background operation (`DIAG:I2C:STRess`, `AUDio:CAPture`, or `DIAG:AUDio:BENCh`) is active, the top bar displays a **red padlock** next to `DG` and blocks conflicting local touch taps/swipes and single `L`/`R` presses (blinking the padlock and showing a rate-limited `TOUCH LOCKED BY REMOTE / HOLD 3S TO UNLOCK` or `BUSY: REMOTE OP ACTIVE` advisory). `DISPlay:TEXT` operator popups, advisory dismissal, and the hardware `L + R` UBOOT chord always remain active. Hold any point on the touchscreen continuously for **`>= 3.0 s`** (when no operator popup is showing) to clear an explicit `REMOTE` lock locally; explicit remote lock also clears automatically on `*RST` or BLE disconnect.

---

## 8. `DISPlay:TEXT` Operator Popup Overlay

![Operator popup overlay](images/ui/popup.jpg)

Sent over SCPI (`DISPlay:TEXT "<line1|line2|...>",<seconds>,<vib_ms>`) to prompt a bench operator during automated tests:
- Renders up to 4 lines (`<= 24` chars/line, uppercase) inside a cyan-bordered modal box.
- Counts down in amber (`seconds` `0..600`), then switches to green **`GO`** (if `seconds = 0`, shows `GO` immediately).
- **Any touch tap or swipe anywhere on the screen** closes the popup, is **consumed** (never leaks to the page underneath), sets `ACK=1` for `DISPlay:TEXT?`, and logs `POPUP_ACK`.

---

## 9. Best Measurement Practice

Follow these guidelines for clean, accurate current and energy readings:

1. **Operate over BLE with `[HID]` disconnected:**
   - Normal operation uses BLE (direct or via the Raspberry Pi gateway) with no USB cable attached to the side `[HID]` port.
   - Keeping `[HID]` connected to a non-isolated host creates ground-loop return paths and injects USB activity noise (`-2.80` to `+7.66 mA` scatter at `AVG = 4`, and `~0.55 mAh/h` idle creep at `AVG = 16`). Use the `[HID]` port only for UBOOT backup and firmware flashing, or power it through a galvanic USB isolator.
   - **Automatic `[HID]` advisory popup:** When a USB data host enumerates on `[HID]` (`usb_otg_online(0) == SLAVE_MODE` at startup after `1.5 s` or on live plug-in with a `30 s` cooldown), the T3 displays a C2-safe 5-second advisory (`USB HID CONNECTED / SELF-DRAW / GND LOOP / USE ISOLATED SUPPLY / OR RUN CURR ZERO`, dismissible early by tap/swipe without affecting `DISPlay:TEXT?` `ACK`). *Hardware limitation:* because `TCFG_OTG_MODE = OTG_SLAVE_MODE` detects USB data-host enumeration (D+/D- bus reset/SOF) and the PCB has no dedicated `[HID]` VBUS-sense pin, a charger-only (data-less) power cable on `[HID]` does not trigger the popup.
2. **Connect the power supply to the self-draw-free port for your board revision:**
   - Two ATORCH T3 PCB revisions exist with **mirrored `5 mΩ` shunt placement**, identified automatically by the fitted barometer (visible on `MENU → ABOUT` and `DIAG`):
     - **`ENS220` boards (`V2.0.4`, most tested units):** Put the **power supply on Bottom (female)** and the **load on Top (male)**. Meter self-draw bypasses the shunt (`+0.23 mA` raw idle, `0.00 mA` microphone leak, up to `20×` lower loaded noise, and `0.03%` accuracy at `1.0 A`). Current displays as positive (`+A`, green arrow). Putting the supply on **Top (male)** sends `~45–55 mA` of meter self-draw through the shunt (requires `ZERO` after warm-up).
     - **`BMP280` boards (`T3/P/L`, `GXCAS I340U`, stock `V2.0.3`):** The shunt side is **mirrored**. Put the **power supply on Top (male)** and the **load on Bottom (female)** to bypass meter self-draw (`0.0000 A` idle vs. `~58 mA` on Bottom). Firmware automatically reverses the sign in `AUTO` mode (`SETTINGS → REVERSE` overrides `AUTO` / `FIXED: ON` / `FIXED: OFF`).
   - Whenever you power from the non-bypassed port, run **`ZERO`** (`SENSe:CURRent:ZERO`) after a 25-second warm-up at your operating voltage, and re-zero if the supply voltage or microphone/backlight state changes. Power (`W`), `Ah`, and `Wh` always remain positive.
   - **USB-C PD chargers:** An intelligent USB-C PD charger connected directly to the T3 and a passive load keeps `VBUS = 0 V` because neither device provides a `5.1 kΩ` `CC` pull-down resistor (`Rd`). Connect a downstream PD sink or inline PD trigger (for example, a KM003C) to wake `VBUS`.
3. **Adjust `INA226 AVG`, conversion time, dead-band, and sampling rate for your workload (`SETTINGS` → `INA226 AVG` or SCPI):**
   - **`AVG = 4` (default, `8.8 ms` / `113.6 Hz`):** Best for fast transient and peak capture (`I MAX` / `V MIN`). On standalone BLE benches with `[HID]` disconnected, bottom-port idle reads `0.00 mA` (`100%` exact zero) immediately from fresh boot (`s_i_zero_ua = 0`; raw OEM `v_offset` and `i_zero` are logged in `OEM_CAL` while `VBUS` uses `v_gain` only per D11) and top-port post-zero reads `<= 1.7 mA` peak (`89–98%` zero).
   - **`AVG = 16` (`35.2 ms` / `28.4 Hz`):** Achieves `0.00 mA` (`100%` exact zero) on both top and bottom ports whenever `[HID]` is disconnected.
   - **`AVG = 64` (`140.8 ms` / `7.1 Hz`):** Recommended when `[HID]` must stay connected or for very low-current measurements (`0.00 mA`, `100%` exact zero even with `[HID]` attached, while still faster than the `5 Hz` graph history).
   - **Hysteretic dead-band (`SENSe:CURRent:DEADband`, default `1.00 mA`, range `0.00..10.00 mA`):** Exits zero at `|I| >= db` and re-enters zero at `|I| < 0.75 × db` (so `0.75–1.00 mA` is sticky once active; `SENSe:CURRent:ZERO` and `SENSe:ACCumulator:RESet` re-enter zero). Suppresses idle noise chatter and gates `Ah`/`Wh`/active-time integration so zero-load noise cannot creep accumulators upward (set `0.00` to inspect raw `~0.5 mA/LSB` readings).
   - **Conversion times & sub-10 ms burst pacing (`SENSe:AVERage:CTIMe`, `SENSe:SAMPling:RATE`, `SENSe:SAMPling:STATus?`):** Default `1100,1100 µs` at `100 Hz`. For fast `2–5 ms` inrush or droop capture, select `AVG = 1`, `CTIMe = 588,588` (or `<= 588`), and `SENSe:SAMPling:RATE 500` (`2 ms` `usr_timer` pacing with automatic OS-yield protection under heavy load; tapping `INA226 AVG` on `SETTINGS` while `RATE > 100 Hz` shows an advisory). `Ah`/`Wh` integrate using measured microsecond `dt` while `SC7A20`, barometer, and `D+`/`D-` cadences stay unchanged at every rate (`10..500 Hz`).

*(Full Top vs. Bottom, `[HID]`, and EL15 loaded comparison tables: [calibration.md](scpi/calibration.md) §5 and [ac707n-br35-technical-notes.md](hardware/ac707n-br35-technical-notes.md) §6.1. For browser-based live graphing, flash-log backfill, and remote control over WebBLE or `ws_bridge.py`, see [WebBLE & WebSocket `ZGraph` Console](scpi/web-console.md).)*
