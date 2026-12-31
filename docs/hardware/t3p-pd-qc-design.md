# ATORCH T3P (USB-PD 2.0/3.0/3.1 EPR & QC 2.0/3.0) — Hardware Reference & Firmware Design Specification

**Status:** Pre-Hardware Design Baseline *(Waiting for ordered ATORCH T3P units to arrive for Gate 0 bench verification)*  
**Last Updated:** 2026-12-31  
**Firmware Baseline Audited:** `0.6.2-scpi+7e3a78f` (`main` @ `7e3a78f`)  
**Target Models:** `ATORCH T3P` (`MODEL=T3P`) and shared passive `D+`/`D-` extensions for `ATORCH T3` (`MODEL=T3`)  
**Author / Auditor:** ISO Embedded Firmware Audit & Architecture Specification (`P1 Safety → P2 Reliability → P3 Performance → P4 Efficiency → P5 Documentation Sync`)

---

## Table of Contents
1. [Scope, Verification Discipline & Clean-Room Hygiene](#1-scope-verification-discipline--clean-room-hygiene)
2. [ATORCH T3P Hardware & Stock Firmware Evidence](#2-atorch-t3p-hardware--stock-firmware-evidence)
3. [FUSB302B (`0x22`) Silicon Register Map, FIFO Framing & Timing](#3-fusb302b-0x22-silicon-register-map-fifo-framing--timing)
4. [Protocol Engine Specifications (PD 2.0/3.0/3.1 EPR, SOP'/SOP'' Cable, QC 2.0/3.0)](#4-protocol-engine-specifications-pd-203031-epr-sopsop-cable-qc-2030)
5. [P1 High-Voltage Safety Architecture & Fault Interlocks](#5-p1-high-voltage-safety-architecture--fault-interlocks)
6. [Pure-C99 Firmware Architecture, Concurrency & Data Structures](#6-pure-c99-firmware-architecture-concurrency--data-structures)
7. [70+ Operator Ergonomic GUI Specification (`240×240` ST7789V)](#7-70-operator-ergonomic-gui-specification-240240-st7789v)
8. [SCPI-99 Command Tree, Error Mapping, Syslog Events & Web Console](#8-scpi-99-command-tree-error-mapping-syslog-events--web-console)
9. [Flash Partition Geometry, Build Strategy & Memory Budget (Including `E1` & `E2`)](#9-flash-partition-geometry-build-strategy--memory-budget-including-e1--e2)
10. [Gate 0 Bench Arrival Checklist & Staged Bring-Up Plan](#10-gate-0-bench-arrival-checklist--staged-bring-up-plan)

---

## 1. Scope, Verification Discipline & Clean-Room Hygiene

### 1.1 Purpose
This document specifies the complete hardware interface, safety interlocks, firmware module design, 70+ ergonomic GUI layouts, SCPI-99 protocol tree, Flash partition migration, and byte-level Flash/SRAM/`HEAP_FLOOR` budget to support the **ATORCH T3P** USB Type-C power meter and protocol analyzer (`4.5–50 V`, `0–6 A` continuous / `12 A` peak, USB-PD 2.0 / 3.0 / 3.1 EPR up to `48 V / 240 W`, E-Marker `SOP'`/`SOP''` cable inspection, and `QC 2.0 / 3.0`) in `ate-atorch-t3-open`.

### 1.2 Verification Labels
In accordance with project audit rules, every hardware and protocol detail is explicitly tagged:
- **`VERIFIED`**: Proven by reproducible static byte checks against stock T3P firmware binaries, live T3P hardware captures cross-checked with an inline Infineon `CY4500-EPR` protocol analyzer, official silicon datasheets, or microscope PCB photography.
- **`INFERRED`**: Logically derived from verified silicon/SDK behavior (`AC707N` Mask ROM, `FUSB302B` datasheet, or shared `T3/P/L` PCB traces), requiring confirmation at Gate 0.
- **`UNVERIFIED`**: Not yet observable from public T3P binaries or photos (specifically the exact `AC707N` GPIO network or companion IC driving `D+`/`D-` for active QC 2.0/3.0 triggering, `FUSB302B` `INT_N` GPIO routing, and T3P shunt polarity). **No code may drive unverified pins before Gate 0 bench verification.**

### 1.3 Clean-Room & License Hygiene
- Factual T3P hardware discovery references public reverse-engineering evidence published by **PD240 Lab (`@inuchanbt`)** in [`inuchanbt/t3p-standalone-rs`](https://github.com/inuchanbt/t3p-standalone-rs) (commit `d6dfd0de`) and [`inuchanbt/apdo-doom-on-t3p`](https://github.com/inuchanbt/apdo-doom-on-t3p) (commit `f11daca0`), alongside `@rsipka`'s shared `T3/P/L` PCB photography ([Discussion #2](https://github.com/ksstech/ate-atorch-t3-open/discussions/2)).
- Because `t3p-standalone-rs` and `apdo-doom-on-t3p` are licensed under `GPL-2.0-or-later` while `ate-atorch-t3-open` is `AGPL-3.0-or-later` (`vendor/open-atorch-t3/` is `GPL-3.0-only`), **zero source code is copied from those repositories**. Only non-copyrightable hardware facts (I²C bus pins, 7-bit device addresses, chip register definitions, stock binary offsets, and USB-IF / onsemi datasheet protocol rules) are used here, with full research attribution in `README.md` and `CHANGELOG.md`.

---

## 2. ATORCH T3P Hardware & Stock Firmware Evidence

### 2.1 Verified Stock T3P Firmware Images & Cryptographic Digests

| Artifact | Size (Bytes) | CRC-16 / Key | SHA-256 Digest | Verified Facts |
|---|---:|---|---|---|
| `T3P Firmware Version 3.0.3.bin` *(update container)* | `1,540,096` (`0x178000`) | Chip key `0x8D07`, align `4096 B` | `72571d747e9da86194deddae3802992f846415c45b82d7b28f8aa567af30acb2` | `AC707N` SDFILE container, `Flash len = 0x1FF000`, `key_mac @ 0x1FF000` (`2 MiB` NOR), `app_dir_head @ 0x005000`, `app.bin @ 0x005100`. |
| Unpacked `3.0.3` `files/app.bin` | `1,465,664` (`0x165D40`) | `dcrc = 0x1DB5` | `ecd03d659db7c961585ffd1e090a7325a82433a1c270f5964f268ddb5c1bdc0c` | Entry `0x0C000100`; `.bss` `0x101A80..0x11F0E0`, `.data` `0x11F0E0..0x120C60`, `.data_code` `0x120C60..0x1233A0`, initial `RAM0` heap `0x1233A0..0x136E00` (`80,480 B`). |
| Unpacked `top/uboot.boot` *(identical across 4 stock builds)* | `17,904` (`0x0045F0`) | `0x0000C0..0x0046AF` | `53b7b7f6ec1711becb538625a5afe4b45cc3dba5fafee8bcb229bd12d0791ec1` | Checks `ubootZst` RAM tag (`0x100214`) **or `PA11` (Left button) active-low** (`0x103EA0..0x103ED6`) before `app.bin` to enter USB-HID IAP (`0483:5750`, Usage `FF00:0001`, `"ATORCH T3P V1.0.1"`). |
| Shared `0x000000..0x004FFF` encrypted boot prefix | `20,480` (`0x005000`) | LFSR `0xFFFF` | `b0f4f136666588e03481a837cf3b2022dae35f5d3b5d2b78449affa2c15c6fe0` | Identical across `3.0.2`, `3.0.2-fix`, `3.0.2-beta`, and `3.0.3`; untouched by normal slot updates `>= 0x005000`. |

*(Earlier stock `app.bin` sizes verified in `apdo-doom-on-t3p/docs/RESEARCH.ja.md:36-41`: `3.0.2` = `1,413,216 B` [`0xD5B9`], `3.0.2-fix` = `1,418,592 B` [`0xC2EA`], `3.0.2-beta` = `1,444,000 B` [`0xA857`].)*

### 2.2 Disassembly Address Evidence in Stock T3P `3.0.3` (`app.bin` @ `0x0C000100`)

| XIP Address | Verified Instruction / Table Content | Hardware Meaning (`VERIFIED`) |
|---|---|---|
| `0x0C0113BE` | `INA226` reg `0x02` read via `0x0C00EB6E` + IEEE-754 float `0.0016123f` (`d0 53 d3 3a`) | `VBUS` scale = **`1.6123 mV/LSB`** (identical `~1.29:1` front-end divider to ATORCH T3, `0..52.83 V` full scale). |
| `0x0C011448` | `INA226` reg `0x01` read via `0x0C00EB6E` + signed `int16_t` shift/scale | `IBUS` scale = **`0.5 mA/LSB`** (`2.5 µV/LSB ÷ 5 mΩ` `R005` shunt, `±16.384 A` ADC full scale; identical to T3). |
| `0x0C00EB7E` | Wire addr `0x80` (`7-bit 0x40`), `len = 2`, big-endian 16-bit read; checks `DIE_ID (0xFF) == 0x2260` | `INA226` / `GXCAS I340U` power monitor on Bus 1 (`PB02/PB01`). |
| `0x0C11BCFC` | `<7I` struct `(0, 0x12, 0x11, 0x11, 0, 400000, 0x10000)` copied at `0x0C0EA58C` | **Bus 1 (`PB02` SCL = `0x12`, `PB01` SDA = `0x11`)** configured at **`400 kHz`**. |
| `0x0C00DC1C`, `0x0C00DC3E` | Register read/write helper to wire addr **`0x44` (`7-bit 0x22`)** on `PB02/PB01` | **onsemi `FUSB302B` USB-PD PHY** sharing Bus 1 (`PB02/PB01`) with `INA226` (`0x40`) and `SC7A20` (`0x19`). |
| `0x0C159BF4` | ASCII string `"fusb302_task\0"` (referenced via `0x0C1119C8`) | Stock RTOS task dedicated to `FUSB302B` Type-C / USB-PD handling. |
| `0x0C0E6CE6..0x0C0E6CF4`, `0x0C15A1EC` | Wire addr `0x32` (`7-bit 0x19`), `WHOAMI (0x0F) == 0x11`, 8-pair FIFO init, 6-byte `0xA8` read `>>> 4` | **Silan `SC7A20`** 3-axis accelerometer on Bus 1 (`PB02/PB01`). |
| `0x0C111A10` | `<6I` struct `(0, 6, 5, 0x11, 0, 100000)` | **Bus 0 (`PA06` SCL = `6`, `PA05` SDA = `5`)** configured at **`100 kHz`**. |
| `0x0C0015CC..0x0C001708` | `CST816D` (`7-bit 0x15`) on `PA06/PA05`, `PA02` RST, `PB08` falling IRQ, 5 B read @ `0x02` | **Hynitron `CST816D`** capacitive touch controller on Bus 0 (identical to T3). |
| `0x0C0E6D74..0x0C0E6DE6` | Wire addr **`0xEE` (`7-bit 0x77`)** on **`PA06/PA05` (Bus 0!)**, `ID (0xD0) == 0x58`, `24 B` cal @ `0x88`, `0xF4` ctrl | **Bosch `BMP280` barometer relocated from Bus 1 (`PB02/PB01`) to Bus 0 (`PA06/PA05`) on T3P!** |
| `0x0C0E6E1A`, `0x0C011F48` | Fallback probe/init to **`7-bit 0x20`** (`0x06..0x09`, `0x14` status, `0x17` 24-bit `/ 64` Pa) on Bus 0 | **ScioSense `ENS220`** alternate barometer support on Bus 0 (`PA06/PA05`). |
| `0x0C0708AE..0x0C0708BC` | `st7789v` 4-wire SPI DBI (`PA07` CS, `PA08` SDA, `PA09` DC, `PA12` CLK, `PC00` RST, `IO_LCD_PG` `0xE7` BL) | **Sitronix `ST7789V`** `240×240` RGB565 IPS LCD (identical to T3). |
| `0x0C00E982..0x0C0112AA` | `IO_MT_PG` (`0xE8`) routed to `MCPWM` Timer1/CH1 (`10 kHz`, `80%` duty) | Haptic vibration coin motor (identical to T3). |
| `0x0C00F458`, `0x0C0C0134` | `MIC0` on `PA04` capless mode, `ADC_CON1 = 0x00083223` (`DCC = 8`), `PGA <= 5` | Onboard electret microphone on BR35 Audio ADC (identical to T3). |
| `0x0C11B4CC`, `0x0C1593E1` | `"T3P_BLE"`, `"T3P_SPP"`, `"Version: 3.0.3"` (`0x0C15A11D`) | Stock BLE/SPP advertising names confirming integrated 2.4 GHz BLE radio. |

### 2.3 Physical Correlation with Shared `T3 / P / L` PCB Photos
Inspection of `@rsipka`'s high-resolution photos of the `T3/P/L` PCB ([t3-pl-pcb-front.jpg](t3-pl-pcb-front.jpg), [t3-pl-pcb-back.jpg](t3-pl-pcb-back.jpg)) reveals why ATORCH calls the board family `T3/P/L`:
- **Front side (`t3-pl-pcb-front.jpg`):** Populated with `JL C14F530PUC AC7076A6` (`QFN32`, `2 MiB` internal SPI NOR), `24.000 MHz` crystal, `SC7A20` (`XXK G2` LGA-12), `R005` (`5 mΩ` 2512 alloy shunt), `GXCAS I340U` (MSOP-10 `INA226`-compatible 16-bit ADC), `5145` wide-input high-voltage buck converter (`> 50 V` rated), and 12-pin LCD/touch FPC connector.
- **Rear side (`t3-pl-pcb-back.jpg`):**
  1. **Dead center:** Unpopulated **14-lead `2.5 × 2.5 mm` WQFN + exposed thermal ground pad** (`3` pads top, `3` pads bottom, `4` pads left, `4` pads right) — exact mechanical match for **onsemi `FUSB302BMPX` (`CASE 510BM`, `0.5 mm` pitch)**.
  2. **Bottom-left:** Unpopulated `+` / `-` battery solder pads + rectangular IC outline (for the `T3L` internal battery model).
  3. **Top-left / bottom-right:** `BMP280` metal-lid sensor, electret microphone capsule, two side tactile buttons (`PA11`, `PB07`), meandered PCB 2.4 GHz BLE antenna, and side `[HID]` USB-C receptacle.
  4. **PCB revision note (`INFERRED`):** Because stock T3P `3.0.3` accesses `BMP280` (`0x77`) on **`PA06/PA05` (Bus 0)** whereas `@rsipka`'s `T3` (`V2.0.3`) accesses `BMP280` (`0x77`) on **`PB02/PB01` (Bus 1)**, the production `T3P` PCB either routes `BMP280` to `PA06/PA05` on a dedicated `T3P` artwork spin or bridges it cleanly; Gate 0 microscope inspection of the arriving `T3P` PCB will document both sides in full.

### 2.4 Complete T3P Bus & Peripheral Topology

```mermaid
flowchart TB
    subgraph MCU["JieLi AC7076A6 (BR35, pi32v2, 2 MiB NOR, 220 KiB RAM0 + 24 KiB .dcache_ram_bss)"]
        HW_IIC0["HW_IIC_0 Polling Master<br/>(400 kHz, LSB clock-hooked)"]
        SOFT_IIC0["Soft-I2C Master<br/>(100 kHz, s_i2c_mutex[0])"]
        DBI["JL_DBI + DMA<br/>(48.0 MHz PLL_96M)"]
        GPADC["12-bit GPADC + GPIO"]
        AUD["BR35 Audio ADC (PA04)"]
        USB_FS["Full-Speed USB OTG (HID)"]
        BLE_RF["2.4 GHz BLE 5.x (NUS)"]
    end

    subgraph BUS1["Bus 1: PB02 (SCL) / PB01 (SDA) — Owned by t3_sampler (PRIO+2)"]
        INA["INA226 / I340U (0x40)<br/>VBUS 1.6123 mV, SHUNT 0.5 mA"]
        FUSB["onsemi FUSB302B (0x22)<br/>DEVICE_ID=0x91, CC1/CC2/VCONN"]
        IMU["Silan SC7A20 (0x19)<br/>WHOAMI=0x11, 32-lvl HW FIFO"]
    end

    subgraph BUS0["Bus 0: PA06 (SCL) / PA05 (SDA) — Shared under s_i2c_mutex[0]"]
        TP["CST816D Touch (0x15)<br/>PA02 RST, PB08 INT"]
        BARO["BMP280 (0x77) / ENS220 (0x20)<br/>2 Hz Temp + Pressure"]
    end

    subgraph USBC["Pass-Through USB-C Ports (4.5–50 V, 0–12 A, R005 5 mOhm)"]
        VBUS_RAIL["Solid VBUS + R005 Shunt<br/>(No internal load cutoff FET!)"]
        CC_LINES["CC1 / CC2 + VCONN<br/>(300 mA HW OCP)"]
        DPDM_LINES["D+ (PC03) / D- (PC02)<br/>+ Active QC Network (Gate 0)"]
        RIPP_AC["AC Ripple AFE (PA10)"]
    end

    HW_IIC0 --> INA & FUSB & IMU
    SOFT_IIC0 --> TP & BARO
    DBI --> LCD["ST7789V 240x240 IPS<br/>(PA7/8/9/12, PC0, IO_LCD_PG)"]
    INA --- VBUS_RAIL
    FUSB --- CC_LINES
    GPADC --- DPDM_LINES & RIPP_AC & NTC["NTC (PB00)"]
```

---

## 3. FUSB302B (`0x22`) Silicon Register Map, FIFO Framing & Timing

### 3.1 `FUSB302BMPX` 14-Lead WQFN (`2.5 × 2.5 mm`) Pin Functions (`VERIFIED` Datasheet)
- **Pins 10 (`CC1`) & 1, 13, 14 (`CC2`):** Type-C Configuration Channel I/O (`Rd` `5.1 kΩ` pull-downs, `Rp` `80/180/330 µA` current sources, `MDAC` voltage sense, `VCONN` power switches, and `300 kbps` BMC PD transceiver).
- **Pin 2 (`VBUS`):** UFP `VBUS` comparator sense (`VBUSOK` threshold `~4.0 V` + `MDAC` `420 mV/LSB` up to `26.88 V`; note `FUSB302B` `VBUS` pin absolute max rating is `28 V` — check PCB series divider/clamp on T3P at Gate 0 before enabling `MEAS_VBUS` above `20 V`; our primary `VBUS` measurement always uses `INA226` `0x40`, rated `0..50 V`!).
- **Pins 3, 4 (`VDD`):** `2.7..5.5 V` chip supply.
- **Pins 11, 12 (`VCONN`):** `2.7..5.5 V` supply input for internal `VCONN` switches to `CC1`/`CC2` (`<= 50 Ω` `R_ON`, hardware OCP + thermal protection).
- **Pins 6 (`SCL`), 7 (`SDA`), 5 (`INT_N`):** `400 kHz` Fast-Mode / `1 MHz` Fm+ I²C slave (`7-bit 0x22` for `FUSB302BMPX`) + open-drain active-low `INT_N`.
- **Pins 8, 9 & Center Pad (`GND`):** Ground. *(Notice: **zero `D+`/`D-` pins exist on `FUSB302B`**.)*

### 3.2 Complete `FUSB302B` Register Map (`7-bit 0x22` / `8-bit 0x44 W, 0x45 R`)

| Reg | Name | R/W | T3P Boot Val | Bit Breakdown (`[7] .. [0]`) & Hardware Semantics (`VERIFIED`) |
|---:|---|---:|---:|---|
| `0x01` | `DEVICE_ID` | R | **`0x91`** | `[7:4]` `VERSION_ID` (`1001b` = `FUSB302B`), `[3:2]` `PRODUCT_ID` (`00b`), `[1:0]` `REVISION_ID` (`01b`). Probe mask: `(val & 0xF0) == 0x90`. |
| `0x02` | `SWITCHES0` | R/W | **`0x03`** | `[7]` `PU_EN2` (`Rp` CC2), `[6]` `PU_EN1` (`Rp` CC1), `[5]` `VCONN_CC2`, `[4]` `VCONN_CC1`, `[3]` `MEAS_CC2`, `[2]` `MEAS_CC1`, `[1]` `PDWN2` (`Rd` CC2), `[0]` `PDWN1` (`Rd` CC1). *Never assert `VCONN_CCx` and `MEAS_CCx`/`PDWNx` on the same pin simultaneously.* |
| `0x03` | `SWITCHES1` | R/W | `0x20` *(or `0x00`)* | `[7]` `DATAROLE` (`1`=DFP, `0`=UFP), `[6:5]` `SPECREV` (`00`=Rev1.0, `01`=Rev2.0, `10`=Rev3.0 — **copied into hardware `AUTO_CRC` `GoodCRC` packets!**), `[4]` `POWERROLE` (`1`=Source, `0`=Sink), `[2]` `AUTO_CRC` (`1`=autonomous `78 µs` `GoodCRC`), `[1]` `TXCC2`, `[0]` `TXCC1`. |
| `0x04` | `MEASURE` | R/W | `0x31` | `[6]` `MEAS_VBUS` (`1` = route `VBUS/10` to `MDAC` [`420 mV/LSB`]; `0` = route selected `MEAS_CCx` to `MDAC` [`42 mV/LSB`]), `[5:0]` `MDAC[5:0]` (`threshold = (MDAC + 1) * 42 mV`, range `42 mV .. 2.688 V`). **Keep `MEAS_VBUS = 0`**; always read `VBUS` from `INA226` (`0x40`). |
| `0x05` | `SLICE` | R/W | `0x60` | `[7:6]` `SDAC_HYS` BMC comparator hysteresis, `[5:0]` `SDAC` BMC slice threshold (keep factory default `0x60`). |
| `0x06` | `CONTROL0` | R/W | `0x24` | `[6]` `TX_FLUSH` (self-clearing), `[5]` `INT_MASK` (`1`=mask global `INT_N`), `[3:2]` `HOST_CUR` (`00`=off, `01`=`80 µA` Default, `10`=`180 µA` `1.5 A`, `11`=`330 µA` `3.0 A`), `[1]` `AUTO_PRE`, `[0]` `TX_START`. |
| `0x07` | `CONTROL1` | R/W | `0x00` | `[6]` `ENSOP2DB`, `[5]` `ENSOP1DB`, `[4]` `BIST_MODE2`, `[2]` `RX_FLUSH` (self-clearing), `[1]` `ENSOP2` (`SOP''` RX enable), `[0]` `ENSOP1` (`SOP'` RX enable). |
| `0x08` | `CONTROL2` | R/W | **`0x02`** | `[7:6]` `TOG_SAVE_PWR`, `[5]` `TOG_RD_ONLY`, `[3]` `WAKE_EN`, `[2:1]` `MODE` (`01`=Snk toggle), `[0]` `TOGGLE` (`0`=manual software control). Keep `TOGGLE = 0` (`0x02`). |
| `0x09` | `CONTROL3` | R/W | **`0x06`** | `[6]` `SEND_HARD_RESET` (self-clearing), `[4]` `BIST_TMODE`, `[3]` `AUTO_HARDRESET`, `[2]` `AUTO_SOFTRESET`, `[1:0]` *(Wait: datasheet `[2:1]` `N_RETRIES` `0..3`, `[0]` `AUTO_RETRY`: `0x05` = 2 retries + `AUTO_RETRY` [PD 3.x], `0x07` = 3 retries + `AUTO_RETRY` [PD 2.0], `0x06` = 3 retries with `AUTO_RETRY=0` at boot)*. |
| `0x0A` | `MASK` | R/W | `0x00` | Interrupt masks for `INTERRUPT` (`0x42`). |
| `0x0B` | `POWER` | R/W | **`0x01`** | `[3]` `PWR3` (Internal oscillator for BMC TX/RX), `[2]` `PWR2` (Measure block & `MDAC`), `[1]` `PWR1` (Receiver & current refs), `[0]` `PWR0` (Bandgap + wake).<br>Modes: `0x01` = Idle low-power; `0x09` = Osc on, RX off (safe FIFO flush); `0x07` = RX + Measure only (`TX` osc off, passive sniffer); **`0x0F` = All blocks powered** (active RX/TX/`MDAC`). |
| `0x0C` | `RESET` | W | `0x00` | `[1]` `PD_RESET` (resets BMC PD logic & TX/RX state without resetting I²C registers — **must pulse before enabling `AUTO_CRC` on every attach**), `[0]` `SW_RESET` (full chip register reset to defaults). |
| `0x0D` | `OCPREG` | R/W | `0x0F` | `[3]` `OCP_RANGE` (`1` = `100..800 mA` in `100 mA` steps; `0` = `10..80 mA`), `[2:0]` `OCP_CUR`. **`0x0A` (`1010b`) = `300 mA` `VCONN` hardware OCP** (`VCONN` USB Type-C spec min `1 W @ 5 V = 200 mA`). |
| `0x0E` | `MASKA` | R/W | `0x00` | Interrupt masks for `INTERRUPTA` (`0x3E`). |
| `0x0F` | `MASKB` | R/W | `0x00` | Interrupt masks for `INTERRUPTB` (`0x3F`). |
| `0x3C` | `STATUS0A` | R | `0x00` | `[5]` `SOFTFAIL`, `[4]` `RETRYFAIL`, `[3:2]` `POWER3:2`, `[1]` `SOFTRST`, `[0]` `HARDRST`. |
| `0x3D` | `STATUS1A` | R | `0x00` | `[5:3]` `TOGSS` toggle state, `[2]` `RXSOP2DB`, `[1]` `RXSOP1DB`, `[0]` `RXSOP`. |
| `0x3E` | `INTERRUPTA` | R-clr | `0x00` | **Read-to-clear:** `[7]` `I_OCP_TEMP`, `[6]` `I_TOGDONE`, `[5]` `I_SOFTFAIL`, `[4]` `I_RETRYFAIL`, `[3]` `I_HARDSENT`, `[2]` `I_TXSENT` (GoodCRC received for TX!), `[1]` `I_SOFTRST`, `[0]` `I_HARDRST`. |
| `0x3F` | `INTERRUPTB` | R-clr | `0x00` | **Read-to-clear:** `[0]` `I_GCRCSENT` (Hardware `AUTO_CRC` just transmitted a `GoodCRC`!). |
| `0x40` | `STATUS0` | R | **`0x01`** | `[7]` `VBUSOK`, `[6]` `ACTIVITY` (BMC CC transitions active right now — wait until `0` before popping partial frame or transmitting!), `[5]` `COMP` (`1` if pin voltage `> MDAC` threshold), `[4]` `CRC_CHK` (last received packet CRC-32 valid), `[3]` `ALERT`, `[2]` `WAKE`, `[1:0]` `BC_LVL` (`00` `<200 mV`, `01` `200..660 mV`, `10` `660..1230 mV`, `11` `>1230 mV`; **`11b` = `SinkTxOK` `Rp 3.0A` in PD 3.x!**). |
| `0x41` | `STATUS1` | R | `0x28` | `[7]` `RXSOP2`, `[6]` `RXSOP1`, `[5]` `RX_EMPTY`, `[4]` `RX_FULL`, `[3]` `TX_EMPTY`, `[2]` `TX_FULL`, `[1]` `OVRTEMP`, `[0]` `OCP`. *(Quiescent empty state: `(STATUS1 & 0x3F) == 0x28`.)* |
| `0x42` | `INTERRUPT` | R-clr | `0x00` | **Read-to-clear:** `[7]` `I_VBUSOK`, `[6]` `I_ACTIVITY`, `[5]` `I_COMP_CHNG`, `[4]` `I_CRC_CHK`, `[3]` `I_ALERT` (FIFO full/alert latch), `[2]` `I_WAKE`, `[1]` `I_COLLISION`, `[0]` `I_BC_LVL`. |
| `0x43` | `FIFOS` | R/W | — | **`80-byte` RX FIFO** (read) / **`48-byte` TX FIFO** (write). |

> [!IMPORTANT]
> **Atomic 5-Byte Status Burst (`0x3E..0x42`):** Registers `INTERRUPTA (0x3E)`, `INTERRUPTB (0x3F)`, `STATUS0 (0x40)`, `STATUS1 (0x41)`, and `INTERRUPT (0x42)` are contiguous! Always read all 5 bytes in a **single `HW_IIC_0 @ 400 kHz` burst read (`~220 µs`)** and latch every read-to-clear bit (`I_TXSENT`, `I_RETRYFAIL`, `I_HARDRST`, `I_GCRCSENT`, `I_CRC_CHK`, `I_ALERT`, `I_COLLISION`) into software state immediately so no transient hardware event is ever lost between polls.

### 3.3 TX & RX FIFO Token Protocol (`FIFOS 0x43`)

#### RX FIFO Record Layout (`7 .. 35 bytes` per USB-PD frame)
1. Read `3 bytes` from `0x43`: `[0] = rx_token`, `[1] = hdr_lo`, `[2] = hdr_hi`.
   - `sop_type = rx_token >> 5`: **`7` (`0xE0`) = `SOP`**, **`6` (`0xC0`) = `SOP'`**, **`5` (`0xA0`) = `SOP''`**.
   - `ndo = (hdr_hi >> 4) & 0x07U` (`0..7` 32-bit Data Objects).
   - `rem_bytes = 4U * ndo + 4U` (payload objects + trailing 4-byte little-endian IEEE 802.3 `CRC-32`).
2. Read `rem_bytes` (`4 .. 32 bytes`) from `0x43` in a single burst (`<= 35 B` total frame).
3. Verify software IEEE `CRC-32` over `hdr_lo, hdr_hi, payload[0 .. 4*ndo - 1]` against the 4-byte trailer (reuse our fast XIP nibble-table CRC-32 from `t3_ota.c` — zero extra lookup table!).

#### TX FIFO Token Stream (`11 .. 39 bytes` written to `0x43` in one burst)
| Ordered Sequence | Token Bytes | Purpose |
|---|---|---|
| `SOP` Sync | `0x12, 0x12, 0x12, 0x13` (`SYNC1, SYNC1, SYNC1, SYNC2`) | Addresses port partner (`Source` / `Sink`). |
| `SOP'` Sync | `0x12, 0x12, 0x1B, 0x1B` (`SYNC1, SYNC1, SYNC3, SYNC3`) | Addresses near cable plug E-Marker (`SOP'`). |
| `SOP''` Sync | `0x12, 0x1B, 0x12, 0x1B` (`SYNC1, SYNC3, SYNC1, SYNC3`) | Addresses far active cable plug (`SOP''`). |
| `PACKSYM` | `0x80 \| (2 + 4 * ndo)` (`0x82 .. 0x9E`) | Declares exact raw byte count (`2..30 B`) following `PACKSYM`. |
| Header + Payload | `hdr_lo, hdr_hi, payload[0 .. 4*ndo - 1]` | Little-endian 16-bit PD header + `0..28 B` data objects. |
| Suffix | `0xFF, 0x14, 0xFE, 0xA1` (`JAMCRC, EOP, TXOFF, TXON`) | Appends hardware CRC-32, 4b5b `EOP`, disables TX after EOP, and starts BMC transmission. |

### 3.4 Bus 1 (`PB02/PB01`, `HW_IIC_0 @ 400 kHz`) Real-Time Utilization Budget

| Bus 1 Client | Idle / Passive Rate | Active PD Burst Rate | Single Transfer Time (`HW0 @ 400 kHz`) | Bus 1 Duty Cycle |
|---|---:|---:|---:|---:|
| `INA226` (`0x40`, VBUS + SHUNT) | `100 Hz` *(up to `500 Hz`)* | `100 Hz` *(kept active for P1 OVP/OCP!)* | `522 µs` *(measured on silicon)* | `5.2%` @ `100 Hz` |
| `SC7A20` (`0x19`, IMU) | `5 Hz` (`25 Hz` `ATT`, `40 Hz` burst `VIB`) | Paused or `5 Hz` during `<= 1.5 s` active scan | `420 µs` | `0.2%` idle (`7.2%` `VIB`) |
| `FUSB302B` (`0x22`) status poll (`0x3E..0x42`, 5 B) | `0 Hz` (off) or `20 Hz` (`INT_N` IRQ if wired) | `1,000 Hz` (`1 ms` `usr_timer` during active capture/handshake) | **`~220 µs`** (`8 B` wire) | `0.4%` idle / `22.0%` burst |
| `FUSB302B` (`0x22`) full `35 B` EPR FIFO drain | Event-driven only | Peak `2` chunks in `15 ms` | **`~1,080 µs`** (`38 B` wire) | `< 15%` transient |
| `BMP280` / `ENS220` Barometer | **On Bus 0 (`PA06/PA05`) on T3P!** | **0% Bus 1 load!** | `0 µs` on Bus 1 | **`0.0%` on Bus 1** |
| **Combined Bus 1 Peak (`100 Hz` INA + `1 kHz` PD burst)** | — | — | — | **`~27.4%` steady / `< 43%` peak chunk** |

Because `t3_ui` renders asynchronously via `48.0 MHz` DBI DMA at `TASK_PRIO_BASE - 1` while `t3_sampler` owns `HW_IIC_0 @ 400 kHz` at **`TASK_PRIO_BASE + 2`**, `ate-atorch-t3-open` drains `FUSB302B`'s `80 B` RX FIFO roughly **15× faster** than single-threaded bit-banged designs, with **zero LCD freeze required**.

---

## 4. Protocol Engine Specifications (`PD 2.0/3.0/3.1 EPR`, `SOP'`/`SOP''` Cable, `QC 2.0/3.0`)

### 4.1 Mode 1 — Non-Invasive Passive USB-PD Sniffer (`HIGH-Z` & `5V WAKE`)
- **Sub-mode `HIGH-Z` (Default for inline pass-through monitoring):**
  - Configuration: `POWER = 0x09` → `CONTROL1 = RX_FLUSH` → verify `STATUS1 == 0x28` → `SWITCHES1 = 0x00` (`AUTO_CRC = 0`, `TXCC1/2 = 0`) → `SWITCHES0 = 0x04` (`MEAS_CC1`, **both `PDWN1` & `PDWN2` OFF!**) or `0x08` (`MEAS_CC2`, auto-selected by `ACTIVITY` / `MDAC` voltage > `0.25 V`) → `POWER = 0x07` (RX + Measure on, TX osc off).
  - **Electrical impact:** High-impedance comparator input (`> 1 MΩ`), **zero `5.1 kΩ` `Rd` double-loading**, zero BMC transmissions. Completely invisible to an inline laptop/phone + EPR charger!
- **Sub-mode `5V WAKE` (Optional standalone charger wake without negotiation):**
  - Configuration: `SWITCHES0 = 0x07` (`PDWN1 | PDWN2 | MEAS_CC1`, or single active CC `0x05`/`0x0A`), `SWITCHES1 = 0x00` (`AUTO_CRC = 0`). Wakes `vSafe5V` on a bare USB-C charger with no downstream device attached; because `AUTO_CRC = 0`, the source sends `Source_Capabilities` (`nCapsCount` times), T3P decodes and caches all SPR PDOs passively, and `VBUS` never rises above `5 V`.
- **Live Decoded Sniffer State:**
  - Decodes and caches the most recent **SPR `Source_Capabilities` (`1..7` PDOs)**, **2-chunk `EPR_Source_Capabilities` (`PDOs 8..11`: `28 V`, `36 V`, `48 V` Fixed + `15–48 V` `EPR AVS`)**, latest **`Request` / `EPR_Request` RDO** (active PDO index, operating/max current or PPS voltage/current), **`EPR_Mode`** state (`ENTER`, `ACK`, `OK`, `FAIL 0x00..0x05`, `EXIT`), and **`SOP'` Cable Identity** if `ENSOP1` is enabled during initial attach!
  - Records up to **`128` non-`GoodCRC` / non-`KeepAlive` frames** in `s_pd_capture_ring` (`.dcache_ram_bss`, `6 B/entry`: `uint16_t rel_10ms`, `uint8_t hdr_lo`, `uint8_t hdr_hi`, `uint8_t detail`, `uint8_t extra`), while incrementing saturating 16-bit counters for `GoodCRC`, `EPR_KeepAlive`, and `EPR_KeepAlive_Ack`.

### 4.2 Mode 2 — Safe `5 V`-Clamped Charger Capability Interrogator (`CHARGER V5` + Safe EPR Peek)
Designed so an operator can plug a unknown USB-C charger into the T3P (with output port open and `|I_bus| <= 15 mA`) and extract **100% of its SPR/EPR capabilities, manufacturer VID/PID, wattage, internal temperature, and PD revision while keeping `VBUS` strictly at `5.0 V` (`4.5..5.5 V`)**:
1. **Pre-Arm Detach (`RD OFF`):** Verify `|I_bus| <= 15 mA`. If `VBUS` is already present, briefly open `Rd` (`SWITCHES0 = 0x04` for `400 ms` `tPDDebounce` detach) so the charger resets cleanly to detached state, verify `VBUS < 4.0 V`, pulse `RESET = PD_RESET`, flush TX/RX FIFOs, set `SWITCHES1 = 0x25` (`AUTO_CRC = 1`, `TXCC1`, `Sink`, `Rev 2.0` initially), `CONTROL3 = 0x05` (`2` retries + `AUTO_RETRY`), and assert `Rd` (`SWITCHES0 = 0x05` or `0x0A`).
2. **Wait for `Source_Capabilities` (`<= 1,500 ms`) & Negotiate `5 V` Contract:**
   - Parse `PDO 1` (must be Fixed `5.00 V`); update `SWITCHES1[6:5]` to `10b` (`0x45`, `Rev 3.0`) if `hdr_lo & 0xC0 == 0x80` (`PD 3.x`, else set `CONTROL3 = 0x07` `3` retries for `PD 2.0`).
   - Transmit `Request` (`MessageID = 0`, `Object Position = 1`, `Operating Current = min(PDO1_max, 500 mA)`, `No USB Suspend = 1`, **`EPR_Mode_Capable = 1` bit 23 set** if `PDO 1` bit 23 advertises `EPR_Mode_Capable`!).
   - Expect `Accept` (`<= 45 ms`) and `PS_RDY` (`<= 550 ms`), verifying `INA226` `VBUS` remains inside **`4,500 .. 5,500 mV`** at every step. If `PD 2.0`, finish with `PD 2.0 5V OK`.
3. **PD 3.x Four-Query Extended Sweep (Waiting for `SinkTxOK`: `(STATUS0 & 0x43) == 0x03` before each TX):**
   - `ID 1`: `Get_Source_Cap_Extended` (`Ctrl 17`) → `Source_Capabilities_Extended` (`Ext 1`, `24–25 B` `SCEDB`: `VID`, `PID`, `XID`, `FW`, `HW`, `holdup_ms`, `SPR_PDP_W`, `EPR_PDP_W`).
   - `ID 2`: `Get_Status` (`Ctrl 18`) → `Status` (`Ext 2`, `6–7 B` `SDB`: `Internal_Temp`, `Present_Input`, `Present_Battery_Input`, `Event_Flags`, `Temp_Status`).
   - `ID 3`: `Get_Source_Info` (`Ctrl 23` / `0x17`) → `Source_Info` (`Data 11`, `4–8 B` `SIDO`: `Port_Type`, `Port_Maximum_PDP`, `Port_Present_PDP`, `Port_Reported_PDP`).
   - `ID 4`: `Get_Revision` (`Ctrl 24` / `0x18`) → `Revision` (`Data 12`, `4 B` `RMDO`: `Rev.Major`, `Rev.Minor`, `Ver.Major`, `Ver.Minor`).
   - *(Per `CHARGER V5` hardware findings on Lenovo/Delta/HKY 240 W chargers: `Not_Supported` [`Ctrl 16`] on an optional query is recorded cleanly without aborting subsequent queries.)*
4. **Optional Non-Elevating `5 V` EPR Capability Peek (Only when `PDO 1` advertises `EPR_Mode_Capable` and `EPR_PDP > 100 W`):**
   - Send `EPR_Mode(Enter, sink_pdp)` → receive `EPR_Mode(Enter_Ack)` → receive `EPR_Mode(Enter_Succeeded)` → receive `EPR_Source_Capabilities` Chunk 0 (`28 B`), send `EPR_Source_Capabilities` Chunk Request (`chunk = 1`), receive Chunk 1 (`PDOs 8..11`) → **immediately send `EPR_Mode(Exit)` without requesting any `> 5 V` PDO!** `VBUS` stays `5.0 V` from start to finish!
5. **Guaranteed PHY Restore:** Detach `Rd` (`350 ms`) and restore passive baseline registers (`SWITCHES0/1`, `CONTROL0/1/3`, `POWER`).

### 4.3 Mode 3 — Standalone E-Marker & Active Cable Reader (`SOP'` / `SOP''`)
Requires T3P powered via side `[HID]` port with both pass-through measurement ports free of any external `VBUS` source (`INA226` `VBUS < 4,000 mV`):
1. **CC Line Pre-Flight (`MDAC` Safety Probe):**
   - With `Rd` enabled (`SWITCHES0 = 0x03`), verify `CC1 < 168 mV` and `CC2 < 168 mV` (`MDAC = 0x03`) — aborts with `CC_BUSY` if an external `Rp` source is attached!
   - Enable `330 µA` `Rp` on `CC1` and `CC2` (`CONTROL0 = 0x2C`, `SWITCHES0 = 0xC4` / `0xC8`) with `VCONN` OFF, and run a 6-step `MDAC` binary search (`0..63`, `2 ms` settle per step) on both pins:
     - Identify which pin has `Ra` (`800..1,200 Ω` → `~260..400 mV`, `MDAC` code `4..13` = `168..588 mV`) and which pin is the open communication CC (`> 2.604 V`, `MDAC > 0x3D`) — **supporting BOTH plug orientations automatically** (`CC1 = comm / CC2 = VCONN` OR `CC2 = comm / CC1 = VCONN`)!
2. **`300 mA`-OCP `VCONN` Power-Up:**
   - Program `OCPREG = 0x0A` (`300 mA`), flush FIFOs, enable `ENSOP1`, route `Rp (330 µA) + MEAS` to `CC_comm` and `VCONN` to `CC_ra`, and monitor `STATUS0`/`STATUS1` (`OCP_TEMP`, `VBUSOK`, `ACTIVITY`) across a `55 ms` `VCONN` power-on settle window.
3. **`SOP'` / `SOP''` Query Sequence (`SWITCHES1` = DFP/Source + `AUTO_CRC` on `CC_comm`):**
   - **`Discover Identity` (`SVDM 0xFF00`):** Try PD 3.0 (`SVDM 2.0`, `0xFF00A001`) first; if `NAK`/`NO_CRC`, fall back to PD 2.0 (`SVDM 1.0`, `0xFF008001`). Decode ID Header VDO (Passive vs Active cable, Modal support, VID), Cert Stat VDO (`XID`), Product VDO (`PID`, `bcdDevice`), and Cable VDO 1.0 / Active VDO 1.3 (`3 A / 5 A`, `20 / 30 / 40 / 50 V`, `EPR_Capable`, `USB 2.0 / Gen1 / Gen2 / USB4 Gen3 40G / Gen4 80G`, optical/retimer/redriver, latency length).
   - **Conditional Follow-Ups:**
     - If `Modal_Operation_Supported`: `Discover SVIDs` (up to `4` pages = `16` unique sorted SVIDs, e.g., `0x8087` Thunderbolt / `0xFF01` DisplayPort) + `Discover Modes` per SVID.
     - If `PD 3.x`: `Get_Manufacturer_Info` (`Ext 6`, target = cable plug → VID/PID + ASCII manufacturer string).
     - If `Active Cable` (`PD 3.x`): `SOP'` `Get_Status` (plug internal temperature & thermal shutdown flags); if `SOP'' Controller Present` bit is set, enable `ENSOP2`, send `SOP''` `Soft_Reset` (`MessageID = 0` sync), and send `SOP''` `Get_Status`.
4. **Mandatory `VCONN` Teardown:** Remove `VCONN` first (`SWITCHES0`), restore all 9 PHY registers with dual-retry verification, and wait `230 ms` (`tVCONNZero`) before returning.

### 4.4 Mode 4 — `D+` / `D-` Protocol Classifier (`T3` + `T3P`) & Active `QC 2.0 / 3.0` (`T3P`)

#### Passive `D+` / `D-` Classification Table (Pure `PC03`/`PC02` GPADC, `High-Z`, `300 ms` Hysteresis — Shared by `T3` and `T3P`)
| `D+` Voltage (`mV`) | `D-` Voltage (`mV`) | `VBUS` (`V`) | Classified Protocol Enum (`USB:QC:CLASs?`) |
|---:|---:|---:|---|
| `< 300` | `< 300` | `4.4 .. 5.6` | `SDP_OR_OPEN` *(Standard Downstream Port / USB-C 5 V only)* |
| `400 .. 2,200` (`|D+ - D-| < 150`) | `400 .. 2,200` | `4.4 .. 5.6` | `BC12_DCP` *(Shorted `D+`/`D-` Dedicated Charging Port, `1.5 A`)* |
| `1,000 .. 1,450` | `1,000 .. 1,450` | `4.4 .. 5.6` | `SAMSUNG_2A` *(Samsung `1.2 V / 1.2 V` divider)* |
| `1,750 .. 2,250` | `2,450 .. 2,950` | `4.4 .. 5.6` | `APPLE_1P0A` *(`2.0 V / 2.7 V`)* |
| `2,450 .. 2,950` | `1,750 .. 2,250` | `4.4 .. 5.6` | `APPLE_2P1A` *(`2.7 V / 2.0 V`)* |
| `2,450 .. 2,950` | `2,450 .. 2,950` | `4.4 .. 5.6` | `APPLE_2P4A` *(`2.7 V / 2.7 V`, `12 W`)* |
| `325 .. 1,950` (`~600`) | `< 300` | `4.4 .. 5.6` | `QC2_5V` *(HVDCP unlocked at `5 V`)* |
| `> 2,200` (`~3,300`) | `325 .. 1,950` (`~600`) | `8.0 .. 10.2` | `QC2_9V` |
| `325 .. 1,950` (`~600`) | `325 .. 1,950` (`~600`) | `10.8 .. 13.2` | `QC2_12V` |
| `> 2,200` (`~3,300`) | `> 2,200` (`~3,300`) | `18.0 .. 21.5` | `QC2_20V` *(Class B)* |
| `325 .. 1,950` (`~600`) | `> 2,200` (`~3,300`) | `3.4 .. 21.5` | `QC3_CONT` *(QC 3.0 Continuous `200 mV`-step mode)* |

#### Active `QC 2.0` & `QC 3.0` State Machine (`T3P` Only — Hardware Driver Bound at Gate 0)
- **Hardware Abstraction (`t3_bsp_qc_set_lines(t3_qc_lvl_t dp, t3_qc_lvl_t dm)` where `t3_qc_lvl_t ∈ { QC_HIZ, QC_0V, QC_0V6, QC_3V3 }`):**
  - Abstracted behind a 4-state BSP call so the pure-C99 state machine (`t3_qc_proto.c`) is 100% host-tested immediately, while the physical `AC707N` GPIO / resistor-divider or companion-IC implementation is filled in only after Gate 0 stock `3.0.3` disassembly + microscope verification.
- **Handshake & Stepping Timing (Qualcomm HVDCP Spec):**
  1. **Mutual Exclusion with USB-PD:** Before driving `D+`/`D-`, ensure active PD contract is at `5 V` (or `Rd`-only `5V WAKE`, `AUTO_CRC = 0`); never run active PD `> 5 V` and active QC simultaneously!
  2. **HVDCP `1.35 s` Unlock:** Drive `D+ = QC_0V6`, `D- = QC_HIZ` for `1,350 ms` (spec `tGLITCH_BC_DONE = 1.0..1.25 s`), then sample `D-` via `GPADC`: charger must open its `D+`/`D-` short so `D-` drops `< 300 mV` (`20 kΩ` internal charger pull-down). If `D-` stays `>= 400 mV`, charger is `BC1.2 DCP` only (not QC capable) — release to `QC_HIZ` and report `NO_QC`.
  3. **`QC 2.0` Discrete Selection:** `5 V = (0.6 V, 0 V)`, `9 V = (3.3 V, 0.6 V)`, `12 V = (0.6 V, 0.6 V)`, `20 V = (3.3 V, 3.3 V)` (gated by `V_LIMIT`).
  4. **`QC 3.0` Continuous `±200 mV` Pulse Stepping (`3.6 V .. V_LIMIT`):** Enter Continuous Mode with `(D+ = 0.6 V, D- = 3.3 V)` (`60 ms` settle); `+200 mV` step = pulse `D+ → 3.3 V` for `1 ms` (`tGLITCH_V_CHANGE >= 200 µs`) then back to `0.6 V` (`30 ms` `VBUS` settle + `INA226` readback check); `-200 mV` step = pulse `D- → 0.6 V` for `1 ms` then back to `3.3 V`.

---

## 5. P1 High-Voltage Safety Architecture & Fault Interlocks

> [!CAUTION]
> **P1 Safety Invariant:** Because `VBUS` is wired straight through between the female and male USB-C connectors with **no disconnect switch**, firmware must treat every active voltage transition above `vSafe5V` (`5.5 V`) as a **potentially destructive energetic operation** against any attached downstream equipment.

```mermaid
stateDiagram-v2
    [*] --> PASSIVE : Cold/Warm Boot, *RST, ABORt, WDT, I2C Error, VBUS < 3.8V
    PASSIVE --> SCAN_5V : Arm Charger Scan (|I| <= 15 mA, VBUS clamped 4.5..5.5V)
    PASSIVE --> CABLE_VCONN : Arm Cable Read (VBUS < 4.0V, CC idle, 300 mA VCONN OCP)
    SCAN_5V --> PASSIVE : Done / VBUS > 5.5V / Error / Cancel
    CABLE_VCONN --> PASSIVE : Done (VCONN off + 230 ms discharge) / OCP / Error

    PASSIVE --> ARM_DIALOG : Local Tap TRIGGER (Refused if |I| > 15 mA)
    ARM_DIALOG --> PASSIVE : Cancel / < 1.0s Release / 10s Timeout / Popup Preempt
    ARM_DIALOG --> HV_ARMED_5V : Continuous 1,000 ms Local Hold ("UNPLUG OUTPUT LOAD!")

    HV_ARMED_5V --> HV_ACTIVE : Request PD/PPS/QC <= V_LIMIT (Default 20.0V; 2nd Confirm for EPR 28..48V)
    HV_ACTIVE --> HV_ARMED_5V : 1-Tap SAFE 5V (Sends PDO1 5V / QC 5V immediately)
    HV_ACTIVE --> PASSIVE : OVP / OCP / VBUS < 3.8V / Remote BLE Disc / *RST / ABORt
```

### 5.1 Six Mandatory P1 Hardware/Firmware Interlocks

| ID | Interlock Name | Exact Condition & Threshold | Enforcement Action & Audit Log |
|---|---|---|---|
| **P1-S1** | **Passive Zero-Emission Default** | Boot, `*RST`, `ABORt`, WDT reset, `FUSB302B` NACK, or `VBUS < 3,800 mV` for `>= 50 ms`. | `SWITCHES1 = 0x00` (`AUTO_CRC = 0`, `TX = 0`), `D+/D- = High-Z`, `hv_armed = 0`, `v_limit_mv = 20000`. |
| **P1-S2** | **Downstream Load-Current Pre-Arm Gate** | Calibrated `|I_bus| > 15,000 µA` (`15.0 mA`, evaluated on self-draw-compensated reading) when arming `SCAN_5V`, `CABLE_VCONN`, or `HV-ARM`. | Refuse arming (`SCPI -221,"Settings conflict; load current present"`); show 3 s warning `"LOAD CURRENT DETECTED / UNPLUG OUTPUT FIRST"`; emit `PD_BLK_LOAD`. |
| **P1-S3** | **`VBUS`-Off & `300 mA` `VCONN` Cable Gate** | `CABLE_VCONN` requires `INA226` `VBUS < 4,000 mV` **and** `MDAC` check confirming zero external `Rp`/traffic on `CC1` & `CC2` before `OCPREG = 0x0A` (`300 mA`) `VCONN` enable. | Abort immediately and cut `SWITCHES0` `VCONN` within `1 ms` on `I_OCP_TEMP`, `OCP`, `OVRTEMP`, or `VBUSOK`; emit `PD_VCONN_ERR`. |
| **P1-S4** | **Local Physical `1.0 s` Hold-to-Arm (`HV-ARM`)** | Any active `> 5.5 V` trigger requires `1,000 ms` continuous physical touch/key hold on `UNPLUG OUTPUT LOAD! / VBUS CAN REACH 48V` (reusing PR #8 `t3_zdlg_t` engine). Remote SCPI **cannot** self-arm unless `SYSTem:DIAGnostic ON` is active. | Auto-expires after `5 min` idle at `5 V`; shows persistent inverted red `HV!` top-bar badge while armed/active; emits `PD_ARM` / `PD_DISARM`. |
| **P1-S5** | **Two-Tier Voltage Ceiling & `100–500 Hz` OVP/OCP Trip** | Default `V_LIMIT = 20,000 mV` (`SPR`). Elevating `V_LIMIT` into `20,001 .. 48,000 mV` (`EPR`, hard ceiling `48.0 V < 50 V` rating) requires explicit `EPR >20V` confirmation. Every `INA226` sample checks:<br>• **OVP:** `VBUS > min(1.12 * V_target + 500 mV, 49,500 mV)` (`3` consecutive samples or `> 49.8 V` single sample)<br>• **OCP:** `|I_bus| > I_limit` (default `6.5 A` for `100 ms` or `12.0 A` instant). | Immediately transmit `PDO 1 (5 V)` Request + `CONTROL3 = SEND_HARD_RESET` + open `Rd` + `D+/D- = High-Z`, disarm `HV-ARM`, fire `200 ms` haptic alert, display red fault popup, and emit `PD_OVP_TRIP` / `PD_OCP_TRIP`. |
| **P1-S6** | **1-Tap `SAFE 5V` & BLE Disconnect Dead-Man** | Single tap on `SAFE 5V` footer (zero hold delay!), `USB:PD:TRIGger:SAFE`, `ABORt`, or BLE link loss during a remotely commanded `> 5 V` contract. | Negotiates `PDO 1 (5.0 V)` (`<= 30 ms`), releases `QC` lines to `High-Z`, and (on BLE loss / `ABORt`) clears `HV-ARM` and logs `PD_SAFE`. |

---

## 6. Pure-C99 Firmware Architecture, Concurrency & Data Structures

### 6.1 Module Layout & Zero-Task-Addition Concurrency Model
No new RTOS task is created (`0 B` task TCB/stack heap cost!). All Bus 1 (`PB02/PB01`) I²C operations remain **100% single-owner inside `t3_sampler` (`TASK_PRIO_BASE + 2`)**:

```text
firmware/
├── core/
│   ├── t3_model.h       # Compile-time MODEL=T3 vs MODEL=T3P traits (#define T3_HAS_PD_QC 0/1)
│   ├── t3_fusb302.h/.c  # Pure-C99 FUSB302B register/FIFO/MDAC/VCONN driver (callback I2C ops for host sim!)
│   ├── t3_pd_proto.h/.c # Pure-C99 USB-PD 2.0/3.0/3.1 EPR policy, sniffer, Charger V5, SOP'/SOP'' cable, trigger
│   └── t3_qc_proto.h/.c # Pure-C99 passive D+/D- classifier (T3 + T3P) & QC 2.0/3.0 pulse engine (T3P)
├── proto/
│   └── t3_scpi.c        # USB:PD:* and USB:QC:* command handlers
└── ui/
    └── t3_ui_minimal.c  # PAGE_PD_HUB, PAGE_PD_SNIFF, PAGE_PD_CAPS, PAGE_PD_CABLE, PAGE_PD_TRIG + HV-ARM modal
```

- **Dynamic `1 ms` Burst Pacing Without Changing OS Tick:**
  - When `t3_pd_proto` is idle or in passive `5V WAKE`, `t3_sampler` runs at its normal `100 Hz` (`10 ms`) cadence (or `INT_N` GPIO IRQ wake if Gate 0 confirms `INT_N` is wired).
  - Only while an active PD capture window (`SNIFF`, `SCAN_5V`, `CABLE_VCONN`) or PD contract handshake (`Request → Accept → PS_RDY`, `<= 600 ms`) is in flight, `t3_sampler` enables its existing **`1 ms`/`2 ms` `usr_timer` semaphore wake** (`s_usr_tmr_id` in [t3_sampler.c:156](../../firmware/core/t3_sampler.c#L156)) to drain up to `4` `FUSB302B` RX FIFO frames per pass, reverting automatically to `10 ms` tick sleep once `PS_RDY` settles (where `PPS` needs only `1` packet per `5,000 ms` and `EPR` needs `1` `KeepAlive` packet per `300 ms`).
- **Bus 0 (`PA06/PA05`) Barometer Coexistence on T3P:**
  - In `t3_bsp.c`, `t3_bsp_detect_board()` probes `0x77` (`BMP280`) and `0x20` (`ENS220`) on Bus 1 (`PB02/PB01`) first; if absent (as on T3P), it probes Bus 0 (`PA06/PA05`) under `s_i2c_mutex[0]` and records `s_baro_bus = 0U` (`1 B`). All subsequent `2 Hz` `t3_bsp_read_baro()` reads use `s_baro_bus` under `s_i2c_mutex[s_baro_bus]`, cleanly serializing with event-driven `CST816D` (`0x15`) touch reads.

### 6.2 Compact C99 Data Structures (`312 B` `RAM0` `.bss` + `1,024 B` `.dcache_ram_bss`)

```c
/* 1. Compact decoded PDO descriptor (8 B x 11 = 88 B in RAM0 .bss: 7 SPR + 4 EPR) */
typedef struct {
    uint16_t min_mv_10;   /* 10 mV units: 330..4800 -> 3.30..48.00 V */
    uint16_t max_mv_10;   /* 10 mV units: 500..4800 -> 5.00..48.00 V */
    uint16_t ma_or_pdp;   /* 10 mA units for Fixed/PPS (0..500 = 5.00 A), or Watts for AVS PDP */
    uint8_t  type;        /* 0=NONE, 1=FIXED, 2=BATT, 3=VAR, 4=PPS, 5=SPR_AVS, 6=EPR_AVS */
    uint8_t  flags;       /* bit0=epr_capable, bit1=unconstrained, bit2=dual_role, bits7:4=pos(1..11) */
} t3_pd_pdo_t;            /* 8 B */

/* 2. Live PD + QC summary in RAM0 .bss (224 B total; readable on ANY page & over SCPI) */
typedef struct {
    t3_pd_pdo_t pdos[11];         /*  88 B: SPR[0..6] (pos 1..7), EPR[7..10] (pos 8..11) */
    uint32_t    last_rdo;         /*   4 B: most recent Request / EPR_Request RDO */
    uint32_t    src_xid;          /*   4 B: SCEDB XID */
    uint32_t    cable_vdo1;       /*   4 B: SOP' Cable VDO 1 */
    uint32_t    cable_vdo2;       /*   4 B: SOP' Active Cable VDO 2 */
    uint32_t    arm_until_ms;     /*   4 B: local HV-ARM expiry timestamp */
    uint32_t    next_ka_ms;       /*   4 B: next 300 ms EPR_KeepAlive or 5000 ms PPS re-request */
    uint16_t    v_target_mv;      /*   2 B: active triggered target voltage (5000..48000) */
    uint16_t    i_target_ma;      /*   2 B: active requested current (100..5000) */
    uint16_t    v_limit_mv;       /*   2 B: P1 software OVP ceiling (default 20000; max 48000) */
    uint16_t    i_limit_ma;       /*   2 B: P1 software OCP ceiling (default 6500) */
    uint16_t    src_vid, src_pid; /*   4 B: charger VID/PID from SCEDB */
    uint16_t    cbl_vid, cbl_pid; /*   4 B: cable VID/PID from SOP' Identity */
    uint16_t    msg_cnt;          /*   2 B: saturating non-GoodCRC SOP frame count */
    uint16_t    gcrc_cnt;         /*   2 B: saturating GoodCRC count */
    uint16_t    epr_ka_cnt;       /*   2 B: saturating EPR KeepAlive count */
    uint16_t    epr_ka_ack_cnt;   /*   2 B: saturating EPR KeepAlive_Ack count */
    uint16_t    src_rev_bcd;      /*   2 B: RMDO revision/version */
    uint8_t     phy_ok;           /*   1 B: 1 if FUSB302B 0x91 verified on Bus 1 */
    uint8_t     mode;             /*   1 B: PASSIVE_HIZ, WAKE5V, SCAN5V, CABLE, TRIG_PD, TRIG_QC */
    uint8_t     cc_active;        /*   1 B: 0=none, 1=CC1, 2=CC2 */
    uint8_t     spec_rev;         /*   1 B: 2=PD2.0, 3=PD3.0/3.1 */
    uint8_t     spr_cnt, epr_cnt; /*   2 B: valid SPR (0..7) and EPR (0..4) PDO counts */
    uint8_t     active_pdo_pos;   /*   1 B: 1..11 active contracted object position */
    uint8_t     epr_active;       /*   1 B: 1 if in active EPR mode (requires 300 ms KeepAlive) */
    uint8_t     hv_armed;         /*   1 B: 1 if local 1.0 s HV-ARM active */
    uint8_t     epr_unlocked;     /*   1 B: 1 if >20 V tier explicitly unlocked */
    uint8_t     spr_pdp_w;        /*   1 B: advertised SPR PDP Watts */
    uint8_t     epr_pdp_w;        /*   1 B: advertised EPR PDP Watts (up to 240 W) */
    uint8_t     src_temp_c;       /*   1 B: charger Status internal temp C (0=N/A) */
    uint8_t     cbl_state;        /*   1 B: 0=NONE, 1=PASSIVE, 2=ACTIVE, 3=ERR */
    uint8_t     cbl_temp_c;       /*   1 B: active cable plug temp C */
    uint8_t     qc_class;         /*   1 B: passive D+/D- protocol enum (T3 & T3P) */
    uint8_t     warn_flags;       /*   1 B: FIFO alert, partial EPR, VCONN OCP, OVP/OCP trip bits */
    char        cbl_maker[17];    /*  17 B: NUL-terminated cable maker from Get_Manufacturer_Info */
    uint8_t     _pad[52];         /*  reserved/status bytes -> exact 224 B */
} t3_pd_summary_t;

/* 3. Deep Sniffer & Cable VDM Capture Ring in .dcache_ram_bss (1,024 B -> 0 B RAM0 cost!) */
typedef struct {
    uint16_t rel_10ms;  /* timestamp delta from capture start (0..655.35 s) */
    uint8_t  hdr_lo;
    uint8_t  hdr_hi;
    uint8_t  detail;    /* RDO pos / Ext chunk flags / EPR_Mode action */
    uint8_t  extra;     /* EPR_Mode data / VDM cmd */
} t3_pd_sniff_row_t;    /* 6 B x 128 = 768 B */

typedef struct {
    t3_pd_sniff_row_t ring[128];   /* 768 B circular packet history */
    uint16_t          svids[16];   /*  32 B discovered cable SVIDs */
    uint32_t          mode_vdos[16];/* 64 B primary mode VDO per SVID */
    uint32_t          raw_id_vdos[7];/*28 B raw SOP' Discover Identity VDOs */
    uint8_t           scedb_raw[26];/* 26 B raw Source_Capabilities_Extended */
    uint8_t           sdb_raw[8];  /*   8 B raw Status Data Block */
    uint8_t           head, count, svid_cnt, _rsv[95]; /* -> exact 1,024 B */
} t3_pd_dcache_ws_t;
```

---

## 7. 70+ Operator Ergonomic GUI Specification (`240×240` ST7789V)

Designed strictly for a **70+ year old operator with impaired eyesight and shaking hands** (maximum stroke height using the `322`-glyph `SMOOTH` Azeret Mono font, `>= 4.5:1` WCAG contrast across all 7 themes including `BLACK` and `LIGHT`, zero tiny cramped labels, and `>= 48 px` tall touch targets with `>= 4 px` guard spacing):

### 7.1 Navigation & Screen Layouts (`240 × 240 px`)
- **Top Status Bar (`y = 0..21`):** Existing direction arrow, blinking red padlock (`SYST:LOCK`), amber `DG` pill (`SYST:DIAG`), `BLE` status — plus an **inverted red `HV!` pill** whenever `HV-ARM` or `> 5.5 V` active triggering is engaged.
- **`HOME` Info Strip:** Displays live passive/negotiated protocol tag (e.g., `PD3 20V`, `EPR 28V`, `PPS`, `QC2 9V`, `APPLE 2.4A`, `DCP`) in place of raw voltage clutter when enabled.
- **`PAGE_MENU` Entry:** On `MODEL=T3P`, adds **`PD / QC`** tile opening `PAGE_PD_HUB` (`2×2` grid of **`112 × 82 px`** high-contrast tiles at `y = 26..196` + `40 px` `BACK` footer):
  1. **`SNIFFER`** (`x = 4..115, y = 26..107`) → `PAGE_PD_SNIFF`
  2. **`CHARGER`** (`x = 124..235, y = 26..107`) → `PAGE_PD_CAPS`
  3. **`CABLE`** (`x = 4..115, y = 114..195`) → `PAGE_PD_CABLE`
  4. **`TRIGGER`** (`x = 124..235, y = 114..195`) → `HV-ARM` modal → `PAGE_PD_TRIG`

### 7.2 Subpage Ergonomics
1. **`PAGE_PD_SNIFF` (`LIVE SNIFFER`):**
   - Top summary card (`y = 24..72`): Large `24 px` live contract (`20.0V 3.0A  PD3.0`) + mode toggle pill (`[ HIGH-Z ]` / `[ 5V WAKE ]`, `108 × 44 px`).
   - Scrollable 5-row packet list (`y = 76..192`, `22 px` row stride, large `16 px` smooth glyphs: `> SRC_CAP  5 PDO`, `< REQ P4   20V`, `> ACCEPT   I2`, `> PS_RDY   I3`).
   - Footer (`y = 196..239`, `44 px` tall): `[ BACK ]` (`76×44`), `[ CLEAR ]` (`76×44`), `[ PAUSE ]` (`76×44`).
2. **`PAGE_PD_CAPS` (`5V CHARGER SCAN`):**
   - 1-tap `[ SCAN AT 5V ]` (`152 × 48 px`) when idle; once scanned, swipe or tap `[ PAGE ]` (`76 × 48 px`) across 3 clean, uncluttered large-font cards:
     - **Card 1 (`SPR PDOs`):** Up to 5 rows/page at `24 px` stride (`1: 5.0V  3.0A`, `2: 9.0V  3.0A`, `4: 20.0V 5.0A`, `5: 3.3-21V 5A`).
     - **Card 2 (`EPR PDOs`):** `8: 28.0V 5.0A`, `9: 36.0V 5.0A`, `10: 48.0V 5.0A`, `AVS 15-48V 240W`.
     - **Card 3 (`CHARGER ID`):** `VID:PID 32AC:0022`, `SPR 100W / EPR 240W`, `PD 3.2`, `TEMP 38C`.
3. **`PAGE_PD_CABLE` (`E-MARKER READER`):**
   - Giant `28 px` headline (`50V  5A  EPR` or `20V  3A`), `20 px` speed line (`USB4 GEN3 40G`), type (`PASSIVE` / `ACTIVE 36C`), and maker/ID (`EEVER 20C2:0A14`), plus `[ READ ]` (`112 × 48 px`) and `[ BACK ]` (`112 × 48 px`).
4. **`PAGE_PD_TRIG` (`ACTIVE VOLTAGE TRIGGER`):**
   - **`y = 24..74` (`50 px` Live Meter Card):** Giant `32 px` live `INA226` `VBUS` + `20 px` `IBUS` (`20.03V  0.00A`) so the operator sees real wire voltage immediately.
   - **`y = 78..126` (`48 px` Mode & Profile Row):** `[ MODE: PD FIX ]` (`148 × 48 px` cycles `PD FIX → PPS → EPR → QC2 → QC3`) + `[ LIM 20V ]` (`80 × 48 px`).
   - **`y = 132..184` (`52 px` Large Adjust Controls):** **`[  -  ]` (`74 × 52 px`)**, target readout **`15.0 V`** (`80 × 52 px`), **`[  +  ]` (`74 × 52 px`)** (`±1 PDO` in Fixed/QC2; `±100 mV` tap / `±1.0 V` hold in PPS; `±200 mV` in QC3).
   - **`y = 190..238` (`48 px` Full-Width Emergency Drop):** **`[   SAFE 5V / OFF   ]` (`232 × 48 px` solid high-contrast red/green button)** — one tap anywhere across the bottom third immediately drops `VBUS` to `5 V`!

---

## 8. SCPI-99 Command Tree, Error Mapping, Syslog Events & Web Console

### 8.1 Proposed SCPI Command Reference (`USB:PD:*` & `USB:QC:*`)

| SCPI Command / Query | Availability | Parameters / Return Format | Safety Gate & Notes |
|---|---|---|---|
| `SYSTem:MODel?` | `T3`, `T3P` | `"T3"` or `"T3P"` | Matches `*IDN?` model field (`ATORCH,T3P,...`). |
| `USB:QC:CLASs?` | **`T3` & `T3P`** | `"SDP_OR_OPEN"`, `"BC12_DCP"`, `"APPLE_2P4A"`, `"SAMSUNG_2A"`, `"QC2_9V"`, `"QC3_CONT"`, etc. | 100% passive `PC03`/`PC02` GPADC classifier. |
| `USB:PD:STATus?` | `T3P` *(`-241` on `T3`)* | `phy_ok,mode,cc,rev,armed,arm_rem_s,v_lim_mv,v_tgt_mv,spr_cnt,epr_cnt,rdo_pos,msg_cnt,gcrc_cnt,warn` | Single-line CSV, PyVISA-safe. |
| `USB:PD:SNIFf:MODe <OFF\|HIGHZ\|WAKE5V>` | `T3P` | Query `USB:PD:SNIFf:MODe?` → `"HIGHZ"` | Passive only; refused (`-221`) while actively triggering `> 5 V`. |
| `USB:PD:SNIFf:COUNt?` | `T3P` | `retained_rows,total_msgs,goodcrc,epr_ka,epr_ka_ack` | Reads saturating counters. |
| `USB:PD:SNIFf:DATA? [<start>,<count>]` | `T3P` | Semicolon-delimited decoded rows (`t_ms,role,type,detail`) capped `<= 220 B`/query | Reads `.dcache_ram_bss` 128-row ring (`0 B` heap). |
| `USB:PD:SNIFf:CLEar` | `T3P` | Clears sniffer ring and counters | Safe at any time. |
| `USB:PD:SCAN` | `T3P` | Runs `5 V`-clamped Charger V5 + optional `5 V` EPR peek | Requires `\|I_bus\| <= 15 mA` (`-221` if load present); `VBUS` stays `4.5..5.5 V`. |
| `USB:PD:CAPS?` | `T3P` | `pos:type:min_mv:max_mv:ma_or_w;...` (`1..11`) | Returns cached SPR + EPR PDOs from sniff or scan. |
| `USB:PD:EXTended?` | `T3P` | `vid_hex,pid_hex,xid_hex,fw,hw,spr_w,epr_w,temp_c,rev_hex,q_mask` | Returns `CHARGER V5` PD 3.x extended fields. |
| `USB:PD:CABLe:SCAN` | `T3P` | Runs standalone `300 mA`-OCP `VCONN` `SOP'`/`SOP''` cable scan | Requires `VBUS < 4.0 V` (`[HID]` power) & `CC` idle (`-221` otherwise). |
| `USB:PD:CABLe?` | `T3P` | `state,active,epr,max_v,max_a,speed_str,vid_hex,pid_hex,"maker",temp_c,svid_csv` | Returns decoded E-Marker / Active cable summary. |
| `USB:PD:TRIGger:ARM?` | `T3P` | `armed,remaining_s,epr_unlocked` | **No `ARM ON` SCPI command exists** (physical `1 s` hold required unless `SYST:DIAG ON`). |
| `USB:PD:TRIGger:VOLTage:LIMit <mv>` | `T3P` | `5000 .. 48000` (`> 20000` requires `epr_unlocked` or `SYST:DIAG ON`) | Query `...LIMit?` → `20000`. |
| `USB:PD:TRIGger:FIXED <pos>[,<ma>]` | `T3P` | Requests Fixed PDO `1..10` (`<= V_LIMIT`) | Requires `HV-ARM` (or `SYST:DIAG ON`) and `\|I_bus\| <= 15 mA` on entry from `5 V`. |
| `USB:PD:TRIGger:PPS <pos>,<mv>[,<ma>]` | `T3P` | Requests PPS/AVS APDO (`20 mV` / `100 mV` steps `<= V_LIMIT`) | Autonomous `5.0 s` PPS / `300 ms` EPR KeepAlive maintained by `t3_sampler`. |
| `USB:QC:TRIGger:MODe <OFF\|QC2\|QC3>` | `T3P` | Runs `1.35 s` HVDCP unlock (`-240` if charger not QC capable) | Requires `HV-ARM` (or `SYST:DIAG ON`). |
| `USB:QC:TRIGger:VOLTage <mv>` | `T3P` | `5000\|9000\|12000\|20000` (`QC2`) or `3600..20000` (`QC3`, `200 mV` steps `<= V_LIMIT`) | Requires active `QC2`/`QC3` mode + `HV-ARM`. |
| `USB:PD:TRIGger:SAFE` | `T3P` | Drops `VBUS` to `5 V` (`PDO 1`), releases `QC` to `High-Z`, disarms `HV-ARM` | **Always accepted** (even when `SYST:LOCK ON` or un-armed). |

### 8.2 Structured `6E400004` Event-Log / RFC 5424 Syslog Tags
`PD_ARM`, `PD_DISARM`, `PD_BLK_LOAD`, `PD_SCAN_OK`, `PD_CBL_OK`, `PD_VCONN_ERR`, `PD_TRIG_SET` (`v1 = target_mv, v2 = pdo_or_mode`), `PD_SAFE` (`v1 = reason`), `PD_OVP_TRIP` (`v1 = meas_mv, v2 = lim_mv`), `PD_OCP_TRIP` (`v1 = meas_ma, v2 = lim_ma`).

### 8.3 WebBLE Console (`web/console.html`) & LAN Bench Portal (`ate-bench-portal`) Integration
- When `*IDN?` returns `ATORCH,T3P,...`, `web/console.html` (`0 B` firmware Flash cost!) automatically reveals a **`PD / QC Inspector`** drawer:
  - Live `D+`/`D-` protocol pill (also shown for standard `T3` via `USB:QC:CLASs?`), PDO capability table (`Scan 5V`), E-Marker cable badge (`Read Cable`), live PD packet sniffer table, and safety-gated `Trigger` controls (displaying local `HV-ARM` status + instant red **`SAFE 5V`** button).

---

## 9. Flash Partition Geometry, Build Strategy & Memory Budget (Including `E1` & `E2`)

### 9.1 Stock T3P `3.0.3` → Open Firmware Flash Partition Migration (`2 MiB` NOR)

| NOR Address Range | Stock T3 (`V2.0.4`) | Stock T3P (`V3.0.3`) | Open Firmware (`MODEL=T3` & `MODEL=T3P`) | Notes & Safety |
|---|---|---|---|---|
| `0x000000..0x004FFF` (`20 KiB`) | `root` + `uboot.boot` (`0x75A6`) + `isd_config.ini` + `otp_cfg` | `root` + **HID-IAP `uboot.boot` (`53b7b7f6`, `PA11` key gate!)** + `isd_config.ini` + `otp_cfg` | **100% Untouched & Write-Protected** | Preserves factory trim AND T3P's `PA11` power-on USB-HID IAP recovery bootloader! |
| `0x005000..0x137FFF` (`1,228 KiB`) | `app_area_head` + `app.bin` + `54,048 B` OEM `res` | Stock `3.0.3` `app.bin` (`1,465,664 B`) + `<= 53,696 B` `res` extends to **`0x178000`** | **`app_area_head` (`VM=0x138000, len=0x8000`) + `~1.10 MiB` `app.bin` + preserved T3P OEM `res`** (with `0x12A000..0x137FFF` BLE-OTA `res` scratch) | Open `MODEL=T3P` `app.bin` is **`~365 KiB` smaller** than stock `3.0.3`, fitting comfortably below `0x12A000`! |
| `0x138000..0x13FFFF` (`32 KiB`) | `VM` (`TCFG_VM_SIZE = 32`) | *(Inside stock `3.0.3` `app.bin` tail)* | **`32 KiB` JieLi `VM` (`btstack` radio trims)** | Converted once from T3P backup via `convert_template_v203.py --model t3p`. |
| `0x140000..0x1EFFFF` (`704 KiB`) | Oversized blank `VM` tail | Stock `3.0.3` `app.bin` tail (`0x140000..0x177FFF`) + stock `VM` (`>= 0x178000`) | **`704 KiB` LittleFS (`littlefs` logs, `/cfg/*.bin`, `/ota/stage.bin` BLE OTA)** | Identical `704 KiB` LittleFS & wireless BLE-OTA on both `T3` and `T3P`! |
| `0x1F0000..0x1F3FFF` (`16 KiB`) | `VM` tail + `BTIF` + `EXIF` | *(Verify `BTIF`/`EXIF` @ Gate 0)* | `8 KiB` `T3C1` `nvcal` (`0x1F0000..0x1F1FFF`) + `BTIF` + `EXIF` | Verify zero overlap at Gate 0 before enabling `nvcal` writes on T3P. |
| `0x1F4000..0x1FEFFF` (`44 KiB`) | `40 KiB` OEM `DATA` (`KV00` factory cal) + `4 KiB` survival vault | *(Verify `DATA` `KV00` offset @ Gate 0)* | **Read-only OEM `KV00` factory cal** + `0x1FE000` vault | Never erased; 2-pass full `2 MiB` backup restores 100% stock `3.0.3` layout. |
| `0x1FF000..0x1FFFFF` (`4 KiB`) | `key_mac` (`0x1FFF40..47`) | `key_mac` (`0x1FF000`, `VERIFIED` in `audit_stock_recovery.py:90`) | **100% Untouched & Write-Protected** | Checked by `t3_uboot_same_meter.py` to prevent cross-unit flashing. |

### 9.2 Byte-Level Flash, `.bss`, `.dcache_ram_bss` & `HEAP_FLOOR` Budget

**Current Verified Baseline (`7e3a78f` on `T3-Orange`):**
- `app.bin` = **`1,071,328 B`** → BLE-OTA ceiling **`1,145,824 B`** (`0x12A000 - 0x005100 - 54,048`) → **`74,496 B` (`72.75 KiB`) BLE-OTA Flash headroom**.
- `.t3ota` = **`644,907 B`** (`629.8 KiB` of `704 KiB` LittleFS).
- `.bss` = **`92,224 B`**, `.data` = `6,976 B`, `_MALLOC_SIZE` = **`93,696 B`**, `DIAG:OTA:LAST? HEAP_FLOOR` = **`9,472 B`** (mandatory floor `>= 8,192 B` → **`1,280 B` `RAM0` `.bss` headroom**).
- `.dcache_ram_bss` (`0x00372000`, `24,576 B` static SRAM outside `RAM0`): `~8,500 B` used → **`> 15,000 B` free at `0 B` `HEAP_FLOOR` cost**.

| Component | XIP Flash (`app.bin`) | `RAM0` `.bss` (`1:1` vs `HEAP_FLOOR`) | `.dcache_ram_bss` (`0 B` `HEAP_FLOOR` cost) | Target Builds |
|---|---:|---:|---:|---|
| **Baseline (`7e3a78f`)** | **`1,071,328 B`** | **`92,224 B`** | `~8,500 B` | `MODEL=T3`, `MODEL=T3P` |
| Passive `D+`/`D-` Classifier + `USB:QC:CLASs?` (`t3_qc_proto.c` base) | `+750 B` | `+8 B` | `0 B` | **Both `T3` & `T3P`** |
| `t3_fusb302.c` (`0x22` PHY, FIFO, `MDAC`, `VCONN`, Bus-0 baro fallback) | `+3,200 B` | `+32 B` | `0 B` | `MODEL=T3P` |
| `t3_pd_proto.c` (Sniff, SPR/EPR, Charger V5, `SOP'`/`SOP''` Cable, Trigger + KeepAlives) | `+8,800 B` | `+224 B` | **`+1,024 B`** | `MODEL=T3P` |
| Active `QC 2.0 / 3.0` Trigger Engine (`t3_qc_proto.c` active) | `+1,350 B` | `+16 B` | `0 B` | `MODEL=T3P` |
| `t3_ui_minimal.c` (`PAGE_PD_HUB/SNIFF/CAPS/CABLE/TRIG` + `HV-ARM` reuse of `t3_zdlg_t`) | `+6,600 B` | `+32 B` | `0 B` | `MODEL=T3P` |
| `t3_scpi.c` + `t3_help.c` (`USB:PD:*`, `USB:QC:TRIG*`, XIP help topic) | `+3,800 B` | `0 B` | `0 B` | `MODEL=T3P` |
| **Deferred `E1` (PR #11 `@rsipka` on-device `PAGE_UPDATE` OTA screen)** | **`+2,660 B`** | **`+140 B`** | `0 B` | **Both `T3` & `T3P`** |
| **Deferred `E2` (PR #12 `@rsipka` `2 s` left-key screen lock / `SYST:LOCK:SCR`)** | **`+1,430 B`** | **`+14 B`** | `0 B` | **Both `T3` & `T3P`** |
| **Projected `MODEL=T3` Total (`+ Passive QC + E1 + E2`)** | **`~1,076,168 B`** *(margin: **`69,656 B` / `68.0 KiB`**)* | **`92,386 B`** *(`HEAP_FLOOR ≈` **`9,310 B`**)* | `~8,500 B` | **PASS (`> 8,192 B`)** |
| **Projected `MODEL=T3P` Total (`Full PD/EPR/Cable/QC + E1 + E2`)** | **`~1,099,918 B`** *(margin: **`45,906 B` / `44.8 KiB`**)* | **`92,690 B`** *(`HEAP_FLOOR ≈` **`9,006 B`**)* | **`~9,524 B`** *(of `24,576 B`)* | **PASS (`> 8,192 B`)** |

### 9.3 Architectural Decision: Separate `MODEL=T3` / `MODEL=T3P` Targets
- Adopting compile-time **`MODEL=T3` (default) and `MODEL=T3P`** via `firmware/core/t3_model.h` (aligned with PR #9's `MODEL` infrastructure, while generalizing `t3_ota.c`'s `"ATORCH," T3_MODEL_NAME ","` KMP prefix matcher) keeps `MODEL=T3` `23.7 KiB` leaner, enforces hardware-matched BLE-OTA `"wrong_model"` rejection, sets distinct `*IDN?` (`ATORCH,T3P,...`) and BLE advertisement (`T3P_MTR`), and allows **both `@rsipka` items `E1` and `E2` to fit comfortably on both `T3` and `T3P`**.

---

## 10. Gate 0 Bench Arrival Checklist & Staged Bring-Up Plan

> [!IMPORTANT]
> **Hold Until Hardware Arrival:** Per project direction, firmware implementation is held until the ordered ATORCH T3P unit(s) arrive on the bench. Execute **Gate 0** below in strict chronological order before erasing or writing any Flash sector on a T3P unit.

### 10.1 Gate 0 — Non-Destructive Arrival Audit (Execute First on Arrival)
1. **Stock Behavior & USB Descriptor Baseline (Read-Only):**
   - Power the T3P via a `5 V`-only USB-A-to-C cable on the measurement input and record stock UI screens, firmware version (`V3.0.x`), BLE advertising name/MAC (`T3P_BLE`), and idle self-draw on Top (male) vs Bottom (female) port (identifying the self-draw-free port and shunt polarity).
   - Connect the side `[HID]` port to Linux (`tbdev` / Pi) and capture `lsusb -v` descriptors in normal APP mode (`0483:5750`, Usage `FF02:0002`, product string).
2. **Mask-ROM `BR35UBOOT1.00` Entry & 2-Pass Full `2 MiB` Backup:**
   - Test non-destructive entry into `BR35UBOOT1.00` (`/dev/sg*`) via `scripts/t3_uboot_probe.py` (or `L+R` key chord if supported by stock `3.0.x`).
   - Run `scripts/t3_backup.py` to capture **two consecutive `2,097,152 B` (`0x000000..0x1FFFFF`) full NOR dumps in a single halted UBOOT session**, verify identical SHA-256 hashes, and archive the golden per-unit backup offline.
3. **Offline Disassembly & Partition Verification from Unit's Own `2 MiB` Dump:**
   - Inspect `root[0..5]` (`0x000000..0x004FFF`), `app_area_head` (`0x005000`: exact `app.bin`, `VM`, `PRCT`, `BTIF`, `EXIF` addresses/lengths), `res` directory (`DATA` offset — confirm `0x1F4000..0x1FDFFF` OEM `KV00` `550c00000001` calibration record), and `key_mac` (`0x1FFF40..0x1FFF47`).
   - Disassemble the unit's own stock `app.bin` around `PC02`/`PC03` GPADC and `fusb302_task` to extract:
     1. Exact GPIO pins / pull-up-pull-down / companion IC commands used for **active `QC 2.0 / 3.0`** (and any `AFC`/`FCP`/`SCP`/`UFCS` hardware support);
     2. Exact GPIO pin (if any) wired to **`FUSB302B` Pin 5 (`INT_N`)**; and
     3. Exact `FUSB302B` `CC1`/`CC2` switching logic for both plug orientations.
4. **Microscope PCB Teardown Photography (`docs/images/t3p-pcb-front.jpg` & `t3p-pcb-back.jpg`):**
   - Photograph both PCB sides under the Tomlov TM4K microscope to verify IC package markings (`AC7076A6`, `FUSB302B*`, `INA226`/`I340U`, `BMP280`/`ENS220`, `SC7A20`, and any `D+`/`D-` switch/resistor network or `VBUS` divider on `FUSB302B` Pin 2).

### 10.2 Post-Arrival Implementation Phases (`T3P-1` → `T3P-4`)
1. **Phase `T3P-1` (Template & Passive Bring-Up):** Add `--model t3p` to `convert_template_v203.py` + `t3_model.h`, verify boot + `BR35UBOOT1.00` + stock restore round-trip on T3P, verify Bus-0 barometer fallback, verify `INA226` zero/polarity, and bring up `t3_fusb302.c` + passive `HIGH-Z` / `5V WAKE` sniffer + `PAGE_PD_SNIFF` + `USB:QC:CLASs?`.
2. **Phase `T3P-2` (Safe `5 V` Active Interrogation):** Bring up `5 V`-clamped `CHARGER V5` + non-elevating EPR capability peek (`PAGE_PD_CAPS`, `USB:PD:SCAN`, `CAPS?`, `EXTended?`) and `[HID]`-powered `300 mA`-OCP `VCONN` `SOP'`/`SOP''` cable reader (`PAGE_PD_CABLE`, `USB:PD:CABLe*`).
3. **Phase `T3P-3` (P1-Hardened Active Triggering):** Bring up `1.0 s` local `HV-ARM` dialog, `15 mA` load gate, `100–500 Hz` OVP/OCP hardware trip, `300 ms` `EPR_KeepAlive` & `5.0 s` `PPS` keep-alive, `QC 2.0 / 3.0` active stepping, `PAGE_PD_TRIG`, `USB:PD:TRIGger:*`, and `web/console.html` PD/QC drawer.
4. **Phase `T3P-4` (Memory Audit & `E1` / `E2` Integration):** Measure live silicon `app.bin`, `.t3ota`, `UI`/`SAMPLER` stack HWM, and two-pass BLE-OTA `DIAG:OTA:LAST? HEAP_FLOOR` on T3P; once confirmed within the §9.2 budget (`>= 8,192 B` `HEAP_FLOOR`), integrate `@rsipka`'s deferred `E1` (`PAGE_UPDATE`) and `E2` (`2 s` left-key screen lock).
