# Raspberry Pi / Linux BLE-to-TCP SCPI, Syslog & Audio Gateway

Exposes the ATORCH T3 BLE Nordic UART Service (NUS) on the LAN as a single-client raw TCP VISA socket (`TCPIP::<pi-host>::5026::SOCKET`) via the unified `gateway/pi/t3-ble-gateway.py` (`bleak`) systemd service, with automatic UTC wall-clock sync, optional `6E400004` RFC 5424 UDP Syslog forwarding, and `6E400005` (`T3A1`) local `.wav` capture.

For the ATORCH T3, `t3-ble-gateway.py` replaces both `ble-serial` and `ser2net` in a single daemon. The installer never touches `/etc/ser2net.yaml` — `ser2net` remains a good fit for serial bench instruments running alongside the T3 gateway on the same Pi.

## 1. Architecture & Port Allocation

```
VISA / TCP client (LAN)
   │  TCP :5026 (raw SCPI-99, \n terminated, single-client)
   ▼
t3-ble-gateway.service  (t3-ble-gateway.py in /home/<user>/t3-scpi-gw/.venv, user <user>)
   ├── 6E400002/6E400003  BLE NUS SCPI RX/TX (MTU 517) + UTC clock sync
   ├── 6E400004           Event log notify -> RFC 5424 UDP Syslog (with SYST:LOG:POP? fallback)
   └── 6E400005           T3A1 audio capture -> /var/lib/t3-audio/*.wav (0700)
   ▼
BlueZ (hci0) -> ATORCH T3 (<T3_BLE_MAC>, T3_MTR)
```

Coexistence on the gateway host:
- **TCP `:5026`** — `t3-ble-gateway.service` (`TCP_NODELAY`, single-client semantics: a second simultaneous connection receives `Port already in use\r\n` and closes so `t3-scpi-healthcheck.py` never disrupts active ATE sessions; idle connections close after `client_timeout_sec`, default `60 s`).
- **`hci0`** — shared cleanly with other BlueZ BLE services via BlueZ D-Bus (`bleak`).
- **Serial instruments (`ser2net`)** — untouched by `install-gateway.sh` and free to run on other TCP ports alongside `:5026`.

## 2. Deployed Files

| Repo source | Target on gateway host | Purpose |
|---|---|---|
| `gateway/pi/t3-ble-gateway.py` | `/usr/local/bin/t3-ble-gateway.py` | Unified BLE NUS → TCP SCPI + UTC sync + RFC 5424 Syslog + `6E400005` `.wav` writer (`--config` + optional `--instance <name>`) |
| `gateway/pi/t3-ble-gateway.service` | `/etc/systemd/system/t3-ble-gateway.service` | Single-meter systemd unit (`StateDirectory=t3-audio`, `0700`) |
| `gateway/pi/t3-ble-gateway@.service` | `/etc/systemd/system/t3-ble-gateway@.service` | Multi-meter MAC-agnostic systemd template (`StateDirectory=t3-audio-%i`, `--instance %i`) |
| `gateway/pi/t3-ble-gateway.conf.example` | `/etc/t3-ble-gateway.conf` | Shared INI configuration (`[gateway]`, `[syslog]`, `[audio]`, `[imu_cal]`, plus optional `[instance:<name>]` sections) |
| `gateway/pi/t3-scpi-healthcheck.py` | `/usr/local/bin/t3-scpi-healthcheck.py` | Queries `*IDN?` on the configured TCP port; treats `Port already in use` and `BLE not connected` (powered-off bench standby) as healthy (`exit 0`, quiet); restarts the gateway service only on genuine daemon hang/crash |
| `gateway/pi/t3-scpi-healthcheck.service` / `t3-scpi-healthcheck@.service` | `/etc/systemd/system/t3-scpi-healthcheck*.service` | Single-meter and `@%i` template oneshot healthcheck units |
| `gateway/pi/t3-scpi-healthcheck.timer` / `t3-scpi-healthcheck@.timer` | `/etc/systemd/system/t3-scpi-healthcheck*.timer` | Periodic healthcheck timers (jittered via `RandomizedDelaySec`) |
| `gateway/pi/install-gateway.sh` | Run from repo root or `gateway/pi/` | Idempotent installer supporting single-meter and `T3_INSTANCE=<name>` multi-meter installs (never edits `/etc/ser2net.yaml`) |

