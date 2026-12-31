# ATORCH T3 (JieLi AC707N / BR35) — Consolidated MCU & Hardware Technical Reference

**Last Updated:** 2026-12-22  
**Firmware Baseline:** `v0.6.0` (`0.6.0-scpi`, `ate-atorch-t3-open`)  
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

The `2 MiB` Puya `P25Q16H` SPI0 NOR flash (`0x000000..0x1FFFFF`, JEDEC `0x856015`, `512 × 4 KiB` erase sectors) uses JieLi's `SDFILE` partition structure. Decoded and CRC-16 verified across two independent retail units (`V2.0.4` stock backups) and `e_badge_707_sdk_200` (`d0167685d032`):

### 2.1 Complete `0x000000..0x1FFFFF` `SDFILE` Partition Map

#### Zone 1 — Root Directory & Boot Region (`0x000000..0x004FFF`, `20 KiB` = `5` sectors, LFSR key `0xFFFF`, identical across units)

| Byte Range | Size | `SDFILE` Entry | Contents & Hardware Role |
|---|---:|---|---|
| `0x000000..0x00001F` | `32 B` | `root[0]` | Flash header (`AC707N`, ver `0.01`, `len=0x1FF000`, `hcrc=0x4B0B`). |
| `0x000020..0x0000BF` | `160 B` | `root[1..5]` | Five 32-byte `SDFILE` root directory descriptors. |
| `0x0000C0..0x0046AF` | `17,904 B` (`0x45F0`) | `root[1]` `uboot.boot` | Stage-1 bootloader (`dcrc=0x75A6`): configures 4-wire DTR SPI0, validates `0x005000` `dcrc0`/`dcrc1`, implements USB `BR35UBOOT1.00` (`/dev/sg*`), and jumps to XIP `0x0C000100`. |
| `0x0046B0..0x004736` | `135 B` (`0x0087`) | `root[2]` `isd_config.ini` | Plain TLV boot config (`dcrc=0x1D7D`): `SPI=4_3_1_0`, `NORFLASH_DTR_EN=1`, `NORFLASH_WPS_EN=0`, `RESET=PB07_08_0` (`8 s` active-low hardware reset on Right button `PB07`), `SD_LATCH_IO`. |
| `0x004737..0x004836` | `256 B` (`0x0100`) | `root[5]` `otp_cfg` | `75 B` active trim/OTP data (`0x004737..0x004781`) + `181 B` `0xFF`. |
| `0x004837..0x004FFF` | `1,993 B` | *(tail)* | Unreferenced `0xFF` tail sharing `4 KiB` erase sector `0x004000..0x004FFF` with the end of `uboot.boot`, `isd_config.ini`, and `otp_cfg` — **never erase or modify `< 0x005000`**. |

#### Zone 2 — Application Slot (`0x005000..0x137FFF`, `0x133000` = `1,228 KiB` / `1,257,472 B` = `307` sectors, LFSR key `0x8D07 ^ (rel >> 2)`)

| Byte Range | Size | `SDFILE` Entry | Contents & Packing Details |
|---|---:|---|---|
| `0x005000..0x0050FF` | `256 B` (`0x0100`) | `app_area_head` (`root[3]`) | 8-slot `SDFILE` directory (`dcrc0` in `entry[0]`): `entry[0]` `app_area_head` (`0x0C000100`), `entry[1]` `app.bin` (`dcrc1`), `entry[2]` `VM` (`0x138000..0x1F1FFF`), `entry[3]` `PRCT` (`0x000000..0x138000`), `entry[4]` `BTIF` (`0x1F2000`), `entry[5]` `EXIF` (`0x1F3000`). Note `dcrc0` and `dcrc1` cover strictly `0x005000 .. (0x005100 + len(app.bin))`. |
| `0x005100..0x0FFFFF` *(at `v0.5.3`)* | `1,028,096 B` (`0xFB000` padded with header) | `app.bin` + OEM `res` | Compiled `app.bin` (`970,336 B` / `0xECE60` at `v0.5.3`) + `54,048 B` (`0xD320`) OEM `res` directory (`EXT_RESERVED`, `DATA` pointer → `0x1F4000` `len=0x00A000`, `tone_en` `19,024 B` `.wtg`/`.sin` voice prompts, `cfg_tool.bin`, `p11_code.bin`, `config.dat`). |
| `0x100000..0x137FFF` *(at `v0.5.3`)* | `229,376 B` (`224.0 KiB`, `56` sectors) | *(free headroom)* | Unused `0xFF` slot tail (`v0.5.3` uses **`81.8%`** padded / `1,024,640 B` **`81.5%`** unpadded of `0x133000`; historical `v0.5.2`: `app.bin = 967,008 B`, slot `1,024,000 B` / `81.4%`; `v0.5.1`: Release `995,328 B` / `79.2%`, DIAGS `1,011,712 B` / `80.5%`). |

