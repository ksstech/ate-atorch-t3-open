/*
 * ATORCH T3 Open Firmware — Monotonic 64-bit Uptime & Wall-Clock Time Sync (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_TIME_H
#define T3_TIME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Valid UTC epoch range: 2000-01-01T00:00:00.000Z .. 2099-12-31T23:59:59.999Z */
#define T3_TIME_MIN_EPOCH_MS  946684800000ULL
#define T3_TIME_MAX_EPOCH_MS  4102444799999ULL

typedef struct {
    uint32_t last_raw_ms;     /* last 32-bit jiffies_msec() sample */
    uint8_t  raw_inited;
    uint64_t uptime_ms;       /* wrap-free 64-bit monotonic uptime ms */
    uint8_t  date_set;        /* SYST:DATE or EPOCH called */
    uint8_t  time_set;        /* SYST:TIME or EPOCH called */
    uint8_t  synced;          /* 1 once EPOCH set OR both DATE and TIME set */
    uint64_t base_epoch_ms;   /* UTC epoch ms at last sync */
    uint64_t sync_uptime_ms;  /* uptime_ms at last sync */
} t3_time_state_t;

void t3_time_init(t3_time_state_t *st, uint32_t now_raw_ms);

/* Advance wrap-free 64-bit uptime_ms (call periodically, at least once per 24 days) */
uint64_t t3_time_tick(t3_time_state_t *st, uint32_t now_raw_ms);

/* Alias for wrap-free 64-bit uptime_ms seeded from boot jiffies_msec() (P3-02) */
uint64_t t3_time_uptime_ms(t3_time_state_t *st, uint32_t now_raw_ms);

/* Read current timestamp: UTC epoch_ms if synced==1, else 64-bit uptime_ms */
void t3_time_now(t3_time_state_t *st, uint32_t now_raw_ms,
                 uint64_t *out_ts_ms, uint8_t *out_synced);

/* Parse "<unix_s>" or "<unix_s>.<m|mm|mmm>" -> epoch_ms; returns 0 or -222 */
int t3_time_parse_epoch_str(const char *s, uint64_t *out_epoch_ms);

/* Setters return 0 on success, -222 on out-of-range / invalid calendar date */
int t3_time_set_epoch_ms(t3_time_state_t *st, uint32_t now_raw_ms, uint64_t epoch_ms);
int t3_time_set_date(t3_time_state_t *st, uint32_t now_raw_ms,
                     int32_t year, int32_t mon, int32_t day);
int t3_time_set_hms(t3_time_state_t *st, uint32_t now_raw_ms,
                    int32_t hour, int32_t min, int32_t sec);

/* Getters (if unsynced, DATE returns 2000,1,1 and TIME returns uptime-based HH:MM:SS) */
void t3_time_get_date(t3_time_state_t *st, uint32_t now_raw_ms,
                      int32_t *year, int32_t *mon, int32_t *day);
void t3_time_get_hms(t3_time_state_t *st, uint32_t now_raw_ms,
                     int32_t *hour, int32_t *min, int32_t *sec);

/* Format epoch_ms as "YYYY-MM-DDTHH:MM:SS.mmmZ" */
int t3_time_format_iso(uint64_t epoch_ms, char *buf, size_t cap);

/* Format uint64_t decimal without relying on %llu (JieLi vsnprintf is 32-bit only) */
int t3_time_format_u64(uint64_t val, char *buf, size_t cap);

/* Format elapsed duration ms as "<d>d<hh>h<mm>m<ss>s" (days 0..999, no leading zero) */
int t3_time_format_dhms(uint64_t ms, char *buf, size_t cap);

/* Format accumulated charge/energy for HOME scale-2 row (<= 19 chars combined, no labels):
 *   Ah: 3 decimals up to 99.999Ah, 2 decimals from 100.00Ah up.
 *   Wh: 3 decimals up to 999.999Wh, 2 decimals from 1000.00Wh up. */
int t3_fmt_ah(uint64_t charge_uas, char *buf, size_t cap);
int t3_fmt_wh(uint64_t energy_uws, char *buf, size_t cap);

/* HOME formatters (pure C99, exact width guarantees):
 * - t3_fmt_val5: always exactly 5 chars for MINMAX V/I/P micro-units (3/2/1/0 dec; neg loses 1 dec)
 * - t3_fmt_val6: always exactly 6 chars for HERO V/I/P micro-units (4/3/2/1/0 dec; neg loses 1 dec)
 * - t3_fmt_home_time_baro: session time "HhMMmSS" (left) + pressure ("835HPA"/"--HPA", right), <= 19 chars
 * - t3_fmt_home_bottom: "D+2.38 D-2.35 27.4C" ("--C" on NTC fault), always 19 chars */
int t3_fmt_val5(int64_t micro_val, char *buf, size_t cap);
int t3_fmt_val6(int64_t micro_val, char *buf, size_t cap);
int t3_fmt_home_time_baro(uint64_t session_ms, uint8_t baro_valid, uint32_t pressure_pa,
                          char *tbuf, size_t tcap, char *bbuf, size_t bcap);
int t3_fmt_home_bottom(int32_t dp_uv, int32_t dm_uv, uint8_t temp_valid, int16_t temp_deci_c,
                       char *buf, size_t cap);
void t3_fmt_milli2(char *dst, size_t cap, int32_t m);
void t3_fmt_deci1(char *dst, size_t cap, int32_t d);

#ifdef __cplusplus
}
#endif

#endif /* T3_TIME_H */
