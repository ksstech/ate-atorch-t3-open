#!/usr/bin/env python3
"""Idempotent AC707N SDK overlay for ATORCH T3 Open Firmware (F1 + BLE NUS SCPI).

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Applies all required AC707N board/USB/LCD/BLE-RCSP patches on top of clean
.t3orig backups inside .ref/Open-Atorch-T3/sdk/ac707n/SDK, strips LVGL to
maximize RAM/flash headroom, replaces legacy 0xFFE0 GATT/advertising with the
128-bit Nordic UART Service (0x0060..0x006B: 6E400001..0005), and compiles
third_party/scpi + vendor/open-atorch-t3 + firmware/.
"""
from __future__ import annotations

import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
REF_ROOT = REPO_ROOT / ".ref" / "Open-Atorch-T3"
SDK_ROOT = REF_ROOT / "sdk" / "ac707n" / "SDK"


def load_base(rel: str) -> tuple[pathlib.Path, str]:
    p = SDK_ROOT / rel
    orig = p.with_name(p.name + ".t3orig")
    if not orig.exists():
        shutil.copy2(p, orig)
    txt = orig.read_text(encoding="utf-8", errors="replace")
    return p, txt.replace("\r\n", "\n")


def replace_fn_body(txt: str, sig: str, new_fn: str, label: str) -> str:
    start = txt.find(sig)
    if start < 0:
        raise RuntimeError(f"[{label}] missing {sig.strip()}")
    depth = 0
    end = -1
    i = start + len(sig) - 2  # at opening '{'
    while i < len(txt):
        ch = txt[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
        i += 1
    if end < 0:
        raise RuntimeError(f"[{label}] unbalanced braces in {sig.strip()}")
    return txt[:start] + new_fn + txt[end:]


def restore_overlay() -> int:
    if not (SDK_ROOT / "Makefile").exists():
        print(f"[apply_f1_overlay] ERROR: SDK not found at {SDK_ROOT}", file=sys.stderr)
        return 1
    res = subprocess.run([sys.executable, str(REF_ROOT / "scripts" / "apply_t3_bsp.py"), "--restore"])
    if res.returncode != 0:
        return res.returncode
    restored = 0
    for orig in sorted(SDK_ROOT.rglob("*.t3orig")):
        target = orig.with_name(orig.name[:-len(".t3orig")])
        shutil.copy2(orig, target)
        restored += 1
    for gen_dir in ("t3_f1", "t3_bsp", "t3_meter_fw"):
        gp = SDK_ROOT / "apps" / "watch" / gen_dir
        if gp.exists():
            shutil.rmtree(gp)
    print(f"[apply_f1_overlay] Restored {restored} SDK files from .t3orig backups and cleaned t3_f1.")
    return 0


def write_lf(p: pathlib.Path, txt: str) -> None:
    p.write_text(txt.replace("\r\n", "\n"), encoding="utf-8")


def replace_once(txt: str, old: str, new: str, label: str) -> str:
    if old not in txt:
        raise RuntimeError(f"[{label}] pattern not found:\n{old}")
    return txt.replace(old, new, 1)


def sync_f1_sources() -> list[str]:
    """Copy F1 firmware, vendor BSP, and ksstech/scpi into SDK/apps/watch/t3_f1."""
    dst = SDK_ROOT / "apps" / "watch" / "t3_f1"
    if dst.exists():
        shutil.rmtree(dst)
    (dst / "include").mkdir(parents=True)
    (dst / "src").mkdir(parents=True)

    header_copies = [
        REPO_ROOT / "third_party" / "scpi" / "include" / "scpi.h",
        REPO_ROOT / "vendor" / "littlefs" / "lfs.h",
        REPO_ROOT / "vendor" / "littlefs" / "lfs_util.h",
        REPO_ROOT / "vendor" / "help" / "help.h",
        REPO_ROOT / "vendor" / "graphing" / "graph_cascade.h",
        REPO_ROOT / "vendor" / "graphing" / "graph_view.h",
        REPO_ROOT / "vendor" / "open-atorch-t3" / "include" / "t3_board.h",
        REPO_ROOT / "vendor" / "open-atorch-t3" / "include" / "t3_bsp.h",
        REPO_ROOT / "firmware" / "core" / "t3_i2c_diag.h",
        REPO_ROOT / "firmware" / "core" / "t3_mem_diag.h",
        REPO_ROOT / "firmware" / "core" / "t3_dbg.h",
        REPO_ROOT / "firmware" / "core" / "t3_time.h",
        REPO_ROOT / "firmware" / "core" / "t3_evlog.h",
        REPO_ROOT / "firmware" / "core" / "t3_vib.h",
        REPO_ROOT / "firmware" / "core" / "t3_mic.h",
        REPO_ROOT / "firmware" / "core" / "t3_fft.h",
        REPO_ROOT / "firmware" / "core" / "t3_audio_cap.h",
        REPO_ROOT / "firmware" / "core" / "t3_audio.h",
        REPO_ROOT / "firmware" / "core" / "t3_att.h",
        REPO_ROOT / "firmware" / "core" / "t3_nvcal.h",
        REPO_ROOT / "firmware" / "core" / "t3_fs.h",
        REPO_ROOT / "firmware" / "core" / "t3_help.h",
        REPO_ROOT / "firmware" / "core" / "t3_ota.h",
        REPO_ROOT / "firmware" / "core" / "t3_ble_acl.h",
        REPO_ROOT / "firmware" / "core" / "t3_popup.h",
        REPO_ROOT / "firmware" / "core" / "t3_meas.h",
        REPO_ROOT / "firmware" / "core" / "t3_version.h",
        REPO_ROOT / "firmware" / "core" / "t3_sampler.h",
        REPO_ROOT / "firmware" / "proto" / "t3_scpi.h",
        REPO_ROOT / "firmware" / "transport" / "t3_rx_ring.h",
        REPO_ROOT / "firmware" / "transport" / "t3_ble_scpi.h",
        REPO_ROOT / "firmware" / "ui" / "t3_ui.h",
        REPO_ROOT / "firmware" / "ui" / "t3_gfx_strip.h",
        REPO_ROOT / "firmware" / "ui" / "t3_ui_style.h",
        REPO_ROOT / "firmware" / "ui" / "t3_font_smooth.h",
    ]
    for h in header_copies:
        shutil.copy2(h, dst / "include" / h.name)

    # Stamp T3_BUILD_SHA into overlaid t3_version.h
    ver_h = dst / "include" / "t3_version.h"
    build_sha = "nogit"
    try:
        sha_res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "rev-parse", "--short=7", "HEAD"],
            capture_output=True, text=True, check=True,
        )
        build_sha = sha_res.stdout.strip() or "nogit"
        st_res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "status", "--porcelain"],
            capture_output=True, text=True, check=True,
        )
        if st_res.stdout.strip():
            build_sha += "-dirty"
    except Exception:
        pass
    ver_txt = ver_h.read_text(encoding="utf-8")
    ver_txt = ver_txt.replace('#define T3_BUILD_SHA    "dev"', f'#define T3_BUILD_SHA    "{build_sha}"')
    ver_h.write_text(ver_txt, encoding="utf-8")

    # C-P2-1: allow -DscpiCHAN_MAX=1 override without modifying the third_party/scpi submodule
    subprocess.run(
        [sys.executable, str(REPO_ROOT / "scripts" / "patch_scpi_h.py"),
         str(REPO_ROOT / "third_party" / "scpi" / "include" / "scpi.h"),
         str(dst / "include" / "scpi.h")],
        check=True,
    )

    src_copies = [
        REPO_ROOT / "third_party" / "scpi" / "scpi.c",
        REPO_ROOT / "third_party" / "scpi" / "scpi_ieee.c",
        REPO_ROOT / "third_party" / "scpi" / "scpi_line.c",
        REPO_ROOT / "vendor" / "littlefs" / "lfs.c",
        REPO_ROOT / "vendor" / "littlefs" / "lfs_util.c",
        REPO_ROOT / "vendor" / "help" / "help.c",
        REPO_ROOT / "vendor" / "graphing" / "graph_cascade.c",
        REPO_ROOT / "vendor" / "graphing" / "graph_view.c",
        REPO_ROOT / "vendor" / "open-atorch-t3" / "src" / "t3_bsp.c",
        REPO_ROOT / "firmware" / "core" / "t3_i2c_diag.c",
        REPO_ROOT / "firmware" / "core" / "t3_mem_diag.c",
        REPO_ROOT / "firmware" / "core" / "t3_time.c",
        REPO_ROOT / "firmware" / "core" / "t3_evlog.c",
        REPO_ROOT / "firmware" / "core" / "t3_vib.c",
        REPO_ROOT / "firmware" / "core" / "t3_mic.c",
        REPO_ROOT / "firmware" / "core" / "t3_fft.c",
        REPO_ROOT / "firmware" / "core" / "t3_audio_cap.c",
        REPO_ROOT / "firmware" / "core" / "t3_audio.c",
        REPO_ROOT / "firmware" / "core" / "t3_att.c",
        REPO_ROOT / "firmware" / "core" / "t3_nvcal.c",
        REPO_ROOT / "firmware" / "core" / "t3_fs.c",
        REPO_ROOT / "firmware" / "core" / "t3_help.c",
        REPO_ROOT / "firmware" / "core" / "t3_ota.c",
        REPO_ROOT / "firmware" / "core" / "t3_ble_acl.c",
        REPO_ROOT / "firmware" / "core" / "t3_popup.c",
        REPO_ROOT / "firmware" / "core" / "t3_sampler.c",
        REPO_ROOT / "firmware" / "proto" / "t3_scpi.c",
        REPO_ROOT / "firmware" / "transport" / "t3_rx_ring.c",
        REPO_ROOT / "firmware" / "transport" / "t3_ble_scpi.c",
        REPO_ROOT / "firmware" / "ui" / "t3_gfx_strip.c",
        REPO_ROOT / "firmware" / "ui" / "t3_ui_style.c",
        REPO_ROOT / "firmware" / "ui" / "t3_font_smooth.c",
        REPO_ROOT / "firmware" / "ui" / "t3_ui_minimal.c",
        REPO_ROOT / "firmware" / "app" / "t3_app_main.c",
    ]
    rel_srcs = []
    for s in src_copies:
        shutil.copy2(s, dst / "src" / s.name)
        rel_srcs.append(f"apps/watch/t3_f1/src/{s.name}")

    # Clean stale reference directories if present
    for stale in ("t3_bsp", "t3_meter_fw"):
        sp = SDK_ROOT / "apps" / "watch" / stale
        if sp.exists():
            shutil.rmtree(sp)

    return rel_srcs


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply or restore F1 + BLE NUS SCPI overlay on AC707N SDK.")
    ap.add_argument("--restore", action="store_true", help="Restore original SDK files from .t3orig backups")
    args = ap.parse_args()
    if args.restore:
        return restore_overlay()

    if not (SDK_ROOT / "Makefile").exists():
        print(f"[apply_f1_overlay] ERROR: SDK not found at {SDK_ROOT}", file=sys.stderr)
        return 1

    # First run upstream apply_t3_bsp.py --project meter to establish clean hardware/USB/LCD base
    # (uses .t3orig backups so it is idempotent), then apply our F1 + NUS-only BLE overrides cleanly.
    # T3_DIAG_CANDIDATE: upstream apply_t3_bsp.py injects the 2 KiB USB crash/log RAM0 reservation
    #   (sdk_ld.c RAM0_END = RAM_LIMIT_H - 0x800), putbyte/excpt_putbyte hooks (debug_uart_config.c),
    #   and USB vendor diagnostic requests 0xC0-0xDF/0xF9/0xFD (user_setup.c) — diagnostic, planned for future gating.
    res = subprocess.run([sys.executable, str(REF_ROOT / "scripts" / "apply_t3_bsp.py"), "--project", "meter"])
    if res.returncode != 0:
        return res.returncode

    f1_srcs = sync_f1_sources()

    # 1. build/include_dir.txt -> add apps/watch/t3_f1/include
    p, txt = load_base("build/include_dir.txt")
    txt = txt.rstrip() + "\n-Iapps/watch/t3_f1/include\n"
    write_lf(p, txt)

    # 2. build/Makefile.mk -> strip LVGL, add F1 sources + scpiLINE_MAX/scpiREPLY_MAX defines
    if os.environ.get("BUILD_DIAGS") is not None:
        print(
            "[apply_f1_overlay] WARNING: BUILD_DIAGS is deprecated and ignored; "
            "v0.5.2 builds a single unified firmware image (use SYST:DIAG ON at runtime).",
            file=sys.stderr,
        )
    p, txt = load_base("build/Makefile.mk")
    txt = re.sub(
        r"^\t(?:apps/common/ui/lvgl_v8/|cpu/br35/liba/lvgl_v8\.a).*\n",
        "",
        txt,
        flags=re.MULTILINE,
    )
    txt = replace_once(
        txt,
        "include build/fileList.mk",
        # N4: scpiCHAN_MAX=1 matches single BLE NUS SCPI channel; any second SCPI connection
        # requires raising scpiCHAN_MAX (+1,676 B .bss per channel), otherwise it would
        # silently share channel 0's error queue and status registers.
        "DEFINES += -DscpiLINE_MAX=256 -DscpiREPLY_MAX=256 -DscpiCHAN_MAX=1 "
        "-DLFS_NAME_MAX=63 -DLFS_NO_MALLOC -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -DLFS_NO_ASSERT "
        "-DhelpMAX_TOPICS=16 -DhelpMAX_OVERRIDE=4 -DhelpBLOCK_TEXT=512 -DhelpBLOCK_RUNS=24 -DHELP_NO_MALLOC "
        "-DGRAPH_VIEW_NO_RING -DGRAPH_CASCADE_CFG_I32=0 -DGRAPH_CASCADE_CFG_AVG=0 "
        "-DT3_OTA_TARGET_AC707N=1\n"
        "c_SRC_FILES += " + " ".join(f1_srcs) + "\n\ninclude build/fileList.mk",
        "build/Makefile.mk",
    )
    write_lf(p, txt)
    print("[apply_f1_overlay] Configured single unified firmware build.")

    # 3. sdk_config.h -> keep LVGL disabled (0), never time out BLE advertising
    p = SDK_ROOT / "apps/watch/board/br35/sdk_config.h"
    txt = p.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
    txt = replace_once(
        txt,
        "#define CONFIG_LVGL_UI_ENABLE 1 // LVGL",
        "#define CONFIG_LVGL_UI_ENABLE 0 // LVGL (disabled in F1; pluggable later)",
        "sdk_config.h (disable LVGL)",
    )
    txt = replace_once(
        txt,
        "#define TCFG_DUAL_CONN_INQUIRY_SCAN_TIME 120 // 开机可被发现时间 (s)",
        "#define TCFG_DUAL_CONN_INQUIRY_SCAN_TIME 0 // F1: never stop BLE advertising",
        "sdk_config.h (disable ADV timeout)",
    )
    write_lf(p, txt)

    # 4. ui_app_def.h -> keep ST7789V LCD driver enabled without LVGL/JLUI
    p, txt = load_base("apps/watch/include/ui/ui_app_def.h")
    txt = replace_once(
        txt,
        "#if (CONFIG_JL_UI_ENABLE || CONFIG_LVGL_UI_ENABLE)",
        "#if (CONFIG_JL_UI_ENABLE || CONFIG_LVGL_UI_ENABLE || TCFG_SPI_LCD_ENABLE)",
        "ui_app_def.h",
    )
    write_lf(p, txt)

    # 5. app_main.c -> register t3_sampler, t3_audio, t3_scpi, t3_ui tasks and call t3_app_start()
    p, txt = load_base("apps/watch/app_main.c")
    txt = replace_once(
        txt,
        '    {"btstack",             3 + TASK_PRIO_BASE,     0,   1024,  256 },',
        '    {"btstack",             3 + TASK_PRIO_BASE,     0,   1024,  256 },\n'
        '    {"t3_sampler",          2 + TASK_PRIO_BASE,     0,   1024,  64  },\n'
        '    {"t3_audio",            1 + TASK_PRIO_BASE,     0,   512,   64  },\n'
        '    {"t3_scpi",             0 + TASK_PRIO_BASE,     0,   1536,  64  },\n'
        '    {"t3_ui",               TASK_PRIO_BASE - 1,     0,   1024,  64  },\n'
        '    {"t3_ota",              TASK_PRIO_BASE - 2,     0,   640,   0   },',
        "app_main.c (task_info_table F1)",
    )
    txt = replace_once(
        txt,
        "#if (defined CONFIG_LVGL_UI_ENABLE && CONFIG_LVGL_UI_ENABLE)\n"
        "    extern const struct ui_devices_cfg ui_cfg_data;\n"
        "    extern int lvgl_ui_init(void *param);\n"
        "    lvgl_ui_init((void *)&ui_cfg_data);\n"
        "#endif",
        "#if (defined CONFIG_LVGL_UI_ENABLE && CONFIG_LVGL_UI_ENABLE)\n"
        "    extern const struct ui_devices_cfg ui_cfg_data;\n"
        "    extern int lvgl_ui_init(void *param);\n"
        "    lvgl_ui_init((void *)&ui_cfg_data);\n"
        "#else\n"
        "    extern const struct ui_devices_cfg ui_cfg_data;\n"
        "    extern void t3_app_start(void *param);\n"
        "    t3_app_start((void *)&ui_cfg_data);\n"
        "#endif",
        "app_main.c (t3_app_start)",
    )
    write_lf(p, txt)

    # 6. multi_protocol_main.c -> start from pristine .t3orig (no legacy 0xFFE0 0x0050..0x0055)
    #    and append 128-bit Nordic UART Service (0x0060..0x006B: 6E400001..0005)
    p, txt = load_base("apps/common/third_party_profile/multi_protocol_main.c")
    nus_att = (
        "    // 0x0060 PRIMARY_SERVICE 6E400001-B5A3-F393-E0A9-E50E24DCCA9E (Nordic UART SCPI)\n"
        "    0x18, 0x00, 0x02, 0x00, 0x60, 0x00, 0x00, 0x28,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e,\n"
        "    // 0x0061 CHARACTERISTIC 6E400002-... (NUS RX: WRITE | WRITE_WITHOUT_RESPONSE)\n"
        "    0x1b, 0x00, 0x02, 0x00, 0x61, 0x00, 0x03, 0x28, 0x0c, 0x62, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e,\n"
        "    // 0x0062 VALUE 6E400002-... (WRITE | WRITE_WITHOUT_RESPONSE | DYNAMIC | UUID128)\n"
        "    0x16, 0x00, 0x0c, 0x03, 0x62, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e,\n"
        "    // 0x0063 CHARACTERISTIC 6E400003-... (NUS TX: NOTIFY)\n"
        "    0x1b, 0x00, 0x02, 0x00, 0x63, 0x00, 0x03, 0x28, 0x10, 0x64, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e,\n"
        "    // 0x0064 VALUE 6E400003-... (NOTIFY | UUID128)\n"
        "    0x16, 0x00, 0x10, 0x02, 0x64, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e,\n"
        "    // 0x0065 CLIENT_CHARACTERISTIC_CONFIGURATION (NUS TX CCCD)\n"
        "    0x0a, 0x00, 0x0a, 0x01, 0x65, 0x00, 0x02, 0x29, 0x00, 0x00,\n"
        "    // 0x0066 CHARACTERISTIC 6E400004-... (NUS LOG TX: NOTIFY)\n"
        "    0x1b, 0x00, 0x02, 0x00, 0x66, 0x00, 0x03, 0x28, 0x10, 0x67, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x04, 0x00, 0x40, 0x6e,\n"
        "    // 0x0067 VALUE 6E400004-... (NOTIFY | UUID128)\n"
        "    0x16, 0x00, 0x10, 0x02, 0x67, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x04, 0x00, 0x40, 0x6e,\n"
        "    // 0x0068 CLIENT_CHARACTERISTIC_CONFIGURATION (NUS LOG TX CCCD)\n"
        "    0x0a, 0x00, 0x0a, 0x01, 0x68, 0x00, 0x02, 0x29, 0x00, 0x00,\n"
        "    // 0x0069 CHARACTERISTIC 6E400005-... (NUS AUDIO TX: NOTIFY)\n"
        "    0x1b, 0x00, 0x02, 0x00, 0x69, 0x00, 0x03, 0x28, 0x10, 0x6a, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x05, 0x00, 0x40, 0x6e,\n"
        "    // 0x006A VALUE 6E400005-... (NOTIFY | UUID128)\n"
        "    0x16, 0x00, 0x10, 0x02, 0x6a, 0x00,"
        " 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x05, 0x00, 0x40, 0x6e,\n"
        "    // 0x006B CLIENT_CHARACTERISTIC_CONFIGURATION (NUS AUDIO TX CCCD)\n"
        "    0x0a, 0x00, 0x0a, 0x01, 0x6b, 0x00, 0x02, 0x29, 0x00, 0x00,\n\n"
    )
    txt = replace_once(txt, "    // END\n    0x00, 0x00,\n};", nus_att + "    // END\n    0x00, 0x00,\n};", "multi_protocol_main.c (NUS)")
    write_lf(p, txt)

    # 7. ble_rcsp_adv.c -> start from pristine .t3orig:
    #    - ADV_IND: Flags (0x06) + Complete Local Name "T3_MTR" (no legacy 16-bit 0xFFE0 UUID)
    #    - SCAN_RSP: Complete 128-bit NUS UUID (6E400001-...) + Complete Local Name "T3_MTR"
    p, txt = load_base("apps/common/third_party_profile/jieli/rcsp/adv/ble_rcsp_adv.c")
    new_adv_fn = (
        "int rcsp_make_set_adv_data(void)\n"
        "{\n"
        "    (void)rcsp_adv_fill_mac_addr;\n"
        "    u8 offset = 0;\n"
        "    u8 *buf = adv_data;\n"
        "    memset(buf, 0, 31);\n"
        "    offset += make_eir_packet_val(&buf[offset], offset, HCI_EIR_DATATYPE_FLAGS, 0x06, 1);\n"
        '    offset += make_eir_packet_data(&buf[offset], offset, HCI_EIR_DATATYPE_COMPLETE_LOCAL_NAME, (void *)"T3_MTR", 6);\n'
        "    __this->modify_flag = 0;\n"
        "    adv_data_len = offset;\n"
        "    app_ble_adv_data_set(rcsp_server_ble_hdl, buf, offset);\n"
        "    app_ble_adv_data_set(rcsp_server_ble_hdl1, buf, offset);\n"
        "    return 0;\n"
        "}"
    )
    new_rsp_fn = (
        "int rcsp_make_set_rsp_data(void)\n"
        "{\n"
        "    u8 offset = 0;\n"
        "    u8 *buf = scan_rsp_data;\n"
        "    memset(buf, 0, 31);\n"
        "    static const u8 nus_uuid_128bit[16] = {\n"
        "        0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,\n"
        "        0x93, 0xF3, 0xA3, 0xB5, 0x01, 0x00, 0x40, 0x6E\n"
        "    };\n"
        "    offset += make_eir_packet_data(&buf[offset], offset, HCI_EIR_DATATYPE_COMPLETE_128BIT_SERVICE_UUIDS, (void *)nus_uuid_128bit, 16);\n"
        '    offset += make_eir_packet_data(&buf[offset], offset, HCI_EIR_DATATYPE_COMPLETE_LOCAL_NAME, (void *)"T3_MTR", 6);\n'
        "    scan_rsp_data_len = offset;\n"
        "    app_ble_rsp_data_set(rcsp_server_ble_hdl, buf, offset);\n"
        "    app_ble_rsp_data_set(rcsp_server_ble_hdl1, buf, offset);\n"
        "    return 0;\n"
        "}"
    )
    txt = replace_fn_body(txt, "int rcsp_make_set_adv_data(void)\n{\n", new_adv_fn, "ble_rcsp_adv.c (adv)")
    txt = replace_fn_body(txt, "int rcsp_make_set_rsp_data(void)\n{\n", new_rsp_fn, "ble_rcsp_adv.c (rsp)")
    write_lf(p, txt)

    # 8. ble_rcsp_server.c -> start from pristine .t3orig and route NUS 0x0062/0x0065/0x0068/0x006B,
    #    MTU exchange, connect/disconnect, can_send_now, notify helpers, and P3-01 latency=0 bench params
    p, txt = load_base("apps/common/third_party_profile/jieli/rcsp/ble_rcsp_server.c")
    txt = replace_once(
        txt,
        "    {25, 32, 16, 600},",
        "    {12, 24, 0, 600}, /* P3-01: USB-powered bench instrument (15..30 ms, latency=0) */",
        "ble_rcsp_server.c (P3-01 latency=0)",
    )
    txt = replace_once(
        txt,
        "static void can_send_now_wakeup(void)\n{\n    putchar('E');",
        "extern void t3_ble_scpi_on_can_send(void);\n"
        "extern int t3_ble_scpi_on_connect_ex(u16 con_handle, u8 addr_type, const u8 *peer_le6);\n"
        "extern void t3_ble_scpi_on_disconnect(void);\n"
        "extern void t3_ble_scpi_on_mtu(u16 mtu);\n"
        "extern void t3_ble_scpi_on_cccd(u8 enabled);\n"
        "extern void t3_ble_scpi_on_log_cccd(u8 enabled);\n"
        "extern void t3_ble_scpi_on_aud_cccd(u8 enabled);\n"
        "extern void t3_ble_scpi_on_rx(const u8 *data, u16 len);\n\n"
        "static void can_send_now_wakeup(void)\n{\n    t3_ble_scpi_on_can_send();",
        "ble_rcsp_server.c (can_send_now)",
    )
    txt = replace_once(
        txt,
        "        case ATT_EVENT_CAN_SEND_NOW:\n"
        "            can_send_now_wakeup();\n"
        "            break;",
        "        case ATT_EVENT_CAN_SEND_NOW:\n"
        "            can_send_now_wakeup();\n"
        "            break;\n\n"
        "        case ATT_EVENT_MTU_EXCHANGE_COMPLETE:\n"
        "            t3_ble_scpi_on_mtu(att_event_mtu_exchange_complete_get_MTU(packet));\n"
        "            break;",
        "ble_rcsp_server.c (MTU event)",
    )
    txt = replace_once(
        txt,
        "                hci_con_handle_t con_handle = little_endian_read_16(packet, 4);\n"
        '                log_info("HCI_SUBEVENT_LE_CONNECTION_COMPLETE: %0x\\n", con_handle);\n'
        "                bt_rcsp_set_conn_info(con_handle, NULL, true);",
        "                hci_con_handle_t con_handle = little_endian_read_16(packet, 4);\n"
        '                log_info("HCI_SUBEVENT_LE_CONNECTION_COMPLETE: %0x\\n", con_handle);\n'
        "                bt_rcsp_set_conn_info(con_handle, NULL, true);\n"
        "                if (t3_ble_scpi_on_connect_ex(con_handle, packet[7], &packet[8]) != 0) {\n"
        "                    if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl) == con_handle) {\n"
        "                        app_ble_disconnect(rcsp_server_ble_hdl);\n"
        "                    } else if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl1) == con_handle) {\n"
        "                        app_ble_disconnect(rcsp_server_ble_hdl1);\n"
        "                    }\n"
        "                    break;\n"
        "                }",
        "ble_rcsp_server.c (connect)",
    )
    txt = replace_once(
        txt,
        "        case HCI_EVENT_DISCONNECTION_COMPLETE:\n"
        '            log_info("HCI_EVENT_DISCONNECTION_COMPLETE: %0x\\n", packet[5]);',
        "        case HCI_EVENT_DISCONNECTION_COMPLETE:\n"
        '            log_info("HCI_EVENT_DISCONNECTION_COMPLETE: %0x\\n", packet[5]);\n'
        "            t3_ble_scpi_on_disconnect();",
        "ble_rcsp_server.c (disconnect)",
    )
    txt = replace_once(
        txt,
        "void bt_rcsp_custom_att_write_callback(void *hdl, hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t transaction_mode, uint16_t offset, uint8_t *buffer, uint16_t buffer_size)\n{",
        "void bt_rcsp_custom_att_write_callback(void *hdl, hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t transaction_mode, uint16_t offset, uint8_t *buffer, uint16_t buffer_size)\n"
        "{\n"
        "    if (att_handle == 0x0065) {\n"
        "        check_connetion_updata_deal(connection_handle);\n"
        "        t3_ble_scpi_on_cccd((buffer && buffer_size > 0 && buffer[0]) ? 1U : 0U);\n"
        "    } else if (att_handle == 0x0068) {\n"
        "        check_connetion_updata_deal(connection_handle);\n"
        "        t3_ble_scpi_on_log_cccd((buffer && buffer_size > 0 && buffer[0]) ? 1U : 0U);\n"
        "    } else if (att_handle == 0x006B) {\n"
        "        check_connetion_updata_deal(connection_handle);\n"
        "        t3_ble_scpi_on_aud_cccd((buffer && buffer_size > 0 && buffer[0]) ? 1U : 0U);\n"
        "    } else if (att_handle == 0x0062) {\n"
        "        t3_ble_scpi_on_rx(buffer, buffer_size);\n"
        "    }",
        "ble_rcsp_server.c (NUS 0x0062/0x0065/0x0068/0x006B)",
    )
    txt = replace_once(
        txt,
        "uint16_t bt_rcsp_custom_att_read_callback(",
        "static int t3_ble_send_norm(u16 att_handle, const u8 *data, u16 len)\n"
        "{\n"
        "    if (!data || len == 0) return -1;\n"
        "    void *hdl = NULL;\n"
        "    if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl)) {\n"
        "        hdl = rcsp_server_ble_hdl;\n"
        "    } else if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl1)) {\n"
        "        hdl = rcsp_server_ble_hdl1;\n"
        "    } else {\n"
        "        return -1;\n"
        "    }\n"
        "    int ret = app_ble_att_send_data(hdl, att_handle, (u8 *)data, len, ATT_OP_NOTIFY);\n"
        "    if (ret == 0) return 0;\n"
        "    if (ret == BLE_BUFFER_FULL || ret == BLE_CMD_RET_BUSY) return 1;\n"
        "    return -1;\n"
        "}\n\n"
        "int t3_ble_nus_notify(const u8 *data, u16 len)\n"
        "{\n"
        "    return t3_ble_send_norm(0x0064, data, len);\n"
        "}\n\n"
        "int t3_ble_log_notify(const u8 *data, u16 len)\n"
        "{\n"
        "    return t3_ble_send_norm(0x0067, data, len);\n"
        "}\n\n"
        "int t3_ble_aud_notify(const u8 *data, u16 len)\n"
        "{\n"
        "    return t3_ble_send_norm(0x006A, data, len);\n"
        "}\n\n"
        "void t3_ble_force_disconnect(void)\n"
        "{\n"
        "    if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl)) {\n"
        "        app_ble_disconnect(rcsp_server_ble_hdl);\n"
        "    }\n"
        "    if (app_ble_get_hdl_con_handle(rcsp_server_ble_hdl1)) {\n"
        "        app_ble_disconnect(rcsp_server_ble_hdl1);\n"
        "    }\n"
        "}\n\n"
        "uint16_t bt_rcsp_custom_att_read_callback(",
        "ble_rcsp_server.c (t3_ble_nus_notify)",
    )
    write_lf(p, txt)

    # 9. sdk_used_list.c -> remove LVGL-only symbols so LTO links cleanly without LVGL
    p = SDK_ROOT / "apps/watch/sdk_used_list.c"
    txt = p.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
    for sym in ("lv_res_fopen\n", "lv_res_fget_attrs\n", "lv_res_fclose\n"):
        txt = txt.replace(sym, "")
    write_lf(p, txt)

    print(f"[apply_f1_overlay] Applied F1 + BLE NUS SCPI overlay ({len(f1_srcs)} C files).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
