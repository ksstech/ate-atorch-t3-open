> **Historical design record; may not match current code.**

# Phase 1 — Code & JieLi AC707N SDK Investigation

Read-only investigation against:
- Reference repo: `.ref/Open-Atorch-T3` (`b60c326`, gitignored)
- JieLi SDK: `e_badge_707_sdk_200` (`.ref/Open-Atorch-T3/sdk/ac707n/SDK`)
- Baseline build artifacts: `sdk.elf`, `sdk.map`, `symbol_tbl.txt` (built 2026-12-15 on `<build-host>`)
- SCPI library: `third_party/scpi-parser` (`8866159`, BSD-2)

---

## 1. Exact BLE RX Path

| Item | Verified finding | Source citation |
|---|---|---|
| SDK ATT write entry | Weak hook `bt_rcsp_custom_att_write_callback(hdl, con_handle, att_handle, transaction_mode, offset, buffer, buffer_size)` | `SDK/interface/btstack/third_party/rcsp/btstack_rcsp_user.h:165` |
| Implementation (meter build) | Patched into `apps/common/third_party_profile/jieli/rcsp/ble_rcsp_server.c:1258` by `.ref/Open-Atorch-T3/scripts/apply_t3_bsp.py:746-761` | `ble_rcsp_server.c:1258-1266` |
| Handles reaching `t3_ble_on_rx()` | `0x0052` (`0xFFE1` value) and `0x0055` (`0xFFE2` value). Handle `0x0053` (`0xFFE1` CCCD) sets `s_t3_ffe1_notify_en` and calls `check_connetion_updata_deal(connection_handle)`. | `ble_rcsp_server.c:1260-1266` |
| Execution task / context | Runs inside the RTOS **`"btstack"`** task (`priority = 3 + TASK_PRIO_BASE`, stack `768` or `1024` words). | `SDK/apps/watch/app_main.c:80-82` |
| Reference bug found | `s_t3_ffe1_notify_en` is **not cleared** in `HCI_EVENT_DISCONNECTION_COMPLETE`, risking stale notify state across reconnects. Our firmware must reset CCCD flags on disconnect (or use `ATT_OP_AUTO_READ_CCC`). | `ble_rcsp_server.c:611-640` |

**Implication for SCPI:** Do **not** run `SCPI_Input()` or blocking sensor reads inside `btstack`. Copy RX bytes into a ring buffer and post a wake message (`os_taskq_post` / semaphore) to a dedicated SCPI/app task.

---

## 2. Exact BLE TX Path, MTU & Flow Control

| Item | Verified finding | Source citation |
|---|---|---|
| Notify helper | `t3_ble_gatt_notify(data, len)` checks `s_t3_ffe1_notify_en`, then calls `app_ble_att_send_data(rcsp_server_ble_hdl, 0x0052, (u8 *)data, len, ATT_OP_NOTIFY)` (or `rcsp_server_ble_hdl1` if active). | `ble_rcsp_server.c:1294-1305` |
| SDK send API | `ble_cmd_ret_e app_ble_att_send_data(void *_hdl, u16 att_handle, u8 *data, u16 len, att_op_type_e att_op_type)` | `SDK/interface/btstack/third_party/common/app_ble_spp_api.h:85` |
| CCCD-aware notify mode | `ATT_OP_AUTO_READ_CCC = 0` checks peer CCCD automatically; `ATT_OP_NOTIFY = 1` sends without checking CCCD; `ATT_OP_INDICATE = 2` sends indication with ack. | `SDK/interface/btstack/le/att.h:46-48` |
| Local max MTU | `ATT_LOCAL_PAYLOAD_SIZE = 517`, applied via `ble_vendor_set_default_att_mtu(ATT_LOCAL_PAYLOAD_SIZE)`. | `multi_protocol_main.c:32`, `ble_rcsp_server.c:81,1171` |
| Negotiated MTU event | `ATT_EVENT_MTU_EXCHANGE_COMPLETE` (`0xB5`), MTU extracted via `att_event_mtu_exchange_complete_get_MTU(packet)`, routed in `ble_rcsp_multi_common.c`. Effective max notify chunk = `min(negotiated_mtu, 517) - 3` (default `20` B before exchange, up to `514` B after). | `att.h:27`, `btstack_event.h:2296-2306`, `ble_rcsp_multi_common.c:276` |
| TX buffer & flow control | `ATT_SEND_CBUF_SIZE = 1024` (`512*2`). Query free TX bytes with `app_ble_att_vaild_len_get(void *_hdl)`. Full buffer returns `BLE_BUFFER_FULL`. Stack fires `ATT_EVENT_CAN_SEND_NOW` → `can_send_now_wakeup()`. | `multi_protocol_main.c:33`, `app_ble_spp_api.h:88`, `ble_api.h:110`, `ble_rcsp_server.c:424-431,573-575` |

---

## 3. Adding a Second Custom 128-bit UUID GATT Service (Nordic UART Service)

JieLi's ATT table (`rcsp_profile_data[]` in `SDK/apps/common/third_party_profile/multi_protocol_main.c:55-135`) uses BTstack's binary attribute database format. Exact 128-bit UUID encoding verified in `SDK/apps/common/third_party_profile/jieli/trans_data_demo/le_trans_data.h:88-102`:

