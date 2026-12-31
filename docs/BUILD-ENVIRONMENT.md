# Build, Flash & Gateway Environment Guide

This document compares supported host topologies and shows how to run host testing, Docker cross-compilation, direct-USB backup/flashing, and the BLE-to-TCP VISA gateway on a **single Linux x86_64 host** (or split between a Linux x86_64 build host and a Raspberry Pi).

For the full end-to-end step-by-step installation guide (including recovery and troubleshooting), see **[INSTALL.md](INSTALL.md)**.

---

## 1. Topology Options Comparison

| Option | Hosts Required | Build Speed | Flashing Reliability | LAN VISA Gateway (`:5026`) | Best For |
|---|---|---|---|---|---|
| **S1 — Single Linux x86_64 Host *(Recommended)*** | 1 (Ubuntu/Debian x86_64 + BT + USB) | **Fast** (~60 s after first image build) | **Highest** (direct USB, ~15 s) | Built-in (`t3-ble-gateway.py`) | Most developers & lab benches |
| **S2 — macOS / Windows Workstation** | 1 (host tests only) | Linux x86_64 required for `build_f1.sh` (use a Linux x86_64 VM) | **Linux only** (no macOS/Windows flash support) | Optional (`bleak` direct BLE client) | Editing & running native host unit tests |
| **S3 — x86_64 Build Server + Raspberry Pi *(Recommended Split)*** | 2 (Ubuntu x86_64 + RPi4/5) | **Fast** (~60 s) | **Highest** (direct USB on Pi, ~15 s) | Dedicated always-on Pi gateway | Headless build host + dedicated bench Pi |

> **OS Requirement:** Firmware compilation (`scripts/build_f1.sh`) requires **Linux x86_64** with Docker. Stock backup and flashing (`t3_backup.py`, `t3_flash_slot.py`) require **Linux** (any architecture, including Raspberry Pi `/dev/sg*` SCSI generic support) — macOS and Windows are not supported for backup or flashing.

---

## 2. Non-Root USB & UBOOT udev Rules (Linux Flash Host)

Install `/etc/udev/rules.d/99-atorch-t3.rules` and add your login user to the `plugdev` group (`sudo usermod -aG plugdev "$USER"`, then re-login) so backup and flash commands run without `root`:

```udev
# ATORCH T3 APP / HID-IAP (0483:5750), running custom USB live-log (0483:5b50), JieLi BR35 UBOOT (4c4a:2942)
SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="5750", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="5b50", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="usb", ATTR{idVendor}=="4c4a", ATTR{idProduct}=="2942", GROUP="plugdev", MODE="0660"
SUBSYSTEM=="scsi_generic", ATTRS{idVendor}=="4c4a", ATTRS{idProduct}=="2942", GROUP="plugdev", MODE="0660"
```

Reload rules:
```bash
sudo udevadm control --reload-rules && sudo udevadm trigger
```

---

## 3. Simplified Single-Host Linux x86_64 Setup (All-in-One)

A **single Linux x86_64 host** (Ubuntu 24.04 LTS or Debian 12/13 with USB + Bluetooth) combines **host testing + Docker cross-compilation + direct-USB backup/flashing + BLE-to-TCP VISA gateway** in one machine.

### Step 1 — Install Prerequisites (Ubuntu 24.04 / Debian 12–13 x86_64)

```bash
sudo apt-get update
sudo apt-get install -y \
  git build-essential curl ca-certificates \
  docker.io \
  python3 python3-venv libusb-1.0-0 usbutils \
  bluez
sudo usermod -aG docker,plugdev "$USER"
# Log out and back in (or run `newgrp docker`) so Docker and udev permissions apply
```

*(Note: `scripts/build_f1.sh` invokes `docker build` and `docker run` directly, so no Docker Compose package is required on Ubuntu 24.04, Debian 12 `bookworm`, or Debian 13 `trixie`. For optional `scripts/build_ref_meter.sh`, install `docker-compose-v2` on Ubuntu 24.04 or `docker-compose` on Debian 12/13.)*

Install the udev rules from §2 above so the T3 can be backed up and flashed without `sudo`.

### Step 2 — Clone Repo, Pin Reference & Set Up Python Tools

```bash
git clone --recursive https://github.com/ksstech/ate-atorch-t3-open.git
cd ate-atorch-t3-open

# Python venv for backup/flash/recovery tools (jl-uboot-tool + pyusb + libusb-package)
python3 -m venv .venv
.venv/bin/pip install -r third_party/jl-uboot-tool/requirements.txt pyusb libusb-package

# Pinned external reference (Dockerfile, SDK patcher, slot packer)
git clone https://github.com/ThomasSebastianLE/Open-Atorch-T3.git .ref/Open-Atorch-T3
git -C .ref/Open-Atorch-T3 checkout b60c326
```

