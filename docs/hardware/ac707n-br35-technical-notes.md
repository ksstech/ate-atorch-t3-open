# ATORCH T3 (JieLi AC707N / BR35) — Consolidated MCU & Hardware Technical Reference

**Last Updated:** 2026-12-21  
**Firmware Baseline:** `v0.5.3` (`0.5.3-scpi`, `ate-atorch-t3-open`)  
**Upstream SDK:** JieLi `e_badge_707_sdk_200` (pinned commit `d0167685d032`), `vendor/open-atorch-t3/` (`b60c326`)

This document consolidates all verified **AC707N / BR35** silicon, peripheral, clock-tree, memory, display, audio, I²C, BLE, flash, and SDK runtime findings discovered through ELF/disassembly analysis and live hardware characterization on the ATORCH T3.

---

## 1. SoC Identity, Core, Toolchain & Co-Processor

| Property | Verified Value |
|---|---|
| **SoC / Family** | JieLi **AC707N** (architecture codename **BR35**) |
| **Main CPU ISA** | JieLi `pi32v2` (32-bit RISC/DSP, little-endian, LLVM/clang + gold LTO) |
| **Chip Key (UBOOT)** | `0x8D07` |
| **SPI NOR Flash** | `2 MiB` internal/external SPI0 NOR, JEDEC ID `0x856015` (Puya P25Q16H) |
| **USB Bootloader / Hook** | Running custom firmware (`v0.5.1+`) enumerates USB `0483:5B50` (confirmed via `lsusb`): upstream `apply_t3_bsp.py` sets base `idProduct = 0x5750` in `descriptor.c`, and the JieLi SDK's `user_setup.c` (`get_device_descriptor` response) adds `i + 1` to the high byte `tx_payload[11]` for each active USB class bit (`HID_CLASS` = `BIT(3)` → `0x57 + 4 = 0x5B` → `0x5B50`). Stock APP and HID-IAP use `0483:5750`; `t3_uboot_probe.py` accepts both. EP0 probe returns `8 × 0xFF`, reboot trigger enters `BR35 UBOOT1.00` SCSI mass-storage loader (`/dev/sg*`). |
| **Low-Power Co-Processor (`P11`)** | Separate low-power core loaded from closed OEM binary `p11_code.bin` (`10,380 B`, no source or compiler in SDK). Disabled (`TCFG_SENSOR_HUB_P11 == DISABLE`) in this firmware. |
| **Pristine SDK Policy** | `scripts/fetch_sdk.py --verify-only` validates 7 pinned upstream SDK files against `scripts/sdk_manifest.sha256` (checking `.t3orig` backups when overlays are active). All BSP/app changes are applied at build time via `.ref/Open-Atorch-T3/scripts/apply_t3_bsp.py --project meter` (called by `scripts/apply_f1_overlay.py`). |

---

## 2. SPI NOR Flash Layout & Slot Packing

The 2 MiB SPI NOR flash (`0x000000..0x1FFFFF`) is partitioned as follows:

| Address Range | Size | Contents & Safety Rule |
|---|---:|---|
| `0x000000..0x004FFF` | `20 KiB` | OEM bootloader + flash directory header — **do not erase/overwrite**. |
| `0x005000..0x137FFF` | `0x133000` (`1,257,472 B`) | **Firmware Slot:** packed image containing our compiled `app.bin` + OEM `res` (`54,048 B`, `0xd320`) + dual CRCs (`dcrc0`, `dcrc1`). |
| `0x138000..0x1FFFFF` | `800 KiB` | **VM / Calibration / BT MAC / OEM NVRAM boundary — NEVER write `>= 0x138000`!** |

- Flashing MUST go through `scripts/t3_flash_slot.py --slot <path>`, which enforces the `< 0x138000` upper bound and performs a full readback SHA-256 verification before resetting out of UBOOT.
- At `v0.5.3` (single unified build `0.5.3-scpi`):
  - **Unified (`0.5.3-scpi`):** `app.bin = 970,336 B` (`0xece60`), packed slot = `1,028,096 B` (`0xfb000`, **`81.8%`** of `0x133000`; `1,024,640 B` / **`81.5%`** unpadded payload, `224.0 KiB` free slot headroom).
  - *(Historical baselines: `v0.5.2` unified `app.bin = 967,008 B` / slot `1,024,000 B` (`81.4%`); `v0.5.1` Release `app.bin = 938,496 B` / slot `995,328 B` (`79.2%`), DIAGS `app.bin = 953,536 B` / slot `1,011,712 B` (`80.5%`).)*

### 2.1 UBOOT Backup & Reset Tooling Findings

Two BR35 / stock-firmware behaviors affect host backup and flashing tools:

1. **Stock `V2.0.4` Boot-Time NVRAM Append (`>= 0x138000`):**
   - Stock ATORCH T3 `V2.0.4` writes FlashDB (`KV00`) / VM state records into `>= 0x138000` on **every** normal APP boot (observed non-`0xFF` bytes growing across consecutive boots even with no user interaction, while `0x000000..0x137FFF` stays 100% byte-for-byte identical).
   - Consequently, taking two full-2 MiB verification dumps with an intervening reboot into stock firmware produces a false full-image SHA-256 mismatch.
   - **Rule:** Multi-pass backup verification MUST execute all `read 0x0 0x200000 <out_N>` passes within a **single halted `BR35UBOOT1.00` session** (as `scripts/t3_backup.py` does, resolving `--out-dir` to absolute paths before invoking `jluboottool.py` in `third_party/jl-uboot-tool/`). After all read passes and host-side checks finish, a `finally` block issues a separate `reset` invocation (unless `--no-reset` is set) so even a failed read or hash mismatch safely returns the read-only meter to APP mode while still exiting non-zero.