- Slot flashing MUST go through `scripts/t3_flash_slot.py --slot <path>`, which enforces the `< 0x138000` upper bound and performs a full readback SHA-256 verification before resetting out of UBOOT.

#### Zone 3 — Upper Data, NVRAM & Factory Region (`0x138000..0x1FFFFF`, `800 KiB` = `200` sectors)

| Byte Range | Size (`4 KiB` Sectors) | `SDFILE` Entry | Contents & Stock Occupancy |
|---|---:|---|---|
| `0x138000..0x1F1FFF` | `744 KiB` (`186`, `len=0x0BA000`) | `app_area_head[2]` `VM` | JieLi `syscfg` / `vm.a` wear-leveled NVRAM (`5A 5A 5A FF` header at `0x138000` with `~250 B` active; `185` sectors `0x139000..0x1F1FFF` = `740 KiB` are `100%` `0xFF` on stock backups). In `SDK/apps/watch/board/br35/sdk_config.h:35` (`#define TCFG_VM_SIZE 32`) and `user_cfg.c:66-67` (`vm_max_sector_align_size_config = TCFG_VM_SIZE`), runtime `vm.a` management is **already capped at `32 KiB` (`0x138000..0x13FFFF`, `8` sectors)**, actively used by `btctrler.a`/`btstack.a`/`cpu.a` (`id=53` XOSC/LRC trim, `CFG_BT_TRIM_INFO=93`, `CFG_BT_FRE_OFFSET=110`, `CFG_BLE_MODE_INFO=83`; user IDs `CFG_USER_DEFINE_BEGIN..END = 1..49`). |
| `0x1F2000..0x1F2FFF` | `4 KiB` (`1`) | `app_area_head[4]` `BTIF` | Bluetooth interface config sector (`100%` `0xFF` on both audited units). |
| `0x1F3000..0x1F3FFF` | `4 KiB` (`1`) | `app_area_head[5]` `EXIF` | JieLi RCSP single-bank OTA handoff/scratch metadata sector (`100%` `0xFF` on both units). |
| `0x1F4000..0x1FDFFF` | `40 KiB` (`10`, `len=0x00A000`) | `res[1]` `DATA` | **ATORCH OEM FlashDB (`FDB0` / `KV00`):** holds per-unit factory `INA226` calibration (`550c00000001`: `v_gain`, `i_gain`, `v_offset`, `i_zero`) and stock accumulators. Strictly read-only in open firmware (`TCFG_DATA_STORAGE_FDB_ENABLE = DISABLE`). |
| `0x1FE000..0x1FEFFF` | `4 KiB` (`1`) | *(unallocated)* | Unreferenced in `root`, `app_area_head`, and `res` (`100%` `0xFF` on both units; used only when `CONFIG_ANC_ENABLE=1` in `isd_config_rule.c` for earphone `ANCIF`/`ANCIF1`). |
| `0x1FF000..0x1FFFFF` | `4 KiB` (`1`) | `root[4]` `key_mac` | Unique factory MAC sector: **`8` active bytes at `0x1FFF40..0x1FFF47`** (`0x1FFF40..0x1FFF45` = 6-byte little-endian factory MAC; `0x1FFF46..0x1FFF47` = **big-endian (`>H`) `CRC-16/XMODEM` (`poly=0x1021, init=0x0000`)** over those 6 bytes, verified across both retail units; remaining `4,088 B` = `0xFF`). **Never erase or overwrite.** |

