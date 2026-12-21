---
name: Bug report
about: Report a firmware, gateway, or tooling bug
title: "[Bug]: "
labels: bug
---

> **WARNING: NEVER attach flash backups (`*.bin`), OEM slot templates, or packed slot images.** They contain your unit's unique Bluetooth MAC address, factory calibration, and OEM data.

### Environment
- **Firmware `*IDN?` response:** (e.g. `ATORCH,T3,<redacted>,0.5.3-scpi`)
- **Diagnostics unlocked (`SYST:DIAG?`):** `0` (locked, default) / `1` (unlocked)
- **Stock firmware version (before flashing):** (e.g. `V2.0.4`)
- **Host OS & architecture:** (e.g. Ubuntu 24.04 x86_64, Raspberry Pi OS Debian 13 aarch64)
- **Gateway in use:** `t3-ble-gateway.py` / direct `bleak` / none

### Steps to Reproduce
1.
2.
3.

### Expected Behavior

### Actual Behavior

### Logs / Output (redact MAC addresses and hostnames)
```text

```