2. **Benign `host status:07` (`DID_ERROR`) on `jluboottool.py reset`:**
   - `DasShell.do_reset()` in `third_party/jl-uboot-tool/jluboottool.py` sends `RUN_APP` (`0xFC0C`) via Linux `SG_IO` (`SG_DXFER_FROM_DEV`), expecting a 16-byte reply plus SCSI CSW.
   - `br35loader.bin` resets the SoC immediately upon receiving `0xFC0C` and tears down USB before transmitting the CSW, causing Linux `sg` to return `DID_ERROR` (`host status:07`). `do_reset()` catches the exception, prints `<!> Exiting.. Transfer failed: info:01, host status:07, driver status:00`, prints `**** interrupted ****`, and exits `0`.
   - This is completely benign after a verified read or write. Always keep `reset` as a separate final invocation (after host-side verification) so a real read/write transport failure can never be conflated with the expected reset disconnect.
3. **Cross-Unit Hardware Consistency & BLE MAC Derivation:**
   - Audited across two independent ATORCH T3 retail units (black and orange enclosures): both share identical `AC707N / BR35` silicon (`0x8D07`), Puya `0x856015` 2 MiB SPI NOR flash, byte-for-byte identical stock `V2.0.4` `0x000000..0x137FFF` image, identical I²C sensor suite (`CST816D` `0x15`, `SC7A20` `0x19`, `ENS220` `0x20`, `INA226` `0x40`), and verified `48.0 MHz` (`DPI_CON=0x0644`) ST7789V LCD timing.
   - Note that stock `V2.0.4` (`T3_BLE`) and open firmware (`T3_MTR`, via JieLi SDK `bt_get_mac_addr()`) advertise **different BLE MAC addresses** on the same physical unit; always re-scan for `T3_MTR` after flashing rather than reusing the stock `T3_BLE` MAC.

---

## 3. Memory Architecture (`RAM0`, `.dcache_ram_bss`, Heap & Tasks)

### 3.1 Linker Memory Regions (Verified in `sdk.elf` / `v0.5.3` Unified `0.5.3-scpi`)

| Region / Section | VMA | Size (`v0.5.3` `0.5.3-scpi`) | Notes |
|---|---|---:|---|
| `.boot_info` | `0x00100560` | `160 B` (`0xa0`) | Boot parameters |
| `.irq_stack` | `0x00100600` | `2,048 B` (`0x800`) | Interrupt stack |
| `.mmu_tlb` | `0x00101000` | `2,688 B` (`0xa80`) | MMU page table |
| `.bss` | `0x00101a80` | `59,776 B` (`0xe980`) | Zero-initialized static RAM (`+0 B` vs `v0.5.2`; `-2,496 B` vs `v0.5.1` Release via unioned UI scratch & ping-pong mic DMA) |
| `.data` | `0x00110400` | `6,912 B` (`0x1b00`) | Initialized static RAM (`+0 B` vs `v0.5.2`) |
| `.data_code` | `0x00111f00` | `19,008 B` (`0x4a40`) | RAM-resident hot code (`jiffies_usec` @ `0x001122c2`, `jiffies_usec2offset` @ `0x00112314`, ISRs, flash routines) |
| **Dynamic Heap (`_MALLOC_SIZE`)** | Remainder of `RAM0` | **`130,240 B`** (`127.2 KiB`) | Idle free heap on silicon: **`93,440–94,208 B`** (`~91–92 KiB`); mandatory safety floor: `>= 32,768 B` (`32 KiB`). |
| `.dcache_ram_bss` | `0x00372000` | `24,576 B` (`0x6000`) | **3 unlocked D-cache ways** usable as fast static SRAM! Holds `8,192 B` 16-bank rotating ping-pong mic DMA pool (`s_mic_pp[16][256]`) + `T3A1` ADPCM/packet encoder scratch buffers (`0` corruption verified in 60 s stress and `DIAG:DCAChe` tests). |
| `.icache_ram_bss` | `0x003c4000` | `16,384 B` (`0x4000`) | I-cache RAM region |
| `.text` (XIP Flash) | `0x0c000100` | `944,416 B` (`0xe6920`) | Code + rodata in SPI NOR flash |

### 3.2 Firmware RTOS Task Table (`scripts/apply_f1_overlay.py`)

| Task | Priority | Stack (`words × 4 B`) | Queue | Ownership |
|---|---|---:|---:|---|
| `t3_sampler` | `TASK_PRIO_BASE + 2` *(highest app task; below `btstack` `3+base`)* | `4,096 B` (`1024`) | `64` | Exclusive owner of Bus 1 (`INA226`, `SC7A20`, `ENS220`/`BMP280`), 100 Hz sampling, 400 Hz IMU FIFO drain, 25 Hz attitude engine, min/max settle & popup state |
| `t3_audio` | `TASK_PRIO_BASE + 1` | `2,048 B` (`512`) | `64` | BR35 mic ADC IRQ wake, 64–512 Radix-2 FFT, 3-zone acoustic sentinel, `ONESHOT`/`STREAM` encoder |
| `t3_scpi` | `TASK_PRIO_BASE + 0` | `6,144 B` (`1536`) | `64` | SCPI command parser/dispatch, BLE NUS TX (`6E400003`/`0004`/`0005`), sole consumer of `t3_evlog` |
| `t3_ui` | `TASK_PRIO_BASE - 1` *(lowest)* | `4,096 B` (`1024`) | `64` | ST7789V strip renderer (`240×24` single `11,520 B` buffer), Bus 0 `CST816D` touch, keys, unlocked haptic motor pulses |

