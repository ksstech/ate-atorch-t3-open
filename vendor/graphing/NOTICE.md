# `vendor/graphing/` — Vendored `ksstech/graphing` (`z-comp/graphing`)

- **License:** `AGPL-3.0-or-later`
- **Copyright:** Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
- **Files vendored verbatim (Phase G4):**
  - `graph_cascade.h` / `graph_cascade.c` (Layer 1 multi-tier cascade, zero heap, zero 64-bit div)
  - `graph_view.h` / `graph_view.c` (Layer 2 range/Y-map/dash compiled with `-DGRAPH_VIEW_NO_RING`)
- Parity against `../../z-comp/graphing/` is checked in `tests/host/test_web_console.py` whenever the sibling repo is present locally.
