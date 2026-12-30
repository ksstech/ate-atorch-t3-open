/*
 * ATORCH T3 Open Firmware — Measurement Snapshot & Provider Interface
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_MEAS_H
#define T3_MEAS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "t3_i2c_diag.h"
#include "t3_att.h"
#include "t3_nvcal.h"
#include "t3_popup.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_HIST_FAST_LEN 75U   /* 5 Hz x 15 s (serves 5s and 15s windows) */
#define T3_HIST_SLOW_LEN 300U  /* 1 Hz x 300 s (serves 60s and 300s windows) */
#define T3_HIST_LEN      T3_HIST_SLOW_LEN

/* P2 Item 8: History channel mask bits for selective snapshot copy & stats.
 * All channels are continuously recorded in sampler rings so switching pages
 * always has complete gap-free history; the mask avoids copying unused arrays. */
#define T3_HIST_CH_V     (1U << 0)
#define T3_HIST_CH_I     (1U << 1)
#define T3_HIST_CH_P     (1U << 2)
#define T3_HIST_CH_DP    (1U << 3)
#define T3_HIST_CH_DM    (1U << 4)
#define T3_HIST_CH_TEMP  (1U << 5)
#define T3_HIST_CH_VIB   (1U << 6)
#define T3_HIST_CH_MIC   (1U << 7)
#define T3_HIST_CH_ALL   0x00FFU

/* Sentinel stored in history temp_dc[] when NTC thermistor is open/short faulted (0 B .bss). */
#define T3_HIST_TEMP_INVALID ((int16_t)-32768)

typedef struct {
    int32_t  min;
    int32_t  avg;
    int32_t  max;
} t3_stat_i32_t;

typedef struct {
    uint16_t count;                 /* 0..T3_HIST_LEN, oldest at [0], newest at [count-1] */
    uint8_t  temp_stat_valid;       /* 1 if >= 1 valid NTC sample in window, else 0 */
    int32_t  v_mv[T3_HIST_LEN];     /* VBUS mV */
    int32_t  i_ma[T3_HIST_LEN];     /* IBUS mA (signed) */
    int32_t  p_mw[T3_HIST_LEN];     /* Power mW */
    int16_t  dp_mv[T3_HIST_LEN];    /* USB D+ mV */
    int16_t  dm_mv[T3_HIST_LEN];    /* USB D- mV */
    int16_t  temp_dc[T3_HIST_LEN];  /* NTC 0.1 C */
    uint16_t vib_rms[T3_HIST_LEN];  /* P6: SC7A20 HPF RMS mg */
    uint16_t vib_peak[T3_HIST_LEN]; /* P6: SC7A20 HPF peak mg */
    uint16_t mic_db[T3_HIST_LEN];   /* P6: Mic relative level dBrel */
    t3_stat_i32_t v_stat;
    t3_stat_i32_t i_stat;
    t3_stat_i32_t p_stat;
    t3_stat_i32_t dp_stat;
    t3_stat_i32_t dm_stat;
    t3_stat_i32_t temp_stat;
    t3_stat_i32_t vib_peak_stat;
} t3_hist_snapshot_t;

/* Ordered by descending alignment (u64/i64, u32/i32, u16/i16, u8) for minimal padding. */
typedef struct {
    /* 64-bit fields (80 B) */
    int64_t  power_uw;       /* microwatts (vbus * |ibus|) */
    int64_t  power_min_uw;   /* session minimum power (HOME UI; reset with acc) */
    int64_t  power_max_uw;
    uint64_t charge_uas;     /* microamp-seconds -> Ah = charge_uas / 3.6e9 */
    uint64_t energy_uws;     /* microwatt-seconds -> Wh = energy_uws / 3.6e9 */
    uint64_t session_time_ms;/* continuous monotonic ms since boot / last acc reset */
    uint64_t active_time_ms; /* ms with |I| outside dead-band (uint64_t, wrap-free) */
    uint64_t vbus_max_ts_ms; /* timestamp when vbus_max_uv was latched */
    uint64_t ibus_max_ts_ms; /* timestamp when ibus_max_ua was latched */
    uint64_t last_zero_ts_ms;/* timestamp of last SENS:CURR:ZERO completion */

    /* 32-bit fields (76 B) */
    uint32_t seq;            /* monotonic sequence number */
    uint32_t timestamp_ms;   /* monotonic uptime in ms */
    int32_t  vbus_uv;        /* microvolts */
    int32_t  ibus_ua;        /* microamps, signed */
    int32_t  vbus_min_uv;
    int32_t  vbus_max_uv;
    int32_t  ibus_max_ua;    /* absolute max |ibus| (SCPI SENS:PEAK:CURR) */
    int32_t  ibus_min_ua;    /* signed session min current (HOME UI) */
    int32_t  ibus_smax_ua;   /* signed session max current (HOME UI) */
    int32_t  dp_uv;          /* USB D+ microvolts */
    int32_t  dm_uv;          /* USB D- microvolts */
    uint32_t pressure_pa;    /* barometer in Pa (0 if absent) */
    int32_t  altitude_dm;    /* barometer altitude in 0.1 m */
    uint32_t sea_level_pa;   /* QNH sea-level reference in Pa */
    uint32_t ripple_vpp_uv;  /* ripple peak-to-peak uV */
    uint32_t ripple_freq_hz; /* estimated ripple frequency Hz (zero-crossing) */
    uint32_t heap_total_b;   /* P2 heap diagnostics (1 Hz sampled) */
    uint32_t heap_free_b;
    uint32_t heap_min_free_sampled;

    /* 16-bit fields (16 B) */
    uint16_t ina_avg_count;  /* active INA226 AVG setting (1,4,16,64,128) */
    int16_t  temp_deci_c;    /* NTC temperature in 0.1 C */
    int16_t  baro_temp_cc;   /* barometer temp in 0.01 C */
    int16_t  accel_x;
    int16_t  accel_y;
    int16_t  accel_z;
    uint16_t auto_rot_deg;   /* 0, 90, 180, 270 */
    uint16_t max_loop_ms;    /* worst-case sampler iteration time in ms (R1-12) */

    /* 8-bit flags (8 B) */
    uint8_t  ina_valid;      /* 1 if INA226 online & last read valid */
    uint8_t  temp_valid;     /* 1 if NTC thermistor reading valid (0 on open/short fault) */
    uint8_t  baro_valid;     /* 1 if ENS220/BMP280 online & valid */
    uint8_t  ripple_valid;   /* 1 if ripple capture valid */
    uint8_t  baro_is_ens220; /* 1=ENS220, 0=BMP280 */
    uint8_t  accel_valid;    /* 1 if SC7A20 online & valid */
    uint8_t  vbus_max_synced;
    uint8_t  ibus_max_synced;
    uint8_t  last_zero_synced;
    uint8_t  minmax_valid;   /* 1 once >= 1 INA sample recorded since boot/acc reset */
    uint8_t  i_dir;          /* T3_I_DIR_*: how far the sign of ibus_ua can be trusted */
} t3_meas_snapshot_t;

/* Pure-C session min/max tracker for HOME V/I/P rows (shared by sampler & host tests).
 * Does NOT alter SCPI absolute ibus_max_ua or power_max_uw semantics. */
static inline void t3_meas_minmax_reset(t3_meas_snapshot_t *snap)
{
    if (!snap) return;
    snap->minmax_valid = 0U;
    snap->ibus_min_ua  = 0x7FFFFFFF;
    snap->ibus_smax_ua = (-0x7FFFFFFF - 1);
    snap->power_min_uw = 0x7FFFFFFFFFFFFFFFLL;
}

static inline void t3_meas_minmax_sample(t3_meas_snapshot_t *snap,
                                         int32_t v_uv, int32_t i_ua, int64_t p_uw)
{
    if (!snap) return;
    if (!snap->minmax_valid) {
        snap->vbus_min_uv  = v_uv;
        snap->vbus_max_uv  = v_uv;
        snap->ibus_min_ua  = i_ua;
        snap->ibus_smax_ua = i_ua;
        snap->power_min_uw = p_uw;
        snap->power_max_uw = p_uw;
        snap->minmax_valid = 1U;
    } else {
        if (v_uv < snap->vbus_min_uv)  snap->vbus_min_uv  = v_uv;
        if (v_uv > snap->vbus_max_uv)  snap->vbus_max_uv  = v_uv;
        if (i_ua < snap->ibus_min_ua)  snap->ibus_min_ua  = i_ua;
        if (i_ua > snap->ibus_smax_ua) snap->ibus_smax_ua = i_ua;
        if (p_uw < snap->power_min_uw) snap->power_min_uw = p_uw;
        if (p_uw > snap->power_max_uw) snap->power_max_uw = p_uw;
    }
}