*Total firmware task stacks:* `16,384 B` (`16 KiB`), allocated out of `RAM0` heap at startup.

### 3.3 Mask-ROM µC/OS Kernel, `10 ms` Tick & Sub-ms Wakeups

- **RTOS Kernel:** JieLi's customized **µC/OS** kernel (`-DCONFIG_UCOS_ENABLE` in `SDK/Makefile`), wrapped behind JieLi's `os_*` API (`os_api.h`, `os_type.h`). The core kernel (`OSInit`, `OSTaskCreate`, `OSTimeDly`, `OS_Sched`, `OSCtxSw`, `os_time_tick`, `os_sem_*`, `os_mutex_*`, `os_taskq_*`, `pmalloc`/`vmalloc`) lives directly in **AC707N Mask ROM** (jump table `0x000FFE58..0x000FFFCC` in `sdk.map`) at zero flash cost.
- **`10 ms` OS Tick Cannot Be Safely Changed to `1 ms`:** `OS_TICKS_PER_SEC = 100` (`os_type.h`), `HZ = 100L`, and `msecs_to_jiffies(ms) = ms / 10` (`jiffies.h`) are compile-time constants baked into both the Mask-ROM kernel and all closed-source prebuilt `.a` archives (`btctrler.a`, `btstack.a`, `system.a`, `cpu.a`, `media.a`, `vm.a`). Accelerating `os_time_tick()` would run BLE supervision/connection timers, watchdogs, and power-management timeouts 10× too fast.
- **Why Replacing the OS (e.g. FreeRTOS) Is Impractical:** Every closed-source prebuilt `.a` library (including the undocumented BR35 BLE baseband `btctrler.a` / `btstack.a`) is compiled against `-DCONFIG_UCOS_ENABLE` (`sizeof(OS_SEM) = 16 B` vs. `~88 B` under `CONFIG_FREE_RTOS_ENABLE`) and calls directly into the Mask-ROM jump table.
- **Sub-10 ms Precision Pattern (Use Instead of `os_time_dly`):** The SDK provides hardware-timer-backed **`1 ms`** timers (`usr_timer_add()` / `sys_hi_timer_add()` in `interface/system/timer.h`) and **`µs`** hardware timers (`JL_TIMERx` / `sys_cpu_timer`) independent of the `10 ms` OS tick. Wake tasks directly from hardware-timer or peripheral ISRs via `os_sem_post()` (the same proven pattern used on `dbi_spi_isr` for the `48 MHz` LCD).

---

## 4. Clock Tree, Dynamic Clock Scaling & Timing Pitfalls

1. **Boot vs Steady-State System Clock:**
   - During the first ~10–20 seconds after boot, AC707N `clock_manager` runs at high PLL frequency (`PLL_288M` / `192 MHz`).
   - Once idle/BLE settles, `clock_manager` lowers `sys_clk` / `hsb_clk` / `lsb_clk` to **`24 MHz`** (optimal for low self-draw and low RF/acoustic EMI).
2. **Broken Wall-Clock Primitives Under Clock Scaling:**
   - **`timer_get_ms()` (perf_counter):** drifts **~6× slow** after `sys_clk` drops to `24 MHz`. **Never use for timeouts, timestamps, or integration.**
   - **`udelay()`:** stretches **~7× longer** than nominal once `sys_clk` drops to `24 MHz` (directly causing bit-banged `soft_i2c` `udelay(5)` to drop from ~100 kHz to **`~11 kHz`** effective!).
   - **Safe Clocks:** Always use **`jiffies_msec()`** (1 ms resolution) and **`jiffies_usec()`** for elapsed time, integration (`Ah`/`Wh`), dwell timers, and profiling.
3. **Peripheral Clock-Change Hooks:**
   - SDK `iic_hw_v2.c` computes `HW_IIC_0` baud only once at init and registers no clock-change callback.
   - Our BSP registers `LSB_CRITICAL_HANDLE_REG(t3_i2c_clk, ...)` (`SDK/interface/driver/clock.h:143`) and refreshes `hw_iic_set_baud()` under the bus mutex whenever `clk_get("lsb")` or `clk_get("sys")` changes.
4. **OS Tick Resolution:**
   - `os_time_dly(1)` sleeps for **1 OS tick = `10 ms`** (up to `10–20 ms` depending on tick phase). Never use `os_time_dly(1)` inside tight DMA completion loops!

---

## 5. Display (`ST7789V` 240×240) & BR35 `DBI` / `DPI_CON` Discovery

### 5.1 Hardware Interface & Register Map

