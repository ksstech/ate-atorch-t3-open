/*
 * ATORCH T3 Open Firmware — I2C Bus Diagnostic & Stress Helpers (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_i2c_diag.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int streq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

const char *t3_i2c_drv_name(uint8_t drv)
{
    switch (drv) {
    case T3_I2C_DRV_SOFT:  return "SOFT";
    case T3_I2C_DRV_HW0:   return "HW0";
    case T3_I2C_DRV_HWP11: return "HWP11";
    default:               return "UNK";
    }
}

const char *t3_i2c_stress_state_name(uint8_t state)
{
    switch (state) {
    case T3_I2C_STRESS_IDLE:    return "IDLE";
    case T3_I2C_STRESS_RUNNING: return "RUNNING";
    case T3_I2C_STRESS_DONE:    return "DONE";
    case T3_I2C_STRESS_ABORTED: return "ABORTED";
    default:                    return "UNK";
    }
}

int t3_i2c_parse_bus(const char *s, uint8_t *out_bus)
{
    if (!s || !out_bus) return -224;
    if (streq_ci(s, "BUS0")) {
        *out_bus = 0U;
        return 0;
    }
    if (streq_ci(s, "BUS1")) {
        *out_bus = 1U;
        return 0;
    }
    return -224;
}

int t3_i2c_parse_drv(const char *s, uint8_t *out_drv)
{
    if (!s || !out_drv) return -224;
    if (streq_ci(s, "SOFT")) {
        *out_drv = T3_I2C_DRV_SOFT;
        return 0;
    }
    if (streq_ci(s, "HW0")) {
        *out_drv = T3_I2C_DRV_HW0;
        return 0;
    }
    if (streq_ci(s, "HWP11")) {
        *out_drv = T3_I2C_DRV_HWP11;
        return 0;
    }
    return -224;
}

int t3_i2c_validate_mode(uint8_t bus, uint8_t drv, int32_t khz)
{
    if (bus > 1U) return -224;
    if (drv > T3_I2C_DRV_HWP11) return -224;
    /* HW_P11_IIC_0 is physically wired only to PB02/PB01 (BUS1) */
    if (bus == 0U && drv == T3_I2C_DRV_HWP11) return -224;
    if (khz != 100 && khz != 400) return -222;
    return 0;
}

int t3_i2c_validate_stress_count(int32_t count)
{
    if (count < 1 || count > (int32_t)T3_I2C_STRESS_MAX_COUNT) {
        return -222;
    }
    return 0;
}

uint32_t t3_i2c_calc_thru_khz(uint32_t ina_avg_us)
{
    if (ina_avg_us == 0U) return 0U;
    /* 96 bit-periods / ina_avg_us (MHz * 1000 = kHz), rounded to nearest integer */
    return (uint32_t)(((uint64_t)T3_I2C_INA226_2REG_BITS * 1000ULL + (ina_avg_us / 2U)) / ina_avg_us);
}

static const char *t3_i2c_known_name(uint8_t addr7)
{
    switch (addr7) {
    case 0x15U: return "CST816D";
    case 0x19U: return "SC7A20";
    case 0x20U: return "ENS220";
    case 0x40U: return "INA226";
    case 0x77U: return "BMP280";
    default:    return "DEV";
    }
}

int t3_i2c_format_scan(uint8_t drv, uint16_t khz, const uint8_t *addrs,
                       uint8_t n_addrs, char *buf, size_t cap)
{
    if (!buf || cap == 0U) return -1;
    int pos = snprintf(buf, cap, "%s,%ukHz,DEVS=", t3_i2c_drv_name(drv), (unsigned)khz);
    if (pos < 0 || (size_t)pos >= cap) return -1;

    if (!addrs || n_addrs == 0U) {
        int w = snprintf(buf + pos, cap - (size_t)pos, "NONE");
        return (w < 0 || (size_t)(pos + w) >= cap) ? -1 : (pos + w);
    }

    for (uint8_t i = 0U; i < n_addrs; i++) {
        int w = snprintf(buf + pos, cap - (size_t)pos, "%s0x%02X:%s",
                         (i > 0U) ? ";" : "", (unsigned)addrs[i],
                         t3_i2c_known_name(addrs[i]));
        if (w < 0 || (size_t)(pos + w) >= cap) {
            return -1;
        }
        pos += w;
    }
    return pos;
}

int t3_i2c_format_stats(const t3_i2c_stats_t *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0U) return -1;
    int w = snprintf(
        buf, cap,
        "STATE=%s,DRV=%s,KHZ=%u,DONE=%u/%u,OK=%u,NACK=%u,TMO=%u,LOCK=%u,MISM=%u,REC=%u,ELAPSED_MS=%u,AVG_US=%u,MAX_US=%u,INA_AVG_US=%u,THRU_KHZ=%u,CLK_REINIT=%u,BUSOFF=%u",
        t3_i2c_stress_state_name(st->state),
        t3_i2c_drv_name(st->drv),
        (unsigned)st->khz,
        (unsigned)st->done_cnt,
        (unsigned)st->target_cnt,
        (unsigned)st->tx_ok,
        (unsigned)st->nack,
        (unsigned)st->timeout,
        (unsigned)st->reslock_busy,
        (unsigned)st->mismatch,
        (unsigned)st->recovery,
        (unsigned)st->elapsed_ms,
        (unsigned)st->avg_us,
        (unsigned)st->max_us,
        (unsigned)st->ina_avg_us,
        (unsigned)st->thru_khz,
        (unsigned)st->clk_reinit,
        (unsigned)st->busoff
    );
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}