/* Board type, told apart by the barometer. */
#define T3_BOARD_UNKNOWN 0U /* no barometer confirmed: absent, or the probe failed */
#define T3_BOARD_BMP280  1U
#define T3_BOARD_ENS220  2U

/* One detection attempt. BMP280 needs its ID. ENS220 only has to answer, so its answer counts only
 * if the BMP280 address stays silent: a bus with SDA stuck low answers at every address. */
static inline uint8_t t3_board_identify(void *ctx,
                                        int (*bmp280_id_ok)(void *ctx),
                                        int (*bmp280_answers)(void *ctx),
                                        int (*ens220_answers)(void *ctx))
{
    int bmp_ans = bmp280_answers(ctx);
    if (bmp_ans && bmp280_id_ok(ctx)) return T3_BOARD_BMP280;
    if (ens220_answers(ctx) && !bmp_ans) return T3_BOARD_ENS220;
    return T3_BOARD_UNKNOWN;
}

/* Shunt side of the detected board. Stock V2.0.3/V2.0.4 firmware tells the two board types apart
 * the same way: BMP280 boards read Bottom -> Top as negative, ENS220 boards as positive. An
 * unknown board falls back to normal, and t3_board_guard_step() asks for a warning. */
static inline uint8_t t3_meas_i_reverse_auto(uint8_t board)
{
    return (board == T3_BOARD_BMP280) ? 1U : 0U;
}

#define T3_BOARD_RETRY_MAX 10U /* sampler retries at 2 Hz, after the attempts at boot */
#define T3_BOARD_UNK_TEXT  "BOARD NOT DETECTED|CURRENT MAY BE REVERSED|CHECK SETTINGS: REVERSE"
#define T3_BOARD_UNK_MS    8000U

typedef enum {
    T3_BOARD_ACT_NONE  = 0,
    T3_BOARD_ACT_RETRY = 1, /* probe the barometer again */
    T3_BOARD_ACT_WARN  = 2  /* AUTO fell back to normal; set guard->warned once shown */
} t3_board_act_t;

typedef struct {
    uint8_t tries;
    uint8_t warned;
} t3_board_guard_t;

/* Call at 2 Hz. After a RETRY probe, count it in g->tries together with its result, so that the
 * direction stays PENDING until the last probe is done. Retries come first, then one warning each time AUTO is in use on an unknown board. */
static inline t3_board_act_t t3_board_guard_step(t3_board_guard_t *g, uint8_t board, uint8_t mode)
{
    if (board != T3_BOARD_UNKNOWN) return T3_BOARD_ACT_NONE;
    if (g->tries < T3_BOARD_RETRY_MAX) return T3_BOARD_ACT_RETRY;
    if (mode != T3_I_REV_AUTO) {
        g->warned = 0U;
        return T3_BOARD_ACT_NONE;
    }
    return g->warned ? T3_BOARD_ACT_NONE : T3_BOARD_ACT_WARN;
}

/* Effective direction (1 = negate) for a T3_I_REV_* mode. */
static inline uint8_t t3_meas_i_reverse_eff(uint8_t mode, uint8_t auto_rev)
{
    if (mode == T3_I_REV_ON)  return 1U;
    if (mode == T3_I_REV_OFF) return 0U;
    return auto_rev ? 1U : 0U;
}

/* Trust in the current sign. PENDING lasts only while retries can still change the direction. */
#define T3_I_DIR_OK       0U
#define T3_I_DIR_PENDING  1U /* AUTO, board not detected yet: the sign may still flip */
#define T3_I_DIR_FALLBACK 2U /* AUTO, board unknown, retries used up: normal direction assumed */

static inline uint8_t t3_meas_i_dir_state(uint8_t board, uint8_t mode, uint8_t tries)
{
    if (mode != T3_I_REV_AUTO || board != T3_BOARD_UNKNOWN) return T3_I_DIR_OK;
    return (tries < T3_BOARD_RETRY_MAX) ? T3_I_DIR_PENDING : T3_I_DIR_FALLBACK;
}

/* Zero-corrected shunt current. The zero offset is kept in the raw sensor domain so it
 * stays valid when the direction is toggled. */
static inline int32_t t3_meas_apply_ibus_ua(int32_t raw_i_ua, int32_t i_zero_ua, uint8_t i_reverse)
{
    int32_t i_ua = raw_i_ua - i_zero_ua;
    return i_reverse ? -i_ua : i_ua;
}

/* A sample computed under one direction and published under another needs its sign flipped. */
static inline int32_t t3_meas_resign_ibus_ua(int32_t i_ua, uint8_t rev_sampled, uint8_t rev_now)
{
    return ((rev_sampled != 0U) != (rev_now != 0U)) ? -i_ua : i_ua;
}

/* Re-express the live and session min/max current after a direction change. */
static inline void t3_meas_flip_current(t3_meas_snapshot_t *snap)
{
    if (!snap) return;
    int32_t old_min    = snap->ibus_min_ua;
    snap->ibus_ua      = -snap->ibus_ua;
    snap->ibus_min_ua  = -snap->ibus_smax_ua;
    snap->ibus_smax_ua = -old_min;
}

static inline void t3_meas_minmax_display(const t3_meas_snapshot_t *snap,
                                          int32_t *vmin, int32_t *vmax,
                                          int32_t *imin, int32_t *imax,
                                          int64_t *pmin, int64_t *pmax)
{
    if (!snap) return;
    if (!snap->minmax_valid) {
        if (vmin) *vmin = snap->vbus_uv;
        if (vmax) *vmax = snap->vbus_uv;
        if (imin) *imin = snap->ibus_ua;
        if (imax) *imax = snap->ibus_ua;
        if (pmin) *pmin = snap->power_uw;
        if (pmax) *pmax = snap->power_uw;
    } else {
        if (vmin) *vmin = snap->vbus_min_uv;
        if (vmax) *vmax = snap->vbus_max_uv;
        if (imin) *imin = snap->ibus_min_ua;
        if (imax) *imax = snap->ibus_smax_ua;
        if (pmin) *pmin = snap->power_min_uw;
        if (pmax) *pmax = snap->power_max_uw;
    }
}

/* P3 / C5: INA226 conversion-time (VBUSCT/VSHCT), averaging, and period-scaled
 * settle/zero window helpers (exact v0.5.1 parity at AVG=4, 1100/1100 us). */
#define T3_INA_AVG_DEF     4U
#define T3_INA_CT_DEF_US   1100U
#define T3_INA_CT_MIN_US   140U
#define T3_INA_CT_MAX_US   8244U

static inline int t3_ina_ct_code(uint16_t ct_us)
{
    switch (ct_us) {
    case 140U:  return 0;
    case 204U:  return 1;
    case 332U:  return 2;
    case 588U:  return 3;
    case 1100U: return 4;
    case 2116U: return 5;
    case 4156U: return 6;
    case 8244U: return 7;
    default:    return -1;
    }
}

static inline int t3_ina_avg_code(uint16_t avg)
{
    switch (avg) {
    case 1U:   return 0;
    case 4U:   return 1;
    case 16U:  return 2;
    case 64U:  return 3;
    case 128U: return 4;
    default:   return -1;
    }
}

static inline uint16_t t3_ina_config_reg(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    int ac  = t3_ina_avg_code(avg);
    int vbc = t3_ina_ct_code(vbus_us);
    int vsc = t3_ina_ct_code(vshunt_us);
    if (ac  < 0) ac  = 1; /* AVG=4 */
    if (vbc < 0) vbc = 4; /* 1100 us */
    if (vsc < 0) vsc = 4; /* 1100 us */
    return (uint16_t)(0x4000U | ((uint16_t)ac << 9) | ((uint16_t)vbc << 6) | ((uint16_t)vsc << 3) | 7U);
}

static inline uint32_t t3_ina_conv_period_us(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    return (uint32_t)avg * ((uint32_t)vbus_us + (uint32_t)vshunt_us);
}

static inline uint32_t t3_ina_conv_period_ms(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    uint32_t us = t3_ina_conv_period_us(avg, vbus_us, vshunt_us);
    return (us + 999U) / 1000U;
}

