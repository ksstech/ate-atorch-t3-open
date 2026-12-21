/*
 * ATORCH T3 Open Firmware — Monotonic 64-bit Uptime & Wall-Clock Time Sync (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_time.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int is_leap_year(int32_t y)
{
    return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
}

static int days_in_month(int32_t y, int32_t m)
{
    static const int8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year(y)) return 29;
    return mdays[m - 1];
}

/* Howard Hinnant's civil-from-days / days-from-civil algorithms (1970-01-01 = day 0) */
static int64_t days_from_civil(int32_t y, int32_t m, int32_t d)
{
    int64_t yr = (int64_t)y - (m <= 2 ? 1 : 0);
    int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    uint32_t yoe = (uint32_t)(yr - era * 400);
    uint32_t doy = (uint32_t)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    uint32_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097LL + (int64_t)doe - 719468LL;
}

static void civil_from_days(int64_t z, int32_t *y, int32_t *m, int32_t *d)
{
    z += 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    uint32_t doe = (uint32_t)(z - era * 146097LL);
    uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    int64_t yr = (int64_t)yoe + era * 400LL;
    uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    uint32_t mp = (5U * doy + 2U) / 153U;
    uint32_t day = doy - (153U * mp + 2U) / 5U + 1U;
    uint32_t mon = mp + (mp < 10U ? 3U : (uint32_t)-9);
    yr += (mon <= 2U ? 1 : 0);
    if (y) *y = (int32_t)yr;
    if (m) *m = (int32_t)mon;
    if (d) *d = (int32_t)day;
}

void t3_time_init(t3_time_state_t *st, uint32_t now_raw_ms)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->last_raw_ms   = now_raw_ms;
    st->raw_inited    = 1U;
    /* P3-02: seed 64-bit uptime_ms from boot jiffies_msec() so SYST:UPTime? and
     * pre-sync event timestamps share the exact same wrap-free boot-relative base. */
    st->uptime_ms     = (uint64_t)now_raw_ms;
    st->base_epoch_ms = T3_TIME_MIN_EPOCH_MS; /* 2000-01-01T00:00:00Z default calendar base */
}

uint64_t t3_time_uptime_ms(t3_time_state_t *st, uint32_t now_raw_ms)
{
    return t3_time_tick(st, now_raw_ms);
}

uint64_t t3_time_tick(t3_time_state_t *st, uint32_t now_raw_ms)
{
    if (!st) return 0ULL;
    if (!st->raw_inited) {
        st->last_raw_ms = now_raw_ms;
        st->raw_inited  = 1U;
        return st->uptime_ms;
    }
    /* P1-01: signed delta handles 32-bit wrap while ignoring out-of-order older readings */
    int32_t d = (int32_t)(now_raw_ms - st->last_raw_ms);
    if (d <= 0) {
        return st->uptime_ms;
    }
    st->last_raw_ms = now_raw_ms;
    st->uptime_ms += (uint64_t)(uint32_t)d;
    return st->uptime_ms;
}

static uint64_t current_calendar_epoch_ms(t3_time_state_t *st, uint32_t now_raw_ms)
{
    uint64_t up = t3_time_tick(st, now_raw_ms);
    uint64_t elapsed = (up >= st->sync_uptime_ms) ? (up - st->sync_uptime_ms) : 0ULL;
    return st->base_epoch_ms + elapsed;
}

void t3_time_now(t3_time_state_t *st, uint32_t now_raw_ms,
                 uint64_t *out_ts_ms, uint8_t *out_synced)
{
    if (!st) {
        if (out_ts_ms) *out_ts_ms = 0ULL;
        if (out_synced) *out_synced = 0U;
        return;
    }
    uint64_t up = t3_time_tick(st, now_raw_ms);
    if (st->synced) {
        uint64_t elapsed = (up >= st->sync_uptime_ms) ? (up - st->sync_uptime_ms) : 0ULL;
        if (out_ts_ms)  *out_ts_ms  = st->base_epoch_ms + elapsed;
        if (out_synced) *out_synced = 1U;
    } else {
        if (out_ts_ms)  *out_ts_ms  = up;
        if (out_synced) *out_synced = 0U;
    }
}