- **Controller:** Sitronix **ST7789V** (`240×240`, 4-wire SPI RGB565 `1T8B`, native little-endian RGB565 verified on microscope, write spec `t_SCYCW >= 16 ns` = `<= 62.5 MHz` max write clock; read spec `<= 6.7 MHz`, unused after init).
- **BR35 Peripheral:** Hardware **DBI** (`JL_DBI` @ `0xfe2200`, `JL_VDOCOM->DPI_CON` @ `0xfe1908`) with DMA + completion IRQ (`dbi_spi_isr`).

### 5.2 Decoded `JL_VDOCOM->DPI_CON` (`0xfe1908`) Bitfield

Decoded from `dbi_clock_set` (`0x0c00578e`) and the 13-entry `dbi_clock_table` (`0x0c0ddf7c`) in `sdk.elf`, then verified directly on live AC707N silicon:

| Bits | Field | Encoding | Verified Silicon Behavior |
|---|---|---|---|
| `[3:0]` | `src` | `0` = **Clock OFF** (stalls DBI!), `1` = `PLL_288M / HSB`, `4` = **`PLL_96M`** | **`src=1` scales with `sys_clk`:** `288 MHz` at boot, **collapses `12×` to `24 MHz`** once `clock_manager` drops `sys_clk` to `24 MHz`! **`src=4` stays locked at `96.0 MHz`** permanently regardless of `sys_clk`! |
| `[5:4]` | `div_odd` | `0 = ÷1`, `1 = ÷3`, `2 = ÷5`, `3 = ÷7` | Exact odd prescaler |
| `[7:6]` | `div_pow2` | `0 = ÷1`, `1 = ÷2`, `2 = ÷4`, `3 = ÷8` | Exact power-of-2 prescaler |
| `[9]` | `en` | `1 = enable` | Clear before updating `[7:0]`, then set `BIT(9) \| BIT(10)` |
| `[10]` | `rst` | `1 = release reset` | Must remain `1` for operation |

$$F_{\text{DBI}} = \frac{F_{\text{src}}}{\text{div\_odd} \times \text{div\_pow2}}$$

**Live Silicon `DPI_CON` Sweep (`240×24×16 = 92,160 bits` per strip):**

| `DPI_CON` | `src` / Dividers | Boot (`UP=4 s`, PLL active) | Steady (`UP>=25 s`, `24 MHz` sys) | Actual Wire Clock (Steady) |
|---|---|---:|---:|---:|
| `0x0621` *(SDK default `idx 11`)* | `src=1`, `÷5` | `1,624 µs` (`57.6 MHz`) | **`19,294 µs`** | **`4.80 MHz`** *(12× collapse!)* |
| `0x0601` | `src=1`, `÷1` | `338 µs` (`288 MHz`, over-spec!) | `3,900 µs` | `24.0 MHz` |
| `0x0684` | `src=4`, `÷4` | `3,857 µs` | `3,900 µs` | `24.0 MHz` |
| `0x0614` *(SDK table `idx 7`)* | `src=4`, `÷3` | `2,892 µs` | `2,942 µs` | `32.0 MHz` |
| **`0x0644` *(adopted in `v0.5.1`)*** | **`src=4`, `÷2`** | **`1,929 µs`** | **`1,951 µs`** | **`48.0 MHz`** (`20.8 ns`, +30% margin vs 16 ns min) |

### 5.3 `dbi_spi_isr` vs `lcd_wait_busy()` Tick-Sleep Stall

- In `lib/ui/cpu/br35/dbi_spi.c`, `dbi_spi_isr` clears the IRQ pending bit (`0xfe2204`/`0xfe2208`), calls `lcd_unlock()`, clears `dbi_var.dbi_busy = 0`, and invokes `dbi_var.dbi_callback(0)` if non-NULL.
- However, the SDK's `lcd_wait_busy()` (`0x0c00651a`) loops on `while (dbi_var.dbi_busy) os_time_dly(1);`, wasting **`4–10+ ms`** per strip waiting for the next `10 ms` OS tick!
- **Fix (`firmware/ui/t3_ui_minimal.c`, zero SDK edits, zero extra strip buffer):**
  1. Register `dbi_var.dbi_callback = lcd_dma_done_cb` to call `os_sem_post(&s_lcd_done_sem)` directly from `dbi_spi_isr`.
  2. Before `s_lcd->draw()`, call `os_sem_set(&s_lcd_done_sem, 0)` (after `set_draw_area()`); afterward loop `while (dbi_var.dbi_busy) os_sem_pend(&s_lcd_done_sem, 5);` (mathematically race-free).
  3. Combined with `DPI_CON = 0x0644` (`48.0 MHz` from `PLL_96M`), per-strip transfer dropped from **`~23–28 ms` (`~3.3 Mbit/s`)** to **`2.05 ms` (`44.9 Mbit/s` effective — >11× faster)**, steady `HOME` frame dropped **`229.9 ms → 44.8 ms` (`-80.5%`)**, 10-tap `HOME` latency dropped **`266.8 / 486.3 ms → 54.7 / 114.8 ms` (`-79.5%`)**, `ATT` 2D hit **`50.1 Hz`**, `ATT` 3D hit **`45.8 Hz`**, and a 10-minute 601-page cycling soak passed with `0` corruption and `0` new mic spectral lines.

### 5.4 Hardware Rotation (`MADCTL 0x36`) & Backlight Rail Coupling

