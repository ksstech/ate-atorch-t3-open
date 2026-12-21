# Contributing to ATORCH T3 Open Firmware

Thank you for your interest in contributing!

## Before Opening a Pull Request

1. **Run the full host test suite** and ensure zero warnings and zero failures:
   ```bash
   make -C tests/host clean test-all
   ```
2. **Firmware changes:** Build locally with `scripts/build_f1.sh` (see [docs/INSTALL.md](docs/INSTALL.md)) and verify on hardware when touching BSP, display, sensor, or BLE code.
3. **Never touch flash `>= 0x138000`** in code or scripts.

## Strict Privacy & Legal Rules

- **NEVER attach or commit flash backups (`backups/*.bin`), OEM slot templates, packed slot images (`t3-f1-scpi-slot.bin`), or stock vendor firmware (`T3 Firmware Version-UP 2.0.4.bin`).** Backups contain your unit's unique Bluetooth MAC address, factory calibration, and copyrighted OEM data.
- **NEVER commit JieLi SDK source or binary files** — use build-time overlays in `scripts/apply_f1_overlay.py`.

## Licensing

By contributing to this repository, you agree that your contributions to this project's code are licensed under **`AGPL-3.0-or-later`** with the Section 7 JieLi AC707N SDK Linking Exception (see [LICENSE](LICENSE) and [README.md](README.md#license--linking-exception)). Changes to isolated files in `vendor/open-atorch-t3/` remain under **`GPL-3.0-only`** with upstream's linking exception (see [vendor/open-atorch-t3/NOTICE.md](vendor/open-atorch-t3/NOTICE.md)).
