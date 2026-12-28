# Calibration Mechanism & Verification Report — ATORCH T3 (SN `000001`)

**Date:** 2026-12-16  
**DUT:** ATORCH T3, SN `000001`, Firmware `0.2.2-scpi-diag` *(Note: `0.2.3`..`0.6.0` inverted `raw_shunt` so `Top → Bottom = +A`; restored to native `INA226` polarity `Bottom (female, IN) → Top (male, OUT) = +A` post-`v0.6.0`)*  
**Reference Load / Meter:** ALIENTEK EL15 (`ALIENTEK,EL15,<EL15_SERIAL>,1.8`, EL15 over LAN)  
**Source:** Anker Prime 250 Port C1 → ChargerLAB POWER-Z KM003C (PD trigger)  
**Galvanic Isolation:** EL15 powered from floating **Ivory PB2201** power bank (unplugged from mains); T3 side `[HID]` USB cable unplugged during sweeps.

---

## 1. Firmware Calibration Mechanism

### 1.1 Hardware Front-End (`INA226` @ I²C1 `0x40`)
- **Bus Voltage (`REG 0x02`):** `1.25 mV/LSB` native × `~1.28984:1` external divider = **`0.0016123 V/LSB`** (`T3_INA226_VBUS_LSB_V` in `vendor/open-atorch-t3/include/t3_board.h`), full scale `~52.8 V`.
- **Shunt Voltage (`REG 0x01`, signed 16-bit):** `2.5 µV/LSB` across a **`5 mΩ`** low-side shunt = **`0.0005 A/LSB` (`0.5 mA/LSB`)** (`T3_INA226_IBUS_LSB_A` in `vendor/open-atorch-t3/include/t3_board.h`), full scale `±16.38 A`.
- **Sampling (`ina226_cfg_for_avg()` in `firmware/core/t3_sampler.c`):** `INA226 CONFIG = 0x4327` (`AVG=4`, `VBUSCT=1.1 ms`, `VSHCT=1.1 ms`, continuous = `8.8 ms/sample`), polled every `10 ms` (`100 Hz`) in the dedicated `t3_sampler` RTOS task.

### 1.2 Read-Only OEM Factory Calibration (`t3_bsp_read_oem_cal`)
- At boot (static `sampler_task()` in `firmware/core/t3_sampler.c`), `t3_bsp_read_oem_cal()` (`vendor/open-atorch-t3/src/t3_bsp.c`) scans the OEM FlashDB partition (`0x1F4000..0x1FE000`) **read-only** for key `550c00000001` (48-byte `KV00` record). Disassembly of stock `V2.0.4` (`0x0c0088c2..0x0c0089a2`) verified the exact 4-float layout (duplicated at `+24..+36` of the value):
  - `rec + 32` (`+0`): `v_gain` (`float`, sanity-clamped `0.85..1.15`) — `VBUS_raw × v_gain`
  - `rec + 36` (`+4`): `i_gain` (`float`, sanity-clamped `0.85..1.15`) — `(raw_i_abs - i_zero) × i_gain`
  - `rec + 40` (`+8`): `v_offset` (`float` in **V**, e.g. `+0.0080..+0.0097 V`) — added to `VBUS` in stock `V2.0.4`; in `v0.5.2`, parsed and logged at boot in `OEM_CAL` but **not** applied to `VBUS` (`s_v_offset_uv = 0`, confirmed by §6.2 stock `V2.0.4` comparison showing stock itself reads `~+10 mV` high due to this factory bias, while omitting it keeps `VBUS` within `<= 2.1 mV` of the reference across `5–12 V`)
  - `rec + 44` (`+12`): `i_zero` (`float` in **A**, `0.000500 A` = `1 LSB` on tested units) — subtracted from unsigned `|raw_i|` in stock `V2.0.4`
  - *(Note: up to `v0.5.1`, `t3_bsp_read_oem_cal()` misread `rec + 40` (`v_offset` in V) as `i_zero_a`, introducing an ~`8–10 mA` boot current offset until `SENSe:CURRent:ZERO` was run; fixed in `v0.5.2`.)*