## 3. Capabilities

- **Automatic UTC time sync + periodic re-sync:** sends `SYST:TIME:EPOCH <unix_s.mmm>` on connect and every `time_resync_sec` (default `3600 s`), capturing an `(anchor_uptime_ms, anchor_epoch_ms)` pair from `SYST:UPTime?` + `SYST:TIME:EPOCH?` so pre-sync (`synced=0`) events reconstruct to true UTC time. Failed syncs back off exponentially (`30 s → 60 s → 120 s ...`, capped at `time_resync_sec`).
- **Dedicated `6E400004` event stream + automatic `SYST:LOG:POP?` fallback:** subscribes to `6E400004-B5A3-F393-E0A9-E50E24DCCA9E` when present; if absent or disabled (`enable_log_notify = false`), polls `SYST:LOG:POP?` serialized under the SCPI transaction lock.
- **Optional RFC 5424 UDP Syslog forwarding:** disabled by default (`[syslog] enabled = false`); enable in `/etc/t3-ble-gateway.conf` by setting `enabled = true` and `host`:
  `<PRI>1 YYYY-MM-DDTHH:MM:SS.mmmZ t3-<MAC12HEX> t3-fw - - - src=<SRC> tag=<TAG> v1=<V1> v2=<V2> synced=<0|1>`
- **Local `6E400005` (`T3A1`) `.wav` capture:** decodes per-packet IMA-ADPCM / PCM16 into `/var/lib/t3-audio/` (`0700`, atomic `*.tmp` → `fsync` → `.wav`, `latest.wav` symlink for complete captures, retention pruning). Never uploads audio automatically.
- **In-daemon timed BLE handover (`SYSTem:GATEway:BLE:*`):** local gateway commands intercepted directly on the TCP SCPI port (never forwarded to the meter) so a browser WebBLE / Bluefy client or bench portal can take over the single-central BLE NUS link without stopping `t3-ble-gateway@.service`:
  - `SYSTem:GATEway:BLE:REL [<seconds>]` (`SYST:GATE:BLE:REL`, `0..7200`, default `1800`): drops the active BlueZ BLE connection within `< 50 ms`, holds off reconnect polling for `<seconds>` (`0` clears holdoff), and replies `OK,<seconds>\n`. While released, forwarded meter commands reply `BLE not connected\r\n` (`t3-scpi-healthcheck.py` continues to exit `0`).
  - `SYSTem:GATEway:BLE:RES` (`SYST:GATE:BLE:RES`): clears any active holdoff immediately so background BLE reconnect resumes, and replies `OK,0\n`.
  - `SYSTem:GATEway:BLE:STAT?` (`SYST:GATE:BLE:STAT?`): returns `<RELEASED|CONNECTED|STANDBY>,<remaining_s>\n`.

## 4. Configuration Reference (`/etc/t3-ble-gateway.conf`)