static inline uint32_t t3_ina_settle_ms(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    uint32_t s = 3U * t3_ina_conv_period_ms(avg, vbus_us, vshunt_us);
    return (s < 300U) ? 300U : s;
}

static inline uint32_t t3_ina_zero_ms(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    uint32_t z = 4U * t3_ina_conv_period_ms(avg, vbus_us, vshunt_us);
    if (z < 320U)  z = 320U;
    if (z > 2000U) z = 2000U;
    return z;
}

/* P3 / C3: Sub-10 ms usr_timer pacing (exact 1 ms divisor rates) and coupled
 * conversion-rate compatibility check. */
#define T3_SAMP_RATE_DEF_HZ 100U
#define T3_SAMP_RATE_MIN_HZ 10U
#define T3_SAMP_RATE_MAX_HZ 500U

static inline uint16_t t3_ina_rate_period_ms(uint16_t rate_hz)
{
    switch (rate_hz) {
    case 10U:  return 100U;
    case 20U:  return 50U;
    case 25U:  return 40U;
    case 50U:  return 20U;
    case 100U: return 10U;
    case 125U: return 8U;
    case 200U: return 5U;
    case 250U: return 4U;
    case 333U: return 3U; /* 3 ms realized period (~333.3 Hz) */
    case 500U: return 2U;
    default:   return 0U;
    }
}

static inline uint32_t t3_ina_conv_rate_hz(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    uint32_t per_us = t3_ina_conv_period_us(avg, vbus_us, vshunt_us);
    return (per_us > 0U) ? (1000000U / per_us) : 0U;
}

static inline int t3_ina_check_rate_compat(uint16_t rate_hz, uint16_t avg,
                                           uint16_t vbus_us, uint16_t vshunt_us)
{
    if (t3_ina_rate_period_ms(rate_hz) == 0U) return -222;
    if (rate_hz <= 100U) return 0;
    uint32_t f_conv = t3_ina_conv_rate_hz(avg, vbus_us, vshunt_us);
    if (f_conv > T3_SAMP_RATE_MAX_HZ) f_conv = T3_SAMP_RATE_MAX_HZ;
    return ((uint32_t)rate_hz <= f_conv) ? 0 : -221;
}

/* P3-B1: High-rate sampler yield guard and realised-rate tracker (pure C99, host-testable).
 * Forces an OS tick yield (os_time_dly(1)) when an iteration consumes >= period_us / 2
 * or after T3_SAMP_MAX_NB_STREAK consecutive non-blocking semaphore waits. */
#define T3_SAMP_MAX_NB_STREAK 4U

typedef struct {
    uint32_t win_start_ms;
    uint32_t win_samples;
    uint32_t max_loop_us;
    uint32_t forced_yields;
    uint16_t realised_hz;
    uint8_t  nb_streak;
} t3_samp_pace_t;

static inline void t3_samp_pace_init(t3_samp_pace_t *p, uint32_t now_ms, uint16_t cfg_hz)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->win_start_ms = now_ms;
    p->realised_hz  = cfg_hz;
}

static inline void t3_samp_pace_reset_stats(t3_samp_pace_t *p, uint32_t now_ms, uint16_t cfg_hz)
{
    if (!p) return;
    p->win_start_ms  = now_ms;
    p->win_samples   = 0U;
    p->max_loop_us   = 0U;
    p->forced_yields = 0U;
    p->realised_hz   = cfg_hz;
    p->nb_streak     = 0U;
}

static inline void t3_samp_pace_record_sample(t3_samp_pace_t *p, uint32_t now_ms)
{
    if (!p) return;
    p->win_samples++;
    uint32_t el = (uint32_t)(now_ms - p->win_start_ms);
    if (el >= 1000U) {
        p->realised_hz  = (uint16_t)((p->win_samples * 1000U + el / 2U) / el);
        p->win_samples  = 0U;
        p->win_start_ms = now_ms;
    }
}

static inline int t3_samp_pace_should_yield(t3_samp_pace_t *p, uint32_t loop_us,
                                            uint32_t period_us, uint8_t prev_nonblock)
{
    if (!p) return 0;
    if (loop_us > p->max_loop_us && loop_us < 60000000U) {
        p->max_loop_us = loop_us;
    }
    if (prev_nonblock) {
        if (p->nb_streak < 255U) p->nb_streak++;
    } else {
        p->nb_streak = 0U;
    }
    if ((period_us > 0U && loop_us >= (period_us / 2U)) ||
        p->nb_streak >= T3_SAMP_MAX_NB_STREAK) {
        p->nb_streak = 0U;
        p->forced_yields++;
        return 1;
    }
    return 0;
}

/* H1 / C5: INA226 min/max settle window after boot and INA config changes (AVG / CTIMe).
 * Suppresses min/max updates until BOTH >= 3 valid polls AND >= dur_ms (max(300, 3*conv_ms))
 * have elapsed. Accumulators and NOW readings are unaffected. */
typedef struct {
    uint32_t start_ms;
    uint32_t dur_ms;
    uint8_t  valid_cnt;
    uint8_t  active;
} t3_minmax_settle_t;

static inline void t3_minmax_settle_arm_ms(t3_minmax_settle_t *st, uint32_t now_ms, uint32_t dur_ms)
{
    if (!st) return;
    st->start_ms  = now_ms;
    st->dur_ms    = (dur_ms < 300U) ? 300U : dur_ms;
    st->valid_cnt = 0U;
    st->active    = 1U;
}

static inline void t3_minmax_settle_arm(t3_minmax_settle_t *st, uint32_t now_ms)
{
    t3_minmax_settle_arm_ms(st, now_ms, 300U);
}

static inline int t3_minmax_settle_step(t3_minmax_settle_t *st, uint32_t now_ms)
{
    if (!st || !st->active) return 1;
    if (st->valid_cnt < 255U) st->valid_cnt++;
    uint32_t elapsed = (uint32_t)(now_ms - st->start_ms);
    uint32_t target  = (st->dur_ms < 300U) ? 300U : st->dur_ms;
    if (st->valid_cnt >= 3U && elapsed >= target) {
        st->active = 0U;
        return 1;
    }
    return 0;
}

/* P3 / C5 / M4: Time-based non-blocking current-zero average
 * (scaled to clamp(max(320, 4*conv_ms), 320, 2000)).
 * Each sample represents one step_ms interval so default 100 Hz (10 ms) / 320 ms
 * completes on exactly 32 samples (exact v0.5.1 parity). */
typedef struct {
    uint32_t start_ms;
    uint32_t dur_ms;
    int64_t  sum;
    uint32_t count;
    uint16_t step_ms;
    uint8_t  active;
} t3_curr_zero_t;

static inline void t3_curr_zero_init(t3_curr_zero_t *z)
{
    if (!z) return;
    memset(z, 0, sizeof(*z));
}

static inline void t3_curr_zero_arm_ex(t3_curr_zero_t *z, uint32_t now_ms,
                                       uint32_t dur_ms, uint16_t step_ms)
{
    if (!z) return;
    z->start_ms = now_ms;
    z->dur_ms   = (dur_ms < 320U) ? 320U : ((dur_ms > 2000U) ? 2000U : dur_ms);
    z->step_ms  = (step_ms > 0U) ? step_ms : 10U;
    z->sum      = 0;
    z->count    = 0U;
    z->active   = 1U;
}

static inline void t3_curr_zero_arm(t3_curr_zero_t *z, uint32_t now_ms, uint32_t dur_ms)
{
    t3_curr_zero_arm_ex(z, now_ms, dur_ms, 10U);
}

static inline int t3_curr_zero_step(t3_curr_zero_t *z, int32_t raw_i_ua,
                                    uint32_t now_ms, int32_t *out_zero_ua)
{
    if (!z || !z->active) return 0;
    z->sum += (int64_t)raw_i_ua;
    z->count++;
    uint32_t covered = (uint32_t)(now_ms - z->start_ms) + (uint32_t)z->step_ms;
    if (z->count >= 1U && covered >= z->dur_ms) {
        int64_t half = (z->sum >= 0) ? (int64_t)(z->count / 2U) : -(int64_t)(z->count / 2U);
        if (out_zero_ua) {
            *out_zero_ua = (int32_t)((z->sum + half) / (int64_t)z->count);
        }
        z->active = 0U;
        return 1;
    }
    return 0;
}

/* Bounded cross-task request/busy handoff wait (pure C99, host-testable).
 * Enforces an explicit upper bound on BOTH the request-pickup phase (req_ticks)
 * and the in-flight busy-drain phase (busy_ticks) so callers can never hang. */