- **Flash protection invariant:** Factory OEM FlashDB `KV00` (`0x1F4000..0x1FDFFF`), bootloader (`< 0x005000`), and factory Bluetooth MAC (`0x1FF000..0x1FFFFF`) are **permanently read-only** (inspectable via `CALibration:OEM?`). In `v0.6.0+`, user calibration (`SENSe:ACCel:CALibration`, `SENSe:RIPPle:CALibration`) is persisted separately via `CALibration:STORe` into dedicated append-only `128 B` `T3C1` ping-pong sectors at `0x1F0000..0x1F1FFF` + `0x1FE000` survival vault (restorable to virgin `0xFF` anytime via `scripts/t3_restore_stock.py`).
- **Runtime zeroing:** `SENSe:CURRent:ZERO` (SCPI) or UI `[ZERO]` captures the current raw shunt reading into RAM `s_i_zero_ua` so no-load current reads `0.0000 A` (clears the T3's own VBUS buck self-draw at the active voltage — `0.25–0.42 W` measured on `v0.2.2` at 85% backlight; `v0.5.0+` runs the backlight at 100% pure DC and draws slightly more, so always run `SENSe:CURRent:ZERO`).
- **Sign convention:** Native `INA226` `raw_shunt` polarity is used directly in `t3_sampler.c` so physical forward flow (**Bottom USB-C female IN → Top USB-C male OUT**, which also bypasses meter self-draw) reports **positive `+A`** and drives the top-bar arrow **green `↑`** (pointing toward Top OUT, rotated automatically with screen orientation). *(Historical `0.2.3`–`0.6.0` builds negated `raw_shunt` so `Top → Bottom = +A`; the 2026-12-16 and `v0.5.1`–`v0.5.2` tables below retain the sign observed on those firmware builds.)*

---

## 2. Critical Bench Requirement: Galvanic Isolation (Ground-Loop Proof)

Because the T3's `5 mΩ` shunt is on the **low-side (GND)** rail, **any** shared ground path between the source (Anker C1), T3 `[HID]` port, and load (EL15 power input) splits return current around the shunt:

| Bench Condition (5 V, `0..2.0 A`) | Measured `T3_I / EL15_I` Slope | Zero-Load Offset | Max Linear Residual | Root Cause |
|---|---:|---:|---:|---|
| `[HID]` plugged into `<pi-host>` + EL15 on shared bench power | `-0.3184 A/A` | `-251.1 mA` | `28.95 mA` | ~68% return current bypassed shunt via `[HID]` + EL15 GND |
| `[HID]` unplugged + EL15 on shared bench power | `-0.1112 A/A` | `-83.0 mA` | `1.87 mA` | ~89% return current bypassed shunt via EL15 USB power GND |
| **`[HID]` unplugged + EL15 on floating Ivory PB2201** | **`-1.0005 A/A`** | **`-49.1 mA`** *(T3 self-draw)* | **`1.05 mA`** | **Single closed loop — 100% current through shunt** |

**Rule:** Always power the electronic load from a floating battery/power bank (or isolated bench supply) and unplug T3 `[HID]` when calibrating current.

---

## 3. Multi-Voltage Calibration Results (2026-12-16)

All sweeps run under galvanic isolation (`Anker C1 → KM003C → T3 → EL15`, EL15 on Ivory PB2201, `[HID]` unplugged, 3-sample average per point). Open-circuit voltage (`0.00 A`) eliminates the `~2.63 Ω` breakout lead IR drop.

### 3.1 Summary Table (`5 / 9 / 12 / 15 / 20 V`)

| Nominal Rail | EL15 V @ 0 A (V) | T3 V @ 0 A (V) | ΔV (mV) | V Error (%) | I Slope (`T3/EL15`)* | Max I Residual (mA) | T3 Self-Draw @ 0 A |
|---|---:|---:|---:|---:|---:|---:|---:|
| **5 V** (run 1) | `4.9881` | `4.9887` | `+0.61` | `+0.012%` | `-1.000511` | `1.05` | `-49.1 mA` (`0.25 W`) |
| **5 V** (run 2) | `4.9863` | `4.9882` | `+1.92` | `+0.038%` | `-1.000179` | `0.56` | `-50.4 mA` (`0.25 W`) |
| **9 V** | `8.9922` | `8.9949` | `+2.69` | `+0.030%` | `-1.000434` | `0.30` | `-33.9 mA` (`0.30 W`) |
| **12 V** | *Not swept* | *Not swept* | — | — | — | — | *Interpolated `~-28 mA`* |
| **15 V** | `14.9778` | `14.9839` | `+6.17` | `+0.041%` | `-1.000384` | `0.12` | `-23.6 mA` (`0.35 W`) |
| **20 V** | `19.8603` | `19.8805` | `+20.13` | `+0.101%` | `-0.999544` | `0.28` | `-21.1 mA` (`0.42 W`) |

*\*Measured on `v0.2.2-scpi-diag` prior to sign inversion. From `v0.2.3-scpi` onward, `T3_I / EL15_I` is **`+1.00022`** (mean across 5–20 V).*

### 3.2 Combined Linear Fits (`5 V – 20 V`)
- **Voltage (open-circuit, 4 points):** `EL15_V = 0.998773 × T3_V + 7.596 mV` (max residual `4.68 mV`).
  - Without any extra software trim, the read-only OEM calibration is within **`≤ 0.101%`** across the full `5–20 V` range (matching the INA226 ±0.1% datasheet spec).
- **Current (`0.00 – 2.00 A`, 5–20 V):** mean linear gain slope **`1.00022`** (`+0.022%` slope error after zeroing), max linear residual **`0.12–1.05 mA`**. No software gain trim required.
- **Meter Self-Draw Caveat (Important):** Because the T3's internal buck regulator returns through the `5 mΩ` low-side shunt, unzeroed `MEAS:CURR?` includes meter self-draw (**`~49 mA` at `5 V`** down to **`~21 mA` at `20 V`** as measured on `0.2.2` with 85% backlight; `v0.5.0+` runs the backlight at 100% pure DC and draws slightly more), which also integrates into `SENS:CHAR?`/`SENS:ENER?`/`SENS:TIME?` while idle. Always run `SENSe:CURRent:ZERO` (or UI `[ZERO]`) at the active bus voltage with no load attached before precision low-current or accumulator measurements.

### 3.3 Per-Rail Sweep Data

#### 5 V (Run 1 — `2.00 A` headroom-limited by `~2.7 Ω` breakout leads)
| Set (A) | EL15 V (V) | T3 V (V) | EL15 I (A) | T3 I (A) |
|---:|---:|---:|---:|---:|
| `0.00` | `4.9881` | `4.9887` | `0.0000` | `-0.0486` |
| `0.10` | `4.6860` | `4.9614` | `0.0999` | `-0.1487` |
| `0.25` | `4.2337` | `4.9212` | `0.2500` | `-0.2993` |
| `0.50` | `3.4830` | `4.8531` | `0.4999` | `-0.5500` |
| `1.00` | `1.9576` | `4.7169` | `1.0002` | `-1.0498` |
| `1.50` | `0.5360` | `4.5819` | `1.4996` | `-1.5504` |
| `2.00` | `0.0848` | `4.5363` | `1.6742` | `-1.7231` |

#### 9 V
| Set (A) | EL15 V (V) | T3 V (V) | EL15 I (A) | T3 I (A) |
|---:|---:|---:|---:|---:|
| `0.00` | `8.9922` | `8.9949` | `0.0000` | `-0.0338` |
| `0.25` | `8.2766` | `8.9273` | `0.2499` | `-0.2840` |
| `0.50` | `7.5286` | `8.8614` | `0.4999` | `-0.5339` |
| `1.00` | `6.0436` | `8.7263` | `1.0002` | `-1.0345` |
| `1.50` | `4.6032` | `8.5923` | `1.4996` | `-1.5344` |
| `2.00` | `3.1982` | `8.4604` | `2.0001` | `-2.0346` |

#### 15 V
| Set (A) | EL15 V (V) | T3 V (V) | EL15 I (A) | T3 I (A) |
|---:|---:|---:|---:|---:|
| `0.00` | `14.9778` | `14.9839` | `0.0000` | `-0.0235` |
| `0.25` | `14.2591` | `14.9153` | `0.2498` | `-0.2735` |
| `0.50` | `13.5132` | `14.8440` | `0.4998` | `-0.5236` |
| `1.00` | `11.9947` | `14.7057` | `1.0001` | `-1.0242` |
| `1.50` | `10.5838` | `14.5658` | `1.4997` | `-1.5237` |

#### 20 V
| Set (A) | EL15 V (V) | T3 V (V) | EL15 I (A) | T3 I (A) |
|---:|---:|---:|---:|---:|
| `0.00` | `19.8603` | `19.8805` | `0.0000` | `-0.0212` |
| `0.25` | `19.1157` | `19.7941` | `0.2500` | `-0.2707` |
| `0.50` | `18.3682` | `19.7116` | `0.4999` | `-0.5209` |
| `1.00` | `16.8385` | `19.5717` | `1.0002` | `-1.0205` |
| `1.50` | `15.3380` | `19.3948` | `1.4997` | `-1.5203` |

---

## 4. BLE Connection Parameter A/B Impact on No-Load Current (`v0.4`)

Because the T3's own MCU/radio supply returns through the `5 mΩ` shunt (§3.2), changing the SDK BLE peripheral connection parameters from the smartwatch default `{25, 32, 16, 600}` (`37.5 ms`, peripheral latency `16`) to `{12, 24, 0, 600}` (`15–30 ms`, negotiated `30.0 ms`, latency `0`) was measured A/B on the same bench setup (`5.00 V` Top USB-C, no load, `[HID]` via galvanic USB 2.0 isolator, `SENS:CURR:ZERO`, `600 s` at `1 Hz` `MEAS:CURR?` + `FETCh?`, `VIB=OFF`):

| Metric (`600 s @ 1 Hz`, `VIB=OFF`) | `OLD_LAT16` (`{25, 32, 16, 600}`) | `NEW_LAT0` (`{12, 24, 0, 600}`) | Gate |
|---|---:|---:|---|
| Negotiated interval / latency | `37.5 ms` / `16` | `30.0 ms` / `0` | — |
| `MEAS:CURR?` mean | `+0.0000 mA` | `-0.0353 mA` | `|mean| <= 0.5 mA` (PASS) |
| `MEAS:CURR?` stdev / nonzero / `IMAX` | `0.0000` / `0/600` / `1.793 mA` | `0.1904` / `20/600` / `2.431 mA` | — |
| `SENS:CHAR?` delta (`10 min`) | `0.00100 mAh` | `0.00800 mAh` | `<= 0.10000 mAh` (PASS) |
| SCPI RTT `p50` / `p99` / `max` (`n=1200`) | `112.9` / `1164.5` / `1262.7 ms` | `60.5` / `90.8` / `120.7 ms` | 0 `>1 s` stalls |
| `LMAX` | `5 ms` | `3 ms` | `<= 20 ms` (PASS) |

60 s BLE-idle check (no BLE client connected): `MEAS:CURR? = 0.000000 A`, `IMAX = 3.149 mA`, `SENS:CHAR? = 0.000003 Ah`, `LMAX = 4 ms`. Latency `0` raises no-load current stdev slightly (`0.19 mA`) while staying >12× inside the drift and charge gates and eliminating `1.26–2.14 s` BLE stalls.

---

## 5. Top vs. Bottom Supply, `[HID]` Impact & `INA226` `AVG` Characterization (Stage 0, `v0.5.1`)

Measured read-only over BLE (`0.5.1-scpi-diag`, `[HID]` unplugged except baseline, floating battery-powered EL15 load, dumb 5 V supply max 500 mA, and Anker Prime 250 USB-C PD supply):

### 5.1 No-Load Sweep (`AVG = 4, 16, 64, 128`, `>= 20 s` each)

| Configuration (`[HID]`, Supply, Port → Load) | Pre-Zero (`AVG=64`) | Post-Zero `AVG=4` (`std`, `% zero`) | Post-Zero `AVG=16` (`std`, `% zero`) | Post-Zero `AVG=64` & `128` (`std`, `% zero`) | `60 s` Idle Drift (`AVG=16` / `64`) | `MIC ON` Leak (`AVG=16`) |
|---|---|---|---|---|---|---|
| **`[HID]` plugged**, no load | `+35.06 mA` | `-2.80..+7.66 mA` (`1.89`, `51.3%`) | `-1.48..+4.50 mA` (`1.06`, `57.5%`) | **`0.00 mA` (`0.00`, `100%`)** | `0.555 mAh/h` (`65 m`) / `0.000` | — |
| **No `[HID]`, Dumb 5 V, TOP → Open** | `+54.96 mA` | `0.00..+1.25 mA` (`0.19`, `97.5%`) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | `0.000 Ah`, `1 µWh` / `0.000` | `+1.24 mA` |
| **No `[HID]`, Anker PD + KM003C, TOP → EL15 OFF** | `+56.04 mA` | `-1.31..+1.68 mA` (`0.43`, `88.8%`) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | — | — |
| **No `[HID]`, Dumb 5 V, BOTTOM → Open** | **`0.00 mA`** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.000 Ah`, `0.000 Wh`** / **`0.000`** | **`0.00 mA`** |
| **No `[HID]`, Anker PD + KM003C, BOTTOM → EL15 OFF** | `+10.02 mA`* (`+0.23 mA` raw) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | — | — |

*\*`+10.02 mA` pre-zero reading was caused by the pre-`v0.5.2` `rec + 40` (`v_offset`) misread noted in §1.2; `CURR_ZERO` confirmed raw shunt current was `+0.233 mA`.*

### 5.2 Loaded EL15 Comparison (`[HID]` Disconnected, `15 s` per `AVG` step)

| Supply & EL15 Setpoint | TOP Supply (`AVG=16` / `AVG=64`) | BOTTOM Supply (`AVG=16` / `AVG=64`) | EL15 Live Reading (`V`, `I`) |
|---|---|---|---|
| **Dumb 5 V, `0.100 A`** | `+101.12` (`std 1.41`) / `+100.50 mA` (`std 0.25`) | **`-100.07` (`std 0.07`)** / **`-100.02 mA` (`std 0.17`)** | `4.98 V`, `99.69–99.77 mA` |
| **Dumb 5 V, `0.400 A`** | `+402.02` (`std 1.44`) / `+402.21 mA` (`std 0.82`) | **`-400.39` (`std 0.07`)** / **`-400.39 mA` (`std 0.07`)** | `4.74 V`, `399.88–399.93 mA` |
| **Anker PD + KM003C, `0.400 A`** | `+400.92` (`std 0.46`) / `+400.81 mA` (`std 0.27`) | **`-400.11` (`std 0.10`)** / **`-400.13 mA` (`std 0.00`)** | `4.76 V`, `399.70–399.79 mA` |
| **Anker PD + KM003C, `1.000 A`** | `+1001.95` (`std 0.46`) / `+1001.73 mA` (`std 0.20`) | **`-1000.41` (`std 0.24`)** / **`-1000.24 mA` (`std 0.07`)** | `4.38–4.40 V`, `999.93–1000.08 mA` |

### 5.3 Key Bench Conclusions
- **Bottom-port supply bypasses the `5 mΩ` shunt for meter self-draw:** Raw idle current is `+0.233 mA` (vs. `~45 mA` on Top), `MIC ON` causes `0.00 mA` shift (vs. `+1.24 mA`), loaded noise drops up to `20×` (`std = 0.07 mA`), and `1.000 A` accuracy reaches `0.031%` without `VBUS`-sag buck current error.
- **USB-C PD wakeup (`Rd` requirement):** Connecting an intelligent USB-C PD charger directly to either T3 port with a passive electronic load leaves `VBUS = 0 V` (screen dark) because neither the T3 nor a passive load provides a `5.1 kΩ` `CC` pull-down (`Rd`). Placing a PD sink/trigger (e.g. KM003C) inline wakes `VBUS` cleanly in both directions.
- **Default `AVG = 4` retained:** `AVG = 4` (`8.8 ms` / `113.6 Hz`) remains the firmware default for fast transient visibility; raising `SENSe:AVERage:COUNt` to `16` (`35.2 ms`) or `64` (`140.8 ms`) suppresses `[HID]`/low-current noise completely.

---

## 6. `v0.5.2` Phase P3 Isolated EL15 Sweep (`v_offset` ON vs. OFF, `Ah`/`Wh` & Idle Drift)

Measured on the Orange T3 (`0.5.2-scpi` @ `c330d54`, default `AVG = 4`, `CTIMe = 1100,1100 µs`, `DEADband = 1.00 mA`, `RATE = 100 Hz`, `[HID]` unplugged, BLE transport, Anker Prime 250 → isolated KM003C PD trigger → T3 → floating Ivory-battery-powered EL15). Boot `OEM_CAL` parsed `v_gain = 0.999085`, `i_gain = 0.996016`, `v_offset = +0.009665 V` (`+9,665 µV`), `i_zero = 0.000500 A` (`s_i_zero_ua = 0` at boot).

### 6.1 Open-Circuit `VBUS` (`0.00 A`) — `v_offset` Applied vs. Not Applied

| Orientation & Rail | KM003C `ready` (V) | EL15 `0 A` (V) | T3 `v_offset` ON (`+9.665 mV`) | T3 `v_offset` OFF (`0 mV`) | `ΔV` vs EL15 (**ON** / **OFF**) | Max `|ΔI|` (`0.25–2.00 A`) |
|---|---:|---:|---:|---:|---|---:|
| **Bottom `5 V`** | `5.002` | `4.9984` | `5.0081` | **`4.9984`** | `+9.61 mV` / **`-0.06 mV`** | `0.97 mA` (`0.06%`) |
| **Bottom `9 V`** | `9.001` | `8.9992` | `9.0089` | **`8.9992`** | `+9.69 mV` / **`+0.03 mV`** | `0.88 mA` (`0.06%`) |
| **Bottom `12 V`** *(PPS)* | `11.992` | `11.9919` | `12.0027` | **`11.9930`** | `+10.78 mV` / **`+1.11 mV`** | `0.91 mA` (`0.05%`) |
| **Bottom `20 V`** | `19.875` | `19.8560` | `19.8723` | **`19.8627`** | `+16.39 mV` / **`+6.72 mV`** | `1.03 mA` (`0.05%`) |
| **Top `5 V`** *(post-zero)* | `5.004` | `4.9971` | `5.0072` | **`4.9976`** | `+10.15 mV` / **`+0.49 mV`** | `4.49 mA` (`0.22%`)* |
| **Top `9 V`** *(post-zero)* | `9.002` | `8.9961` | `9.0077` | **`8.9980`** | `+11.61 mV` / **`+1.94 mV`** | `2.15 mA` (`0.11%`)* |
| **Top `12 V`** *(post-zero)* | `11.992` | `11.9897` | `12.0014` | **`11.9918`** | `+11.75 mV` / **`+2.09 mV`** | `1.25 mA` (`0.06%`)* |
| **Top `20 V`** *(post-zero)* | `19.857` | `19.8660` | `19.8941` | **`19.8844`** | `+28.05 mV` / **`+18.39 mV`** | `1.16 mA` (`0.06%`)* |

*\*On Top-port supply, `VBUS` sags under `1–2 A` cable IR drop, raising the internal constant-power buck regulator's self-draw by `1–4 mA` relative to the `0 A` zero point; Bottom-port supply bypasses the shunt and holds `<= 1.03 mA` (`<= 0.06%`) across all rails.*

### 6.2 `v_offset` Accuracy Finding & Stock `V2.0.4` Root-Cause Proof
- Applying OEM `rec + 40` (`v_offset = +9.665 mV`) degraded `VBUS` accuracy on **all 8 tested points** (`5, 9, 12, 20 V` in both Bottom and Top orientations) against **both** EL15 and KM003C references (and matches the historical Black unit in §3.1 where `v_offset = 0` already held `+0.61..+6.17 mV` at `5–15 V`).
- To distinguish a firmware/disassembly bug from a genuine factory calibration bias in `KV00`, stock `V2.0.4` (`0x5000..0x138000` unmodified OEM slot) was temporarily restored to the same Orange unit and measured open-circuit (`0 A`, `[HID]` unplugged, `6 s` rail settle per step) in both orientations:

| Orientation & Rail | KM003C `ready` (V) | EL15 Mean (`span`, `n=5`) | Stock `V2.0.4` Display | Stock − EL15 | Stock − `v_offset` (`9.665 mV`) − EL15 | Stock `I` |
|---|---:|---:|---:|---:|---:|---:|
| **Top `5 V`** | `5.005` | `5.00110 V` (`1.72 mV`) | **`5.0113 V`** | **`+10.20 mV`** | `+0.54 mV` | `0.0234 A` |
| **Top `9 V`** | `9.005` | `9.00041 V` (`2.49 mV`) | **`9.0110 V`** | **`+10.59 mV`** | `+0.93 mV` | `0.0134 A` |
| **Top `12 V`** *(PPS)* | `11.994` | `11.99426 V` (`3.68 mV`) | **`12.002 V`** | **`+7.74 mV`** | `-1.93 mV` | `0.0115 A` |
| **Top `20 V`** | `19.875` | `19.86818 V` (`0.50 mV`) | **`19.895 V`** | **`+26.82 mV`** | `+17.16 mV` | `0.0070 A` |
| **Bottom `5 V`** | `5.008` | `5.00220 V` (`0.34 mV`) | **`5.0129 V`** | **`+10.70 mV`** | `+1.04 mV` | `0.0000 A` |
| **Bottom `9 V`** | `9.005` | `9.00092 V` (`1.39 mV`) | **`9.0120–9.0126 V`** | **`+11.1..+11.7 mV`** | `+1.4..+2.0 mV` | `0.0000 A` |
| **Bottom `12 V`** *(PPS)* | `11.993` | `11.99291 V` (`1.56 mV`) | **`12.004 V`** | **`+11.09 mV`** | `+1.43 mV` | `0.0000 A` |
| **Bottom `20 V`** | `19.876` | `19.86859 V` (`1.02 mV`) | **`19.895 V`** | **`+26.41 mV`** | `+16.75 mV` | `0.0000 A` |

- **Root cause proven:** Stock `V2.0.4` itself reads **`+10.2..+11.7 mV` high** on `5/9/12 V` and **`+26.4..+26.8 mV` high** on `20 V`, matching the `v_offset`-applied open-source readings to `<= 1.3 mV`. Our `KV00` disassembly (`fadd r0, r0, r7` at `0x0c0088f2`) and parser are exact; the `+9.665 mV` offset is a factory calibration bias baked into this unit's `KV00` record. Keeping **`s_v_offset_uv = 0`** (verified after re-flashing `v0.5.2`: Bottom `5 V` `T3 = 4.99839 V` vs `EL15 = 4.99771 V`, `ΔV = +0.68 mV`) is confirmed as the permanent default while preserving the 4-field `KV00` parser and raw `OEM_CAL` boot log.
- **`20 V` Top vs. Bottom `0 A` equality:** With a `6 s` settle (`EL15 span <= 1.02 mV`), Top `20 V` (`19.895 V` vs `19.86818 V`, `+26.82 mV`) and Bottom `20 V` (`19.895 V` vs `19.86859 V`, `+26.41 mV`) agree to **`0.41 mV`** (matching the initial settled Bottom `20 V` open-source run at `+17.52 mV` without `v_offset`). The earlier `+6.72 mV` Bottom `20 V` `0 A` point in §6.1 was caused by sampling `1.4 s` after the `20 V` PD transition while the Anker `20 V` rail was still ramping down (`19.875 → 19.856 V`) and EL15's ~1 Hz BLE telemetry lagged the T3's `100 Hz` ADC. The remaining `+17 mV` (`+0.085%`) slope at `20 V` is within the `±0.1%` INA226 + external `1.29×` VBUS divider tolerance (KM003C itself reads `19.875–19.876 V`, `+7 mV` above EL15).

### 6.3 Gated-Absolute `Ah`/`Wh` Accuracy & Idle Drift (`5 V`, `AVG = 4`)

| Test | Measured | Expected (`V × \|I\| × t`) | Error |
|---|---|---|---|
| **Bottom `5 V`, `1.000 A`, `30.34 s`** | `0.008427 Ah`, `0.040819 Wh` (`SENS:TIME? = 30.63 s`) | `0.008429 Ah`, `0.040830 Wh` | **`-0.026%` Ah / `-0.027%` Wh** |
| **Top `5 V`, `1.000 A`, `30.33 s`** | `0.008438 Ah`, `0.041465 Wh` (`SENS:TIME? = 30.61 s`) | `0.008437 Ah`, `0.041461 Wh` | **`+0.007%` Ah / `+0.010%` Wh** |
| **Bottom `5 V`, `0 A`, `60 s` idle** | **`0.000000 Ah`, `0.000000 Wh`**, `SENS:TIME? = 0.000 s`, `I = 0.00 mA` | `0.000000` | **`0.000`** |

---

## 7. `v0.5.2` Phase P4 — 6-Pose `SC7A20` Accelerometer Calibration Survey (Orange Unit)

Measured on the Orange T3 (`0.5.2-scpi`, `[HID]` unplugged, powered from Top USB-C `5 V`, BLE transport, 12-sample motionless averages per pose after automatic `< 18 mg` peak-to-peak stillness gating).

### 7.1 Raw 6-Pose Survey (`SENS:ACC:CAL:CLE` Identity)

| Pose | Raw `ax` (mg) | Raw `ay` (mg) | Raw `az` (mg) | Stdev `(x,y,z)` (mg) | Raw `\|g\|` (mg) | Raw `ORI` (`pitch,roll,tilt`) |
|---|---:|---:|---:|---|---:|---|
| **1 — Flat Screen UP (`+Z`)** | `+3.67` | `-11.25` | **`+1079.25`** | `(3.9, 2.8, 3.4)` | `1079.3` | `0.7, 0.2, 0.7` |
| **2 — Flat Screen DOWN (`-Z`)** | `+27.33` | `+2.58` | **`-917.08`** | `(7.3, 4.7, 9.4)` | `917.5` | `-0.3, 179.1, 179.0` |
| **3 — Top USB UP (`-Y`)** | `+5.67` | **`-1000.00`** | `+107.92` | `(2.5, 2.7, 5.7)` | `1005.8` | `83.7, NAN, 83.7` |
| **4 — Bottom USB UP (`+Y`)** | `+5.25` | **`+995.67`** | `+4.42` | `(6.3, 3.1, 4.8)` | `995.7` | `89.7, NAN, 89.8` |
| **5 — Buttons Edge UP (`+X`)** | **`+1022.33`** | `-6.25` | `+117.08` | `(4.9, 7.4, 9.2)` | `1029.0` | `83.2, NAN, 83.2` |
| **6 — `[HID]` Edge UP (`-X`)** | **`-976.17`** | `-21.25` | `+49.75` | `(7.4, 11.4, 9.8)` | `977.7` | `87.2, NAN, 87.4` |

- **Raw factory bias:** `Z` exhibited a **`+81.08 mg`** zero-g offset (`+1079.25` vs `-917.08 mg`, `161.8 mg` peak-to-peak `|g|` spread), which alone induces up to **`4.65°` systematic tilt error** near `90°` vertical orientations (`POSE 3` `83.7°`, `POSE 5` `83.2°`).
- **Computed 6-pose coefficients (`o = (pos + neg) / 2`, `g = 2000 / (pos - neg)`):**
  - `ox = +23.08 mg`, `oy = -2.17 mg`, `oz = +81.08 mg`
  - `gx = 1.0008`, `gy = 1.0022`, `gz = 1.0018`
  - Applied via `SENSe:ACCel:CALibration 23.08,-2.17,81.08,1.0008,1.0022,1.0018` (verified readback `23.08,-2.17,81.08,1.0008,1.0022,1.0018`, audit event `CFG_IMU_CAL,1,0`).

### 7.2 Calibrated Residuals & Live Verification

| Check | Calibrated `(ax, ay, az)` (mg) | Calibrated `\|g\|` (mg) | `\|g\|` Error | Tilt / Residual Notes |
|---|---|---:|---:|---|
| **Pose 1 (`+Z` flat screen up, back case)** | `(-19.4, -9.1, +1000.0)` | `1000.2` | `+0.02%` | `1.23°` (rear housing/cable lift) |
| **Pose 2 (`-Z` flat front screen glass)** | `(+4.3, +4.8, -1000.0)` | `1000.0` | **`0.00%`** | **`0.366°` (`< 0.5°` true-flat glass)** |
| **Pose 3 (`-Y` top USB up)** | `(-17.4, -1000.0, +26.9)` | `1000.5` | `+0.05%` | `88.46°` (hand/edge alignment) |
| **Pose 4 (`+Y` bottom USB up)** | `(-17.8, +1000.0, -76.8)` | `1003.1` | `+0.31%` | `85.61°` (hanging USB-C cable offset) |
| **Pose 5 (`+X` buttons edge up)** | `(+1000.0, -4.1, +36.1)` | `1000.7` | `+0.07%` | `87.93°` (hand/edge alignment) |
| **Pose 6 (`-X` `[HID]` edge up)** | `(-1000.0, -19.1, -31.4)` | `1000.7` | `+0.07%` | `88.20°` (hand/edge alignment) |
| **Live Verify 1 (`0°` flat screen up)** | `(-22.9, +13.1, +1001.4)` | **`1001.8`** | **`+0.18%`** | `1.51°` (rear case) / `0.10°` norm equiv. |
| **Live Verify 2 (`90°` top USB up, hand-held)** | `(-13.6, -998.0, +86.0)` | **`1001.8`** | **`+0.18%`** | `85.08°` (hand tilt to tap screen) / `0.10°` norm equiv. |
| **Live Verify 3 (`90°` buttons up, hand-held)** | `(+1000.1, +23.6, +79.9)` | **`1003.5`** | **`+0.35%`** | `85.43°` (hand tilt to tap screen) / `0.20°` norm equiv. |

- **Summary:** Applying the 6-pose calibration cuts accelerometer `|g|` error by **~23×** (from `-82.5..+79.3 mg` uncalibrated down to **`0.0..+3.5 mg`**, `<= 0.35%`, equivalent to **`<= 0.20°` intrinsic sensor error** across `0°..90°`), achieving **`0.366°` (`< 0.5°`)** on the flat front screen glass. Larger angles on free-hand vertical taps (`~4.6–4.9°`) and rear-case flat placement (`~1.2–1.5°`) reflect operator/housing tilt rather than sensor bias (confirmed by `|g| = 1001.8–1003.5 mg` throughout).
- **On-Device `T3C1` Flash Persistence (`v0.6.0+`, Recommended):** Run **`CALibration:STORe`** once after `SENSe:ACCel:CALibration` (and optional `SENSe:RIPPle:CALibration`) to persist the unit's calibration directly in on-device NOR flash (`0x1F0000..0x1F1FFF` A/B ping-pong + `0x1FE000` survival vault, auto-loaded on every boot and verifiable via `CALibration:STATus?`).
- **Legacy Pi Gateway Auto-Reload (`/etc/t3-ble-gateway.conf`, `v0.5.2`–`v0.5.3`):** On `v0.5.x` units without on-device `T3C1` storage, `[imu_cal]` in `/etc/t3-ble-gateway.conf` can push RAM coefficients on BLE connect:
  ```ini
  [imu_cal]
  enabled = true
  ox = 23.08
  oy = -2.17
  oz = 81.08
  gx = 1.0008
  gy = 1.0022
  gz = 1.0018
  ```

---

## 8. `v0.6.0` On-Device `T3C1` Flash Calibration & Ripple Calibration Reference

- **Storage Architecture (`firmware/core/t3_nvcal.{h,c}`):**
  - Shrinking `app_area_head[2]` (`VM`) to `32 KiB` (`0x138000..0x13FFFF`, matching SDK `TCFG_VM_SIZE = 32` via `scripts/patch_slot_header.py`) dedicates `0x1F0000..0x1F1FFF` (`2 × 4 KiB` A/B ping-pong sectors) and `0x1FE000..0x1FEFFF` (`4 KiB` survival vault mirror) to fixed **`128 B` `T3C1` IEEE CRC-32 records** (`32` append-only saves per sector before an alternate-sector erase).
  - Writes commit payload bytes `0..123` first and trailing `crc32` (`124..127`) last, followed by a full `128 B` uncached `tzflash_origin_read` readback check. BSP flash hooks hard-reject any read, write, or erase outside `[0x1F0000..0x1F1FFF]` and `[0x1FE000..0x1FEFFF]`.
- **SCPI Workflow:**
  ```text
  SYSTem:TIME:EPOCH 1734868800.000
  SENSe:ACCel:CALibration 23.08,-2.17,81.08,1.0008,1.0022,1.0018
  SENSe:RIPPle:CALibration 1.0000,0.00
  CALibration:STORe
  CALibration:STATus?
  CALibration:OEM?
  ```