int t3_time_parse_epoch_str(const char *s, uint64_t *out_epoch_ms)
{
    if (!s || !out_epoch_ms) return -222;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\0' || !isdigit((unsigned char)*s)) return -222;

    uint64_t sec = 0ULL;
    int digits = 0;
    while (isdigit((unsigned char)*s)) {
        if (digits >= 11) return -222;
        sec = sec * 10ULL + (uint64_t)(*s - '0');
        s++;
        digits++;
    }

    uint64_t ms = 0ULL;
    if (*s == '.') {
        s++;
        int frac_digits = 0;
        uint64_t scale = 100ULL;
        if (!isdigit((unsigned char)*s)) return -222;
        while (isdigit((unsigned char)*s)) {
            if (frac_digits >= 3) return -222; /* max millisecond precision (.mmm) */
            ms += (uint64_t)(*s - '0') * scale;
            scale /= 10ULL;
            frac_digits++;
            s++;
        }
    }

    while (*s == ' ' || *s == '\t') s++;
    if (*s != '\0') return -222;

    uint64_t total_ms = sec * 1000ULL + ms;
    if (total_ms < T3_TIME_MIN_EPOCH_MS || total_ms > T3_TIME_MAX_EPOCH_MS) {
        return -222;
    }
    *out_epoch_ms = total_ms;
    return 0;
}

int t3_time_set_epoch_ms(t3_time_state_t *st, uint32_t now_raw_ms, uint64_t epoch_ms)
{
    if (!st) return -200;
    if (epoch_ms < T3_TIME_MIN_EPOCH_MS || epoch_ms > T3_TIME_MAX_EPOCH_MS) {
        return -222;
    }
    uint64_t up = t3_time_tick(st, now_raw_ms);
    st->base_epoch_ms  = epoch_ms;
    st->sync_uptime_ms = up;
    st->date_set       = 1U;
    st->time_set       = 1U;
    st->synced         = 1U;
    return 0;
}

int t3_time_set_date(t3_time_state_t *st, uint32_t now_raw_ms,
                     int32_t year, int32_t mon, int32_t day)
{
    if (!st) return -200;
    if (year < 2000 || year > 2099) return -222;
    int maxd = days_in_month(year, mon);
    if (maxd == 0 || day < 1 || day > maxd) return -222;

    uint64_t cur = current_calendar_epoch_ms(st, now_raw_ms);
    uint64_t tod_ms = cur % 86400000ULL;
    int64_t days = days_from_civil(year, mon, day);
    uint64_t new_epoch_ms = (uint64_t)days * 86400000ULL + tod_ms;

    st->base_epoch_ms  = new_epoch_ms;
    st->sync_uptime_ms = st->uptime_ms;
    st->date_set       = 1U;
    if (st->date_set && st->time_set) {
        st->synced = 1U;
    }
    return 0;
}

int t3_time_set_hms(t3_time_state_t *st, uint32_t now_raw_ms,
                    int32_t hour, int32_t min, int32_t sec)
{
    if (!st) return -200;
    if (hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 59) {
        return -222;
    }

    uint64_t cur = current_calendar_epoch_ms(st, now_raw_ms);
    uint64_t day_base_ms = (cur / 86400000ULL) * 86400000ULL;
    uint64_t tod_ms = ((uint64_t)hour * 3600ULL + (uint64_t)min * 60ULL + (uint64_t)sec) * 1000ULL;

    st->base_epoch_ms  = day_base_ms + tod_ms;
    st->sync_uptime_ms = st->uptime_ms;
    st->time_set       = 1U;
    if (st->date_set && st->time_set) {
        st->synced = 1U;
    }
    return 0;
}

void t3_time_get_date(t3_time_state_t *st, uint32_t now_raw_ms,
                      int32_t *year, int32_t *mon, int32_t *day)
{
    if (!st) return;
    uint64_t cur = current_calendar_epoch_ms(st, now_raw_ms);
    int64_t days = (int64_t)(cur / 86400000ULL);
    civil_from_days(days, year, mon, day);
}

void t3_time_get_hms(t3_time_state_t *st, uint32_t now_raw_ms,
                     int32_t *hour, int32_t *min, int32_t *sec)
{
    if (!st) return;
    uint64_t cur = current_calendar_epoch_ms(st, now_raw_ms);
    uint32_t tod_s = (uint32_t)((cur / 1000ULL) % 86400ULL);
    if (hour) *hour = (int32_t)(tod_s / 3600U);
    if (min)  *min  = (int32_t)((tod_s % 3600U) / 60U);
    if (sec)  *sec  = (int32_t)(tod_s % 60U);
}