### 2.2 Programmatic Write vs. Erase Granularity (`P25Q16H` / `tzflash_api.h` / `jluboottool.py`)

| Operation | Minimum Granularity | Mechanism & Verified Constraints |
|---|---:|---|
| **In-firmware write (`1 → 0` into `0xFF`)** | **`1 byte`** *(down to `1-bit` `1 → 0`, `FDB_WRITE_GRAN = 1`)* | `tzflash_write(buf, len, offset)` (`tzflash_api.h`, `inside_norflash.c`): issues `P25Q16H` Page Program (`0x02`/`0x32`, `1..256 B`), auto-splitting across `256 B` page boundaries under the SDK's internal flash mutex and XIP suspend/lock. Requires task context (`!cpu_in_irq()` and `!cpu_irq_disabled()`). Enables append-only small records without erasing until a sector fills. |
| **Standard erase (`0 → 1` → `0xFF`)** | **`4,096 B` (`4 KiB`, `0x1000`-aligned)** | In-firmware: `tzflash_ioctl(IOCTL_ERASE_SECTOR, addr)` (`0x20`, paired with `ble_busy_wait_idle()`; `64 KiB` block erase `IOCTL_ERASE_BLOCK` `0xD8` also available). Over USB UBOOT (`jluboottool.py`): `ERASE_FLASH_SECTOR` (`0xFB01`, `4 KiB`) and `ERASE_FLASH_BLOCK` (`0xFB00`, `64 KiB`). |
| **Hardware `256 B` page erase (`0x81`)** | `256 B` *(`0x100`-aligned, **unverified in `cpu.a`**)* | Supported in silicon by Puya `P25Q16H` (`Page Erase 0x81`) and defined in `inside_norflash.c` (`IOCTL_ERASE_PAGE = 204`), but **assumed/unverified in prebuilt `cpu.a`** until tested on live silicon. Design all firmware storage around standard `4 KiB` sector erases + `1 B` append writes. |

### 2.3 Open-Firmware Flash Utilization & Stock-Restorability Policy

- **Through `v0.5.3`:** Open firmware flashes strictly `< 0x138000` (`0x005000..0x137FFF`), while `btstack`/`VM` uses JieLi's existing `VM` descriptor at `0x138000` (capped at `32 KiB` in runtime RAM config via `TCFG_VM_SIZE = 32`).
- **Planned `v0.6+` upper-flash partitioning (`712 KiB` unlocked from oversized `744 KiB` `VM`):** Because `TCFG_VM_SIZE = 32` (`vm_max_sector_align_size_config = 32`) already limits `vm.a` to `0x138000..0x13FFFF` (`32 KiB`, `8` sectors), shrinking `app_area_head[2]` `VM` `len` to `0x008000` (`32 KiB`) unlocks **`712 KiB` (`0x140000..0x1F1FFF`, `178` sectors)** without affecting `btctrler.a`/`btstack.a`/`cpu.a` radio trims:
  - **`0x140000..0x1EFFFF` (`704 KiB`, `176` sectors):** **LittleFS (`littlefs`)** general-purpose wear-leveled NOR filesystem for standalone V/I/P logging, persistent event-log history, capture buffering, and temporary **`/ota/stage.bin` staging** during SCPI OTA updates (zero permanent OTA partition waste: `v0.5.3` `app.bin` `970,336 B` compresses to **`647,021 B` / `631.9 KiB` (`66.7%`) with `DEFLATE` (`zlib -9`)** and **`567,360 B` / `554.1 KiB` (`58.5%`) with `LZMA/XZ` (`preset 6`)**).
  - **`0x1F0000..0x1F1FFF` (`8 KiB`, `2` sectors):** Dedicated A/B ping-pong **on-device calibration (`T3C1`, `128 B` fixed CRC-32 record = `32` append-only saves per `4 KiB` sector before erase**: `20 B` header/CRC-32 + `28 B` 6-pose `SC7A20` cal + `20 B` ripple scope cal + `28 B` user electrical/environmental trim deltas + `32 B` reserved).
  - **`0x1FE000..0x1FEFFF` (`4 KiB`, `1` sector):** Isolated survival vault (mirrored `T3C1` calibration backup / crash-WDT black-box post-mortem).
  - **Permanently protected regions:** **`< 0x005000`** (`uboot.boot` / `isd_config.ini` / `otp_cfg`), **`0x1F4000..0x1FDFFF`** (`DATA` OEM `KV00` factory `INA226` calibration), and **`0x1FF000..0x1FFFFF`** (`key_mac`).
