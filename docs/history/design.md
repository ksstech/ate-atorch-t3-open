> **Historical design record; may not match current code.**

# Phase 2 — Firmware & SCPI Architecture Design

> **Scope:** Modular AGPLv3 firmware (`F1`, minimal ST7789V UI initially, LVGL-ready) for ATORCH T3 (JieLi AC707N / BR35), with native IEEE 488.2 / SCPI-99 over BLE (Nordic UART Service), 100 Hz (10 ms) INA226 sampling, and preserved ATorch `0xFFE0` telemetry + USB live-log + recovery paths.

---

## 1. Repository & Layered Firmware Structure (`R1` + `F1`)

```text
ate-atorch-t3-open/
├── firmware/
│   ├── hal/        # AC707N hardware drivers: I2C1 (INA226/SC7A20/baro), GPADC (ripple/D+/D-/NTC), ST7789V, touch, keys
│   ├── core/       # Host-testable: 100 Hz sampler, calibration, accumulators, min/max, atomic measurement snapshot
│   ├── proto/      # Host-testable: SCPI engine (t3_scpi.c/.h on ksstech/scpi) + optional ATorch 36-byte telemetry encoder
│   ├── transport/  # Transport abstraction: BLE NUS SCPI, BLE 0xFFE0 ATorch, future SPP/USB CDC
│   ├── ui/         # Isolated UI behind t3_ui_ops_t: v1 minimal direct ST7789V renderer; LVGL v8 pluggable later
│   └── app/        # AC707N RTOS wiring, task creation, SDK entry hooks
├── vendor/
│   └── open-atorch-t3/   # Selective GPLv3 low-level glue (only if borrowed; retains upstream notices per AGPLv3 §13)
├── third_party/
│   ├── scpi/             # ksstech/scpi table-driven SCPI core submodule (public, pinned 1f70b3a)
│   └── jl-uboot-tool/    # MIT submodule (pinned dc88946)
├── tests/
│   └── host/             # Native macOS/Linux unit tests + TCP SCPI server for PyVISA testing (Phase 3)
├── scripts/              # Linux-native build, SDK fetch, UBOOT probe, backup, pack scripts
└── docs/scpi/            # All project docs, memory, investigation, design, runbook, Pi gateway guide
```

### UI Isolation (`F1` with Future LVGL Option)
`ui/` consumes only read-only `t3_meas_snapshot_t` snapshots and emits high-level user actions (`zero_current`, `reset_accumulators`, `toggle_ble`, `enter_uboot`) via `t3_ui_ops_t`. Neither `core/`, `proto/`, nor `transport/` depends on LVGL or display code.
- **v1:** lightweight direct RGB565 ST7789V status UI (V, I, W, Ah, Wh, D+/D−, temp, BLE/SCPI link state, last SCPI error). Saves substantial flash/RAM over the 93.2%-full LVGL baseline.
- **Future:** swap in an LVGL v8 backend implementing the same `t3_ui_ops_t` without modifying `hal/`, `core/`, `proto/`, or `transport/`.

---

## 2. RTOS, CPU Cores, and 10 ms Sampling Feasibility

### 2.1 RTOS Options (Verified against `e_badge_707_sdk_200`)

| Option | Technical Reality | Recommendation |
|---|---|---|
| **Built-in SDK RTOS (JieLi uC/OS-II in `system.a`)** | `SDK/Makefile:116` compiles with `-DCONFIG_UCOS_ENABLE`; `OS_TICKS_PER_SEC = 100` (10 ms tick, `os_type.h:5`). Precompiled `system.a`, `btstack.a`, `btctrler.a` link directly against `os_api.h` (`os_task_create`, `os_taskq_post/pend`, `OS_MUTEX`, `OS_SEM`, `sys_timer_add`). | **Use for AC707N target.** Wrap `core/` + `proto/` behind a minimal OS shim (`t3_lock`/`t3_unlock`, `t3_time_ms`) so host tests need no RTOS. |
| **Standalone FreeRTOS** | `os_type.h:34` has a `CONFIG_FREE_RTOS_ENABLE` branch, but **no FreeRTOS source or library ships in `e_badge_707_sdk_200`**. Replacing `system.a` breaks linkage with proprietary BLE/BT/power blobs. | **Reject** for AC707N target (not linkable with JieLi BLE blobs). |

### 2.2 Offloading INA226 to Spare / Low-Power Core?