int t3_time_format_iso(uint64_t epoch_ms, char *buf, size_t cap)
{
    if (!buf || cap < 25U) return -1;
    int32_t y = 0, mo = 0, d = 0;
    int64_t days = (int64_t)(epoch_ms / 86400000ULL);
    uint32_t tod_ms = (uint32_t)(epoch_ms % 86400000ULL);
    uint32_t tod_s  = tod_ms / 1000U;
    uint32_t ms     = tod_ms % 1000U;
    civil_from_days(days, &y, &mo, &d);
    int w = snprintf(buf, cap, "%04d-%02d-%02dT%02u:%02u:%02u.%03uZ",
                     (int)y, (int)mo, (int)d,
                     (unsigned)(tod_s / 3600U),
                     (unsigned)((tod_s % 3600U) / 60U),
                     (unsigned)(tod_s % 60U),
                     (unsigned)ms);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

int t3_time_format_u64(uint64_t val, char *buf, size_t cap)
{
    if (!buf || cap < 2U) return -1;
    char rev[24];
    size_t n = 0;
    do {
        rev[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    } while (val != 0ULL && n < sizeof(rev));
    if (n + 1U > cap) return -1;
    for (size_t i = 0; i < n; i++) {
        buf[i] = rev[n - 1U - i];
    }
    buf[n] = '\0';
    return (int)n;
}

int t3_time_format_dhms(uint64_t ms, char *buf, size_t cap)
{
    if (!buf || cap < 14U) return -1;
    uint64_t total_s = ms / 1000ULL;
    uint64_t days = total_s / 86400ULL;
    if (days > 999ULL) {
        days = 999ULL;
        total_s = 999ULL * 86400ULL + 86399ULL;
    }
    uint32_t rem = (uint32_t)(total_s % 86400ULL);
    int w = snprintf(buf, cap, "%ud%02uh%02um%02us",
                     (unsigned)days,
                     (unsigned)(rem / 3600U),
                     (unsigned)((rem % 3600U) / 60U),
                     (unsigned)(rem % 60U));
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

int t3_fmt_ah(uint64_t charge_uas, char *buf, size_t cap)
{
    if (!buf || cap < 10U) return -1;
    uint64_t mah = charge_uas / 3600000ULL;
    int w;
    if (mah <= 99999ULL) {
        w = snprintf(buf, cap, "%u.%03uAh",
                     (unsigned)(mah / 1000ULL), (unsigned)(mah % 1000ULL));
    } else {
        uint64_t cah = mah / 10ULL;
        if (cah > 99999ULL) cah = 99999ULL;
        w = snprintf(buf, cap, "%u.%02uAh",
                     (unsigned)(cah / 100ULL), (unsigned)(cah % 100ULL));
    }
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

int t3_fmt_wh(uint64_t energy_uws, char *buf, size_t cap)
{
    if (!buf || cap < 11U) return -1;
    uint64_t mwh = energy_uws / 3600000ULL;
    int w;
    if (mwh <= 999999ULL) {
        w = snprintf(buf, cap, "%u.%03uWh",
                     (unsigned)(mwh / 1000ULL), (unsigned)(mwh % 1000ULL));
    } else {
        uint64_t cwh = mwh / 10ULL;
        if (cwh > 999999ULL) cwh = 999999ULL;
        w = snprintf(buf, cap, "%u.%02uWh",
                     (unsigned)(cwh / 100ULL), (unsigned)(cwh % 100ULL));
    }
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

static void pad_right5(const char *src, char out[6])
{
    size_t len = strlen(src);
    if (len > 5U) len = 5U;
    size_t pad = 5U - len;
    for (size_t i = 0; i < pad; i++) out[i] = ' ';
    memcpy(out + pad, src, len);
    out[5] = '\0';
}

static void pad_right6(const char *src, char out[7])
{
    size_t len = strlen(src);
    if (len > 6U) len = 6U;
    size_t pad = 6U - len;
    for (size_t i = 0; i < pad; i++) out[i] = ' ';
    memcpy(out + pad, src, len);
    out[6] = '\0';
}

int t3_fmt_val5(int64_t micro_val, char *buf, size_t cap)
{
    if (!buf || cap < 6U) return -1;
    char tmp[12];
    if (micro_val < 0) {
        uint64_t a = (uint64_t)(-(micro_val + 1)) + 1ULL;
        uint64_t r2 = (a + 5000ULL) / 10000ULL;
        if (r2 == 0ULL) {
            memcpy(buf, "0.000", 6U);
            return 5;
        }
        if (r2 < 1000ULL) {
            snprintf(buf, cap, "-%u.%02u", (unsigned)(r2 / 100ULL), (unsigned)(r2 % 100ULL));
            return 5;
        }
        uint64_t r1 = (a + 50000ULL) / 100000ULL;
        if (r1 < 1000ULL) {
            snprintf(buf, cap, "-%u.%u", (unsigned)(r1 / 10ULL), (unsigned)(r1 % 10ULL));
            return 5;
        }
        uint64_t r0 = (a + 500000ULL) / 1000000ULL;
        if (r0 > 9999ULL) r0 = 9999ULL;
        snprintf(tmp, sizeof(tmp), "-%u", (unsigned)r0);
        pad_right5(tmp, buf);
        return 5;
    }

    uint64_t a = (uint64_t)micro_val;
    uint64_t r3 = (a + 500ULL) / 1000ULL;
    if (r3 < 10000ULL) {
        snprintf(buf, cap, "%u.%03u", (unsigned)(r3 / 1000ULL), (unsigned)(r3 % 1000ULL));
        return 5;
    }
    uint64_t r2 = (a + 5000ULL) / 10000ULL;
    if (r2 < 10000ULL) {
        snprintf(buf, cap, "%u.%02u", (unsigned)(r2 / 100ULL), (unsigned)(r2 % 100ULL));
        return 5;
    }
    uint64_t r1 = (a + 50000ULL) / 100000ULL;
    if (r1 < 10000ULL) {
        snprintf(buf, cap, "%u.%u", (unsigned)(r1 / 10ULL), (unsigned)(r1 % 10ULL));
        return 5;
    }
    uint64_t r0 = (a + 500000ULL) / 1000000ULL;
    if (r0 > 99999ULL) r0 = 99999ULL;
    snprintf(tmp, sizeof(tmp), "%u", (unsigned)r0);
    pad_right5(tmp, buf);
    return 5;
}

int t3_fmt_val6(int64_t micro_val, char *buf, size_t cap)
{
    if (!buf || cap < 7U) return -1;
    char tmp[14];
    if (micro_val < 0) {
        uint64_t a = (uint64_t)(-(micro_val + 1)) + 1ULL;
        uint64_t r3 = (a + 500ULL) / 1000ULL;
        if (r3 == 0ULL) {
            memcpy(buf, "0.0000", 7U);
            return 6;
        }
        if (r3 < 10000ULL) {
            snprintf(buf, cap, "-%u.%03u", (unsigned)(r3 / 1000ULL), (unsigned)(r3 % 1000ULL));
            return 6;
        }
        uint64_t r2 = (a + 5000ULL) / 10000ULL;
        if (r2 < 10000ULL) {
            snprintf(buf, cap, "-%u.%02u", (unsigned)(r2 / 100ULL), (unsigned)(r2 % 100ULL));
            return 6;
        }
        uint64_t r1 = (a + 50000ULL) / 100000ULL;
        if (r1 < 10000ULL) {
            snprintf(buf, cap, "-%u.%u", (unsigned)(r1 / 10ULL), (unsigned)(r1 % 10ULL));
            return 6;
        }
        uint64_t r0 = (a + 500000ULL) / 1000000ULL;
        if (r0 > 99999ULL) r0 = 99999ULL;
        snprintf(tmp, sizeof(tmp), "-%u", (unsigned)r0);
        pad_right6(tmp, buf);
        return 6;
    }

    uint64_t a = (uint64_t)micro_val;
    uint64_t r4 = (a + 50ULL) / 100ULL;
    if (r4 < 100000ULL) {
        snprintf(buf, cap, "%u.%04u", (unsigned)(r4 / 10000ULL), (unsigned)(r4 % 10000ULL));
        return 6;
    }
    uint64_t r3 = (a + 500ULL) / 1000ULL;
    if (r3 < 100000ULL) {
        snprintf(buf, cap, "%u.%03u", (unsigned)(r3 / 1000ULL), (unsigned)(r3 % 1000ULL));
        return 6;
    }
    uint64_t r2 = (a + 5000ULL) / 10000ULL;
    if (r2 < 100000ULL) {
        snprintf(buf, cap, "%u.%02u", (unsigned)(r2 / 100ULL), (unsigned)(r2 % 100ULL));
        return 6;
    }
    uint64_t r1 = (a + 50000ULL) / 100000ULL;
    if (r1 < 100000ULL) {
        snprintf(buf, cap, "%u.%u", (unsigned)(r1 / 10ULL), (unsigned)(r1 % 10ULL));
        return 6;
    }
    uint64_t r0 = (a + 500000ULL) / 1000000ULL;
    if (r0 > 999999ULL) r0 = 999999ULL;
    snprintf(tmp, sizeof(tmp), "%u", (unsigned)r0);
    pad_right6(tmp, buf);
    return 6;
}

int t3_fmt_home_time_baro(uint64_t session_ms, uint8_t baro_valid, uint32_t pressure_pa,
                          char *tbuf, size_t tcap, char *bbuf, size_t bcap)
{
    if (!tbuf || tcap < 12U || !bbuf || bcap < 8U) return -1;
    uint64_t total_s = session_ms / 1000ULL;
    if (total_s > 99999ULL * 3600ULL + 3599ULL) {
        total_s = 99999ULL * 3600ULL + 3599ULL;
    }
    uint64_t hrs = total_s / 3600ULL;
    snprintf(tbuf, tcap, "%uh%02um%02u",
             (unsigned)hrs,
             (unsigned)((total_s % 3600ULL) / 60ULL),
             (unsigned)(total_s % 60ULL));

    if (!baro_valid || pressure_pa == 0U) {
        snprintf(bbuf, bcap, "--HPA");
    } else {
        uint32_t hpa = (pressure_pa + 50U) / 100U;
        if (hpa > 9999U) hpa = 9999U;
        snprintf(bbuf, bcap, "%uHPA", (unsigned)hpa);
    }
    return (int)(strlen(tbuf) + 1U + strlen(bbuf));
}

static void fmt_usb_d(const char *pfx, int32_t uv, char out[8])
{
    int32_t mv = (uv > 0) ? (uv / 1000) : 0;
    uint32_t cv = (uint32_t)((mv + 5) / 10);
    if (cv < 1000U) {
        snprintf(out, 8U, "%s%u.%02u", pfx, (unsigned)(cv / 100U), (unsigned)(cv % 100U));
    } else {
        uint32_t dv = (uint32_t)((mv + 50) / 100);
        if (dv > 999U) dv = 999U;
        snprintf(out, 8U, "%s%u.%u", pfx, (unsigned)(dv / 10U), (unsigned)(dv % 10U));
    }
}

int t3_fmt_home_bottom(int32_t dp_uv, int32_t dm_uv, uint8_t temp_valid, int16_t temp_deci_c,
                       char *buf, size_t cap)
{
    if (!buf || cap < 20U) return -1;
    char dp[8], dm[8], ttmp[10], tpad[6];
    fmt_usb_d("D+", dp_uv, dp);
    fmt_usb_d("D-", dm_uv, dm);
    if (!temp_valid) {
        pad_right5("--C", tpad);
    } else if (temp_deci_c <= -100 || temp_deci_c >= 1000) {
        int tc = (temp_deci_c >= 0) ? ((temp_deci_c + 5) / 10) : ((temp_deci_c - 5) / 10);
        if (tc < -99) tc = -99;
        if (tc > 999) tc = 999;
        snprintf(ttmp, sizeof(ttmp), "%dC", tc);
        pad_right5(ttmp, tpad);
    } else {
        int ta = (temp_deci_c < 0) ? -temp_deci_c : temp_deci_c;
        snprintf(ttmp, sizeof(ttmp), "%s%d.%dC",
                 (temp_deci_c < 0) ? "-" : "", ta / 10, ta % 10);
        pad_right5(ttmp, tpad);
    }
    int w = snprintf(buf, cap, "%s %s %s", dp, dm, tpad);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

/* Format milli-units: 2 decimals < 100 ("5.05"), 1 decimal >= 100 ("100.0"), suppressing "-0.00". */
void t3_fmt_milli2(char *dst, size_t cap, int32_t m)
{
    if (!dst || cap == 0U) return;
    uint32_t a = (m < 0) ? ((uint32_t)(-(m + 1)) + 1U) : (uint32_t)m;
    uint32_t whole = a / 1000U;
    if (whole >= 100U) {
        uint32_t d1 = (a % 1000U) / 100U;
        if (m < 0) snprintf(dst, cap, "-%u.%u", (unsigned)whole, (unsigned)d1);
        else       snprintf(dst, cap, "%u.%u", (unsigned)whole, (unsigned)d1);
    } else {
        uint32_t frac = (a % 1000U) / 10U;
        if (m < 0 && (whole > 0U || frac > 0U)) {
            snprintf(dst, cap, "-%u.%02u", (unsigned)whole, (unsigned)frac);
        } else {
            snprintf(dst, cap, "%u.%02u", (unsigned)whole, (unsigned)frac);
        }
    }
}

/* Format tenths ("28.5", "-0.1", "0.0") using unsigned magnitude extraction (safe at INT32_MIN). */
void t3_fmt_deci1(char *dst, size_t cap, int32_t d)
{
    if (!dst || cap == 0U) return;
    uint32_t a = (d < 0) ? ((uint32_t)(-(d + 1)) + 1U) : (uint32_t)d;
    if (d < 0) {
        snprintf(dst, cap, "-%u.%u", (unsigned)(a / 10U), (unsigned)(a % 10U));
    } else {
        snprintf(dst, cap, "%u.%u", (unsigned)(a / 10U), (unsigned)(a % 10U));
    }
}