typedef enum {
    T3_HANDOFF_OK             =  0, /* completed cleanly within req_ticks */
    T3_HANDOFF_DRAINED        =  1, /* started before timeout; busy finished within busy_ticks */
    T3_HANDOFF_CANCELLED      =  2, /* never started within req_ticks; cancelled while slot idle */
    T3_HANDOFF_CANCELLED_BUSY =  3, /* never started within req_ticks; older op still busy */
    T3_HANDOFF_BUSY_TIMEOUT   = -1  /* still busy after req_ticks + busy_ticks (bounded exit) */
} t3_handoff_status_t;

typedef struct {
    int  (*is_done)(void *ctx);           /* locked: 1 if !pending && !busy */
    int  (*cancel_if_pending)(void *ctx); /* locked: clears pending; 1=busy, 0=done, -1=cancelled, -2=cancelled_busy */
    int  (*is_busy)(void *ctx);           /* locked: 1 if busy */
    void (*delay_tick)(void *ctx);        /* unlocked: wait 1 OS tick (10 ms) */
} t3_handoff_ops_t;

static inline t3_handoff_status_t t3_handoff_wait(
    const t3_handoff_ops_t *ops, void *ctx,
    uint16_t req_ticks, uint16_t busy_ticks)
{
    if (!ops || !ops->is_done || !ops->cancel_if_pending ||
        !ops->is_busy || !ops->delay_tick) {
        return T3_HANDOFF_BUSY_TIMEOUT;
    }
    for (uint16_t i = 0U; i < req_ticks; i++) {
        if (ops->is_done(ctx)) return T3_HANDOFF_OK;
        ops->delay_tick(ctx);
    }
    if (ops->is_done(ctx)) return T3_HANDOFF_OK;
    int c = ops->cancel_if_pending(ctx);
    if (c == -2) return T3_HANDOFF_CANCELLED_BUSY;
    if (c < 0)   return T3_HANDOFF_CANCELLED;
    if (c == 0)  return T3_HANDOFF_OK;
    for (uint16_t i = 0U; i < busy_ticks; i++) {
        ops->delay_tick(ctx);
        if (!ops->is_busy(ctx)) return T3_HANDOFF_DRAINED;
    }
    return T3_HANDOFF_BUSY_TIMEOUT;
}

/* Pure-C99 handoff slot state machine (shared by t3_sampler.c & host unit tests, M-1/M-2/M-3).
 * All slot mutations must be called under the owner's lock (s_snap_mutex in firmware). */
typedef struct {
    volatile uint8_t pending;   /* 1 = request waiting for sampler_task */
    volatile uint8_t busy;      /* 1 = sampler_task currently executing hardware op */
    volatile uint8_t timed_out; /* 1 = caller hit BUSY_TIMEOUT; log late completion in sampler_task */
    volatile uint8_t src;       /* T3_CFG_SRC_SCPI (0) or T3_CFG_SRC_UI (1) */
    volatile int32_t val;       /* requested value while pending == 1 */
} t3_handoff_slot_t;

static inline void t3_handoff_slot_submit(t3_handoff_slot_t *h, int32_t val, uint8_t src)
{
    h->val     = val;
    h->src     = src;
    h->pending = 1U;
}

static inline int t3_handoff_slot_is_done(const t3_handoff_slot_t *h)
{
    return (h->pending == 0U && h->busy == 0U) ? 1 : 0;
}

static inline int t3_handoff_slot_cancel_if_pending(t3_handoff_slot_t *h)
{
    if (h->pending != 0U) {
        h->pending = 0U; /* cancel unstarted request atomically under lock */
        /* F1: never drain an older op's busy flag when our request never ran */
        return (h->busy != 0U) ? -2 : -1;
    }
    return (h->busy != 0U) ? 1 : 0;
}

/* M-1: Re-check busy under lock after BUSY_TIMEOUT. If the op finished in the race window
 * between t3_handoff_wait()'s unlocked is_busy() check and re-locking, promote to DRAINED
 * so the caller executes normal readback and CFG_* audit instead of dropping the audit. */
static inline t3_handoff_status_t t3_handoff_slot_finalize_timeout(t3_handoff_slot_t *h,
                                                                   t3_handoff_status_t st)
{
    if (st == T3_HANDOFF_BUSY_TIMEOUT) {
        if (h->busy != 0U) {
            h->timed_out = 1U;
        } else {
            st = T3_HANDOFF_DRAINED;
        }
    }
    return st;
}

/* Sampler-task pickup under lock: returns 1 if picked up (outputs val/src), 0 if idle/busy. */
static inline int t3_handoff_slot_pickup(t3_handoff_slot_t *h, int32_t *out_val, uint8_t *out_src)
{
    if (!h->pending || h->busy) return 0;
    if (out_val) *out_val = h->val;
    if (out_src) *out_src = h->src;
    h->pending   = 0U;
    h->busy      = 1U;
    h->timed_out = 0U;
    return 1;
}

/* Pure-C99 late-completion audit action when sampler_task finishes a handoff op.
 * Returns: 0 = normal (caller handles audit), 1 = late apply (log CFG_* with src|0x80),
 *         -1 = late hardware failure (log *_HW_ERR with v2=-5). */
static inline int t3_handoff_complete_action(uint8_t was_timed_out, int hw_ok)
{
    if (!was_timed_out) return 0;
    return hw_ok ? 1 : -1;
}

/* Sampler-task completion under lock: clears busy & timed_out and returns complete_action. */
static inline int t3_handoff_slot_complete(t3_handoff_slot_t *h, int hw_ok)
{
    uint8_t was_tmo = h->timed_out;
    h->timed_out = 0U;
    h->busy      = 0U;
    return t3_handoff_complete_action(was_tmo, hw_ok);
}

/* M-2: Pure-C99 caller finish evaluator (shared by sampler_handoff_finish & host tests).
 * On CANCELLED, if actual_sw == want && actual_hw == want, returns 0 (normal CFG_* audit);
 * otherwise returns -240 with distinct *out_err_v2 = -6 (pickup timeout, distinct from
 * MIC_HW_ERR -2 rate-restart failure). */
static inline int t3_handoff_eval_finish(t3_handoff_status_t st,
                                         int32_t want, int32_t actual_sw, int32_t actual_hw,
                                         int32_t *out_err_v2)
{
    if (st == T3_HANDOFF_BUSY_TIMEOUT) {
        if (out_err_v2) *out_err_v2 = -3;
        return -240;
    }
    if (st == T3_HANDOFF_CANCELLED_BUSY) {
        if (out_err_v2) *out_err_v2 = -4;
        return -240;
    }
    if (st == T3_HANDOFF_CANCELLED) {
        if (actual_sw == want && actual_hw == want) {
            return 0;
        }
        if (out_err_v2) *out_err_v2 = -6;
        return -240;
    }
    if (actual_sw != want || actual_hw != want) {
        if (out_err_v2) *out_err_v2 = actual_hw;
        return -240;
    }
    return 0;
}

/* P3 / D8: Read-only OEM FlashDB KV00 calibration record (key "550c00000001", 48 B value).
 * Verified against stock V2.0.4 disassembly (0x0c008848..0x0c0089d8):
 *   +0 (rec+32): v_gain     (0.85..1.15)
 *   +4 (rec+36): i_gain     (0.85..1.15)
 *   +8 (rec+40): v_offset_v (V, -0.10..+0.10 V; added to VBUS)
 *  +12 (rec+44): i_zero_a   (A, -0.05..+0.05 A; stock unsigned magnitude offset, not applied to signed IBUS) */
typedef struct {
    float v_gain;
    float i_gain;
    float v_offset_v;
    float i_zero_a;
} t3_oem_cal_t;