| Hardware Block | Verified Finding | Recommendation |
|---|---|---|
| Main CPU (`pi32v2`, up to 288 MHz) | `SDK/interface/driver/cpu/br35/asm/cpu.h:41`: `#define CPU_CORE_NUM 1` (single-core). | Run dedicated `t3_sampler` RTOS task here. |
| Low-power co-processor (`P11`) | Ships only as closed binary `SDK/cpu/br35/tools/p11_code.bin`; no P11 source or compiler in `e_badge_707_sdk_200` (`user_p11_cmd.h` only posts IPC to pre-baked P11 firmware). | **Reject** (closed blob, and unnecessary on a 288 MHz USB-powered MCU). |

### 2.3 10 ms (100 Hz) INA226 Sampling Design

- **INA226 `CONFIG` (`0x00`) register:**
  - Reference `t3_board.h:34` uses `0x4527` (`AVG=16`, `VBUSCT=1.1 ms`, `VSHCT=1.1 ms` → `35.2 ms` per conversion, ~28.4 Hz). Polling at 10 ms with `0x4527` would read duplicate samples.
  - **New default `0x4327`:** `AVG=4`, `VBUSCT=1.1 ms`, `VSHCT=1.1 ms`, continuous Shunt+Bus → **`8.8 ms` per fresh conversion (~113.6 Hz)** — every 10 ms poll gets a fresh, 4× averaged reading.
  - Configurable via SCPI `SENSe:AVERage:COUNt <1|4|16|64|128>` (updates INA226 `CONFIG` bits 11–9 cleanly).
- **I²C1 bus ownership & speed:**
  - `INA226` (`0x40`), `SC7A20` (`0x19`), and `ENS220`/`BMP280` (`0x20`/`0x77`) share I²C1 (`PB02`/`PB01`).
  - **Single bus owner:** only `t3_sampler` touches I²C1 (zero bus contention).
  - Actual bus driver (`vendor/open-atorch-t3/include/t3_board.h:24`): bit-banged soft-I²C (`udelay(5)` ≈ 100 kHz, ~1 ms per INA226 VBUS+SHUNT read). Elapsed-ms scheduling (`t3_sampler.c`) prevents drift in the 10 Hz / 5 Hz / 2 Hz sub-rates, and `max_loop_ms` tracks worst-case iteration duration.
- **Sampling schedule inside `t3_sampler` (10 ms period = 1 OS tick):**
  - Every **10 ms (100 Hz):** read INA226 `VBUS` + `SHUNT`, apply OEM/user calibration + zero offset, integrate Ah/Wh (`dt = 10 ms` → 10× finer integration on pulsed loads than reference 100 ms), update min/max, publish snapshot under `OS_MUTEX`.
  - Every **100 ms (10 Hz):** read USB D+/D− GPADC and NTC temperature.
  - Every **500 ms (2 Hz):** read barometer (`ENS220`/`BMP280`) and optional `SC7A20`.
  - **On demand (SCPI query or UI page):** 256-sample `PA10` ripple capture + zero-crossing frequency estimate (cached with timestamp; re-captured if older than 200 ms on `MEAS:VOLT:RIPP?` / `MEAS:FREQ:RIPP?`; amplitude/frequency scale UNVERIFIED against oscilloscope).

### 2.4 Task & Concurrency Architecture

| Task | Priority (relative) | Responsibility | Sync / IPC |
|---|---|---|---|
| `btctrler` (SDK) | Highest (`4 + base`) | BLE radio / link layer | SDK internal |
| `btstack` (SDK) | High (`3 + base`) | ATT/GATT callbacks (`0x0052`/`0x0055`/`0x0062`/`0x0065`), MTU, `ATT_EVENT_CAN_SEND_NOW` | Pushes NUS RX bytes into lock-free/IRQ-safe SPSC ring buffer (512 B) + posts semaphore to `t3_scpi`. **Never** parses SCPI or touches I²C. |
| `t3_sampler` | Medium-High (`2 + base`) | Exclusive I²C1 & GPADC owner; 10 ms INA226 loop + accumulators | Writes `t3_meas_snapshot_t` under `OS_MUTEX` (hold time < 20 µs); accepts control requests (zero-current, reset bank, set AVG, trigger ripple) via atomic flags / queue. |
| `t3_scpi` | Medium (`1 + base`) | Line framing, `scpi-parser` execution, chunked BLE TX | Reads `t3_meas_snapshot_t` under `OS_MUTEX`; sends responses via `t3_transport_write()`. |
| `t3_ui` | Low (`0 + base`) | Direct ST7789V display refresh (10–20 Hz), buttons, touch | Reads `t3_meas_snapshot_t` under `OS_MUTEX`; sends 1 Hz ATorch `0xFFE0` telemetry if enabled. |

