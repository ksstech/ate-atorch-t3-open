# Security Policy

## Reporting a Vulnerability

Please report security issues privately using **GitHub Private Vulnerability Reporting** (`Security` → `Advisories` → `Report a vulnerability` on this repository). Do **not** open a public issue for unpatched security vulnerabilities, and **never** attach flash backups or slot images.

## Threat Model Summary

- **BLE NUS (`6E400001..0005`):** Unauthenticated by design for headless ATE reconnect (matching standard bench instruments; legacy ATorch `0xFFE0` binary GATT service removed in `v0.6.0`). Any BLE peer in radio range can send SCPI commands (`*RST`, `SENS:CURR:ZERO`, `SENS:ACC:RES`, etc.). Use only in trusted RF environments.
- **Audio Capture Privacy (`6E400005`):** There is no direct SCPI command to arm audio capture; a human normally taps `REC ARM` on the T3 (`CFG_AUD`). Arm state is volatile and auto-disarms on boot, BLE disconnect, `*RST`, and after 30 minutes.
- **Runtime Diagnostics Unlock (`SYSTem:DIAGnostic ON|OFF`):** Disruptive `DIAG:*` commands (including `DIAG:TOUCh:TAP`, which can tap `REC ARM` for automated bench testing) boot locked (`-221` + `DIAG_LOCKED`) and re-lock on boot or `*RST`. Unlocking logs `DIAG_MODE`, displays a 3 s on-screen advisory, and shows a persistent amber `DG` top-bar pill. Because BLE NUS is unauthenticated, any BLE peer in RF range can unlock diagnostics — deploy only in trusted lab/bench RF environments. `DIAG:KEY LR` (UBOOT entry) remains permanently blocked at both SCPI and UI layers.
- **LAN Gateway (`:5026`):** Defaults to `bind_host = 0.0.0.0`. On untrusted networks, set `bind_host` to a local/management interface in `/etc/t3-ble-gateway.conf` or restrict TCP `:5026` with `ufw`/`nftables`.
- **Flash Protection:** Bootloader (`< 0x005000`), OEM FlashDB `KV00` factory `INA226` calibration (`0x1F4000..0x1FDFFF`), and factory Bluetooth MAC (`0x1FF000..0x1FFFFF`) are permanently read-only (`scripts/t3_flash_slot.py` writes strictly `< 0x138000`, `t3_bsp_nvcal_*` hard-rejects addresses outside `0x1F0000..0x1F1FFF` and `0x1FE000..0x1FEFFF`, and `scripts/t3_restore_stock.py` verifies live `0x1FFF40` `key_mac` physical-unit identity before restoring `0x005000..0x1FEFFF`).
