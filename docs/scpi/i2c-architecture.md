# ATORCH T3 (AC707N / BR35) — I²C Hardware, Bus Topology & Utilization Reference

**Applies to:** `v0.4.0–v0.5.2`  
**Date:** 2026-12-16 (updated 2026-12-18)  
**Verified Against:** JieLi `e_badge_707_sdk_200` (commit `d0167685d032`), `vendor/open-atorch-t3/` (`b60c326`), live ATORCH T3 hardware.

---

## 1. AC707N / BR35 Silicon I²C Controllers

Verified in `SDK/interface/driver/cpu/br35/asm/iic_hw.h:4-18`, `SDK/interface/driver/iic_api.h:61-75`, `SDK/interface/driver/cpu/br35/asm/io_omap.h:31-32`, `io_imap.h:73-74`, and `SDK/apps/watch/board/br35/board_ac707n_demo/board_ac707n_demo.c:269-287`:

| Controller Enum | Silicon Domain | Pin Routing Capability | SDK Config (`sdk_config.h:91-96`) | Main-CPU Access API |
|---|---|---|---|---|
| **`HW_IIC_0`** | Main `pi32v2` CPU | Full general GPIO crossbar (`FO_IIC0_SCL` / `FO_IIC0_SDA` / `FI_IIC0_SCL` / `FI_IIC0_SDA`) — routable to any PA/PB/PC pin | `PA06` SCL / `PA05` SDA @ `100 kHz` (`hw_iic_cfg_const[0]`) | `hw_iic_init(HW_IIC_0, ...)`, `hw_i2c_master_read_nbytes_from_device_reg()`, `hw_i2c_master_write_nbytes_to_device_reg()` |
| **`HW_P11_IIC_0`** | `P11` low-power domain (`P11_HW_IIC_NUM = 1`) | P11 PB crossbar (`P11_FO_IIC_SCL` / `P11_FO_IIC_SDA` on `PB0..PB8`, `p11_io_omap.h:13-30`) | `PB02` SCL / `PB01` SDA @ `100 kHz` (`hw_iic_cfg_const[1]`, aliased to `TCFG_HW_I2C1_*`) | **Verified blocked when `TCFG_SENSOR_HUB_P11 == DISABLE`:** linked `hw_iic_init()` (`iic_hw_v2.c:147-149`, `sdk.lst:c07a2bc..c07a2ce`) checks `(P11_IIC->CON & 3) == 3` and returns `IIC_ERROR_NO_INIT (-2)` if P11 did not enable `P11_IIC`. |
| **`HW_IIC_1`** | *Not present on BR35* | Commented out in `iic_hw.h:13`; `HW_P11_IIC_0` serves as the 2nd hardware controller | Aliased to `HW_P11_IIC_0` (`board_ac707n_demo_cfg.h:347-349`) | — |

**Board electrical defaults (`board_ac707n_demo.c:273-286`):**
- `io_mode = PORT_INPUT_PULLUP_10K` (internal 10 kΩ pull-up in addition to PCB external pull-ups)
- `hdrive = PORT_DRIVE_STRENGT_2p4mA`
- `io_filter = 1` (hardware glitch filter `< 1 * Tiic_baud_clk`)
- Stock OEM `V2.0.4` firmware runs `PA06/PA05` at `100 kHz` and `PB02/PB01` at **`400 kHz`** (`Open-Atorch-T3` `agents.md` at commit `b60c326`), confirming the T3 PCB pull-ups and trace capacitance support `400 kHz` Fast-Mode cleanly.

---

## 2. Physical Buses & Attached I²C Devices

### Bus 0 — Capacitive Touch (`PA06` SCL / `PA05` SDA)
| Device | 7-Bit Addr | ID / Verify Register | Max I²C Spec | Aux Pins | Role & Access Pattern |
|---|---:|---|---:|---|---|
| **Hynitron `CST816D`** | `0x15` | `0xA7` (Chip ID) | `400 kHz` | `PA02` RST, `PB08` INT (falling IRQ) | Interrupt-driven 5-byte coordinate read (`0x02..0x06`) only while touched (0% idle, ~60 Hz peak drag). |

