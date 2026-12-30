/*
 * ATORCH T3 Open Firmware — F1 Application Entry Point
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "system/includes.h"
#include "user_cfg.h"
#include "t3_bsp.h"
#include "t3_model.h"
#include "t3_version.h"
#include "t3_dbg.h"
#include "t3_sampler.h"
#include "t3_audio.h"
#include "t3_scpi.h"
#include "t3_ble_scpi.h"
#include "t3_ui.h"

/* Stub required by SDK power_on.c when LVGL UI is omitted */
__attribute__((weak)) void set_need_password(u8 en)
{
    (void)en;
}

static char s_serial_str[20];

static const char *build_unit_serial(void)
{
    /* R1-19: derive unique per-unit *IDN? serial from BT MAC (SDK user_cfg.h:102) */
    const u8 *mac = bt_get_mac_addr();
    if (mac) {
        int all_zero = 1, all_ff = 1;
        for (int i = 0; i < 6; i++) {
            if (mac[i] != 0x00U) all_zero = 0;
            if (mac[i] != 0xFFU) all_ff = 0;
        }
        if (!all_zero && !all_ff) {
            snprintf(s_serial_str, sizeof(s_serial_str),
                     "%02X%02X%02X%02X%02X%02X",
                     mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
            return s_serial_str;
        }
    }
    return T3_SERIAL_STR;
}

static int s_task_rc[4] = { -1, -1, -1, -1 }; /* sampler, audio, scpi, ui */

void t3_app_get_task_rcs(int out4[4])
{
    if (!out4) return;
    for (int i = 0; i < 4; i++) out4[i] = s_task_rc[i];
}

void t3_app_start(void *lcd_cfg)
{
    const char *serial = build_unit_serial();
    T3_DBG_LOG(T3_DBG_INFO, "[t3-f1] Booting ATORCH " T3_MODEL_NAME " Open Firmware %s (SN %s)\n", T3_FW_VERSION, serial);

    t3_bsp_init();

    t3_scpi_config_t scpi_cfg = {
        .serial     = serial,
        .fw_version = T3_FW_VERSION,
        .num_chans  = 1,
        .meas_ops   = t3_sampler_get_meas_ops(),
        .meas_ctx   = NULL,
    };
    int scpi_rc = t3_scpi_global_init(&scpi_cfg);
    if (scpi_rc != 0) {
        T3_DBG_LOG(T3_DBG_ERR, "[t3-f1] ERROR: t3_scpi_global_init failed\n");
    }

    /* R1-13: initialize UI synchronization primitives before starting SCPI task */
    t3_ui_init();

    s_task_rc[0] = t3_sampler_start();
    if (s_task_rc[0] != 0) {
        T3_DBG_LOG(T3_DBG_ERR, "[t3-f1] ERROR: t3_sampler_start failed (%d)\n", s_task_rc[0]);
    }
    s_task_rc[1] = t3_audio_start();
    if (s_task_rc[1] != 0) {
        T3_DBG_LOG(T3_DBG_ERR, "[t3-f1] ERROR: t3_audio_start failed (%d)\n", s_task_rc[1]);
    }
    s_task_rc[2] = t3_ble_scpi_start();
    if (s_task_rc[2] != 0) {
        T3_DBG_LOG(T3_DBG_ERR, "[t3-f1] ERROR: t3_ble_scpi_start failed (%d)\n", s_task_rc[2]);
    }
    s_task_rc[3] = t3_ui_start(lcd_cfg);
    if (s_task_rc[3] != 0) {
        T3_DBG_LOG(T3_DBG_ERR, "[t3-f1] ERROR: t3_ui_start failed (%d)\n", s_task_rc[3]);
    }
}