- **Two mandatory invariants for any flash layout change:**
  1. Every user captures a verified **2-pass full `2 MiB` (`0x000000..0x1FFFFF`) backup** inside one halted UBOOT session before flashing; and
  2. Every region modified by open firmware (`0x005000..0x1FEFFF`) is documented and restorable from **that exact physical unit's** backup so stock `V2.0.4` behavior and factory calibration can always be restored 100% intact.

### 2.4 UBOOT Backup & Reset Tooling Findings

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

### 2.5 Silicon-Verified AC707N / Puya `P25Q16SH` RAM-Commit OTA Rules

1. **`AT(.volatile_ram_code)` vs `AT(.data_code)` PC-Limit MPU:** `sdk.ld`'s `*(.data*)` wildcard matches bare `.data_code` into `.data` below `data_code_pc_limit_begin` (`0x113ce0`), tripping AC707N's hardware PC-limit MPU when executed; `.volatile_ram_code` lands strictly inside `[data_code_pc_limit_begin .. data_code_pc_limit_end]` (`0x113ce0..0x119660`).
2. **`SFC0` ↔ `JL_SPI0` Handoff:** `sfc_suspend(1)` → mode-matched continuous-read exit (`6 × 0xFF` at `0x0800` Quad `(mode | 4) == 0x17` / `0x0400` Dual `mode == 0x16`), `JL_SPI0_CON |= 0x0008U` 1-wire RX enable + `csync`, `1 µs` `tSHSL` CS-high guard, and `sfc_resume(1)` *before* `sfc0_continue_switch(0)/(1)` (never call `sfc_drop_cache` while SFC is suspended).
3. **Puya `P25Q16SH` (`0x856015`) WPS `0x98` Global Block Unlock (`GBULK`):** SDK `flash_code_protect_cb` blocks `tzflash_*` `< 0x138000` and Puya WPS locks sectors independently of `SR1 = 0x00`; issuing `0x06` `WREN` + `0x98` `GBULK` in `.volatile_ram_code` unlocks `< 0x138000` for slot & `0x12A000` `res` backup writes.

### 2.6 Hardware & Flash-Layout Revisions (`ENS220`/`V2.0.4` vs. `BMP280`/`V2.0.3`)