### Bus 1 — Power & Environmental Sensors (`PB02` SCL / `PB01` SDA)
| Device | 7-Bit Addr | ID / Verify Register | Max I²C Spec | `v0.3.0` Rate | `v0.4.0+` Rate | Role & Access Pattern |
|---|---:|---|---:|---:|---:|---|
| **TI `INA226`** | `0x40` | `0xFF` (`DIE_ID = 0x2260`) | `2.94 MHz` (HS) | `100 Hz` (nominal 10 ms) | `100 Hz` | 2 × 16-bit reg reads (`0x02` VBUS, `0x01` SHUNT; `CONFIG=0x4327`, `AVG=4`, `8.8 ms` conv). |
| **Silan `SC7A20`** | `0x19` (SDO=VDD) | `0x0F` (`WHOAMI = 0x11`) | `400 kHz` | `5 Hz` (single sample) | **`400 Hz` HW FIFO** (VIB on, batched single-lock 6 B `0xA8` frames in `v0.5.2`) / **`25 Hz`** on `ATT` page (`v0.5.1`) / `5 Hz` idle | Supports `400 Hz` HR (`0x20=0x77`) + 32-sample Stream FIFO (`0x24=0x40`, `0x2E=0x8F`, `0x2F` count). **Verified silicon erratum:** unlike ST `LIS3DH`, Silan `SC7A20` does **not** wrap `0x2D → 0x28` on contiguous reads `> 6 B` from `0x28\|0x80` (verified on T3 hardware and confirmed in JieLi SDK `sc7a20.c:128-129`); each FIFO frame must be read as a 6-byte `0xA8` transfer inside one locked Bus 1 session. |
| **ScioSense `ENS220`** *(variant A)* | `0x20` | `0x00..0x01` / `0x14` STATUS | `1 MHz` (Fm+) | `2 Hz` | `2 Hz` | 6-byte pressure + temp read + trigger every `500 ms`. |
| **Bosch `BMP280`** *(variant B)* | `0x77` | `0xD0` (`ID = 0x58`) | `3.4 MHz` | `2 Hz` | `2 Hz` | 6-byte pressure + temp burst every `500 ms` (only one of ENS220 / BMP280 populated per unit). |

**Common maximum bus frequency on Bus 1 (`PB02/PB01`):** **`400 kHz`** (bounded by `SC7A20` Fast-Mode max; all other Bus 1 devices support `>= 1 MHz`).

---

## 3. Why `v0.3.0` Used Soft-I²C & Why `P11` Offloading Was Rejected

1. **Why `v0.3.0` used Soft-I²C (`soft_i2c_*` in `vendor/open-atorch-t3/src/t3_bsp.c`):**
   - Borrowed from upstream `Open-Atorch-T3`, which implemented one minimal bit-banged `soft_i2c` driver (`udelay(5)` half-period + `gpio_set_mode()`/`gpio_read()` call overhead → effective **`~75–85 kHz`** SCL at boot) for both Bus 0 and Bus 1 to avoid SDK peripheral table setup.
   - Both hardware controllers (`HW_IIC_0` and `HW_P11_IIC_0`) were unused in `v0.3.0`.
2. **Why offloading `SC7A20` to `P11` co-processor firmware was rejected:**
   - `p11_code.bin` (`10,380 B`) is a closed proprietary binary with no source or P11 compiler in `e_badge_707_sdk_200`.
   - `INA226`, `SC7A20`, and `ENS220`/`BMP280` share the **same physical `PB02/PB01` pins**. Independent P11 polling of `SC7A20` would collide with main-CPU `INA226` polling unless every sensor transaction were proxied through P11 IPC.
   - Using **`HW_IIC_0` directly from the main CPU** + **`SC7A20`'s on-chip 32-sample hardware FIFO @ 400 Hz** gives full `400 Hz` sampling (`200 Hz` Nyquist = `12,000 RPM`) with **zero P11 blob changes** and **100% single-owner (`t3_sampler`) bus exclusivity**.

---

## 4. Bus Timing & Utilization Analysis (Measured vs Theoretical)