---

## 3. Measurement Snapshot Interface (`firmware/core/t3_meas.h`)

```c
typedef struct {
    uint32_t seq;             /* monotonic sequence number */
    uint32_t timestamp_ms;    /* monotonic uptime ms */
    uint8_t  ina_valid;
    uint8_t  baro_valid;
    uint8_t  ripple_valid;
    uint8_t  active_bank;     /* 0 = A, 1 = B */

    /* Full-resolution INA226 (calibrated) */
    int32_t  vbus_uv;         /* microvolts */
    int32_t  ibus_ua;         /* microamps, signed */
    int64_t  power_uw;        /* microwatts (vbus * |ibus|) */
    uint16_t raw_bus;         /* INA226 reg 0x02 */
    int16_t  raw_shunt;       /* INA226 reg 0x01 */
    uint16_t ina_avg_count;   /* active INA226 AVG setting (default 4) */

    /* Running session extrema */
    int32_t  vbus_min_uv;
    int32_t  vbus_max_uv;
    int32_t  ibus_max_ua;
    int64_t  power_max_uw;

    /* Active bank accumulators (10 ms integration) */
    uint64_t charge_uas;      /* microamp-seconds -> Ah = charge_uas / 3.6e9 */
    uint64_t energy_uws;      /* microwatt-seconds -> Wh = energy_uws / 3.6e9 */
    uint32_t active_time_ms;  /* ms with |I| > threshold */

    /* Auxiliary sensors */
    int32_t  dp_uv;           /* USB D+ microvolts */
    int32_t  dm_uv;           /* USB D- microvolts */
    int16_t  temp_deci_c;     /* NTC in 0.1 C */
    uint32_t pressure_pa;     /* barometer in Pa (0 if absent) */
    uint32_t ripple_vpp_uv;   /* ripple peak-to-peak uV */
    uint32_t ripple_freq_hz;  /* dominant FFT frequency Hz */
} t3_meas_snapshot_t;
```

---

## 4. Transport Abstraction & BLE NUS Service

### 4.1 Transport & Line Framing (`firmware/proto/t3_scpi.h`)
- **Core engine:** `third_party/scpi` (`ksstech/scpi`, `1f70b3a`): `scpi.c` + `scpi_ieee.c` + `scpi_line.c`, compiled with `-DscpiLINE_MAX=256 -DscpiREPLY_MAX=256` (zero `malloc`/`free`, ~18.2 KiB `.text` total incl. T3 table).
- **Channel model:** Each transport gets a `t3_scpi_chan_t` (`scpi_t` + `scpi_asm_t`) with its own isolated error queue & IEEE 488.2 status registers (shipped build uses `scpiCHAN_MAX = 1`).
- **Line buffering (`scpi_line.c`):**
  - `CR`, `LF`, or `CR LF` terminates a line; empty lines are ignored; backspace (`0x08`/`0x7F`) edits; control chars (`< 0x20` except `\t`) reject with `-102, "Syntax error"`.
  - Lines exceeding `scpiLINE_MAX` (256 chars) discard until EOL and queue **`-363, "Input buffer overrun"`** (no partial execution).
  - Multiple semicolon-separated commands on one line (`MEAS:VOLT?;:MEAS:CURR?`) are handled natively.
  - Reply rule: every query produces one `\n`-terminated line (failed query emits empty `\n` + queues error).

### 4.2 BLE Nordic UART Service (NUS)
- **ATT table (`multi_protocol_main.c`, appended after `0x0055`):**
  - `0x0060`: Primary Service `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`
  - `0x0061` / `0x0062`: NUS RX `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` (`WRITE | WRITE_WITHOUT_RESPONSE | DYNAMIC`)
  - `0x0063` / `0x0064`: NUS TX `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` (`NOTIFY`)
  - `0x0065`: NUS TX CCCD (`0x2902`)