Two retail PCB revisions of the ATORCH T3 (`AC707N / BR35`, `0x8D07`) have been confirmed on hardware (maintainer's two `ENS220`/`V2.0.4` units and a community-reported `T3/P/L` `BMP280`/`V2.0.3` unit, [Discussion #2](https://github.com/ksstech/ate-atorch-t3-open/discussions/2)):

| Attribute | Revision A (`V2.0.4`, two maintainer units) | Revision B (`T3/P/L`, stock `V2.0.3`, community report) |
|---|---|---|
| **Barometer (board marker)** | ScioSense `ENS220` (`0x20`) | Bosch `BMP280` (`0x77`, `ID=0x58`) |
| **Current-sense IC** | `INA226`-compatible (`0x40`, `DIE_ID=0x2260`) | `GXCAS I340U 2546D01` (`0x40`, `DIE_ID=0x2260`) |
| **Stock `app_area_head` `VM`** | `0x138000`, len `0x0BA000` | **`0x133000`, len `0x0BF000`** (`20 KiB` lower) |
| **Stock `app_area_head` `PRCT`** | `0x000000`, len `0x138000` | **`0x000000`, len `0x133000`** |
| **`BTIF` / `EXIF`** | `0x1F2000` / `0x1F3000` | `0x1F2000` / `0x1F3000` *(unchanged)* |
| **Self-draw-free input port** | **Bottom (female)** (`0.000 A` idle) | **Top (male)** (`0.0000 A` idle) |
| **Raw `Bottom → Top` shunt sign** | **Positive (`+A`)** | **Negative (`-A`)** *(shunt side mirrored)* |

**Flash-Map Logic & Impact:**
- **Why `patch_slot_header.py` fails on `V2.0.3`:** Stock `V2.0.3` places `VM` at `0x133000` (`20 KiB` below `V2.0.4`'s `0x138000`). `scripts/patch_slot_header.py` strictly expects `VM @ 0x138000` and aborts with `entry[2] VM addr 0x00133000 != expected 0x00138000`, leaving an **unpatched** slot file in `build/`.
- **Why flashing an unpatched `V2.0.3` slot is dangerous for BLE OTA:** `scripts/t3_flash_slot.py` currently checks only slot size (`<= 0x133000`) and 32-byte alignment, so it accepts the unpatched file. On-device firmware boots with it, **but wireless BLE OTA (`firmware/core/t3_ota.c`) erases `0x12A000..0x137FFF` as temporary OEM-resource scratch space — which overlaps and destroys the start of the live `VM` area at `0x133000`.**
- **Mitigation:** Convert a `V2.0.3` OEM template once to the `V2.0.4` layout (`VM @ 0x138000`, `PRCT len 0x138000`, recalculated CRCs, old `VM` blanked, OEM resources `<= 56 KiB` preserved) using `scripts/convert_template_v203.py` (PR #3) before packing. Keep the original full `2 MiB` backup unchanged for stock restoration. *(BLE OTA after template conversion has not yet been tested on `V2.0.3` hardware.)*
- **Reference PCB photos (`T3/P/L`, `BMP280`, `GXCAS I340U 2546D01`, courtesy of Radek Sipka `@rsipka`):** [t3-pl-pcb-front.jpg](../images/t3-pl-pcb-front.jpg) (MCU `JL C14F530PUC`, `R005` shunt beside Bottom/female port, `GXCAS I340U`, buck `5145`) and [t3-pl-pcb-back.jpg](../images/t3-pl-pcb-back.jpg) (`BMP280`, electret mic, PCB antenna, unpopulated battery pads).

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
| `t3_ui` | `TASK_PRIO_BASE - 1` | `4,096 B` (`1024`) | `64` | ST7789V strip renderer (`240×24` single `11,520 B` buffer), Bus 0 `CST816D` touch, keys, unlocked haptic motor pulses |
| `t3_ota` | `TASK_PRIO_BASE - 2` *(lowest; created on first `SYST:OTA:VERify?`, killed via `task_kill` before `COMMit` and on `ABORt`/`*RST`)* | `2,560 B` (`640`) | `0` | Background OTA package verification (`LZMA1` dry run and nibble-table CRCs) below `t3_ui` so screen and touch stay responsive; `0 B` heap occupied during `COMMit` |

*Total firmware task stacks:* `16,384 B` (`16 KiB`) allocated out of `RAM0` heap at startup; `t3_ota` temporarily adds `2,560 B` only while verifying and is killed before `SYSTem:OTA:COMMit`.

### 3.3 Mask-ROM µC/OS Kernel, `10 ms` Tick & Sub-ms Wakeups

- **RTOS Kernel:** JieLi's customized **µC/OS** kernel (`-DCONFIG_UCOS_ENABLE` in `SDK/Makefile`), wrapped behind JieLi's `os_*` API (`os_api.h`, `os_type.h`). The core kernel (`OSInit`, `OSTaskCreate`, `OSTimeDly`, `OS_Sched`, `OSCtxSw`, `os_time_tick`, `os_sem_*`, `os_mutex_*`, `os_taskq_*`, `pmalloc`/`vmalloc`) lives directly in **AC707N Mask ROM** (jump table `0x000FFE58..0x000FFFCC` in `sdk.map`) at zero flash cost.
- **`10 ms` OS Tick Cannot Be Safely Changed to `1 ms`:** `OS_TICKS_PER_SEC = 100` (`os_type.h`), `HZ = 100L`, and `msecs_to_jiffies(ms) = ms / 10` (`jiffies.h`) are compile-time constants baked into both the Mask-ROM kernel and all closed-source prebuilt `.a` archives (`btctrler.a`, `btstack.a`, `system.a`, `cpu.a`, `media.a`, `vm.a`). Accelerating `os_time_tick()` would run BLE supervision/connection timers, watchdogs, and power-management timeouts 10× too fast.
- **Why Replacing the OS (e.g. FreeRTOS) Is Impractical:** Every closed-source prebuilt `.a` library (including the undocumented BR35 BLE baseband `btctrler.a` / `btstack.a`) is compiled against `-DCONFIG_UCOS_ENABLE` (`sizeof(OS_SEM) = 16 B` vs. `~88 B` under `CONFIG_FREE_RTOS_ENABLE`) and calls directly into the Mask-ROM jump table.
- **Sub-10 ms Precision Pattern (Use Instead of `os_time_dly`):** The SDK provides hardware-timer-backed **`1 ms`** timers (`usr_timer_add()` / `sys_hi_timer_add()` in `interface/system/timer.h`) and **`µs`** hardware timers (`JL_TIMERx` / `sys_cpu_timer`) independent of the `10 ms` OS tick. Wake tasks directly from hardware-timer or peripheral ISRs via `os_sem_post()` (the same proven pattern used on `dbi_spi_isr` for the `48 MHz` LCD).

### 3.4 BR35 `OSCtxSw2` Demand-Paged Virtual Task Stacks & Virtual vs. Physical Heap Accounting

Verified on live `AC707N / BR35` silicon and `sdk.lst` disassembly during `SYSTem:DIAGnostic:MEMory:PEAK?` and `SYSTem:DIAGnostic:STACk?` bring-up:

1. **Demand-Paged Virtual Task Stacks (`OSCtxSw2`):**
   - On task switch-out, the BR35 kernel (`OSCtxSw2`) unmaps and returns unused virtual stack pages below `SP & ~0xFF` back to the shared `pmalloc` physical page pool, mapping fresh pages back in on switch-in (confirmed via `cpu0 read mmu excption` at `RETI = 0x0C015F8C` on cross-task stack inspection and the exact `2,048 B` free-heap delta between `t3_sampler` and `t3_scpi`).
   - Consequently, **cross-task reads of another task's virtual stack address range fault the MMU**, and startup `0xA5A5A5A5` painting below `SP` is lost as pages recycle through `pmalloc`. Allocating large temporary paint arrays on a live task's stack also risks overflow and inflates `task_info->max_wd` on preemption.
   - **Safe BR35 HWM pattern (`firmware/core/t3_mem_diag.{h,c}`):** Combine kernel `task_info->max_wd * 4` (never cleared by `task_info_reset()`) with a TCB+0 (`OSTCBStkPtr`) current-SP fallback for high-priority tasks that block before `task_info_add()`, plus zero-allocation intra-task leaf `SP` watermarks (`t3_stack_mark_sp()`).
2. **`xPort*` Virtual `heap_mmu` vs. `memory_get_size(P_MEMORY_UNUSED)` Physical `RAM0` Heap:**
   - `xPortGetFreeHeapSize()` and `xPortGetMinimumEverFreeHeapSize()` link cleanly on BR35 (`heap_mmu.c:545,551`), but measure the **virtual `heap_mmu` arena** (e.g. `224,912 → 173,520 B` across OTA commit), whereas `memory_get_size(P_MEMORY_UNUSED)` measures **physical `RAM0` pages** (e.g. `83,712 → 31,744 B`). Thus `SAME=0` in `SYSTem:DIAGnostic:MEMory:PEAK?`.
   - Static `.bss` growth trades **`1:1` byte-for-byte** against physical `_MALLOC_SIZE` (`HEAP_TOT`, verified: `+32 B` `.bss` → `-32 B` `_MALLOC_SIZE`). Size RAM budgets strictly against physical `RAM0` (`FLOOR` / retained `DIAG:OTA:LAST?` `HEAP_FLOOR`), never virtual `PORT_MIN`.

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
  - `CALIB (0x05)` is unused: raw `REG_SHUNT (0x01)` (`2.5 µV/LSB ÷ 5 mΩ = 0.5 mA/LSB`) is natively positive for Bottom (female, IN) → Top (male, OUT) `+A`; raw `REG_BUS (0x02)` (`1.25 mV/LSB × ~1.29:1 divider = 1.6123 mV/LSB`) covers `1.2..50 V`; both scale by read-only OEM FlashDB calibration gains if valid.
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

- **Reverse Supply (Bottom vs. Top Port) & Output-Open Hardware Conclusions (Verified on Silicon):**
  - **Self-Draw-Free Port Depends on Board Revision (`ENS220` vs. `BMP280`):**
    - On **`ENS220` (`V2.0.4`) boards**, the T3's internal buck regulator draws from the **Bottom** side of the `5 mΩ` shunt: powering exclusively from the **Bottom (female) USB-C port** (with `[HID]` unplugged) eliminates meter self-draw (`+0.233 mA` raw vs. `~45 mA` on Top), cuts loaded current noise up to **20×** (`std = 0.07 mA` vs. `1.44 mA`), removes `MIC ON` self-draw leakage (`0.00 mA` vs. `+1.24 mA`), and removes `VBUS`-sag buck current error (`0.031%` error at `1.000 A` vs. `0.165%` on Top). Raw `Bottom → Top` reads **positive (`+I_load`)**.
    - On **`BMP280` (`T3/P/L`, `GXCAS I340U`, `V2.0.3`) boards**, the shunt side is **mirrored**: powering exclusively from the **Top (male) USB-C port** bypasses the shunt (`0.0000 A` idle vs. `-0.058 A` self-draw on Bottom), and raw `Bottom → Top` reads **negative (`-I_load`)**. Community disassembly of both stock `V2.0.3` and `V2.0.4` confirms stock firmware probes `BMP280` first then `ENS220` and uses the barometer solely to select the arrow direction (displaying current unsigned).
    - **Recommended wiring for lowest noise & zero self-draw:** **`Bottom (female) = PSU`** on `ENS220` boards; **`Top (male) = PSU`** on `BMP280` boards.
    - Firmware (PR #5) automatically reverses `BMP280` boards in `AUTO` mode (`SETTINGS → REVERSE` overrides `AUTO` / `FIXED: ON` / `FIXED: OFF`, stored in reserved `T3C1` byte `+92`).
    - In all orientations, `power_uw`, `Ah`, `Wh`, and `I_max` use `|i_ua|` (matching `V × |I| × t` to `<= 0.1%`).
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

- **Advertising & Scan Response (`ble_rcsp_adv.c`):** `ADV_IND` (`11 B`) carries BLE Flags (`0x06`) + Complete Local Name `"T3_MTR"`; `SCAN_RSP` (`26 B`) carries the Complete 128-bit NUS UUID (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`) + `"T3_MTR"` (legacy 16-bit `0xFFE0` service/UUID removed in `v0.6.0`).
- **NUS Service & Characteristics (`0x0060..0x006B`):**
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