Live `v0.4.0` measurements on ATORCH T3 revealed that SDK `udelay()` scales long after AC707N dynamic clock scaling (just as `timer_get_ms()` did in `v0.3.0`), making bit-banged `soft_i2c` roughly **7× slower than nominal**:
- **Measured `soft_i2c` (`udelay(5)`):** INA226 2×16-bit read = **`8,795 µs`** (`~11 kHz` effective throughput, 100% CPU busy-wait — directly explaining `v0.3.0`'s `LMAX = 15–17 ms`). BUS0 `CST816D` 2-transaction stress iteration (`0xA7` + 5 B `0x02`) = `10,049 µs` (**`~5 ms` per touch read** in the UI task when a finger is touching).
- **Measured `HW_IIC_0` polling @ `400 kHz`:** INA226 2×16-bit read = **`522 µs`** (`525–528 µs` steady-state in both BLE-idle and BLE-active clock states — **`16.8×` faster** than Soft-I²C). Comparing `HW0 @ 100 kHz` (`1,262 µs`) vs `HW0 @ 400 kHz` (`522 µs`) gives delta `740 µs` vs theoretical `720 µs` for 96 extra bit-periods = **`389 kHz` actual SCL wire clock**; the remaining `~280 µs` fixed overhead is SDK `udelay()` inside `iic_hw_v2.c:478,516,577,660`.

| Workload | Wire Bytes | Measured Soft-I²C Time | Soft-I²C Util | Measured / Projected `HW0` (400 kHz) Time | `HW0` Util |
|---|---:|---:|---:|---:|---:|
| `INA226` VBUS + SHUNT @ `100 Hz` (2 reg reads) | `10 B` (`96 bits`) | **`8.80 ms`** *(measured)* | **`88%` of 10 ms** *(bottlenecked)* | **`0.52 ms`** *(measured)* | **`5.2%`** |
| `SC7A20` @ `5 Hz` *(single sample)* | `9 B` | `~7.0 ms` *(est.)* | `3.5%` | **`~0.42 ms`** *(from 1.65 ms BUS1 iter)* | `0.2%` |
| `SC7A20` @ `400 Hz` FIFO *(10-sample burst @ `40 Hz` = every 25 ms)* | `66 B` | `~50 ms` *(unviable)* | `>100%` | `~1.8 ms` *(proj., 1 multi-byte burst)* | **`~7.2%`** |
| `ENS220` / `BMP280` @ `2 Hz` | `12 B` | `~8.0 ms` *(est.)* | `1.6%` | `~0.55 ms` | `0.1%` |
| **Bus 1 Total — `v0.3.0` / P0 (100 Hz INA + 5 Hz IMU + 2 Hz Baro)** | — | `LMAX = 16 ms` *(measured)* | — | **`LMAX = 4 ms`** *(measured 10-min soak)* | **`5.5%`** |
| **Bus 1 Total — `v0.4` P4 (100 Hz INA + 400 Hz IMU FIFO + 2 Hz Baro)** | — | Unviable | — | — | **`~12.7%`** |
| **Bus 0 Touch (`CST816D`, `SOFT` @ 100 kHz, event-driven)** | `8 B` | **`~5.0 ms`** *(measured `10.05 ms` / 2 xfers)* | `0%` idle / ~30% peak 60 Hz drag | `0.74 ms` (`HW0 @ 100 kHz`, measured `1.49 ms` / 2 xfers) | — |

---

## 5. Hardware I²C Migration & Verified Topology (`v0.4` Phase 0)

Live P0 silicon & disassembly verification (`sdk.lst:c07a210..c07a2d8`) established three decisive facts:
1. **`HW_P11_IIC_0` requires P11 initialization:** `hw_iic_init(HW_P11_IIC_0, ...)` (`iic_hw_v2.c:147-149`) rejects initialization with `IIC_ERROR_NO_INIT (-2)` whenever `TCFG_SENSOR_HUB_P11 == DISABLE`.
2. **`HW_IIC_0` has no clock-change callback:** `hw_iic_set_baud()` (`iic_hw_v2.c:92-110`) computes `BAUD = clk_lsb / (2 * baud)` once at init (`clock.c:741`). Our BSP registers `LSB_CRITICAL_HANDLE_REG` (`SDK/interface/driver/clock.h:143`) and refreshes `hw_iic_set_baud()` under the bus mutex whenever `lsb`/`sys` changes.
3. **ISR vs Polling overhead:** `hw_i2c_master_read_nbytes_from_device_reg(HW_IIC_0, ...)` uses `hw_iic_master_isr_transmit_cfg()` (`os_sem_create/pend/del` per transfer), adding `~368 µs` of OS overhead per 2-register INA226 read (`608 µs` vs `1,331 µs` at `400` vs `100 kHz` — delta `723 µs` vs theoretical `720 µs` = `398.3 kHz` wire clock). Using the SDK polling primitives (`hw_iic_start`/`tx_byte`/`read_buf`/`stop`, `.ie_en = 0`) eliminates that `368 µs` overhead.

**Adopted default topology:**
- **Bus 1 (`PB02/PB01`, high-duty sensors `INA226` + `SC7A20` + `ENS220`/`BMP280`):** **`HW_IIC_0` (`HW0`) @ `400 kHz` polling** (automatic boot fallback to `SOFT @ 100 kHz` if init/probe fails).
- **Bus 0 (`PA06/PA05`, event-driven `CST816D` touch):** **`SOFT` @ `100 kHz`** (`0%` idle CPU when untouched; `DIAG:I2C:MODE BUS0,HW0,100` remains available in DIAGS builds with exclusive crossbar pin release via `gpio_disable_function`).
