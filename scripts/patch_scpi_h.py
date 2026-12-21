#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""Wrap scpiCHAN_MAX in #ifndef so builds can pass -DscpiCHAN_MAX=1 without
modifying the third_party/scpi submodule. Fails loudly if the expected line is missing."""
from __future__ import annotations

import pathlib
import sys


TARGET = "#define scpiCHAN_MAX\t\t\t4"
REPLACEMENT = "#ifndef scpiCHAN_MAX\n#define scpiCHAN_MAX\t\t\t4\n#endif"


def patch_scpi_h(src: pathlib.Path, dst: pathlib.Path) -> None:
    txt = src.read_text(encoding="utf-8").replace("\r\n", "\n")
    if "#ifndef scpiCHAN_MAX" in txt:
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(txt.encode("utf-8"))
        return
    cnt = txt.count(TARGET)
    if cnt != 1:
        raise SystemExit(
            f"patch_scpi_h: expected exactly 1 occurrence of {TARGET!r} in {src}, found {cnt}"
        )
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(txt.replace(TARGET, REPLACEMENT, 1).encode("utf-8"))


def main() -> int:
    if len(sys.argv) != 3:
        raise SystemExit("Usage: patch_scpi_h.py <input scpi.h> <output scpi.h>")
    patch_scpi_h(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