| Section | Key | Default | Description |
|---|---|---|---|
| `[gateway]` | `mac` | *(required)* | T3 Bluetooth MAC address (`AA:BB:CC:DD:EE:FF`) |
| `[gateway]` | `bind_host` | `0.0.0.0` | TCP bind address (`127.0.0.1` or LAN IP to restrict exposure) |
| `[gateway]` | `port` | `5026` | Raw TCP VISA port (if changed, re-run `install-gateway.sh` with matching `T3_PORT`) |
| `[gateway]` | `client_timeout_sec` | `60` | Idle disconnect timeout for a connected TCP client (seconds) |
| `[gateway]` | `time_resync_sec` | `3600` | Periodic UTC `SYST:TIME:EPOCH` re-sync interval (seconds) |
| `[gateway]` | `enable_log_notify` | `true` | Subscribe to `6E400004` event notify (`false` forces `SYST:LOG:POP?` polling) |
| `[gateway]` | `fallback_poll_sec` | `1.0` | Poll interval for `SYST:LOG:POP?` fallback when `6E400004` is absent/disabled |
| `[gateway]` | `reconnect_delay_sec` | `2.0` | Delay between BLE reconnect attempts (seconds) |
| `[syslog]` | `enabled` | `false` | Forward device events via RFC 5424 UDP Syslog (off by default) |
| `[syslog]` | `host` | `127.0.0.1` | Syslog server hostname or IPv4/IPv6 address |
| `[syslog]` | `port` | `514` | Syslog UDP port |
| `[syslog]` | `facility` | `16` | Syslog facility code (`16` = `local0`) |
| `[audio]` | `enabled` | `true` | Subscribe to `6E400005` (`T3A1`) and write `.wav` files locally |
| `[audio]` | `capture_dir` | `/var/lib/t3-audio` | Capture output directory (`0700`, managed by `StateDirectory=t3-audio`) |
| `[audio]` | `prefix` | `t3` | Filename prefix (`^[A-Za-z0-9_-]{1,32}$`) |
| `[audio]` | `max_files` | `50` | Maximum `.wav` files retained before oldest-first pruning |
| `[audio]` | `max_mb` | `200` | Maximum total capture size in MiB before pruning |
| `[audio]` | `idle_timeout_sec` | `2.0` | Packet-idle timeout (min `0.2 s`) before finalizing an incomplete session as `*_partial.wav` |
| `[imu_cal]` | `enabled` | `false` | Automatically push RAM-only 6-position `SC7A20` calibration (`SENS:ACC:CAL`) on every BLE connect |
| `[imu_cal]` | `ox`, `oy`, `oz` | `0.00` | Per-axis accelerometer zero-g offsets in mg (`-250.0..+250.0`) |
| `[imu_cal]` | `gx`, `gy`, `gz` | `1.0000` | Per-axis accelerometer dimensionless gains (`0.850..1.150`) |
| `[instance:<name>]` | `mac`, `port`, ... | *(optional)* | Per-meter section for `t3-ble-gateway@<name>.service` inheriting shared `[gateway]`, `[syslog]`, `[audio]`, and `[imu_cal]` defaults while overriding `mac`, `port`, and optional `imu_cal_enabled`/`ox`..`gz`; auto-derives `capture_dir = /var/lib/t3-audio-<name>` and `prefix = t3_<name>` unless overridden |

### Zero-Error Powered-Off Bench Standby
- While a T3 meter is powered off or out of BLE range, `t3-ble-gateway.py` logs a single startup `INFO` line (`BLE target <MAC> not present — standing by`), generates **zero** `WARNING`/`ERROR` log spam across background reconnect polls, and answers TCP queries with `BLE not connected\r\n` without logging warnings.
- Each actual BLE connect or disconnect transition emits **one** single `WARNING`-level transition log (`BLE connected to ...` / `BLE disconnected from ... — standing by`) so remote syslog sinks filtering `>= WARNING` record clean 1-line link up/down events with zero steady-state noise.
- `t3-scpi-healthcheck.py` treats `BLE not connected` as healthy standby (`exit 0`, zero output with `--quiet`; pass `--require-ble` for manual CLI checks that must assert live BLE presence) and restarts the gateway service only when the daemon itself is down or wedged.

## 5. Install, Upgrade & Uninstall Commands

### BlueZ GATT Cache Refresh (when upgrading firmware with new GATT characteristics)
```bash
bluetoothctl remove <T3_BLE_MAC>
```

### Install — Single Meter (`sudo` for systemd unit setup)
```bash
sudo T3_MAC=<T3_BLE_MAC> GW_USER=<user> T3_PORT=5026 ./gateway/pi/install-gateway.sh
```
Edit `/etc/t3-ble-gateway.conf` (`[syslog]` / `[audio]` / `[imu_cal]`) if needed and run `sudo systemctl restart t3-ble-gateway.service`.
> **Note:** `t3-scpi-healthcheck.service` reads `port` directly from `/etc/t3-ble-gateway.conf` (`--config /etc/t3-ble-gateway.conf --quiet`), so changing `port` in `/etc/t3-ble-gateway.conf` requires only restarting the gateway service.

