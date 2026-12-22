# Vendored `ksstech/help`

- **Source:** `ksstech/help` (`z-comp/help`, commit `06e49a2c709b78d408118934729917f548e3d75b`)
- **Copyright:** Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
- **Files included:** `help.h`, `help.c`
- **Embedded adaptations (in `help.h` and `help.c`):**
  1. Guarded `helpMAX_TOPICS`, `helpMAX_OVERRIDE`, `helpBLOCK_TEXT`, and `helpBLOCK_RUNS` with `#ifndef` so firmware and host tests can configure compact static bounds (`-DhelpMAX_TOPICS=16 -DhelpMAX_OVERRIDE=4 -DhelpBLOCK_TEXT=512 -DhelpBLOCK_RUNS=24`).
  2. Added `#ifdef HELP_NO_MALLOC` (`-DHELP_NO_MALLOC`) so `xHelpBlocks()` uses a single static `s_help_blk` instead of `calloc`/`free` and `vBGen()` omits `malloc`/`free` (`0 B` dynamic heap).
- **Future transition:** Once `ksstech/help` is published publicly, this vendored copy can be replaced by a git submodule under `third_party/help`.