static inline uint32_t t3_fdb_crc32_ieee(const uint8_t *buf, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; i++) {
        crc ^= (uint32_t)buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

static inline float t3_read_f32_le(const uint8_t *p)
{
    uint32_t w = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                 ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f = 0.0f;
    memcpy(&f, &w, sizeof(f));
    return f;
}

static inline int t3_oem_cal_parse_kv00(const uint8_t *buf, size_t len, size_t kv_pos,
                                        t3_oem_cal_t *out)
{
    static const uint8_t key_cal[12] = {'5','5','0','c','0','0','0','0','0','0','0','1'};
    if (!buf || !out || kv_pos < 4U || kv_pos + 80U > len) {
        return -1;
    }
    if (buf[kv_pos] != 'K' || buf[kv_pos + 1U] != 'V' ||
        buf[kv_pos + 2U] != '0' || buf[kv_pos + 3U] != '0') {
        return -1;
    }
    /* FlashDB status_table precedes KV00 magic:
     *   0x3F = FDB_KV_WRITE (active record),
     *   0x1F = FDB_KV_PRE_DELETE (superseded during GC; reject),
     *   0x0F = FDB_KV_DELETED (reject). */
    if (buf[kv_pos - 4U] != 0x3FU) {
        return -1;
    }
    if (buf[kv_pos + 12U] != (uint8_t)sizeof(key_cal)) {
        return -1;
    }
    if (memcmp(&buf[kv_pos + 20U], key_cal, sizeof(key_cal)) != 0) {
        return -1;
    }
    uint32_t val_len = (uint32_t)buf[kv_pos + 16U] | ((uint32_t)buf[kv_pos + 17U] << 8) |
                       ((uint32_t)buf[kv_pos + 18U] << 16) | ((uint32_t)buf[kv_pos + 19U] << 24);
    if (val_len != 48U) {
        return -1;
    }
    uint32_t stored_crc = (uint32_t)buf[kv_pos + 8U] | ((uint32_t)buf[kv_pos + 9U] << 8) |
                          ((uint32_t)buf[kv_pos + 10U] << 16) | ((uint32_t)buf[kv_pos + 11U] << 24);
    /* FlashDB crc32 covers name_len(1)+pad(3)+value_len(4)+name(12)+value(48) = 68 B */
    if (t3_fdb_crc32_ieee(&buf[kv_pos + 12U], 68U) != stored_crc) {
        return -1;
    }
    float vg   = t3_read_f32_le(&buf[kv_pos + 32U]);
    float ig   = t3_read_f32_le(&buf[kv_pos + 36U]);
    float voff = t3_read_f32_le(&buf[kv_pos + 40U]);
    float iz   = t3_read_f32_le(&buf[kv_pos + 44U]);
    /* Guard against NaN and out-of-range corruption */
    if (!(vg >= 0.85f && vg <= 1.15f) ||
        !(ig >= 0.85f && ig <= 1.15f) ||
        !(voff >= -0.10f && voff <= 0.10f) ||
        !(iz >= -0.05f && iz <= 0.05f)) {
        return -1;
    }
    out->v_gain     = vg;
    out->i_gain     = ig;
    out->v_offset_v = voff;
    out->i_zero_a   = iz;
    return 0;
}

static inline int32_t t3_meas_apply_vbus_uv(uint16_t raw_bus, float v_uv_per_lsb, int32_t v_offset_uv)
{
    int32_t v_uv = (int32_t)((float)raw_bus * v_uv_per_lsb) + v_offset_uv;
    return (v_uv < 0) ? 0 : v_uv;
}

/* P3 / C4: Hysteretic current dead-band (default 1.00 mA = 1000 uA; 0..10000 uA).
 * At default 1.00 mA (exit >= 1000 uA, enter < 750 uA) with 500 uA/LSB INA226 steps,
 * discrete counts 0/1 LSB (< 750 uA) are zero and >= 2 LSB (>= 1000 uA) pass through,
 * giving exact v0.5.1 parity while suppressing single-LSB edge chatter. */
#define T3_CURR_DEADBAND_DEF_UA  1000U
#define T3_CURR_DEADBAND_MAX_UA  10000U

typedef struct {
    uint16_t deadband_ua;
    uint8_t  in_zero;
} t3_curr_db_t;

static inline void t3_curr_db_init(t3_curr_db_t *db)
{
    if (!db) return;
    db->deadband_ua = T3_CURR_DEADBAND_DEF_UA;
    db->in_zero     = 1U;
}

static inline void t3_curr_db_set(t3_curr_db_t *db, uint16_t deadband_ua)
{
    if (!db) return;
    if (deadband_ua > T3_CURR_DEADBAND_MAX_UA) deadband_ua = T3_CURR_DEADBAND_MAX_UA;
    db->deadband_ua = deadband_ua;
    if (deadband_ua == 0U) {
        db->in_zero = 0U;
    }
}

/* P3-M3: Re-enter zero state after SENS:CURR:ZERO or SENS:ACC:RES (preserving deadband_ua). */
static inline void t3_curr_db_reenter_zero(t3_curr_db_t *db)
{
    if (!db) return;
    db->in_zero = (db->deadband_ua > 0U) ? 1U : 0U;
}

static inline int32_t t3_curr_db_apply(t3_curr_db_t *db, int32_t i_ua)
{
    if (!db || db->deadband_ua == 0U) {
        if (db) db->in_zero = 0U;
        return i_ua;
    }
    uint32_t mag       = (i_ua >= 0) ? (uint32_t)i_ua : (uint32_t)(-(int64_t)i_ua);
    uint32_t exit_thr  = (uint32_t)db->deadband_ua;
    uint32_t enter_thr = (exit_thr * 3U) / 4U;
    if (db->in_zero) {
        if (mag >= exit_thr) {
            db->in_zero = 0U;
            return i_ua;
        }
        return 0;
    }
    if (mag < enter_thr) {
        db->in_zero = 1U;
        return 0;
    }
    return i_ua;
}

/* Compute top-bar current-flow arrow screen direction (0=UP, 90=RIGHT, 180=DOWN, 270=LEFT,
 * or -1 when idle/invalid). Dead-band-gated ibus_ua == 0 aligns idle state to DEADband.
 * +A = Bottom (female, IN) -> Top (male, OUT) = UP (0 deg) at rot_deg = 0.
 * CW display rotation moves physical port vectors CCW on screen: (base + 360 - rot) % 360. */
static inline int t3_meas_curr_arrow_deg(uint8_t ina_valid, int32_t ibus_ua,
                                         uint16_t rot_deg, int8_t *out_fwd)
{
    if (!ina_valid || ibus_ua == 0) {
        if (out_fwd) *out_fwd = 0;
        return -1;
    }
    uint16_t base = (ibus_ua > 0) ? 0U : 180U;
    if (out_fwd) *out_fwd = (ibus_ua > 0) ? 1 : -1;
    uint16_t rot = (uint16_t)(rot_deg % 360U);
    return (int)((base + 360U - rot) % 360U);
}

/* P3 / D7: Gated-absolute Ah/Wh/active_time_ms integrator using measured dt_us
 * with exact microsecond remainder carry (eliminates truncation bias at 10..500 Hz). */
typedef struct {
    uint64_t chg_rem_uaus;
    uint64_t eng_rem_uwus;
    uint32_t time_rem_us;
} t3_acc_integ_t;

static inline void t3_acc_integ_reset(t3_acc_integ_t *a)
{
    if (!a) return;
    a->chg_rem_uaus = 0ULL;
    a->eng_rem_uwus = 0ULL;
    a->time_rem_us  = 0U;
}

static inline void t3_acc_integ_step(t3_acc_integ_t *a, uint8_t in_zero,
                                     int32_t abs_i_ua, int64_t p_uw, uint32_t dt_us,
                                     uint64_t *charge_uas, uint64_t *energy_uws,
                                     uint64_t *active_time_ms)
{
    if (!a || in_zero || abs_i_ua <= 0 || dt_us == 0U) {
        return;
    }
    uint64_t c_num = a->chg_rem_uaus + (uint64_t)(uint32_t)abs_i_ua * (uint64_t)dt_us;
    if (charge_uas) *charge_uas += c_num / 1000000ULL;
    a->chg_rem_uaus = c_num % 1000000ULL;

    if (p_uw > 0) {
        uint64_t e_num = a->eng_rem_uwus + (uint64_t)p_uw * (uint64_t)dt_us;
        if (energy_uws) *energy_uws += e_num / 1000000ULL;
        a->eng_rem_uwus = e_num % 1000000ULL;
    }

    uint32_t t_num = a->time_rem_us + dt_us;
    if (active_time_ms) *active_time_ms += (uint64_t)(t_num / 1000U);
    a->time_rem_us = t_num % 1000U;
}

/* v0.5.3 P1.4: Continuous session timer driven by the same dt_us carry as t3_acc_integ_t,
 * guaranteeing session_time_ms >= active_time_ms at every 10..500 Hz sub-tick snapshot. */
typedef struct {
    uint64_t ms;
    uint32_t rem_us;
} t3_sess_timer_t;

static inline void t3_sess_timer_reset(t3_sess_timer_t *t)
{
    if (!t) return;
    t->ms     = 0ULL;
    t->rem_us = 0U;
}

static inline uint64_t t3_sess_timer_step(t3_sess_timer_t *t, uint32_t dt_us)
{
    if (!t) return 0ULL;
    uint32_t t_num = t->rem_us + dt_us;
    t->ms     += (uint64_t)(t_num / 1000U);
    t->rem_us  = t_num % 1000U;
    return t->ms;
}

/* v0.5.3 P1.2: NTC history 1 Hz decimator & window statistics ignoring T3_HIST_TEMP_INVALID. */
static inline void t3_temp_decim_step(int32_t *acc_t, uint8_t *valid_n, int16_t sample_dc)
{
    if (!acc_t || !valid_n || sample_dc == T3_HIST_TEMP_INVALID) return;
    *acc_t += (int32_t)sample_dc;
    (*valid_n)++;
}

static inline int16_t t3_temp_decim_flush(int32_t *acc_t, uint8_t *valid_n)
{
    if (!acc_t || !valid_n) return T3_HIST_TEMP_INVALID;
    int16_t out = (*valid_n > 0U) ? (int16_t)(*acc_t / (int32_t)(*valid_n)) : T3_HIST_TEMP_INVALID;
    *acc_t   = 0;
    *valid_n = 0U;
    return out;
}

static inline void t3_calc_temp_stat_i16(const int16_t *arr, uint16_t n,
                                         t3_stat_i32_t *st, uint8_t *out_valid)
{
    if (!st) return;
    int32_t  mn = 0, mx = 0;
    int64_t  sum = 0;
    uint16_t vn = 0U;
    if (arr) {
        for (uint16_t i = 0U; i < n; i++) {
            if (arr[i] == T3_HIST_TEMP_INVALID) continue;
            int32_t v = (int32_t)arr[i];
            if (vn == 0U) {
                mn = mx = v;
            } else {
                if (v < mn) mn = v;
                if (v > mx) mx = v;
            }
            sum += v;
            vn++;
        }
    }
    if (vn == 0U) {
        st->min = st->avg = st->max = 0;
        if (out_valid) *out_valid = 0U;
    } else {
        st->min = mn;
        st->max = mx;
        st->avg = (int32_t)(sum / (int64_t)vn);
        if (out_valid) *out_valid = 1U;
    }
}

/* v0.5.3 P1.6: 5-sample min/median/max sorter for DIAG:LCD:BENCh? strip timings. */
static inline void t3_stats5_u32(const uint32_t a[5],
                                 uint32_t *out_min, uint32_t *out_med, uint32_t *out_max)
{
    uint32_t s[5] = { a[0], a[1], a[2], a[3], a[4] };
    for (int i = 1; i < 5; i++) {
        uint32_t v = s[i];
        int j = i - 1;
        while (j >= 0 && s[j] > v) {
            s[j + 1] = s[j];
            j--;
        }
        s[j + 1] = v;
    }
    if (out_min) *out_min = s[0];
    if (out_med) *out_med = s[2];
    if (out_max) *out_max = s[4];
}

/* v0.5.3 P1.7 / R2: Microsecond AC ripple Vpp & midpoint-hysteretic period frequency estimator.
 * - Rejects idle GPADC broadband quantization noise (< 40 mVpp -> 0 Hz).
 * - Centers hysteresis on [vmin + vpp/4, vmax - vpp/4] so 5%..95% duty asymmetric buck
 *   spikes always cross both thresholds (unlike mean-centered bands).
 * - Measures Q8 sub-sample interpolated span across full_cycles >= 1 same-polarity edges
 *   (>= 2 half-cycle transitions), rejecting monotonic DC load steps and fractional-window bias. */
#define T3_RIPPLE_MIN_VPP_MV 40U

static inline void t3_ripple_analyze_mv(const uint16_t *samples_mv, uint16_t count,
                                        uint32_t elapsed_us,
                                        uint32_t *vpp_mv, uint32_t *freq_hz)
{
    if (!samples_mv || count < 2U) {
        if (vpp_mv)  *vpp_mv  = 0U;
        if (freq_hz) *freq_hz = 0U;
        return;
    }
    uint16_t vmin = samples_mv[0], vmax = samples_mv[0];
    for (uint16_t i = 1U; i < count; i++) {
        uint16_t v = samples_mv[i];
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
    }
    uint32_t vpp = (uint32_t)(vmax - vmin);
    if (vpp_mv) *vpp_mv = vpp;
    if (!freq_hz) return;
    if (vpp < T3_RIPPLE_MIN_VPP_MV || elapsed_us == 0U) {
        *freq_hz = 0U;
        return;
    }
    uint16_t lo_thr = (uint16_t)((uint32_t)vmin + (vpp / 4U));
    uint16_t hi_thr = (uint16_t)((uint32_t)vmax - (vpp / 4U));
    int8_t   state    = 0;
    int8_t   edge_pol = 0;
    uint32_t first_q8 = 0U, last_q8 = 0U, full_cycles = 0U;
    for (uint16_t i = 0U; i < count; i++) {
        uint16_t v = samples_mv[i];
        if (v <= lo_thr) {
            if (state > 0 && i > 0U) {
                uint16_t v0  = samples_mv[i - 1U];
                uint32_t den = (v0 > v) ? (uint32_t)(v0 - v) : 1U;
                uint32_t num = (v0 > lo_thr) ? ((uint32_t)(v0 - lo_thr) * 256U) : 0U;
                uint32_t x_q8 = ((uint32_t)(i - 1U) * 256U) + (num / den);
                if (edge_pol == 0) {
                    edge_pol = -1;
                    first_q8 = x_q8;
                } else if (edge_pol == -1) {
                    full_cycles++;
                    last_q8 = x_q8;
                }
            }
            state = -1;
        } else if (v >= hi_thr) {
            if (state < 0 && i > 0U) {
                uint16_t v0  = samples_mv[i - 1U];
                uint32_t den = (v > v0) ? (uint32_t)(v - v0) : 1U;
                uint32_t num = (hi_thr > v0) ? ((uint32_t)(hi_thr - v0) * 256U) : 0U;
                uint32_t x_q8 = ((uint32_t)(i - 1U) * 256U) + (num / den);
                if (edge_pol == 0) {
                    edge_pol = 1;
                    first_q8 = x_q8;
                } else if (edge_pol == 1) {
                    full_cycles++;
                    last_q8 = x_q8;
                }
            }
            state = 1;
        }
    }
    if (full_cycles == 0U || last_q8 <= first_q8) {
        *freq_hz = 0U;
        return;
    }
    uint64_t dx_q8 = (uint64_t)(last_q8 - first_q8);
    uint64_t num   = (uint64_t)full_cycles * 1000000ULL * (uint64_t)(count - 1U) * 256ULL;
    uint64_t den   = (uint64_t)elapsed_us * dx_q8;
    *freq_hz = (uint32_t)((num + (den / 2ULL)) / den);
}

typedef struct {
    uint8_t  connected;
    uint16_t mtu;
    uint8_t  notify_en;
} t3_ble_link_info_t;

/* Pure-C sensor register init sequence runner (shared by BSP & host unit tests).
 * Checks every write return code and sets *inited = 1 ONLY when all steps succeed. */
typedef struct {
    uint8_t reg;
    uint8_t val;
    uint8_t delay_ms;
} t3_reg_init_step_t;

static inline int t3_sensor_run_init_seq(const t3_reg_init_step_t *steps,
                                         size_t count,
                                         int (*write_reg)(void *ctx, uint8_t reg, uint8_t val),
                                         void (*delay_fn)(uint8_t ms),
                                         void *ctx,
                                         uint8_t *inited)
{
    if (!steps || !write_reg || !inited) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (write_reg(ctx, steps[i].reg, steps[i].val) != 0) {
            return -1;
        }
        if (steps[i].delay_ms > 0U && delay_fn) {
            delay_fn(steps[i].delay_ms);
        }
    }
    *inited = 1U;
    return 0;
}

