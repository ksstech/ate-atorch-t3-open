/*
 * Host test for the XT369P model values (built with -DT3_MODEL_XT369P=1)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "t3_meas.h"
#include "t3_time.h"

int main(void)
{
    const float v_uv = T3_MODEL_VBUS_LSB_V * 1e6f, i_ua = T3_MODEL_IBUS_LSB_A * 1e6f;

    /* Full scale: ~85.3 V and ~54.7 A, inside the int32 micro-unit range */
    int32_t v = t3_meas_apply_vbus_uv(32767U, v_uv, 0);
    int32_t i = t3_meas_apply_ibus_ua((int32_t)(32767.0f * i_ua), 0, 0U);
    assert(v > 85300000 && v < 85360000);
    assert(i > 54650000 && i < 54710000);

    /* Values above the T3's range still fit the 6-character HOME fields */
    char s[7];
    t3_fmt_val6(v, s, sizeof(s));                          assert(strncmp(s, "85.3", 4) == 0);
    t3_fmt_val6(i, s, sizeof(s));                          assert(strncmp(s, "54.6", 4) == 0);
    t3_fmt_val6(((int64_t)v * i) / 1000000, s, sizeof(s)); assert(strncmp(s, "466", 3) == 0);

    /* The current is reversed whatever the barometer type; the manual setting still overrides it */
    for (uint8_t board = T3_BOARD_UNKNOWN; board <= T3_BOARD_ENS220; board++) {
        assert(t3_meas_i_reverse_auto(board) == 1U);
        assert(t3_meas_i_reverse_eff(T3_I_REV_AUTO, t3_meas_i_reverse_auto(board)) == 1U);
        assert(t3_meas_i_reverse_eff(T3_I_REV_OFF, t3_meas_i_reverse_auto(board)) == 0U);
        assert(t3_meas_i_reverse_eff(T3_I_REV_ON, t3_meas_i_reverse_auto(board)) == 1U);
    }

    /* An unknown barometer is still retried, but the current direction is settled: no warning */
    t3_board_guard_t guard = { 0U, 0U };
    for (unsigned n = 0; n < 100U; n++) {
        t3_board_act_t act = t3_board_guard_step(&guard, T3_BOARD_UNKNOWN, T3_I_REV_AUTO);
        assert(act == (n < T3_BOARD_RETRY_MAX ? T3_BOARD_ACT_RETRY : T3_BOARD_ACT_NONE));
        if (act == T3_BOARD_ACT_RETRY) guard.tries++;  /* as the sampler does after the probe */
        assert(t3_meas_i_dir_state(T3_BOARD_UNKNOWN, T3_I_REV_AUTO, guard.tries) == T3_I_DIR_OK);
    }

    t3_curr_db_t db;
    t3_curr_db_init(&db);
    assert(db.deadband_ua == 2000U);

    assert(strcmp(T3_MODEL_NAME, "XT369P") == 0 && T3_MODEL_HAS_USB_DATA == 0);
    puts("XT369P model values: PASS");
    return 0;
}