- **MTU & TX Chunking:**
  - Track negotiated MTU per connection from `ATT_EVENT_MTU_EXCHANGE_COMPLETE` (`default = 23`, clamped to `ATT_LOCAL_PAYLOAD_SIZE = 517`); `chunk_max = min(mtu - 3, 244)` (`20..244` B, matching `t3_ble_scpi.c:120`).
  - Buffer a complete SCPI response (up to 256 B) and flush in chunks of `chunk_max` via `app_ble_att_send_data(hdl, 0x0064, chunk, n, ATT_OP_NOTIFY)`.
  - **Flow control:** Before each chunk, check `app_ble_att_vaild_len_get(hdl)` and handle `BLE_BUFFER_FULL` by waiting on a semaphore signaled by `can_send_now_wakeup()` (`ATT_EVENT_CAN_SEND_NOW`), with a 500 ms safety timeout (drop remainder & log if peer stalls).
  - **Notifications disabled / disconnected:** If `s_nus_tx_notify_en == 0` or connection handle is `0`, drop TX bytes cleanly without blocking. Clear both `s_nus_tx_notify_en` and `s_ffe1_notify_en` and reset MTU to `23` on `HCI_EVENT_DISCONNECTION_COMPLETE`.
- **Coexistence & Advertising:**
  - `0xFFE0` (`0x0050`–`0x0055`, 36-byte ATorch telemetry @ 1 Hz + 10-byte ATorch RX) remains fully functional and independent of NUS (`0x0060`–`0x0065`).
  - ADV packet (15 / 31 B): `Flags (0x06)` + `16-bit UUID 0xFFE0` + `Complete Local Name "T3_MTR"`.
  - Scan Response (26 / 31 B): `128-bit UUID 6E400001-...` (18 B) + `Shortened/Complete Name "T3_MTR"` (8 B).
- **Classic SPP:** Out of scope for BLE-only v1 (per Phase 1 conclusion); `t3_scpi_transport_t` remains transport-agnostic if SPP is ever added.

---

## 5. SCPI Command Set, Formats, and Error Codes

All numeric responses use plain decimal SI base units without unit suffixes (SCPI-99 standard), terminated with `\n`.

### 5.1 IEEE 488.2 & SCPI Mandatory Commands

| Command | Response / Action |
|---|---|
| `*IDN?` | `ATORCH,T3,<serial>,<fw-version>` (e.g. `ATORCH,T3,000001,0.1.0-scpi`) |
| `*RST` | Reset transient SCPI/measurement settings to defaults (AVG=4, clears session min/max; does **not** wipe calibration or reboot) |
| `*CLS` | Clear status registers and SCPI error queue |
| `*ESE <n>`, `*ESE?`, `*ESR?` | Standard Event Status Enable / Register (`scpi-parser` built-in) |
| `*OPC`, `*OPC?` | Operation Complete (`*OPC?` returns `1`) |
| `*SRE <n>`, `*SRE?`, `*STB?` | Service Request Enable / Status Byte (`scpi-parser` built-in) |
| `*TST?` | Self-test: returns `0` if INA226 online & snapshot valid, `1` otherwise |
| `*WAI` | Wait-to-continue (no-op for synchronous commands) |
| `SYSTem:ERRor[:NEXT]?` | Pop next error (`0,"No error"` when empty) |
| `SYSTem:ERRor:COUNt?` | Number of unread errors in queue |
| `SYSTem:VERSion?` | `1999.0` |
| `SYSTem:UPTime?` | Monotonic uptime in seconds (`%.3f`; `uint32_t` ms wraps at `49.7 days`) |
| `SYSTem:COMMunicate:BLE:STATe?` | `CONNECTED,MTU=<n>,NOTIFY=<0|1>` or `DISCONNECTED` |

### 5.2 Measurement & Sense Commands

