# Third-Party / Borrowed Files Notice (`vendor/open-atorch-t3`)

The three files in this directory (`include/t3_board.h`, `include/t3_bsp.h`, `src/t3_bsp.c`) were borrowed and modified (GPLv3 §5a) from:

- **Project:** Open-Atorch-T3 (`https://github.com/ThomasSebastianLE/Open-Atorch-T3`)
- **Upstream Commit:** `b60c326fbe12f7db522fb6f971dcf8f77a500440` (2026-11-29)
- **License:** GNU General Public License v3.0 (`GPL-3.0-only`) with upstream's JieLi AC707N / BR35 SDK Linking Exception (upstream `README.md` §License):
  > GNU General Public License v3.0 with an additional permission under GPLv3 Section 7 permitting linking with the proprietary Zhuhai JieLi AC707N SDK libraries required to build firmware for the AC707N MCU.

## Modification Notices (GPLv3 §5a)

Modifications Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

All three files carry prominent modification dates and descriptions in their file headers:
- `include/t3_board.h` — modified `2026-12` by `ate-atorch-t3-open` (updated sensor bus pin/calibration constants and HW I²C notes).
- `include/t3_bsp.h` — modified `2026-12` by `ate-atorch-t3-open` (added HW I²C, 400 Hz SC7A20 FIFO, BR35 audio ADC/PGA/DCC, motor blanking, and diagnostic APIs).
- `src/t3_bsp.c` — modified `2026-12` by `ate-atorch-t3-open` (added FlashDB CRC32 validation, clock-invariant `jiffies_msec()`, `HW_IIC_0` @ 400 kHz with clock-change baud refresh & recovery, 400 Hz SC7A20 FIFO & full-scale control, BR35 mic ADC PGA/DCC/rate control, and haptic blanking).

Combined with the AGPLv3 firmware in this repository pursuant to AGPLv3 Section 13 ([LICENSE](../../LICENSE#L540-L559)). These files remain governed by `GPL-3.0-only` with upstream's linking exception.