### Install — Multiple T3 Meters on One Host (Zero Duplicated Unit or Config Files)
Run `install-gateway.sh` once per named unit (`T3_INSTANCE=<name>`). All instances share `/etc/t3-ble-gateway.conf` (`[instance:<name>]`) and the `@` template units (`t3-ble-gateway@<name>.service` + `t3-scpi-healthcheck@<name>.timer`), isolating audio captures automatically under `/var/lib/t3-audio-<name>`:
```bash
sudo T3_INSTANCE=black  T3_MAC=<BLACK_BLE_MAC>  T3_PORT=5027 GW_USER=<user> ./gateway/pi/install-gateway.sh
sudo T3_INSTANCE=orange T3_MAC=<ORANGE_BLE_MAC> T3_PORT=5028 GW_USER=<user> ./gateway/pi/install-gateway.sh
```

Expected status & logs:
```bash
systemctl is-active t3-ble-gateway.service t3-scpi-healthcheck.timer
/usr/bin/ss -ltn | /usr/bin/grep -E ':5026\b'
/usr/bin/journalctl -u t3-ble-gateway.service -u t3-scpi-healthcheck.service -n 20 --no-pager
```

### Uninstall
```bash
sudo systemctl disable --now t3-scpi-healthcheck.timer t3-ble-gateway.service
sudo rm -f /etc/systemd/system/t3-ble-gateway.service \
           /etc/systemd/system/t3-scpi-healthcheck.service \
           /etc/systemd/system/t3-scpi-healthcheck.timer \
           /usr/local/bin/t3-ble-gateway.py \
           /usr/local/bin/t3-scpi-healthcheck.py
sudo systemctl daemon-reload
# Optional: remove config, venv, and local audio captures
sudo rm -rf /etc/t3-ble-gateway.conf /var/lib/t3-audio "/home/<user>/t3-scpi-gw"
```

## 6. Optional Manual Song-ID CLI (`t3-song-id.py`)

`gateway/pi/t3-song-id.py` is a strictly manual, standalone CLI kept in a **separate** Python venv (`gateway/pi/requirements-songid.txt`) and never imported by `t3-ble-gateway.py`. Because `/var/lib/t3-audio/latest.wav` lives in a `0700` directory owned by `GW_USER`, run it as that user:

```bash
python3 -m venv /opt/t3-songid-venv
/opt/t3-songid-venv/bin/pip install -r gateway/pi/requirements-songid.txt
sudo -u <GW_USER> /opt/t3-songid-venv/bin/python gateway/pi/t3-song-id.py --help
```

## 7. LAN Security & Binding
- By default, `t3-ble-gateway.conf` binds `bind_host = 0.0.0.0` on TCP `:5026` so any LAN host can query the T3.
- On shared or untrusted networks, set `bind_host = <lan-ip>` in `/etc/t3-ble-gateway.conf` or restrict TCP `:5026` with `ufw` / `nftables` to trusted ATE hosts only.
- BLE NUS uses unauthenticated connections by design for headless reconnect; deploy only in trusted lab RF environments.

---

## 8. VirtualHere (`vhusbd`) USB Claiming, Coexistence Options & Remote-Access Security

When the Raspberry Pi (or Linux gateway host) also runs **VirtualHere Server** (`vhusbd`, TCP `:7575`) to share bench USB instruments over the network, VirtualHere and the ATORCH T3 USB tooling interact directly at the kernel driver layer.

### 8.1 How VirtualHere Claims the ATORCH T3

An ATORCH T3 connected via its side **`[HID]`** USB-C port presents three distinct USB identities across its lifecycle:

