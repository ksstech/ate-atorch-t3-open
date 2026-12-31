# Installation & Getting Started Guide — ATORCH T3 Open Firmware

This guide walks a first-time user from a stock **ATORCH T3** USB-C power meter to building, flashing, verifying, and connecting to the open SCPI firmware over BLE or a Raspberry Pi LAN VISA gateway.

> **Mandatory Safety Rule:** Always take **two identical 2 MB full-flash backups** before writing anything, keep those backups **private** (they contain your unit's factory `INA226` calibration at `0x1F4000..0x1FDFFF` and unique Bluetooth MAC at `0x1FFF40..0x1FFF47`), and never cross-flash upper NVRAM backups between different physical units. In `v0.5.x`, slot flashing (`scripts/t3_flash_slot.py`) writes strictly `< 0x138000`.
>
> You can restore stock firmware from your own 2 MB backup via UBOOT (§10.1). The two-button HID-IAP path (§10.3) requires the vendor update file `T3 Firmware Version-UP 2.0.4.bin`, which this project does not distribute.

---

## 1. Supported Hardware & Identification

- **Tested hardware:** ATORCH T3 USB-C power meter (JieLi **AC707N / BR35**, 2 MiB SPI NOR flash, TI `INA226`, `SC7A20` accelerometer, `CST816D` touch, `ST7789V` 240×240 IPS LCD).
- **Barometer variants:** Both **`ENS220`** (`0x20`) and **`BMP280`** (`0x77`) boards are auto-detected at boot.
- **Stock firmware tested:** `V2.0.4` (`0483:5750`, `mfr='APP'`, `prod='ATORCH T3 V2.0.4'`). Plug the side **`[HID]`** USB-C port into a Linux host and check:
  ```bash
  lsusb | grep -iE '0483|4c4a'
  # Stock APP: 0483:5750
  ```
  Running `.venv/bin/python scripts/t3_uboot_probe.py --probe` (§3) prints the exact USB manufacturer/product strings (including the stock firmware version) without writing to flash.
- **Safety checks built into the tools:**
  - `scripts/t3_backup.py` verifies the `AC707N` flash header and refuses corrupt/unknown dumps.
  - `pack_t3_slot.py --self-test` verifies the BR35 chip key (`0x8D07`) and slot CRC structure and aborts if your device differs from the supported layout.

---

## 2. What You Need

| Requirement | Supported OS / Details |
|---|---|
| **Build host** | **Linux x86_64** (Ubuntu 24.04 LTS or Debian 12/13) with Docker and Docker Compose v2 — required for `scripts/build_f1.sh` (uses `linux/amd64` container and GNU coreutils). |
| **Backup & flash host** | **Linux (any architecture, incl. Raspberry Pi)** with `/dev/sg*` SCSI generic support and a USB cable to the T3 side **`[HID]`** port. **macOS and Windows are not supported** for backup or flashing (`jl-uboot-tool` requires Linux `/dev/sg*`; host unit tests still run on macOS/Linux). |
| **Single-host option** | One Linux x86_64 PC with USB + Bluetooth can do everything (build, flash, and gateway). See [BUILD-ENVIRONMENT.md](BUILD-ENVIRONMENT.md). |
| **Optional LAN gateway** | Any Linux host or Raspberry Pi (3B+/4B/5/Zero 2W) with Bluetooth (`BlueZ`) to expose BLE NUS as a LAN raw TCP VISA socket on `:5026`. |

### Install Linux Prerequisites & udev Rules

On your Linux build/flash host:

```bash
sudo apt-get update
sudo apt-get install -y \
  git build-essential curl ca-certificates \
  docker.io \
  python3 python3-venv libusb-1.0-0 usbutils

sudo usermod -aG docker,plugdev "$USER"
```

*(Note: `scripts/build_f1.sh` uses `docker build` and `docker run` directly and requires only `docker.io` on Ubuntu 24.04, Debian 12, and Debian 13. If you also run `scripts/build_ref_meter.sh`, install `docker-compose-v2` on Ubuntu 24.04 or `docker-compose` on Debian 12/13 — Debian 12 ships Compose v1 `1.29.2-3` at `/usr/bin/docker-compose`, while Debian 13 ships Compose v2 `2.26.1-4` as `/usr/libexec/docker/cli-plugins/docker-compose`.)*

Install non-root udev rules in `/etc/udev/rules.d/99-atorch-t3.rules`:

```udev
# ATORCH T3 stock APP / HID-IAP (0483:5750), running custom firmware (0483:5b50), JieLi BR35 UBOOT (4c4a:2942)
SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="5750", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="5b50", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="usb", ATTR{idVendor}=="4c4a", ATTR{idProduct}=="2942", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="scsi_generic", ATTRS{idVendor}=="4c4a", ATTRS{idProduct}=="2942", GROUP="plugdev", MODE="0660"
```

Reload udev rules and log out/back in so `docker` and `plugdev` group memberships take effect:

```bash
sudo udevadm control --reload-rules && sudo udevadm trigger
```

### Clone Repository & Create Python Tooling Venv

```bash
git clone --recursive https://github.com/ksstech/ate-atorch-t3-open.git
cd ate-atorch-t3-open

python3 -m venv .venv
.venv/bin/pip install -r third_party/jl-uboot-tool/requirements.txt pyusb libusb-package
```

*(Note: `libusb-package` is used by the HID-IAP recovery script in §10.3.)*

---

## 3. Back Up Your Stock Flash (Mandatory — Keep Private)

Plug the T3 side **`[HID]`** USB-C port directly into your Linux host. If `/dev/sg*` does not exist on your kernel, load the SCSI generic module first:

```bash
sudo modprobe sg
```

1. **Passive probe (zero flash writes):**
   ```bash
   .venv/bin/python scripts/t3_uboot_probe.py --probe
   ```
   Confirm it prints your device's USB manufacturer/product string (e.g. `APP` / `ATORCH T3 V2.0.4`) and exits `0`.

2. **Capture two independent full 2 MB backups:**
   ```bash
   .venv/bin/python scripts/t3_backup.py --count 2 --out-dir backups
   sha256sum backups/t3_flash_backup_*.bin
   ```
   `t3_backup.py` reboots once into `BR35UBOOT1.00`, reads all `2,097,152` bytes twice **within that single halted UBOOT session** (without booting stock firmware in between, because stock `V2.0.4` appends FlashDB/VM state records in `>= 0x138000` on every boot), verifies both dumps are byte-for-byte identical, checks the `AC707N` header, writes `.sha256` sidecar files alongside each `.bin`, and resets the meter back to stock firmware.

   *(Note: during the final `reset`, `jluboottool.py` may print `<!> Exiting.. Transfer failed: info:01, host status:07, driver status:00` and `**** interrupted ****`. That is normal — the BR35 loader resets and drops USB before returning a SCSI status wrapper. As long as `[t3_backup] VERIFIED` succeeds and the meter reboots, the backup is clean.)*

3. **Store both backups off-device and keep them private.** Never commit, share, or attach flash backups to GitHub issues — regions `0x138000..0x1FFFFF` contain your unit's unique Bluetooth MAC address and factory calibration records.

---

## 4. Fetch Open-Atorch-T3 Reference, SDK & Toolchain

Clone the pinned upstream hardware-support repo (`b60c326`) into `.ref/Open-Atorch-T3` and fetch the pinned JieLi AC707N SDK (`d0167685d032`):

```bash
git clone https://github.com/ThomasSebastianLE/Open-Atorch-T3.git .ref/Open-Atorch-T3
git -C .ref/Open-Atorch-T3 checkout b60c326

# Downloads required SDK subtrees into .ref/Open-Atorch-T3/sdk/ac707n and checks SHA-256 manifest
python3 scripts/fetch_sdk.py
```

- `fetch_sdk.py` defaults `--dest` to `.ref/Open-Atorch-T3/sdk/ac707n` and validates 7 pinned SDK files against `scripts/sdk_manifest.sha256`.
- On the first firmware build (§5), Docker builds the `linux/amd64` `t3-ac707n-builder` image (~1 GB) and downloads the SHA-256-pinned JieLi `pi32v2` toolchain and post-build archives from `jl-update.oss-cn-shenzhen.aliyuncs.com` (see `docker/Dockerfile.builder`). Subsequent builds reuse the cached image (~60 s).

---

## 5. Build From Source (Optional — Or Skip to §6a for a Downloaded Release)

If you want to use a CI-built unified `app.bin` from GitHub Releases without installing Docker or downloading the JieLi SDK, skip §4–5 and follow **§6a (Flash a Downloaded Release)** after creating your backup (§3) and local OEM template (§6).

To build from source locally, first verify the native host unit tests pass:

```bash
make -C tests/host clean test
# Expected: 939 C assertions + 19 Python gateway + 6 UBOOT script tests PASS
# Full suite (+ ASan/UBSan): make -C tests/host clean test-all
```

*(Complete §6 first to create `.ref/t3_oem_slot_template_138000.bin` before running the default packed build, or run `PACK=0 scripts/build_f1.sh` to compile `app.bin` only without packing.)*

Build the unified packed slot image:

```bash
scripts/build_f1.sh
```

- **Expected v0.6.0 unified output:** `build/t3-f1-scpi-slot.bin`:
  - **Single unified build (`0.6.0-scpi`):** `app.bin = 1,031,488 B`, packed slot **`1,089,536 B`** (`0x10a000`, **`86.3%`** of `0x133000`). Read-only `DIAG:*` queries and `PAGE_DIAG` are always available; disruptive `DIAG:*` commands boot locked (`-221`) and unlock at runtime via `SYSTem:DIAGnostic ON` (cleared on boot/`*RST`).
- **Supported arguments & environment variables (`scripts/build_f1.sh --help`):**
  - Positional: `scripts/build_f1.sh [template] [out_slot]`
  - `MODEL=T3|XT369P` — meter to build for (default `T3`); see §6b for the XT369P
  - `PACK=0|1` — set `0` to stop after `app.bin` without slot packing (default `1`)
  - `JOBS=<n>` — parallel make jobs (default `nproc`)
  - `CLEAN=0|1` — run `make clean` before compiling (default `0`)
  - `ALLOW_UNPINNED_REF=0|1` — bypass `.ref/Open-Atorch-T3` commit pin check (default `0`)
  - `CONTAINER_ENGINE=docker|podman` — container engine (default: `docker` if installed, else `podman`)
- **Why packed slots are never published:** GitHub Releases publish the CI-built unified `app.bin` and `SHA256SUMS`. Packed slot images embed `54,048 B` of copyrighted OEM resource data extracted from your own device backup and are never distributed — you always pack `app.bin` locally with your own template (§6 / §6a).

---

## 6. Create Your Local OEM Slot Template

The slot packer combines your compiled `app.bin` with the OEM slot header and `54,048 B` OEM resource blob (`cfg_tool.bin`, `p11_code.bin`, `tone_en`, `config.dat`) from your own device. Because those OEM bytes cannot be distributed, extract a read-only template (`0x000000..0x138000`, strictly excluding VM/calibration `>= 0x138000`) from your backup:

```bash
BACKUP_FILE="$(ls -1t backups/t3_flash_backup_*_1.bin | head -n 1)"
dd if="${BACKUP_FILE}" of=.ref/t3_oem_slot_template_138000.bin bs=4096 count=312 status=none
chmod 444 .ref/t3_oem_slot_template_138000.bin
```

**Stock `V2.0.3` only:** its settings area (`VM`) starts at `0x133000` instead of `0x138000`, so packing stops with `entry[2] VM addr 0x00133000 != expected 0x00138000`. **Do not flash the unpatched slot file left behind by that error:** wireless BLE OTA uses `0x12A000..0x137FFF` as temporary scratch space and would overwrite the start of live `VM` at `0x133000`. Convert the template once, then pass the new file as the template (see [ac707n-br35-technical-notes.md](hardware/ac707n-br35-technical-notes.md) §2.6):

```bash
python3 scripts/convert_template_v203.py
scripts/build_f1.sh .ref/t3_oem_slot_template_v203_138000.bin                 # build from source
scripts/pack_slot.sh <app.bin> .ref/t3_oem_slot_template_v203_138000.bin      # or a downloaded Release (§6a)
```

The original template is not modified. The new file is only for packing: restore stock firmware from your full backup (§10). Tested on one `V2.0.3` unit over USB; BLE OTA after the conversion is not tested yet.

You only need to create this template once — reuse it for future firmware updates (§9). Keep `.ref/` private (it is git-ignored).

---

## 6a. Flash a Downloaded Release (`app.bin` — No Docker Required)

If you downloaded a CI-built `app.bin` from GitHub Releases instead of compiling in Docker:

1. **Download `ate-atorch-t3-open-<tag>-app.bin` and `SHA256SUMS`** from the GitHub Release page and verify the checksum:
   ```bash
   sha256sum -c SHA256SUMS --ignore-missing
   ```
2. **Ensure your backup (§3) and local OEM template (§6) are ready**, and check out the pinned `Open-Atorch-T3` packer (no SDK or Docker needed):
   ```bash
   git clone https://github.com/ThomasSebastianLE/Open-Atorch-T3.git .ref/Open-Atorch-T3
   git -C .ref/Open-Atorch-T3 checkout b60c326
   ```
3. **Pack the downloaded `app.bin` with your own local template:**
   ```bash
   scripts/pack_slot.sh ate-atorch-t3-open-<tag>-app.bin      # T3; for the XT369P see §6b
   ```
   *(Pass optional `[template] [out_slot]` arguments if stored elsewhere; default output is `build/t3-f1-scpi-slot.bin`.)*
4. **Flash with full readback verification (§7):**
   ```bash
   .venv/bin/python scripts/t3_flash_slot.py --slot build/t3-f1-scpi-slot.bin
   ```

---

## 6b. ATORCH XT369P (Experimental)

The XT369P (XT-connector meter) uses the same platform with other voltage and current scaling, so it needs its own build. **Never flash a T3 build or template on it, or the other way round.** The values come from its stock `V2.0.3` firmware. The build runs on one XT369P: voltage was correct and a 1 A load read 0.998 A. High currents are untested.

**1. Create the template.** Back up the XT369P first (§3) and check that the backup can be restored. Then make a template from it:

```bash
dd if=<xt369p_backup.bin> of=.ref/xt369p_stock_v203_138000.bin bs=4096 count=312 status=none
python3 scripts/convert_template_v203.py .ref/xt369p_stock_v203_138000.bin .ref/xt369p_oem_slot_template_138000.bin
python3 scripts/t3_restore_stock.py --backup <xt369p_backup.bin> --dry-run    # check the way back
```

**2. Get a packed slot.** Both ways write `build/xt369p-f1-scpi-slot.bin`. Build it yourself, after the setup in §4 (Docker or Podman, and the SDK):

```bash
MODEL=XT369P scripts/build_f1.sh
```

Or pack a downloaded `ate-atorch-t3-open-<tag>-xt369p-app.bin`, without Docker or the SDK. Do steps 1 and 2 of §6a first (checksum and packer):

```bash
MODEL=XT369P scripts/pack_slot.sh ate-atorch-t3-open-<tag>-xt369p-app.bin
```

**3. Flash it:**

```bash
.venv/bin/python scripts/t3_flash_slot.py --slot build/xt369p-f1-scpi-slot.bin
```

The stock XT369P firmware also runs on the D5P, so the script tells them apart by the USB name. If the meter is already in `BR35UBOOT1.00`, or its USB name cannot be read, the script stops and asks you to check the name printed on the meter and add `--model XT369P`. Never do this on a D5P: it is not supported and its current reading would be wrong.

Releases have no `.t3ota` file for the XT369P, because BLE OTA has not been tested on it.

**Way back to stock:** while the new firmware runs, hold both buttons to enter `BR35UBOOT1.00` and restore your backup (§10.1). If it does not start, use the two-button bootloader (§10.3) with a file cut from your own backup, never with the T3's update file:

```bash
dd if=<xt369p_backup.bin> of=xt369p_recovery_bootloader.bin bs=4096 count=310 status=none
.venv/bin/python .ref/Open-Atorch-T3/scripts/atorch_iap_flash.py xt369p_recovery_bootloader.bin
```

The bootloader (`ATORCH D5P_369P V1.0.1`) starts on an XT369P and its update code is the same as on the T3, but this recovery has only been checked offline. It does not check the model of the file, skips the first `0x5000` bytes, and writes from `0x5000` on. Afterwards run the full stock restore (§10.1) to bring back the settings too.

After flashing, compare voltage, current and current direction with a trusted meter at low power before relying on the readings. Use `SETTINGS` → `REVERSE` if the direction is wrong. It advertises over Bluetooth as `XT_MTR`. The D5P, which shares the stock firmware, is not supported.

---

## 7. Flash with Safety Limits & Readback Verification

With the T3 side **`[HID]`** port connected to your Linux flash host:

```bash
.venv/bin/python scripts/t3_flash_slot.py --slot build/t3-f1-scpi-slot.bin
```

What `t3_flash_slot.py` enforces automatically:
- **Hard upper bound:** refuses any slot that would write at or above `0x138000` (protects VM, BT MAC, and factory calibration).
- **Meter model:** reads the installed firmware first and refuses a slot built for another model. A known mismatch is always refused; if the wrong firmware was flashed before, restore the meter's own backup first (§10.1). If the installed firmware cannot be recognised (for example after an interrupted write), confirm the model printed on the meter with `--model T3` or `--model XT369P`.
- **Same meter:** checks the factory MAC before every write and retry over the same USB connection, and never writes to a meter that was swapped in between. A meter without a valid factory MAC is refused.
- **Alignment:** verifies 32-byte alignment of the slot image.
- **Verify-before-reset:** writes `0x5000..`, reads back the entire written range while still in `BR35UBOOT1.00`, compares exact SHA-256 against the source file, and **only then** issues `reset`. On mismatch, it retries (default `--retries 3`) and leaves the device in UBOOT if all retries fail.
- **Useful flags:**
  - `--skip-reboot` — flash directly when the device is already sitting in `BR35UBOOT1.00` (e.g. after a retry or two-button entry).
  - `--retries <n>` — number of write+readback attempts (default `3`).
  - `--device </dev/sgX>` — explicitly select a SCSI generic device; required if several meters are in UBOOT.
- **Physical two-button UBOOT entry:** While this firmware is running, pressing **both physical buttons together** (PB07 right + PA11 left) reboots the T3 into `BR35UBOOT1.00` (the screen freezes until flashed or power-cycled). Power-cycle to return to normal operation.

---

## 8. First Boot & Verification

1. **On-device screen:** Within ~2 seconds the new `HOME` screen appears (`MIN / NOW / MAX` cards for V, A, W + `Ah`/`Wh`, session time, `HPA`, `D+`/`D-`/`°C`, footer `MENU | GRAPH | ZERO`). See [USER-GUIDE.md](USER-GUIDE.md).
2. **USB enumeration check:**
   ```bash
   lsusb | grep -i 0483
   # Running custom firmware (v0.5.1+) enumerates 0483:5b50 (base 0x5750 + SDK HID class offset)
   ```
3. **BLE advertisement check:**
   ```bash
   bluetoothctl --timeout 10 scan on | grep T3_MTR
   ```
   `T3_MTR` advertises BLE Flags (`0x06`) + local name `"T3_MTR"` and exposes the 128-bit Nordic UART Service (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`) in its scan response (`v0.6.0+` removes the legacy ATorch `0xFFE0` binary telemetry service).
4. **Zeroing meter self-draw:** Because the T3's own buck supply returns through the `5 mΩ` shunt (and `v0.5.0+` drives the backlight at `100%` pure DC), idle current reads `~35–60 mA` at `5 V` until zeroed (`~35 mA` measured steady at `24 MHz` via `[HID]`; see [ac707n-br35-technical-notes.md](hardware/ac707n-br35-technical-notes.md) §6.1). Tap **`ZERO`** (or send `SENSe:CURRent:ZERO`) with no load connected at your operating bus voltage.

---

## 9. Updating to a New Release

```bash
git pull
git submodule update --init --recursive
make -C tests/host clean test
scripts/build_f1.sh
.venv/bin/python scripts/t3_flash_slot.py --slot build/t3-f1-scpi-slot.bin
```

- Reuse your existing `.ref/t3_oem_slot_template_138000.bin` — no new backup needed unless you changed units.
- **If the release added BLE GATT characteristics** (e.g. upgrading across `v0.3 → v0.4 → v0.5`), clear BlueZ's GATT cache on your gateway host before reconnecting:
  ```bash
  bluetoothctl remove <T3_BLE_MAC>
  ```
- On the Raspberry Pi gateway, `git pull` and re-run `sudo T3_MAC=<MAC> GW_USER=<user> T3_PORT=5026 ./gateway/pi/install-gateway.sh` (existing `/etc/t3-ble-gateway.conf` is preserved).

---

## 10. Recovery & Rollback to Stock Firmware

### 10.1 UBOOT Rollback (From Your Own 2 MB Backup)

Your `2 MiB` (`2,097,152 B` = `512 × 4 KiB` sectors) backup covers the entire SPI NOR flash (`0x000000..0x1FFFFF`). Understanding how each flash region participates in stock rollback ensures you never overwrite bootloader/MAC sectors or cross-flash another meter's factory calibration (see [ac707n-br35-technical-notes.md](hardware/ac707n-br35-technical-notes.md) §2.1 for the full `SDFILE` map):

| Flash Region | `4 KiB` Blocks (`bs=4096`) | Contents | Stock Rollback Rule |
|---|---:|---|---|
| `0x000000..0x004FFF` (`20 KiB`) | `0..4` (`5` blocks) | `root` directory + `uboot.boot` + `isd_config.ini` + `otp_cfg` | **Never modified and never overwritten** during normal rollback. |
| `0x005000..0x137FFF` (`1,228 KiB`) | `5..311` (`skip=5 count=307`) | **Application slot** (`app_area_head` + `app.bin` + OEM `res`) | **Fast rollback for `v0.5.x`:** Because `v0.5.x` flashes only the app slot (`< 0x138000`), restoring these `307` blocks via `t3_flash_slot.py` returns the meter to stock firmware. |
| `0x138000..0x1FEFFF` (`796 KiB`) | `312..510` (`skip=312 count=199`) | **Upper NVRAM & factory data:** `VM` (`0x138000..0x1F1FFF`), `BTIF` (`0x1F2000`), `EXIF` (`0x1F3000`), OEM `DATA` FlashDB `KV00` factory `INA226` calibration (`0x1F4000..0x1FDFFF`), and `0x1FE000` | **Full state rollback (default of `scripts/t3_restore_stock.py`):** Restored together with the app slot (`0x005000..0x1FEFFF`, `506` blocks total) whenever reverting from `v0.6+` releases that repartition `VM` / LittleFS / `0x1FE000`, or if `VM` state needs a clean reset. **`t3_restore_stock.py` reads live `0x1FFF40..0x1FFF47` `key_mac` first and refuses (`exit 7`, zero writes) to flash a backup from a different meter** so unit-specific `0x1F4000..0x1FDFFF` factory calibration can never be cross-flashed. |
| `0x1FF000..0x1FFFFF` (`4 KiB`) | `511` (`1` block) | `key_mac` unique Bluetooth MAC (`0x1FFF40..0x1FFF47`) | **Never modified and never overwritten** (read in UBOOT by `t3_restore_stock.py` to enforce physical-unit identity). |

#### Recommended MAC-Verified Stock Restore (`scripts/t3_restore_stock.py`)

`scripts/t3_restore_stock.py` validates your `2 MiB` backup offline (`AC707N` `root[0..5]`, `0x005000` `dcrc0`/`dcrc1`, and `0x1FFF40` `key_mac` CRC-16), verifies that the connected physical meter's `0x1FFF40..0x1FFF47` `key_mac` matches the backup before writing a single byte, restores `0x005000..0x1FEFFF` (or `0x005000..0x137FFF` with `--slot-only`), and verifies the full readback SHA-256 before resetting:

```bash
BACKUP_FILE="$(ls -1t backups/t3_flash_backup_*_1.bin | head -n 1)"

# Optional offline validation (zero USB access):
.venv/bin/python scripts/t3_restore_stock.py --backup "${BACKUP_FILE}" --dry-run

# Full MAC-verified stock restore (0x005000..0x1FEFFF, app slot + VM/BTIF/EXIF/DATA/0x1FE000):
.venv/bin/python scripts/t3_restore_stock.py --backup "${BACKUP_FILE}"

# Fast app-slot-only rollback from v0.5.x (0x005000..0x137FFF, 307 x 4 KiB blocks):
.venv/bin/python scripts/t3_restore_stock.py --backup "${BACKUP_FILE}" --slot-only
```

### 10.2 Mid-Write Drop Recovery

If USB drops mid-flash and the meter is still in `BR35UBOOT1.00` (`lsusb` shows `4c4a:2942`), re-run with `--skip-reboot`:

```bash
.venv/bin/python scripts/t3_flash_slot.py --skip-reboot --slot build/t3-f1-scpi-slot.bin
```

If the device stops answering or fails to boot into the app, **unplug Top USB-C IN** (so power comes only from `[HID]`) and use the independent HID-IAP bootloader below.

### 10.3 Independent Two-Button HID-IAP Recovery (Hardware Failsafe)

> **Requirement:** This path requires the vendor update file `T3 Firmware Version-UP 2.0.4.bin`, which this repository does **not** distribute.

1. **Unplug Top USB-C IN** and Bottom USB-C OUT so the meter is completely unpowered.
2. **Hold both physical buttons** (`PB07` right + `PA11` left) while plugging in the side **`[HID]`** USB cable.
3. The T3 enters the independent `ATORCH T3 V1.0.1` HID-IAP bootloader (`0483:5750`, `mfr='IAP'`).
4. Flash the vendor update file (requires `libusb-package` in `.venv`):
   ```bash
   .venv/bin/python .ref/Open-Atorch-T3/scripts/atorch_iap_flash.py "/path/to/T3 Firmware Version-UP 2.0.4.bin"
   ```

---

## 11. Raspberry Pi / Linux BLE-to-TCP VISA Gateway

For the ATORCH T3, `gateway/pi/t3-ble-gateway.py` replaces both `ble-serial` and `ser2net` with a single systemd service (`:5026` SCPI + UTC clock sync + optional RFC 5424 Syslog + local `.wav` audio writer + quiet-standby periodic healthcheck, plus `@<name>` template support for multi-meter hosts). `ser2net` remains a good fit for serial bench instruments running alongside the T3 gateway — `install-gateway.sh` never edits `/etc/ser2net.yaml`.

On the Raspberry Pi (or your single Linux host):

```bash
# 1. Install prerequisites and clone this repo on the Pi
sudo apt-get update
sudo apt-get install -y git python3-venv bluez
sudo systemctl enable --now bluetooth
sudo rfkill unblock bluetooth

git clone https://github.com/ksstech/ate-atorch-t3-open.git
cd ate-atorch-t3-open

# 2. Discover your T3 BLE MAC address
bluetoothctl --timeout 10 scan on | grep T3_MTR

# 3. Install systemd services (replace MAC and user)
sudo T3_MAC=AA:BB:CC:DD:EE:FF GW_USER="$USER" T3_PORT=5026 ./gateway/pi/install-gateway.sh
```

- **Syslog is off by default:** To enable RFC 5424 UDP Syslog forwarding, edit `/etc/t3-ble-gateway.conf` (`[syslog] enabled = true`, `host = <syslog-server>`) and run `sudo systemctl restart t3-ble-gateway.service`.
- **Full config reference, `t3-song-id.py`, and uninstall commands:** See [docs/scpi/pi-gateway.md](scpi/pi-gateway.md).

---

## 12. First SCPI Connection

> **Connection rules:** The gateway serves **one TCP client at a time** (a second client receives `Port already in use\r\n` and closes) and disconnects idle clients after `60 s` (`client_timeout_sec`).

### Quick Shell Check
```bash
printf '*IDN?\nFETCh?\n' | nc -w 3 <pi-host> 5026
```

### PyVISA Example (`pip install pyvisa pyvisa-py`)
```python
import pyvisa

rm = pyvisa.ResourceManager("@py")
t3 = rm.open_resource(
    "TCPIP::<pi-host>::5026::SOCKET",
    read_termination="\n",
    write_termination="\n",
    timeout=5000,
)
print("IDN:", t3.query("*IDN?"))
print("FETCh:", t3.query("FETCh?"))
print("ORI:", t3.query("MEAS:ORI?"))
t3.close()
```

### Direct Local BLE (No Gateway)
To talk directly over local Bluetooth without TCP `:5026`, connect with Python `bleak` to NUS RX (`6E400002-B5A3-F393-E0A9-E50E24DCCA9E`) and subscribe to TX (`6E400003-B5A3-F393-E0A9-E50E24DCCA9E`), sending `\n`-terminated SCPI lines. Full command table: [docs/scpi/command-reference.md](scpi/command-reference.md).

---

## 12.1 Wireless BLE SCPI OTA Update (`scripts/t3_ota_push.py`)

Once `v0.6.0` (with 704 KiB LittleFS + `SYSTem:OTA:*`) is installed, subsequent firmware updates can be pushed over BLE via the Pi TCP gateway without USB `[HID]`:

```bash
# Optional: pack app.bin into a standalone .t3ota (64 B T3O1 header + LZMA1 32 KiB-dict payload)
python3 scripts/t3_ota_push.py --pack-only --app build/app.bin --out build/t3-f1.t3ota

# Stage, verify against raw NOR extents, preserve OEM res, commit from RAM, and wait for reboot
python3 scripts/t3_ota_push.py --host <pi-host> --port 5027 --app build/app.bin --commit
```

- Requires either `SYSTem:DIAGnostic ON` (used automatically by `t3_ota_push.py`) or local **`OTA ARM`** tapped on `PAGE_SETTINGS` (`5 min` timeout, cleared on BLE disconnect / `*RST` / `SYST:OTA:ABORt`).
- Staging writes `/ota/stage.bin` inside `0x140000..0x1EFFFF`, verifies `comp_crc32` directly from raw NOR extents, dry-runs the `LZMA1` decompressor, preserves the running unit's `54,048 B` OEM `res` blob into `0x12A000..0x137FFF`, and enters an `AT(.data_code)` SPI0 RAM commit routine (`0` XIP calls) that erases/writes `0x005000..`, programs `app_area_head` (`VM = 0x8000`) last, clears `0x12A000..0x137FFF`, and reboots.

---

## 13. Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| `t3_uboot_probe.py` exits `1` (not found) | Cable not on side `[HID]` port, or bad charge-only cable | Use a data USB-C cable on side `[HID]`; verify `lsusb` shows `0483:5750` or `0483:5b50`. |
| `t3_uboot_probe.py` exits `2` | `libusb1` backend unavailable | Install `libusb-1.0-0` (or `libusb-package` in `.venv`) and retry. |
| `t3_uboot_probe.py` exits `3` | Permission / USB open error | Install `/etc/udev/rules.d/99-atorch-t3.rules`, add user to `plugdev`, re-login, and replug USB. |
| `t3_uboot_probe.py` exits `4` | Unexpected EP0 probe response (expected `8 × 0xFF`) | Confirm compatible stock firmware via `lsusb -v` `iManufacturer`/`iProduct`; power-cycle with Top USB-C IN unplugged. |
| `t3_uboot_probe.py` exits `5` | Device is in ATORCH HID-IAP bootloader (`mfr='IAP'` / `V1.0.1`) | Power-cycle without holding both buttons to return to APP mode (or recover via §10.3). |
| No `/dev/sg*` device after entering UBOOT | `sg` kernel module not loaded | Run `sudo modprobe sg` (add `sg` to `/etc/modules-load.d/sg.conf` to persist). |
| `docker: permission denied` | User not in `docker` group or shell not refreshed | Run `sudo usermod -aG docker "$USER"` and log out/back in (or `newgrp docker`). |
| `fetch_sdk.py` manifest SHA-256 mismatch | Corrupt download or modified SDK file | Re-run `python3 scripts/fetch_sdk.py --force`. |
| `build_f1.sh` ref-pin error (`expected pinned b60c326`) | `.ref/Open-Atorch-T3` is missing or on another commit | Run `git -C .ref/Open-Atorch-T3 checkout b60c326`. |
| `pack_t3_slot.py --self-test` failure | Wrong chip key (`!= 0x8D07`) or template not from a valid T3 backup | Re-verify your backup with `t3_backup.py`; confirm stock version is ATORCH T3 AC707N. |
| `<!> Exiting.. Transfer failed: info:01, host status:07` / `**** interrupted ****` during `reset` | `br35loader.bin` resets the SoC immediately on `RUN_APP` (`0xFC0C`) and drops USB before sending the SCSI CSW (`DID_ERROR 0x07`) | Benign when preceded by `[t3_backup] VERIFIED` or `[t3_flash] VERIFIED OK`; confirm the meter reboots normally. |
| Two manual flash dumps taken across a reboot have different SHA-256 hashes | Stock `V2.0.4` firmware appends FlashDB/VM NVRAM records in `>= 0x138000` on every boot (`0x000000..0x137FFF` is unchanged) | Always use `scripts/t3_backup.py --count 2`, which captures all verification passes inside one halted UBOOT session before resetting. |
| Gateway log shows `UUID absent (GATT cache?)` | BlueZ cached pre-upgrade GATT table | Run `bluetoothctl remove <T3_BLE_MAC>` and restart `t3-ble-gateway.service`. |
| TCP query returns `BLE not connected` | T3 is powered off or out of BLE range (gateway stands by quietly with zero restarts or error logs; `t3-scpi-healthcheck.py` treats standby as healthy `exit 0`) | Power on the T3; the gateway reconnects automatically and logs a single `BLE connected` event. |
| TCP client receives `Port already in use` | Another client (or script) holds `:5026` open | Close the other connection or wait `60 s` (`client_timeout_sec`) for idle disconnect. |
| `t3_uboot_probe.py` / `t3_flash_slot.py` fails with `Resource busy` (`EBUSY`) or missing `/dev/sg*` while `lsusb -t` shows `Driver=usbfs` | VirtualHere Server (`vhusbd` on `:7575`) claimed the T3 for a remote client | Release the device in the VirtualHere client, or add `0483/5750,0483/5b50,4c4a/2942` to `IgnoredDevices` in `/usr/local/etc/virtualhere/config.ini` (see [docs/scpi/pi-gateway.md](scpi/pi-gateway.md) §8). |
