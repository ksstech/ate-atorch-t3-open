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
| `gateway/pi/t3-ble-gateway.py` | `/usr/local/bin/t3-ble-gateway.py` | Unified BLE NUS → TCP `:5026` SCPI + UTC sync + RFC 5424 Syslog + `6E400005` `.wav` writer |
| `gateway/pi/t3-ble-gateway.service` | `/etc/systemd/system/t3-ble-gateway.service` | Systemd unit (`StateDirectory=t3-audio`, `0700`) |
| `gateway/pi/t3-ble-gateway.conf.example` | `/etc/t3-ble-gateway.conf` | INI configuration (`[gateway]`, `[syslog]`, `[audio]`) |
| `gateway/pi/t3-scpi-healthcheck.py` | `/usr/local/bin/t3-scpi-healthcheck.py` | Queries `*IDN?` on `127.0.0.1:5026`; treats `Port already in use` as healthy; restarts `t3-ble-gateway.service` on failure |
| `gateway/pi/t3-scpi-healthcheck.service` | `/etc/systemd/system/t3-scpi-healthcheck.service` | Oneshot unit invoked by timer |
| `gateway/pi/t3-scpi-healthcheck.timer` | `/etc/systemd/system/t3-scpi-healthcheck.timer` | Runs 45 s after boot, then every 60 s |
| `gateway/pi/install-gateway.sh` | Run from repo root or `gateway/pi/` | Idempotent installer (retires any legacy `t3-ble-serial.service` unit; never edits `/etc/ser2net.yaml`) |

## 3. Capabilities

- **Automatic UTC time sync + periodic re-sync:** sends `SYST:TIME:EPOCH <unix_s.mmm>` on connect and every `time_resync_sec` (default `3600 s`), capturing an `(anchor_uptime_ms, anchor_epoch_ms)` pair from `SYST:UPTime?` + `SYST:TIME:EPOCH?` so pre-sync (`synced=0`) events reconstruct to true UTC time. Failed syncs back off exponentially (`30 s → 60 s → 120 s ...`, capped at `time_resync_sec`).
- **Dedicated `6E400004` event stream + automatic `SYST:LOG:POP?` fallback:** subscribes to `6E400004-B5A3-F393-E0A9-E50E24DCCA9E` when present; if absent or disabled (`enable_log_notify = false`), polls `SYST:LOG:POP?` serialized under the SCPI transaction lock.
- **Optional RFC 5424 UDP Syslog forwarding:** disabled by default (`[syslog] enabled = false`); enable in `/etc/t3-ble-gateway.conf` by setting `enabled = true` and `host`:
  `<PRI>1 YYYY-MM-DDTHH:MM:SS.mmmZ t3-<MAC12HEX> t3-fw - - - src=<SRC> tag=<TAG> v1=<V1> v2=<V2> synced=<0|1>`
- **Local `6E400005` (`T3A1`) `.wav` capture:** decodes per-packet IMA-ADPCM / PCM16 into `/var/lib/t3-audio/` (`0700`, atomic `*.tmp` → `fsync` → `.wav`, `latest.wav` symlink for complete captures, retention pruning). Never uploads audio automatically.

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

## 5. Install, Upgrade & Uninstall Commands

### BlueZ GATT Cache Refresh (when upgrading firmware with new GATT characteristics)
```bash
bluetoothctl remove <T3_BLE_MAC>
```

### Install (`sudo` for systemd unit setup)
```bash
sudo T3_MAC=<T3_BLE_MAC> GW_USER=<user> T3_PORT=5026 ./gateway/pi/install-gateway.sh
```
Edit `/etc/t3-ble-gateway.conf` (`[syslog]` / `[audio]` / `[imu_cal]`) if needed and run `sudo systemctl restart t3-ble-gateway.service`.
> **Note:** Re-running `install-gateway.sh` preserves an existing `/etc/t3-ble-gateway.conf` while updating the healthcheck unit with `T3_PORT`. If you change `port` in `/etc/t3-ble-gateway.conf`, re-run `install-gateway.sh` with the same `T3_PORT` so the healthcheck probes the matching port.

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