| Mode | `VID:PID` | USB Class / Linux Driver | Purpose |
|---|---|---|---|
| Stock `V2.0.4` APP / `V1.0.1` HID-IAP | `0483:5750` | HID (`usbhid`) | Stock firmware (`mfr='APP'`) or 2-button HID-IAP recovery (`mfr='IAP'`) |
| Open SCPI Firmware (`v0.5.x` / `v0.6.x`) | `0483:5b50` | HID (`usbhid`) | Running open firmware (`t3_uboot_probe.py` EP0 `0x00FC` hook) |
| JieLi BR35 UBOOT Bootloader | `4c4a:2942` | Mass Storage (`usb-storage` + `/dev/sg*`) | Flash backup, slot flashing, and stock restore (`jluboottool.py`) |

By default, `vhusbd` listens on `0.0.0.0:7575` and advertises **every** USB device on the host unless excluded in `config.ini` (`IgnoredDevices`). Whenever a remote VirtualHere client issues `USE` — or has **Auto-Use Device** / **Auto-Use Hub** enabled — `vhusbd` detaches the host kernel driver (`usbhid` or `usb-storage`) and claims the interface via **`usbfs`**.

This causes four operational failure modes if left unconfigured:
1. **Local Pi flashing fails (`EBUSY` / missing `/dev/sg*`):** While `vhusbd` holds `usbfs` for a remote client, local scripts (`t3_uboot_probe.py`, `t3_backup.py`, `t3_flash_slot.py`, `t3_restore_stock.py`) cannot claim the interface (`USBError: Resource busy`), and `usb-storage` cannot bind `/dev/sg*` in `BR35UBOOT1.00`.
2. **Remote `--vh-port` flashing re-enumeration race & Linux-only limit:** Passing `--vh-port <hub.port>` to `t3_backup.py` / `t3_flash_slot.py` / `t3_restore_stock.py` triggers an APP (`0483:5750` or `0483:5b50`) → `BR35UBOOT1.00` (`4c4a:2942`) USB disconnect and class change, then loops `vhclientx86_64 -t USE,<vh-port>` until `/dev/sg*` appears. This requires a Linux VirtualHere client (macOS and Windows lack Linux `/dev/sg*`) and carries higher mid-write USB drop risk over TCP than local flashing on the Pi.
3. **Multi-T3 `usb.core.find()` ambiguity:** When two or more T3 meters are attached to the same host (`0483:5b50`), `t3_uboot_probe.py` currently selects the first matching `usb.core.find()` device and has no `--bus` / `--address` / `--usb-path` filter, risking rebooting the wrong meter into UBOOT.
4. **Non-isolated `[HID]` ground-loop & live-rail constraint:** Leaving side `[HID]` plugged into a non-isolated host USB port ties the T3 ground reference to the Pi while measuring a live rail. Use a USB isolator on `[HID]` when permanent USB attachment is required, or keep `[HID]` unplugged and use wireless BLE SCPI OTA (`v0.6.1+`).

### 8.2 Coexistence & Configuration Options

| Option | Summary | Pros | Cons / Caveats |
|---|---|---|---|
| **Option 1 — `IgnoredDevices` in VirtualHere `config.ini` *(Recommended for bench Pi)*** | Exclude all three T3 `VID:PID` pairs (`0483/5750,0483/5b50,4c4a/2942`) on the VH server | T3 always stays on local Pi `usbhid` / `/dev/sg*`; other VH USB devices remain shared; local SSH flashing works cleanly | Remote workstations cannot claim T3 raw USB via VH (use `:5026`+ SCPI & BLE OTA instead) |
| **Option 2 — Client `Auto-Use` Off / Per-Port Ignore** | Keep T3 visible in VH, disable `Auto-Use` on all clients | Allows ad-hoc manual `USE` from a Linux VH client | Fragile — any client with `Auto-Use Hub/Device` re-claims `usbfs` and blocks local Pi tools |
| **Option 3 — Remote Linux Client via `--vh-port`** | Keep T3 in VH and flash from a remote Linux host via `vhclientx86_64` | No SSH session to Pi needed for flashing | Linux-only; higher latency/drop risk across APP → UBOOT re-enumeration |
| **Option 4 — Wireless BLE SCPI OTA (`v0.6.1+`) *(Recommended for routine updates)*** | Flash via `scripts/t3_ota_push.py` over BLE / `:5026`+ without `[HID]` attached | Zero VH claiming, zero ground loop, zero load interruption on live DUTs | Requires `v0.6.0+` already installed; initial stock backup and brick recovery still need `[HID]` USB |

