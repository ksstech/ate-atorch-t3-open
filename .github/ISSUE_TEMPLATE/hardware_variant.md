---
name: Hardware variant report
about: Report a different ATORCH T3 hardware revision, sensor variant, or stock firmware version
title: "[Hardware]: "
labels: hardware
---

> **WARNING: NEVER attach flash backups (`*.bin`), OEM slot templates, or packed slot images.** They contain your unit's unique Bluetooth MAC address, factory calibration, and OEM data.

### Device Identification (Safe Metadata Only)
- **Stock firmware version from `t3_uboot_probe.py --probe`:** (e.g. `ATORCH T3 V2.0.4`)
- **USB VID:PID from `lsusb`:** (e.g. `0483:5750` stock / `0483:5b50` running)
- **Barometer sensor (if known):** `ENS220` (`0x20`) / `BMP280` (`0x77`) / other / unknown
- **Flash JEDEC ID / chip key (if observed in UBOOT output):**

### What Worked / What Failed
- Probe:
- Backup (`t3_backup.py`):
- Slot packing (`pack_t3_slot.py --self-test`):
- Boot & sensors (`*IDN?`, `FETCh?`, `MEAS:PRES?`, `MEAS:ORI?`):

### Additional Notes
