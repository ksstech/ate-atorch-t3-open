/*
 * ATORCH T3 Open Firmware — Legacy ATorch 36-Byte Telemetry & 10-Byte RX Protocol
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_atorch_proto.h"
#include <string.h>

void t3_atorch_encode_frame(const t3_meas_snapshot_t *snap,
                            uint8_t backlight_pct,
                            uint8_t out[T3_ATORCH_FRAME_LEN])
{
    if (!out) return;
    memset(out, 0, T3_ATORCH_FRAME_LEN);
    out[0] = 0xFF;
    out[1] = 0x55;
    out[2] = 0x01;
    out[3] = 0x03;

    if (snap) {
        uint32_t v_c = (uint32_t)((snap->vbus_uv > 0 ? snap->vbus_uv : 0) / 10000);
        int64_t abs_i_ua = (snap->ibus_ua >= 0) ? (int64_t)snap->ibus_ua : -(int64_t)snap->ibus_ua;
        uint32_t i_c  = (uint32_t)(abs_i_ua / 10000LL);
        uint32_t mah  = (uint32_t)(snap->charge_uas / 3600000ULL);
        uint32_t wh_c = (uint32_t)(snap->energy_uws / 36000000ULL);
        uint16_t dm_c = (uint16_t)((snap->dm_uv > 0 ? snap->dm_uv : 0) / 10000);
        uint16_t dp_c = (uint16_t)((snap->dp_uv > 0 ? snap->dp_uv : 0) / 10000);
        int16_t  tc   = (int16_t)(snap->temp_deci_c / 10);
        uint32_t sec  = (uint32_t)(snap->active_time_ms / 1000ULL);
        uint16_t hrs  = (uint16_t)((sec / 3600U) > 0xFFFFU ? 0xFFFFU : (sec / 3600U));
        uint8_t  mins = (uint8_t)((sec % 3600U) / 60U);
        uint8_t  secs = (uint8_t)(sec % 60U);

        out[4]  = (uint8_t)((v_c >> 16) & 0xFFU);
        out[5]  = (uint8_t)((v_c >> 8)  & 0xFFU);
        out[6]  = (uint8_t)(v_c & 0xFFU);
        out[7]  = (uint8_t)((i_c >> 16) & 0xFFU);
        out[8]  = (uint8_t)((i_c >> 8)  & 0xFFU);
        out[9]  = (uint8_t)(i_c & 0xFFU);
        out[10] = (uint8_t)((mah >> 16) & 0xFFU);
        out[11] = (uint8_t)((mah >> 8)  & 0xFFU);
        out[12] = (uint8_t)(mah & 0xFFU);
        out[13] = (uint8_t)((wh_c >> 24) & 0xFFU);
        out[14] = (uint8_t)((wh_c >> 16) & 0xFFU);
        out[15] = (uint8_t)((wh_c >> 8)  & 0xFFU);
        out[16] = (uint8_t)(wh_c & 0xFFU);
        out[17] = (uint8_t)((dm_c >> 8) & 0xFFU);
        out[18] = (uint8_t)(dm_c & 0xFFU);
        out[19] = (uint8_t)((dp_c >> 8) & 0xFFU);
        out[20] = (uint8_t)(dp_c & 0xFFU);
        out[21] = (uint8_t)(((uint16_t)tc >> 8) & 0xFFU);
        out[22] = (uint8_t)((uint16_t)tc & 0xFFU);
        out[23] = (uint8_t)((hrs >> 8) & 0xFFU);
        out[24] = (uint8_t)(hrs & 0xFFU);
        out[25] = mins;
        out[26] = secs;
    }

    out[27] = backlight_pct;
    out[28] = 0x13;
    out[29] = 0x88;
    out[32] = 0x02;
    out[33] = 0x8A;

    uint8_t sum = 0;
    for (int i = 2; i <= 34; i++) {
        sum = (uint8_t)(sum + out[i]);
    }
    out[35] = (uint8_t)(sum ^ 0x44U);
}

int t3_atorch_validate_rx_cmd(const uint8_t *data, size_t len, uint8_t *out_cmd)
{
    if (!data || len < T3_ATORCH_CMD_LEN) {
        return -1;
    }
    if (data[0] != 0xFF || data[1] != 0x55 || data[2] != 0x11 || data[3] != 0x03) {
        return -1;
    }
    uint8_t sum = 0;
    for (size_t i = 2; i <= 8; i++) {
        sum = (uint8_t)(sum + data[i]);
    }
    if ((uint8_t)(sum ^ 0x44U) != data[9]) {
        return -1;
    }
    if (out_cmd) {
        *out_cmd = data[4];
    }
    return 0;
}
