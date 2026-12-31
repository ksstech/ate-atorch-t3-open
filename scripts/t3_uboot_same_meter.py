#!/usr/bin/env python3
"""Run jluboottool.py with one more command: check_mac <hex>.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

check_mac reads the factory MAC of the connected meter and ends the program with exit code 9
before any later command if it is not the expected one. jluboottool.py opens the USB device once
for all its commands, so a write after check_mac can only reach the meter that was checked:
unplugging it makes the open device fail, even if another meter gets the same /dev/sgX name.

Used by t3_flash_slot.py and t3_restore_stock.py; not meant to be started by hand.
"""
from __future__ import annotations

import cmd
import pathlib
import runpy
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

from t3_uboot_common import (  # noqa: E402
    KEY_MAC_IN_SECTOR_OFFSET,
    KEY_MAC_SECTOR_ADDR,
    KEY_MAC_SECTOR_SIZE,
    OTHER_METER_EXIT_CODE,
    TOOL_DIR,
)


def do_check_mac(shell, args: str) -> None:
    """Stop unless the connected meter has this 8-byte factory MAC record (hex)."""
    want, sector = bytes.fromhex(args), b""
    while len(sector) < KEY_MAC_SECTOR_SIZE:  # same read sizes as the tool's own read command
        size = min(KEY_MAC_SECTOR_SIZE - len(sector), shell.flash_io_max)
        data = bytes(shell.dev.flash_read(KEY_MAC_SECTOR_ADDR + len(sector), size))
        if len(data) != size:
            sys.exit("[check_mac] ERROR: incomplete read of the factory MAC. Nothing was written.")
        sector += data
    if len(want) != 8 or sector[KEY_MAC_IN_SECTOR_OFFSET : KEY_MAC_IN_SECTOR_OFFSET + 8] != want:
        print("[check_mac] This is a different meter. Nothing was written to it.", file=sys.stderr)
        sys.exit(OTHER_METER_EXIT_CODE)
    print("[check_mac] Same meter as before.")


def main() -> None:
    cmd.Cmd.do_check_mac = do_check_mac  # the tool's command shell is a cmd.Cmd
    tool = TOOL_DIR / "jluboottool.py"
    sys.argv[0] = str(tool)
    sys.path.insert(0, str(TOOL_DIR))
    runpy.run_path(str(tool), run_name="__main__")


if __name__ == "__main__":
    main()