| Command | Unit | Format | Notes / Error Conditions |
|---|---|---|---|
| `MEASure:VOLTage[:DC]?` | V | `%.6f` | Full INA226 resolution (`vbus_uv * 1e-6`) |
| `MEASure:CURRent[:DC]?` | A | `%.6f` | Signed (`ibus_ua * 1e-6`) |
| `MEASure:POWer?` | W | `%.6f` | `power_uw * 1e-6` |
| `MEASure:RESistance?` | Ω | `%.4f` | `|V / I|`; pushes `-200,"Execution error"` if `|I| < 1 mA` |
| `MEASure:VOLTage:MINimum?` | V | `%.6f` | Session min VBUS |
| `MEASure:VOLTage:MAXimum?` | V | `%.6f` | Session max VBUS |
| `MEASure:CURRent:MAXimum?` | A | `%.6f` | Session max `|I|` |
| `MEASure:POWer:MAXimum?` | W | `%.6f` | Session max power |
| `MEASure:VOLTage:RIPPle?` | V | `%.6f` | `PA10` 256-sample Vpp (triggers capture if stale > 200 ms) |
| `MEASure:FREQuency:RIPPle?` | Hz | `%.1f` | Zero-crossing frequency estimate (UNVERIFIED against scope) |
| `MEASure:VOLTage:DPLus?` | V | `%.4f` | USB D+ voltage |
| `MEASure:VOLTage:DMINus?` | V | `%.4f` | USB D− voltage |
| `MEASure:TEMPerature?` | °C | `%.1f` | NTC temperature |
| `MEASure:PRESsure?` | hPa | `%.2f` | Barometer; pushes `-241,"Hardware missing"` if no baro detected |
| `SENSe:CHARge?` | Ah | `%.6f` | Active bank accumulated charge |
| `SENSe:ENERgy?` | Wh | `%.6f` | Active bank accumulated energy |
| `SENSe:TIME?` | s | `%.3f` | Active bank active-load runtime |
| `SENSe:ACCumulator:RESet` | — | — | Resets active bank Ah, Wh, active time, and session min/max |
| `SENSe:CURRent:ZERO` | — | — | Captures current no-load INA226 shunt offset into `ibus_zero_ua` |
| `SENSe:AVERage:COUNt <n>` | — | — | Sets INA226 AVG (`1`, `4`, `16`, `64`, `128`); `-222,"Data out of range"` otherwise |
| `SENSe:AVERage:COUNt?` | — | `%u` | Returns active INA226 AVG count (default `4`) |
| `FETCh?` | CSV | 8 fields | `V,A,W,Ah,Wh,D+,D-,C` (e.g. `5.012345,1.234500,6.187740,0.123456,0.618900,0.6012,0.5988,31.4`) |

### 5.3 Standard SCPI Error Codes Used
- `0, "No error"`
- `-100`..`-199`: Command/syntax errors (generated by `scpi-parser`)
- `-200, "Execution error"` (`MEAS:RES?` with `|I| < 1 mA`, or INA226 read failure)
- `-222, "Data out of range"` (invalid `SENSe:AVERage:COUNt`)
- `-241, "Hardware missing"` (`MEAS:PRES?` when neither ENS220 nor BMP280 is present)
- `-363, "Input buffer overrun"` (line > 255 bytes before `\n`)

---

## 6. Persistence & Calibration Protection

- **Hard rule:** Never write to raw VM flash (`0x138000..`), BTIF, EXIF, or `key_mac`.
- **OEM calibration:** Read-only at boot via `t3_bsp_read_oem_cal()`.
- **User settings (v1):** Zero-current offset (`ibus_zero_ua`) and INA226 `AVG` count are kept in RAM in v1 (reset on reboot). If persistence is desired later, only an audited unused `syscfg` user ID (`syscfg_write` / `syscfg_read`) will be used after verifying the SDK `syscfg_id.h` table does not collide with any OEM key.

---

## 7. Licensing & Attribution

- **This repository (`firmware/`, `scripts/`, `tests/`, `docs/`):** **GNU Affero General Public License v3.0 (AGPLv3)** ([LICENSE](../../LICENSE)) plus an explicit **AGPLv3 Section 7 Additional Permission (JieLi SDK Linking Exception)** permitting compilation and linking with the locally fetched proprietary JieLi AC707N / BR35 SDK (`e_badge_707_sdk_200`) and distribution of resulting firmware binaries, provided all AGPLv3/GPLv3 source components remain under their respective licenses.
- **Submodules:**
  - `third_party/scpi`: `https://github.com/ksstech/scpi.git` (public, KSS Technologies, MIT).
  - `third_party/jl-uboot-tool`: MIT (`third_party/jl-uboot-tool/LICENSE`).
- **Selective reference borrowing (`R1`):** Any file copied from `Open-Atorch-T3` is placed in `vendor/open-atorch-t3/` with its original GPLv3 header and copyright notice intact (combined under AGPLv3 §13, [LICENSE](../../LICENSE#L540-L559)). `README.md` credits `https://github.com/ThomasSebastianLE/Open-Atorch-T3`.