- All 128-bit UUIDs are stored **little-endian** (reversed byte order).
- `PRIMARY_SERVICE` (128-bit): length `0x18, 0x00` (24 B), flags `0x02, 0x00`, handle (2 B LE), type `0x00, 0x28`, 16-byte UUID (LE).
- `CHARACTERISTIC` (128-bit): length `0x1b, 0x00` (27 B), flags `0x02, 0x00`, handle (2 B LE), type `0x03, 0x28`, props (1 B), value handle (2 B LE), 16-byte UUID (LE).
- `VALUE` (128-bit): length `0x16, 0x00` (22 B), flags `props, 0x02` (`ATT_PROPERTY_UUID128`) or `props, 0x03` (`ATT_PROPERTY_UUID128 | ATT_PROPERTY_DYNAMIC`), handle (2 B LE), 16-byte UUID (LE).
- `CCCD` (`0x2902`): length `0x0a, 0x00` (10 B), flags `0x0a, 0x01`, handle (2 B LE), type `0x02, 0x29`, `0x00, 0x00`.

### Proposed NUS handle allocation (appended after `0x0055` before `0x00, 0x00` END)

| Handle | Attribute | UUID (128-bit) | Properties / Flags |
|---|---|---|---|
| `0x0060` | Primary Service (NUS) | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` | `READ` (`0x02, 0x00`) |
| `0x0061` | Characteristic Decl (RX) | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` | `WRITE \| WRITE_WITHOUT_RESPONSE` (`0x0c`) |
| `0x0062` | Value (RX — host→T3) | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` | `0x0c, 0x03` (DYNAMIC + UUID128) |
| `0x0063` | Characteristic Decl (TX) | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` | `NOTIFY` (`0x10`) |
| `0x0064` | Value (TX — T3→host) | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` | `0x10, 0x02` (NOTIFY + UUID128) |
| `0x0065` | CCCD (TX) | `0x2902` | `0x0a, 0x01` |

- **Routing:** In `bt_rcsp_custom_att_write_callback()`, route `0x0062` to SCPI RX ring buffer and `0x0065` to SCPI notify enable (independent of `0x0052`/`0x0055` ATorch binary telemetry).
- **Advertising:** Legacy ADV payload is 31 B max (Flags 3 B + `0xFFE0` 4 B + Name 8 B = 15 B). A 128-bit NUS UUID requires 18 B (`0x11, 0x07, <16 B>`), which fits in the **31 B Scan Response** (`app_ble_rsp_data_set`), allowing `ble-serial` and WebBLE scanners to discover both services.

---

## 4. Classic SPP in the `meter` Build & BLE vs SPP Assessment

| Item | Verified finding | Source citation |
|---|---|---|
| Config flags | `TCFG_USER_BT_CLASSIC_ENABLE = 1` and `TCFG_BT_SUPPORT_SPP = 1` are **enabled** in the `meter` build (`apply_t3_bsp.py` disables them only for `doom`). | `SDK/apps/watch/board/br35/sdk_config.h:221,240`, `apply_t3_bsp.py:244-253` |
| SDP record | `SDP_RECORD_REGISTER(rcsp_sdp_record_item)` registers `sdp_spp_service_data` (`0x00010004`). | `multi_protocol_main.c:48-52` |
| SPP callbacks | `bredr_handle_register()` registers `spp_data_handler()` (`packet_type`: `1`=connect, `2`=disconnect, `7`=data — currently a stub). Multi-protocol API also exposes `app_spp_hdl_alloc`, `app_spp_data_send`, `app_spp_recieve_callback_register`, `app_spp_state_callback_register`. | `apps/watch/mode/bt/bt.c:235-240`, `bt_event_func.c:272-294`, `app_ble_spp_api.h:112-142` |
| Pairing / discoverability | SSP configured via `bt_set_simple_pair_param(3, 0, 2)` (Just Works / NoInputNoOutput). Discoverable/connectable toggled via `USER_CTRL_WRITE_SCAN_ENABLE` / `USER_CTRL_WRITE_CONN_ENABLE`. | `bt.c:316,1492-1493`, `bt_event_func.c:479-482` |

### BLE vs Classic SPP Comparison (for v1 decision)

| Criterion | BLE (NUS 128-bit GATT) | Classic SPP (RFCOMM) |
|---|---|---|
| Max payload per packet | Up to **514 B** (MTU 517 negotiated; 20 B fallback with chunking) | ~330–990 B RFCOMM frames |
| Pairing / PIN on headless Pi | **None required** (direct GATT connect via `ble-serial`) | Requires BlueZ pairing + trust + `rfcomm` bind/socket |
| Coexistence with `0xFFE0` telemetry | Native (second service on same BLE GATT server) | Separate BR/EDR link; RCSP SPP channel sharing **UNVERIFIED** |
| Radio / RAM overhead | Lower (can even disable unused Classic BT profiles in F1) | Higher (BR/EDR stack + SDP + RFCOMM) |

**Conclusion:** BLE NUS provides equal or better usability and functionality for SCPI over Bluetooth with zero pairing friction. **v1 will target BLE-only**, keeping the transport interface abstract so Classic SPP can be added later if desired.

---

## 5. Measurement Data & Snapshot Architecture

- In reference `.ref/Open-Atorch-T3/projects/t3-meter-fw/src/t3_meter_app.c:88-94, 1322-1505, 1918`:
  - `s_last_v_mv`, `s_last_i_ma`, `s_last_p_mw` are sampled every **100 ms** inside `meter_tick_cb` (LVGL UI timer).
  - `s_last_dp_mv`, `s_last_dm_mv`, `s_last_temp_dc` are updated ~1 Hz; `s_last_baro_pa` periodically; ripple (`t3_bsp_capture_ripple`) on demand.
  - `t3_meter_sample_t` (`shared/t3-bsp/include/t3_bsp.h:17-24`) already exposes full INA226 `raw_bus` (`u16`, 1.25 mV/LSB × divider) and `raw_shunt` (`s16`, 2.5 µV/LSB across 5 mΩ = 0.5 mA/LSB) in addition to `vbus_mv`, `ibus_ma`, `power_mw`.
- SDK RTOS synchronization primitives verified in `SDK/interface/system/os/os_api.h:346,369,380`: `os_mutex_create`, `os_mutex_pend`, `os_mutex_post`, plus task/queue APIs `os_task_create` (`:61`) and `os_taskq_post` (`:139`).
- **F1 Architecture:** Decouple sampling from UI into `core/sampler` (writing an `OS_MUTEX`-protected `t3_meas_snapshot_t` with full INA226 resolution, accumulators, D+/D−, NTC, baro, ripple, and timestamp). Both `ui/` and `proto/` (SCPI) read consistent snapshots without touching I²C/ADC directly.

---

## 6. Memory & Flash Budget

### AC707N Baseline (`sdk.map` & `build_ref_meter.sh`, 2026-12-15)

| Resource | Total / Limit | Reference `meter` (with LVGL) | Free / Margin | Citation |
|---|---|---|---|---|
| Physical SRAM (`RAM_LIMIT_L..H`) | `220 KiB` (`0x100000..0x137000`) | — | — | `sdk.map` (`_RAM_LIMIT_L/H`) |
| Usable `RAM0` (excl. ROM, 2 KiB USB dbg, 512 B UPDATA) | `216.2 KiB` (`0x360b4`) | `.bss` `99.2 KiB` + `.data` `5.7 KiB` + `.data_code` `18.25 KiB` | **`87.75 KiB` free heap** (`_MALLOC_SIZE = 0x15f00`, assert `>= 32 KiB`) | `sdk.map`, `sdk_ld.c:41-55` |
| Cache RAM (`.dcache_ram_bss` / `.icache_ram_bss`) | `24 KiB` / `16 KiB` | Allocated by SDK | — | `sdk.elf` sections 22, 24 |
| App Flash Slot (`0x5000..0x138000`) | `1,228 KiB` (`0x133000`) | `1,148 KiB` (`0x11f000`, **93.2%**, incl. `54,048` B OEM `SDFILE`) | **`~80 KiB` free** | `build_ref_meter.sh` log |

### `scpi-parser` Cost Estimate (Measured `-Os` on host ARM64)

| Component | `.text` | `.data`/`.rodata` | Runtime RAM |
|---|---|---|---|
| `third_party/scpi-parser/libscpi/src/*.c` (9 files) | `28,208 B` (~27.5 KiB) | `2,656 B` (~2.6 KiB, mostly `units.o` tables) | `< 1 KiB` per `scpi_t` context (incl. 256 B input buf + 16-entry error queue) |

**Conclusion:** `scpi-parser` fits comfortably in both RAM and flash even alongside LVGL, and dropping LVGL in **F1** will reclaim substantial additional flash and RAM.

---

## 7. Remaining UNVERIFIED Items (with Verification Steps)

| Item | How to verify |
|---|---|
| Exact `pi32v2` LTO `.text`/`.bss` size of `scpi-parser` and exact flash/RAM freed by omitting LVGL in F1 | Measure from `sdk.map` on first F1 firmware build in Phase 4. |
| Actual negotiated BLE MTU between `<pi-host>` (BlueZ on Debian 13 `trixie` + `ble-serial`) and AC707N `rcsp_server_ble_hdl` | Log `ATT_EVENT_MTU_EXCHANGE_COMPLETE` over USB live-log (`usb_log.py`) during Phase 4 bringup. |
| Whether `app_ble_att_send_data(..., ATT_OP_AUTO_READ_CCC)` honors CCCD on custom 128-bit handle `0x0064` without extra RCSP registration | Test on hardware in Phase 4; fallback is explicit CCCD tracking on `0x0065` cleared on `HCI_EVENT_DISCONNECTION_COMPLETE`. |
| Classic SPP concurrency with RCSP (`0x00010004`) | Out of scope for BLE-only v1; test only if SPP is later requested. |
| BlueZ `bluetoothd` version and `ser2net` / `ble-serial` install on `<pi-host>` | Verify on `<pi-host>` at start of Phase 4. |