#### Option 1 Configuration (`/usr/local/etc/virtualhere/config.ini`)

Append the three ATORCH T3 `VID/PID` entries to `IgnoredDevices` in `config.ini` (comma-separated, preserving any existing devices) and restart `virtualhere.service`:

```ini
# Preserve existing ignored devices and add ATORCH T3 (APP/IAP, open-fw, BR35UBOOT)
IgnoredDevices=<existing_vid/pid,...>,0483/5750,0483/5b50,4c4a/2942
```

```bash
sudo systemctl restart virtualhere.service
lsusb -t   # Verify T3 shows Driver=usbhid (not Driver=usbfs)
```

*(Other instruments on the same Raspberry Pi remain unaffected in VirtualHere.)*

### 8.3 Remote-Access Security Concerns (WireGuard vs. Firewall Port-NAT)

Both **VirtualHere (`:7575`)** and the **SCPI TCP gateways (`:5026`+)** are **plaintext, unauthenticated LAN protocols** by default. Exposing either service through a WAN firewall port-forward (DNAT) creates severe compromise and physical bench hazards:

| Exposed Port / Service | Default Auth & Encryption | Impact if Port-Forwarded (NAT) to Public Internet |
|---|---|---|
| **VirtualHere Server (`:7575`)** *(and `EasyFind` cloud relay if enabled)* | None (`0.0.0.0:7575`, plaintext) | Full remote raw USB host control: an attacker can send EP0 `0x00FC` to reboot any attached T3 into `BR35UBOOT1.00`, read the full 2 MiB flash (including unique `key_mac` and factory `INA226` calibration), flash arbitrary firmware, or take over every other USB programmer/serial/hub device on the bench Pi. |
| **T3 SCPI Gateway (`:5026` / `:5027` / `:5028`)** *(and sibling bench PSU/load SCPI ports)* | None (`bind_host = 0.0.0.0`, plaintext) | Arbitrary remote SCPI control: enable `SYST:DIAG ON`, push unsigned/malicious firmware via `SYST:OTA:*`, trigger `SYST:REBoot`, format LittleFS (`MMEM:FORM`), alter `CAL:*` or `BLE:ACL`, lock out the local touchscreen (`SYST:LOCK ON`), and — on sibling PSU/electronic-load ports — change output voltages/currents remotely. |

> **Important:** `SYSTem:COMMunicate:BLE:ACL` (`firmware/core/t3_ble_acl.c`) restricts **Bluetooth LE centrals** connecting to the T3 radio; it does **not** authenticate TCP clients connecting to `t3-ble-gateway.py` on `:5026`+.

#### Recommended Remote-Access Architecture
1. **Never port-forward/DNAT `:7575` or SCPI ports (`:5025..:5028`) to the public Internet**, and disable VirtualHere `EasyFind` if remote cloud relay is not strictly required.
2. **Terminate remote access at a WireGuard VPN (or hardened SSH bastion):**
   - With **WireGuard**, remote clients reach the Pi gateway cleanly using **Option 1 (`IgnoredDevices`) + Option 4 (`t3_ota_push.py` over `:5026`+)** with zero raw USB exposure and zero firmware-flash drop risk.
   - Restrict `:7575` and SCPI TCP ports on the Pi host firewall (`ufw` / `nftables`) strictly to trusted LAN and WireGuard subnets (or set `bind_host` to the LAN/WireGuard IP in `/etc/t3-ble-gateway.conf`).
3. **If VirtualHere must ever cross an untrusted link:** Enable VirtualHere TLS (`SSLPort`) and `ServerAuthorization` in `config.ini` in addition to VPN + source-IP firewalling.