typedef struct {
    int  (*get_snapshot)(void *user_ctx, t3_meas_snapshot_t *out);
    int  (*reset_accumulators)(void *user_ctx);
    int  (*zero_current)(void *user_ctx);
    int  (*set_curr_deadband)(void *user_ctx, uint16_t deadband_ua);
    int  (*get_curr_deadband)(void *user_ctx, uint16_t *deadband_ua);
    int  (*set_avg_count)(void *user_ctx, uint16_t avg_count);
    int  (*set_ina_ctime)(void *user_ctx, uint16_t vbus_us, uint16_t vshunt_us);
    int  (*get_ina_ctime)(void *user_ctx, uint16_t *vbus_us, uint16_t *vshunt_us);
    int  (*set_samp_rate)(void *user_ctx, uint16_t rate_hz);
    int  (*get_samp_rate)(void *user_ctx, uint16_t *rate_hz);
    int  (*get_samp_status)(void *user_ctx, char *buf, size_t cap);
    int  (*trigger_ripple)(void *user_ctx);
    int  (*get_ble_info)(void *user_ctx, t3_ble_link_info_t *out);
    int  (*reset_defaults)(void *user_ctx);
    int  (*self_test)(void *user_ctx); /* returns 0 on pass, non-zero on fail */

    /* Optional UI / rotation / altimeter hooks */
    int  (*set_rotation)(void *user_ctx, int16_t deg); /* -1=AUTO, 0/90/180/270 */
    int  (*get_rotation)(void *user_ctx, int16_t *cfg_deg, uint16_t *active_deg);
    int  (*zero_altitude)(void *user_ctx);

    /* P1 wall-clock time sync hooks */
    int  (*time_set_date)(void *user_ctx, int32_t year, int32_t mon, int32_t day);
    int  (*time_get_date)(void *user_ctx, int32_t *year, int32_t *mon, int32_t *day);
    int  (*time_set_hms)(void *user_ctx, int32_t hour, int32_t min, int32_t sec);
    int  (*time_get_hms)(void *user_ctx, int32_t *hour, int32_t *min, int32_t *sec);
    int  (*time_set_epoch_ms)(void *user_ctx, uint64_t epoch_ms);
    int  (*time_get_epoch_ms)(void *user_ctx, uint64_t *epoch_ms, uint8_t *synced);
    int  (*time_get_uptime_ms)(void *user_ctx, uint64_t *uptime_ms);

    /* P3 MPSC event/Syslog ring hooks (shared consumer with 6E400004 notify) */
    int  (*log_pop)(void *user_ctx, char *buf, size_t cap); /* 1=entry, 0=empty, <0=err */
    int  (*log_stats)(void *user_ctx, uint32_t *queued, uint32_t *total_drops);
    int  (*log_clear)(void *user_ctx);

    /* P4 / P6 400 Hz SC7A20 hardware FIFO vibration/rattle monitor hooks */
    int  (*vib_set_state)(void *user_ctx, uint8_t enable);
    int  (*vib_get_state)(void *user_ctx, uint8_t *enabled);
    int  (*vib_set_range)(void *user_ctx, int32_t range_g);
    int  (*vib_get_range)(void *user_ctx, uint8_t *range_g);
    int  (*vib_set_threshold)(void *user_ctx, int32_t thresh_mg);
    int  (*vib_get_threshold)(void *user_ctx, uint16_t *thresh_mg);
    int  (*vib_get_status)(void *user_ctx, char *buf, size_t cap);
    int  (*vib_get_meas)(void *user_ctx, uint8_t *enabled, uint16_t *rms_mg, uint16_t *peak_mg);

    /* P5 / P6 microphone 3-zone acoustic sentinel hooks (opt-in, default OFF, never persisted) */
    int  (*mic_set_state)(void *user_ctx, uint8_t enable);
    int  (*mic_get_state)(void *user_ctx, uint8_t *enabled);
    int  (*mic_set_gain)(void *user_ctx, int32_t gain);
    int  (*mic_get_gain)(void *user_ctx, uint8_t *gain);
    int  (*mic_set_low)(void *user_ctx, int32_t low_dbrel);
    int  (*mic_get_low)(void *user_ctx, int16_t *low_dbrel);
    int  (*mic_set_high)(void *user_ctx, int32_t high_dbrel);
    int  (*mic_get_high)(void *user_ctx, int16_t *high_dbrel);
    int  (*mic_set_hyst)(void *user_ctx, int32_t hyst_dbrel);
    int  (*mic_get_hyst)(void *user_ctx, int16_t *hyst_dbrel);
    int  (*mic_set_dwell)(void *user_ctx, int32_t dwell_ms);
    int  (*mic_get_dwell)(void *user_ctx, uint32_t *dwell_ms);
    int  (*mic_get_status)(void *user_ctx, char *buf, size_t cap);
    int  (*mic_get_meas)(void *user_ctx, uint8_t *enabled, uint8_t *level_dbrel, uint8_t *zone);
    /* v0.5 P1: full MIC sampling & FFT config/query hooks */
    int  (*mic_set_srate)(void *user_ctx, int32_t srate);
    int  (*mic_get_srate)(void *user_ctx, uint16_t *srate);
    int  (*mic_set_dcc)(void *user_ctx, int32_t dcc);
    int  (*mic_get_dcc)(void *user_ctx, uint8_t *dcc);
    int  (*mic_set_fft_size)(void *user_ctx, int32_t fft_size);
    int  (*mic_get_fft_size)(void *user_ctx, uint16_t *fft_size);
    int  (*mic_set_fft_window)(void *user_ctx, uint8_t win);
    int  (*mic_get_fft_window)(void *user_ctx, uint8_t *win);
    int  (*mic_get_fft_freq)(void *user_ctx, uint32_t *peak_hz_deci);
    int  (*mic_get_fft_spec)(void *user_ctx, uint8_t bins32[32]);
    /* v0.5 P3: configurable audio capture hooks (AUDio:CAPture:*) */
    int  (*aud_cap_set_mode)(void *user_ctx, uint8_t mode);
    int  (*aud_cap_get_mode)(void *user_ctx, uint8_t *mode);
    int  (*aud_cap_set_codec)(void *user_ctx, uint8_t codec);
    int  (*aud_cap_get_codec)(void *user_ctx, uint8_t *codec);
    int  (*aud_cap_set_dur)(void *user_ctx, int32_t dur_ms);
    int  (*aud_cap_get_dur)(void *user_ctx, uint16_t *dur_ms);
    int  (*aud_cap_start)(void *user_ctx);
    int  (*aud_cap_stop)(void *user_ctx);
    int  (*aud_cap_status)(void *user_ctx, char *buf, size_t cap);

    /* v0.5.1 attitude / orientation hooks (volatile tare; cleared on boot & *RST) */
    int  (*att_get)(void *user_ctx, t3_att_state_t *out);
    int  (*att_zero)(void *user_ctx);
    int  (*att_zero_clear)(void *user_ctx);

    /* v0.5.2 P4 6-position SC7A20 accelerometer calibration (preserved across *RST; persisted via CAL:STOR) */
    int  (*acc_cal_set)(void *user_ctx, const t3_att_cal_t *cal);
    int  (*acc_cal_get)(void *user_ctx, t3_att_cal_t *out);
    int  (*acc_cal_clear)(void *user_ctx);

    /* v0.6.0 Phase 2: ripple scope calibration & on-device T3C1 flash calibration */
    int  (*ripp_cal_set)(void *user_ctx, const t3_ripple_cal_t *cal);
    int  (*ripp_cal_get)(void *user_ctx, t3_ripple_cal_t *out);
    int  (*ripp_cal_clear)(void *user_ctx);
    int  (*curr_rev_set)(void *user_ctx, uint8_t mode); /* T3_I_REV_*; survives *RST; persist via CAL:STOR */
    int  (*curr_rev_get)(void *user_ctx, uint8_t *reverse); /* effective direction, 1 = negated */
    int  (*curr_rev_auto_get)(void *user_ctx, uint8_t *is_auto);
    int  (*curr_rev_board_get)(void *user_ctx, uint8_t *board, uint8_t *i_dir); /* T3_BOARD_*, T3_I_DIR_* */
    int  (*cal_store)(void *user_ctx);
    int  (*cal_load)(void *user_ctx);
    int  (*cal_get_status)(void *user_ctx, char *buf, size_t cap);
    int  (*cal_get_oem)(void *user_ctx, uint8_t *out_valid, t3_oem_cal_t *out_cal);

    /* v0.5.1 Phase 2d operator popup hooks (DISPlay:TEXT) */
    int  (*popup_show)(void *user_ctx, const char *text, int32_t seconds, int32_t vib_ms);
    int  (*popup_get)(void *user_ctx, uint8_t *active, uint16_t *rem_s, uint8_t *ack);
    int  (*popup_clear)(void *user_ctx);

    /* P2b / D10 runtime diagnostics unlock & debug log level hooks */
    int  (*diag_set_unlocked)(void *user_ctx, uint8_t unlock, uint8_t src);
    int  (*diag_get_unlocked)(void *user_ctx, uint8_t *unlocked);
    void (*diag_log_locked)(void *user_ctx, int32_t cmd_id);
    int  (*dbg_set_level)(void *user_ctx, uint8_t level, uint8_t src);
    int  (*dbg_get_level)(void *user_ctx, uint8_t *level);

    /* P4 / D12 local touch/button lockout hooks */
    int  (*lock_set_remote)(void *user_ctx, uint8_t locked, uint8_t src);
    int  (*lock_get_mask)(void *user_ctx, uint8_t *mask);

    /* Read-only and runtime-unlocked diagnostic hooks */
    int  (*diag_touch_tap)(void *user_ctx, int16_t x, int16_t y);
    int  (*diag_touch_swipe)(void *user_ctx, int16_t x1, int16_t y1, int16_t x2, int16_t y2);
    int  (*diag_key)(void *user_ctx, uint8_t key_mask); /* 1=L, 2=R, 3=LR */
    int  (*diag_set_page)(void *user_ctx, const char *page_name);
    int  (*diag_set_rotation)(void *user_ctx, int16_t deg); /* G2: temporary override restored on lock or *RST */
    int  (*diag_get_ui_state)(void *user_ctx, char *buf, size_t cap);

    /* P0 I2C diagnostic & stress hooks */
    int  (*diag_i2c_scan)(void *user_ctx, uint8_t bus, char *buf, size_t cap);
    int  (*diag_i2c_set_mode)(void *user_ctx, uint8_t bus, uint8_t drv, uint16_t khz);
    int  (*diag_i2c_get_mode)(void *user_ctx, uint8_t bus, uint8_t *drv, uint16_t *khz);
    int  (*diag_i2c_stress_start)(void *user_ctx, uint8_t bus, uint32_t count);
    int  (*diag_i2c_stress_abort)(void *user_ctx);
    int  (*diag_i2c_get_stats)(void *user_ctx, uint8_t bus, t3_i2c_stats_t *out);
    int  (*diag_i2c_reset_stats)(void *user_ctx, int8_t bus); /* -1 = both */

    /* P2 component memory diagnostics */
    int  (*diag_get_mem)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_get_mem_peak)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_get_stack)(void *user_ctx, char *buf, size_t cap);

    /* P3 forced overflow test hook */
    int  (*diag_log_burst)(void *user_ctx, uint32_t count);

    /* P4/P6/v0.5 FIFO overrun, motor-buzz blanking & mic/LCD reg/timing proof hooks */
    int  (*diag_vib_hold)(void *user_ctx, uint16_t hold_ms);
    int  (*diag_vib_motor)(void *user_ctx, uint16_t duration_ms, uint8_t blank_vib);
    int  (*diag_mic_regs)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_mic_set_preg)(void *user_ctx, uint8_t en);
    int  (*diag_mic_wake_probe)(void *user_ctx, uint8_t en);
    int  (*diag_mic_bench)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_dcache_fill)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_dcache_check)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_mic_set_bl)(void *user_ctx, uint8_t pct);
    int  (*diag_aud_bench_start)(void *user_ctx, uint16_t pkt_len, uint16_t dur_ms);
    int  (*diag_aud_bench_status)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_aud_force_drop)(void *user_ctx);
    int  (*diag_aud_force_expire)(void *user_ctx);
    int  (*diag_lcd_info)(void *user_ctx, char *buf, size_t cap);  /* pure read-only */
    int  (*diag_lcd_probe)(void *user_ctx, char *buf, size_t cap); /* locked 5-strip bench */

    /* v0.5.3 D14 selectable HOME layout (t3_home_layout_t); saved to flash, preserved across *RST */
    int  (*set_home_layout)(void *user_ctx, uint8_t layout, uint8_t src);
    int  (*get_home_layout)(void *user_ctx, uint8_t *layout);

    /* UI colour theme (t3_theme_t) & font (t3_font_t); saved to flash, preserved across *RST */
    int  (*set_theme)(void *user_ctx, uint8_t theme);
    int  (*get_theme)(void *user_ctx, uint8_t *theme);
    int  (*set_font)(void *user_ctx, uint8_t font);
    int  (*get_font)(void *user_ctx, uint8_t *font);
    /* V / A / W letters on HOME (0 / 1); saved to flash, preserved across *RST */
    int  (*set_units)(void *user_ctx, uint8_t on);
    int  (*get_units)(void *user_ctx, uint8_t *on);

    /* v0.6.0 Phase 3: 704 KiB LittleFS (MMEMory:*) & standalone logger (DATA:LOG:*) */
    int  (*fs_get_status)(void *user_ctx, char *buf, size_t cap);
    int  (*fs_catalog)(void *user_ctx, const char *dir, char *buf, size_t cap);
    int  (*fs_read_hex)(void *user_ctx, const char *path, int32_t offset, int32_t len,
                        char *buf, size_t cap);
    int  (*fs_delete)(void *user_ctx, const char *path);
    int  (*fs_format)(void *user_ctx);
    int  (*dlog_set_interval)(void *user_ctx, int32_t interval_ms);
    int  (*dlog_get_interval)(void *user_ctx, uint32_t *interval_ms);
    int  (*dlog_set_mode)(void *user_ctx, uint8_t mode);
    int  (*dlog_get_mode)(void *user_ctx, uint8_t *mode);
    int  (*dlog_set_maxsize)(void *user_ctx, int32_t max_size_b);
    int  (*dlog_get_maxsize)(void *user_ctx, uint32_t *max_size_b);
    int  (*dlog_set_events)(void *user_ctx, uint8_t enable);
    int  (*dlog_get_events)(void *user_ctx, uint8_t *enabled);
    int  (*dlog_start)(void *user_ctx);
    int  (*dlog_stop)(void *user_ctx);
    int  (*dlog_clear)(void *user_ctx);
    int  (*dlog_get_status)(void *user_ctx, char *buf, size_t cap);
    int  (*dlog_read)(void *user_ctx, int32_t start_idx, int32_t count, char *buf, size_t cap);

    /* v0.6.0 Phase 4: On-device & SCPI help (ksstech/help) */
    int  (*help_topics)(void *user_ctx, char *buf, size_t cap);
    int  (*help_query)(void *user_ctx, const char *topic, int32_t start_line,
                       char *buf, size_t cap);

    /* v0.6.0 Phase 5: Stage-verify-then-RAM-commit SCPI OTA */
    int  (*ota_begin)(void *user_ctx, uint32_t total_len, uint32_t file_crc32, uint8_t clear_logs);
    int  (*ota_data)(void *user_ctx, uint32_t offset, const char *b64_str, size_t b64_len);
    int  (*ota_pos)(void *user_ctx, char *buf, size_t cap);
    int  (*ota_verify)(void *user_ctx, char *buf, size_t cap);
    int  (*ota_commit)(void *user_ctx);
    int  (*ota_abort)(void *user_ctx);
    int  (*ota_status)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_ota_spiprobe)(void *user_ctx, char *buf, size_t cap);

    /* v0.6.1 remote soft-reboot & BLE post-mortem OTA/crash diagnostics */
    int  (*syst_reboot)(void *user_ctx);
    int  (*diag_ota_last)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_crash_status)(void *user_ctx, char *buf, size_t cap);
    int  (*diag_crash_clear)(void *user_ctx);

    /* v0.6.0 Phase 6: Persistent BLE central peer-MAC allowlist */
    int  (*ble_peer_q)(void *user_ctx, char *buf, size_t cap);
    int  (*ble_acl_q)(void *user_ctx, char *buf, size_t cap);
    int  (*ble_acl_add)(void *user_ctx, const char *arg);
    int  (*ble_acl_set_state)(void *user_ctx, uint8_t enable);
    int  (*ble_acl_clear)(void *user_ctx);

    /* Phase G4: Read-only 500 Hz Raw Tier-1 trace export (TRACe:STATus?, TRACe:DATA?) */
    int  (*trace_get_status)(void *user_ctx, uint32_t *out_count, uint32_t *out_cap,
                             uint16_t *out_rate_hz, uint32_t *out_span_ms);
    int  (*trace_read_raw)(void *user_ctx, uint32_t oldest_idx,
                           int32_t *out_v_mv, int32_t *out_i_ma);
} t3_meas_ops_t;

#ifdef __cplusplus
}
#endif

#endif /* T3_MEAS_H */