### Step 3 — Mandatory Dual 2 MB Backup & Local OEM Template Extraction

Plug the T3 side **`[HID]`** USB-C port directly into this Linux host:

```bash
# 1. Passive probe (no flash writes)
.venv/bin/python scripts/t3_uboot_probe.py --probe

# 2. Take two identical 2 MB backups and store off-device (keep private!)
.venv/bin/python scripts/t3_backup.py --count 2 --out-dir backups
sha256sum backups/t3_flash_backup_*.bin

# 3. Extract read-only 0x000000..0x138000 slot-packing template (strictly excludes VM/cal >= 0x138000)
BACKUP_FILE="$(ls -1t backups/t3_flash_backup_*_1.bin | head -n 1)"
dd if="${BACKUP_FILE}" of=.ref/t3_oem_slot_template_138000.bin bs=4096 count=312 status=none
chmod 444 .ref/t3_oem_slot_template_138000.bin
```

### Step 4 — Fetch Pinned SDK, Run Host Tests & Build in Docker

```bash
# Fetch JieLi AC707N SDK (pinned commit d0167685d032 + SHA-256 manifest verification)
python3 scripts/fetch_sdk.py

# Run native host unit tests (939 C assertions + 19 gateway + 6 UBOOT script tests; test-all adds ASan/UBSan)
make -C tests/host clean test

# Build unified AC707N firmware in Docker
# First run builds the Docker image (~1 GB) and downloads SHA-256-pinned JieLi toolchain archives
# from jl-update.oss-cn-shenzhen.aliyuncs.com (docker/Dockerfile.builder; ~60 s on subsequent runs)
scripts/build_f1.sh
```

Expected output: `build/t3-f1-scpi-slot.bin` (`1,004 KiB` / `1,028,096 B`, `81.8%` of `0x133000` for unified `0.5.3-scpi`; `1,024,640 B` / `81.5%` unpadded payload) with printed SHA-256.

#### Using Podman instead of Docker

`scripts/build_f1.sh` also runs with rootless Podman (`sudo apt-get install -y podman`; no `docker` group needed):

```bash
CONTAINER_ENGINE=podman scripts/build_f1.sh
```

Podman keeps its own images, so the first run builds the image again. If an earlier Docker build left root-owned files in `.ref/Open-Atorch-T3`, the script stops and prints the `chown` command to run. `scripts/build_ref_meter.sh` still requires Docker Compose.

### Step 5 — Direct-USB Readback-Verified Flash

```bash
.venv/bin/python scripts/t3_flash_slot.py --slot build/t3-f1-scpi-slot.bin
```

`t3_flash_slot.py` writes `0x5000..`, reads back every byte, verifies exact SHA-256 **before** issuing `reset`, and retries up to 3 times on transient USB errors.

### Step 6 — Enable Local BLE-to-TCP VISA Gateway (`:5026`) on the Same Host

```bash
sudo systemctl enable --now bluetooth
sudo rfkill unblock bluetooth

# Discover your T3 BLE MAC address
bluetoothctl --timeout 10 scan on | grep T3_MTR

# Install systemd units (t3-ble-gateway.service :5026 + 60s healthcheck)
sudo T3_MAC=AA:BB:CC:DD:EE:FF GW_USER="$USER" T3_PORT=5026 ./gateway/pi/install-gateway.sh
```

For the T3, `t3-ble-gateway.py` replaces both `ble-serial` and `ser2net` (`ser2net` remains a good fit for serial bench instruments running alongside the T3 gateway).

Test immediately from the same machine (or any LAN host):
```bash
printf '*IDN?\nFETCh?\n' | nc -w 3 127.0.0.1 5026
```

### Alternative: Direct Local BLE Only
If you only need SCPI on the local host (no LAN TCP socket), skip Step 6 and connect directly from Python using `bleak` to NUS RX (`6E400002-B5A3-F393-E0A9-E50E24DCCA9E`) and TX (`6E400003-B5A3-F393-E0A9-E50E24DCCA9E`).

---

## 4. Note on Pre-Built Releases & Licensing

See [README.md](../README.md#license--linking-exception), [LICENSE](../LICENSE), and [vendor/open-atorch-t3/NOTICE.md](../vendor/open-atorch-t3/NOTICE.md):
- **GitHub Releases publish unpacked `app.bin` files only**, one for the T3 and an experimental one for the XT369P (`-xt369p-app.bin`, [INSTALL.md](INSTALL.md) §6b) (built by GitHub Actions from the release tag with `SHA256SUMS`, alongside the complete source tarball). Pack `app.bin` locally with `scripts/pack_slot.sh` and your own device template ([INSTALL.md](INSTALL.md) §6a).
- **Never distribute packed slot images (`t3-f1-scpi-slot.bin`), OEM templates, or flash backups:** packed slots embed `54,048 B` of copyrighted ATORCH/JUWEI OEM resource data from your own device backup.