- **Zero-offset verified rotations (`apply_lcd_rotation`):**
  - `0°`: `MADCTL = 0x00`, `flip_180 = 0`
  - `90°`: `MADCTL = 0x60`, `flip_180 = 0`
  - `180°`: `MADCTL = 0x00`, `flip_180 = 1` *(in-RAM strip reverse)*
  - `270°`: `MADCTL = 0x60`, `flip_180 = 1` *(in-RAM strip reverse)*
- **Backlight PWM → Mic ADC Coupling:** Running the backlight at `85%` (`10 kHz` MCPWM) injects strong `10 kHz` and `20 kHz` rail-coupling tones directly into the onboard microphone ADC. Driving backlight at **`100%` pure DC** completely eliminates both tones (with slightly higher meter self-draw; null via `SENSe:CURRent:ZERO`).

---

## 6. I²C Controllers, Pin Map & Sensor Topology

*(Full bus timing & utilization analysis in [i2c-architecture.md](../scpi/i2c-architecture.md).)*

- **Silicon Controllers:** BR35 has **`HW_IIC_0`** (main CPU full GPIO crossbar) and **`HW_P11_IIC_0`** (`PB0..PB8` P11 domain; **blocked with `IIC_ERROR_NO_INIT (-2)`** whenever `TCFG_SENSOR_HUB_P11 == DISABLE`). There is **no `HW_IIC_1`**.
- **Polling vs ISR:** SDK `hw_i2c_master_read_nbytes_from_device_reg()` creates/pends/deletes an `OS_SEM` per transfer (`+368 µs` overhead); using SDK polling primitives (`hw_iic_start`/`tx_byte`/`read_buf`/`stop`, `.ie_en = 0`) achieves **`522 µs`** for an `INA226` 2-register read (`389 kHz` actual wire SCL, **`16.8×` faster** than Soft-I²C's `8,795 µs`).

| Bus | Pins | Default Driver | Attached Devices (7-bit Addr, ID) | Notes |
|---|---|---|---|---|
| **Bus 0 (Touch)** | `PA06` SCL, `PA05` SDA (`PA02` RST, `PB08` INT) | `SOFT @ 100 kHz` *(0% idle)* | **Hynitron `CST816D`** (`0x15`, `0xA7`) | Interrupt-driven; `DIAG:I2C:MODE BUS0,HW0,100` supported with exclusive crossbar release. |
| **Bus 1 (Sensors)** | `PB02` SCL, `PB01` SDA | **`HW_IIC_0 @ 400 kHz` polling** *(auto-fallback to `SOFT`)* | **TI `INA226`** (`0x40`, `DIE_ID=0x2260`), **Silan `SC7A20`** (`0x19`, `WHOAMI=0x11`), **ScioSense `ENS220`** (`0x20`) **or Bosch `BMP280`** (`0x77`, `ID=0x58`) | Single-owner `t3_sampler`; 9-clock SDA-low bus recovery; `SC7A20` runs 400 Hz HR + 32-sample HW FIFO (`0x20=0x77`, `0x24=0x40`, `0x2E=0x8F`). |

- **SC7A20 Physical Axis Orientation (0° Upright Screen):** `+X` = screen RIGHT, `+Y` = USB-C IN (TOP), `+Z` = OUT of screen face (flat face-up reads `≈ (0, 0, +1000 mg)`).
- **SC7A20 Silicon Erratum (No Multi-Sample FIFO Wrap Beyond 6 Bytes):** Verified on live ATORCH T3 hardware (and confirmed in JieLi SDK `sc7a20.c:128-129`): unlike ST `LIS3DH`, Silan `SC7A20` (`WHOAMI = 0x11`) does **not** wrap the auto-increment register pointer `0x2D → 0x28` across FIFO entries on reads `> 6 B` from `0xA8` (`0x28 | 0x80`); longer reads advance into `0x2E`/`0x2F`/`0x30+` and corrupt samples `2..N`. `t3_bsp_sc7a20_drain_fifo()` therefore holds the Bus 1 mutex and runs `t3_i2c_prepare_hw_locked()` once across `0x2F` plus back-to-back 6-byte `0xA8` reads.
- **INA226 Cold-Boot / Averaging Settle:** After boot or `SENS:AVER:COUN` change, the first 1–2 conversions can report transient sub-volt readings; min/max latching waits for `>= 3` `10 ms` sampler polls **and** `>= 300 ms` (`t3_minmax_settle_t`; corresponds to `>= 3` INA226 conversions up to `AVG=4`).

### 6.1 `INA226` Configuration, Sampling Rate, No-Load Jitter & Port Topology

- **Register Configuration (`0x40`, `DIE_ID = 0x2260`):**
  - `t3_bsp_init()` writes `T3_INA226_CFG_DEFAULT = 0x4527` (`AVG=16`), then `t3_sampler` startup writes **`CONFIG (0x00) = 0x4327`** (`AVG=4`, `VBUSCT = 1.1 ms`, `VSHCT = 1.1 ms`, `MODE = 111` continuous Shunt + Bus).
  - Runtime averaging via `SENSe:AVERage:COUNt <1|4|16|64|128>` updates `CONFIG[11:9]` (`0x4127` / `0x4327` / `0x4527` / `0x4727` / `0x4927`) while `VBUSCT` and `VSHCT` remain `1.1 ms`. Hardware conversion period is `AVG × 2.2 ms` (`8.8 ms / 113.6 Hz` at `AVG=4`; `35.2 ms / 28.4 Hz` at `AVG=16`; `140.8 ms / 7.1 Hz` at `AVG=64`; `281.6 ms / 3.55 Hz` at `AVG=128`).
  - `CALIB (0x05)` is unused: raw `REG_SHUNT (0x01)` (`2.5 µV/LSB ÷ 5 mΩ = 0.5 mA/LSB`) is negated so Top IN → Bottom OUT is `+A`; raw `REG_BUS (0x02)` (`1.25 mV/LSB × ~1.29:1 divider = 1.6123 mV/LSB`) covers `1.2..50 V`; both scale by read-only OEM FlashDB calibration gains if valid.
- **Verified Live Polling Rate:** Measured over `300.546 s` on Bus 1 (`HW_IIC_0 @ 400 kHz`, `0` NACK/TMO/BUSOFF): `62,790` total transactions minus `SC7A20` (`5 Hz`, `1` transaction/read) and `ENS220` (`2 Hz`, counting `2` transactions/read: status + data) = **`~30,042` INA226 2-register reads = `99.96 Hz`** (`10.00 ms` tick-locked by `os_time_dly(1)`, `558 µs` avg per 2-register read).
- **No-Load `±` Current Jitter, `[HID]` Impact & Live `AVG` Sweeps (`0.5.1-scpi-diag`, BLE-Only):**
  - Meter self-draw depends on supply voltage, backlight setting, and active peripherals: `~21–50 mA` across `20–5 V` at `85%` backlight (`~49 mA` @ `5 V` on VBUS), and **`~35–60 mA` @ `5 V`** at `100%` pure-DC backlight (`~45 mA` true regulator draw at `5.07 V`, `~35 mA` seen across the shunt when powered via `[HID]` due to partial `[HID]` return bypass).
  - **Stage 0 Bench Evaluation (Top vs. Bottom Supply, Dumb 5 V vs. Anker Prime 250 PD + KM003C, Floating Battery-Powered EL15 Load, `[HID]` Disconnected vs. Connected):**

| Configuration (`[HID]`, Supply, Port → Load) | Pre-Zero (`AVG=64`) | Post-Zero `AVG=4` (`std`, `% zero`) | Post-Zero `AVG=16` (`std`, `% zero`) | Post-Zero `AVG=64` (`std`, `% zero`) | `60 s` Idle Drift (`AVG=16` / `64`) | `MIC ON` Leak (`AVG=16`) |
|---|---|---|---|---|---|---|
| **`[HID]` plugged**, no load *(earlier sweep)* | `+35.06 mA` | `-2.80..+7.66 mA` (`1.89 mA`, `51.3%`) | `-1.48..+4.50 mA` (`1.06 mA`, `57.5%`) | **`0.00 mA` (`0.00`, `100%`)** | `0.555 mAh/h` (`65 m` run) / `0.000` | — |
| **No `[HID]`, Dumb 5 V, TOP → Open** | `+54.96 mA` | `0.00..+1.25 mA` (`0.19 mA`, `97.5%`) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | `0.000 Ah`, `1 µWh` / `0.000` | **`+1.24 mA`** |
| **No `[HID]`, Anker PD + KM, TOP → EL15 OFF** | `+56.04 mA` | `-1.31..+1.68 mA` (`0.43 mA`, `88.8%`) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | — | — |
| **No `[HID]`, Dumb 5 V, BOTTOM → Open** | **`0.00 mA`*** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.000 Ah`, `0.000 Wh`** / **`0.000`** | **`0.00 mA`** |
| **No `[HID]`, Anker PD + KM, BOTTOM → EL15 OFF** | `+10.02 mA`* (`+0.23 mA` raw!) | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | **`0.00 mA` (`0.00`, `100%`)** | — | — |

*\*Stage 0b OEM `KV00` root-cause finding (verified on two units + stock `V2.0.4` disassembly):* In the Bottom-port Anker run, `CURR_ZERO` logged **`+233 µA` (`+0.233 mA`)** raw shunt current — proving **zero meter self-draw flows through the `5 mΩ` shunt on Bottom-port supply**. Disassembling stock `V2.0.4` (`0x0c0088c2..0x0c0089a2`, `r9 = 0x00123060`) and comparing both units' FlashDB `KV00 550c00000001` 48-byte records proved an upstream field-mapping bug in `t3_bsp_read_oem_cal()`:
  - `rec + 32` (`+0`, `[r9+116]`): **`v_gain`** (`float`, unit 1: `0.997478`, unit 2: `0.999085`) → `VBUS_raw * v_gain`
  - `rec + 36` (`+4`, `[r9+120]`): **`i_gain`** (`float`, unit 1: `0.997506`, unit 2: `0.996016`) → multiplied onto `(raw_i_abs - i_zero)`
  - `rec + 40` (`+8`, `[r9+124]`): **`v_offset` (`V`, NOT `i_zero`!)** (`float`, unit 1: `+0.008041 V`, unit 2: `+0.009665 V`) → added to `VBUS` (`3f e5 70 00`, `fadd`)
  - `rec + 44` (`+12`, `[r9+128]`): **`i_zero` (`A`)** (`float`, `0.000500 A` = `0.500 mA` on both units) → subtracted from unsigned `|raw_i|` (`3f e5 41 06`, `fsub`)
  - In `v0.5.1`, reading `rec + 40` (`+9.665 mV` voltage offset) as `iz_a` and negating it set `s_i_zero_ua = -9.665 mA`, which added `+9.67 mA` to current at boot (`+0.233 + 9.665 ≈ +9.90 mA`, matching `+10.02 mA` in Step 6). Fixed in `v0.5.2` P3.
  - *Reproducing the stock `V2.0.4` disassembly from a user's own full flash backup (`backup.bin`):*
    1. Locate the active 48-byte FlashDB `KV00` record in `0x1F0000..0x1FFFFF` with magic `KV00` (`st = 0x3F`, key `550c00000001`, value length `48`) and unpack four little-endian IEEE-754 `float32` fields at `rec + 32..+47`.
    2. Descramble the stock `app.bin` section starting at flash offset `0x5000` (using the BR35 JieLi flash-enc CRC-16 LFSR keystream `seed = 0xFFFF`, step per 32-byte block with `block_addr >> 5`, matching `jl_descramble` / `pack_t3_slot.py`), extract the executable payload at load address `0x0c000000`, and inspect `0x0c008848..0x0c0089d8` alongside `pi32v2` FPU opcode verification via the pinned JieLi LLVM toolchain (`clang -target pi32v2 -mcpu=r3 -O2 -c` + `llvm-objdump -d` inside `t3-ac707n-builder:latest`, JieLi `pi32v2` LLVM 10).

| Loaded EL15 Comparison (`[HID]` Disconnected) | TOP Supply (`AVG=16` / `AVG=64`) | BOTTOM Supply (`AVG=16` / `AVG=64`) | EL15 Reference |
|---|---|---|---|
| **Dumb 5 V, `0.100 A`** | `+101.12` (`std 1.41 mA`) / `+100.50 mA` (`std 0.25 mA`) | **`-100.07` (`std 0.07 mA`)** / **`-100.02 mA` (`std 0.17 mA`)** | `99.69–99.77 mA` |
| **Dumb 5 V, `0.400 A`** | `+402.02` (`std 1.44 mA`) / `+402.21 mA` (`std 0.82 mA`) | **`-400.39` (`std 0.07 mA`)** / **`-400.39 mA` (`std 0.07 mA`)** | `399.88–399.93 mA` |
| **Anker PD + KM, `0.400 A`** | `+400.92` (`std 0.46 mA`) / `+400.81 mA` (`std 0.27 mA`) | **`-400.11` (`std 0.10 mA`)** / **`-400.13 mA` (`std 0.00 mA`)** | `399.70–399.79 mA` |
| **Anker PD + KM, `1.000 A`** | `+1001.95` (`std 0.46 mA`) / `+1001.73 mA` (`std 0.20 mA`) | **`-1000.41` (`std 0.24 mA`)** / **`-1000.24 mA` (`std 0.07 mA`)** | `999.93–1000.08 mA` |

- **Reverse Supply (Bottom Port) & Output-Open Hardware Conclusions (Verified on Silicon):**
  - **Bottom Port Bypasses Shunt for Meter Self-Draw:** Because the T3's internal buck regulator draws from the Bottom side of the `5 mΩ` shunt, powering exclusively from the **Bottom USB-C port** (with `[HID]` unplugged) eliminates meter self-draw (`+0.233 mA` raw vs. `~45 mA` on Top), cuts loaded current noise up to **20×** (`std = 0.07 mA` vs. `1.44 mA`), removes `MIC ON` self-draw leakage (`0.00 mA` vs. `+1.24 mA`), and removes `VBUS`-sag buck current error (`0.031%` error at `1.000 A` vs. `0.165%` on Top). Current reads negative (`-I_load`) while `power_uw`, `Ah`, `Wh`, and `I_max` use `|i_ua|` (matching `V × |I| × t` to `<= 0.1%`).
  - **USB-C PD Wakeup Requirement:** Connecting an intelligent USB-C PD supply directly to either port with a passive electronic load leaves `VBUS = 0 V` (screen dark) because neither the T3 nor a passive load presents a `5.1 kΩ` `Rd` pull-down on `CC1`/`CC2`; placing a PD sink/trigger inline wakes `VBUS` cleanly in both directions.
  - **No Dedicated Output-Connected / Open-Port Hardware Sense:** Static reverse-engineering of OEM `V2.0.4` confirms the ATORCH T3 PCB has **no USB-PD PHY/controller IC** (no `FUSB302`/`HUSB238`/etc.), **no `CC1`/`CC2` GPIO or ADC tap**, **no per-port load-switch/FET**, and **only a single `VBUS` tap and single `D+`/`D-` passthrough tap (`PC03`/`PC02`)**. Hardware therefore cannot distinguish an unplugged output port from a connected zero-current load.

---

## 7. Onboard Microphone & BR35 Hardware Audio ADC

- **Verified Hardware Registers (readable via `DIAG:MIC:REGS?`):**
  - `ADA_CON0[24]` — `0 dB` preamp enable (`audio_adc_mic_0dB_en()`)
  - `ADA_CON1[26:24]` — analog PGA gain (`0..5`, configurable via `SENSe:MICrophone:GAIN`)
  - `ADC_CON1[19:16]` — hardware DC-blocker high-pass filter (`0..15`, configurable via `SENSe:MICrophone:DCC`, default `8`)
- **Sample Rates:** Hardware ADC supports `8000..48000 Hz` (`SENSe:MICrophone:SRATe`).
- **Dynamic DMA Heap Lifecycle:** `audio_adc_mic_open()` allocates its DMA buffer from `RAM0` heap and `audio_adc_mic_close()` frees it cleanly (`0 B` leak verified across 100× enable/disable cycles).
- **EMI Cleanliness:** Verified with covered-mic `48 kHz` / 512-pt Hann FFT A/B tests: `100%` DC backlight eliminated `10/20 kHz` PWM tones, and raising LCD SPI from `4.8 MHz` to `48.0 MHz` (`DPI_CON=0x644`) introduced `0` new spectral lines across all 32 bands (`0..24 kHz`, median floor `37–38 dBrel`).

---

## 8. BLE Stack (`btstack`) & GATT Transport Notes

- **NUS Service & Characteristics:**
  - `6E400002` (Write): SCPI command RX (`t3_rx_ring`)
  - `6E400003` (Notify): SCPI response TX
  - `6E400004` (Notify): Structured `t3_evlog` event stream (forwarded as RFC 5424 UDP syslog by Pi gateway)
  - `6E400005` (Notify): Locally armed `T3A1` binary audio capture packets (14 B header + CRC-16/CCITT-FALSE + IMA-ADPCM/PCM16 payload)
- **JieLi Return-Code Normalization:** `app_ble_att_send_data()` returns negative `BLE_BUFFER_FULL (-97)` / `BLE_CMD_RET_BUSY (-100)` when GATT TX buffers are saturated; all three notify pumps treat these as retryable backpressure rather than fatal errors and pace `6E400005` in WDT-safe 4-packet bursts.
- **Sustained Throughput:** `14,000 B/s` admission ceiling cleanly supports `8..24 kHz` IMA-ADPCM streaming (`60 s` @ `16 kHz` & `24 kHz` verified with `miss=0, drop=0, crc=0`).

---

## 9. GPIO, Physical Keys, Haptic Motor & Analog Inputs

- **Physical Buttons:** `PA11` (left key), `PB07` (right key). Pressing both keys together while the firmware runs enters `BR35UBOOT1.00` (`t3_bsp_enter_uboot()`); the synthetic `DIAG:KEY LR` path is blocked.
- **Haptic Motor:** Blocking `t3_bsp_motor_buzz_ex(ms, duty, blank_vib)` MUST never be called while holding `s_snap_mutex`, `s_cfg_mutex`, or `s_cap_mutex` (dispatched unlocked on `t3_ui` / outside locks). Passing `blank_vib = 1` blanks `t3_vib` motion/vibration alerting during the pulse.
- **USB `D+`/`D-` & NTC Thermistor:** Read via BR35 GPADC. Open/short NTC faults (`temp_valid = 0`) return SCPI `-241` (`Hardware missing`) and render `--C` instead of bogus `-30.0 °C`.

---

## 10. SDK Libc, Compiler & Runtime Quirks

1. **Minimal `snprintf` Format Support:** JieLi's linked `snprintf` does **not** support `%08lX` (silently skips the format specifier and shifts all subsequent varargs!). Use `%08x` / `%x` / `%u` / `%ld` (avoid `%lX`).
2. **LLVM Gold LTO Stack Warnings:** Pre-built OEM/SDK libraries (BT baseband, AEC/NS, FATFS) emit linker stack-size warnings (`> 256 B`); these originate inside untouched SDK `.a` archives and are expected.
3. **Host-Test Portability:** Pure-C99 logic (`t3_scpi`, `t3_att`, `t3_popup`, `t3_gfx_strip`, `t3_fft`, `t3_audio_cap`, `t3_vib`, `t3_mic`, `t3_evlog`, `t3_time`, `t3_i2c_diag`, `t3_mem_diag`) builds cleanly on host with `-std=c99 -O2 -Wall -Wextra -Werror` and `-fsanitize=address,undefined` (`939` unified C99 assertions `+ 19` Python gateway `+ 6` UBOOT helper tests).

---

## 11. Vendor Reference Documents (External Downloads — Not Tracked in Git)

Copyrighted vendor PDFs are excluded from the repository (`D15`; store locally in git-ignored `.ref/` if downloaded) and verified by byte size and SHA-256 checksum from the JieLi distributor product page (`https://www.yunthinker.com/productshow_64-4.html`):

| File (Local `.ref/`) | Description & Source URL | Size | SHA-256 |
|---|---|---:|---|
| `JieLi_AC7076A_datasheet.pdf` | Zhuhai JieLi Technology AC7076A Datasheet, V1.3 (`2025-09-30`, 22 pages, English, scanned). Section 5 IC marking notes flash digit `6` = `16 Mbit` (`2 MiB`) internal SPI NOR flash. Source: https://www.yunthinker.com/static/upload/file/20260311/1773216698585160.pdf | `7,978,833 B` | `07321446c945d18b0f8eecc9cc645d04d586c3a4fb7388d247bca5ae7a163626` |
| `JieLi_AC7076A_reference_schematic.pdf` | JieLi `AC7076A BT_SmartWatch V1.0` reference schematic (`2024-12-18`, 1 page). Shows QFN32 (`4×4 mm`) pinout and application notes (smartwatch reference circuit, not the ATORCH T3 PCB). Source: https://www.yunthinker.com/static/upload/file/20260311/1773216787981433.pdf | `381,269 B` | `e9258e6ec77c564be157a8998e99f083c0c9f501ec811fb1b32f3c48cd14d413` |
