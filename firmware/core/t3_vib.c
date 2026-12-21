/*
 * ATORCH T3 Open Firmware — 400 Hz SC7A20 Vibration / Rattle Monitor (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_vib.h"

#include <stdio.h>
#include <string.h>

static uint32_t isqrt64(uint64_t n)
{
    if (n == 0ULL) return 0U;
    uint64_t x = n;
    uint64_t y = (x + 1ULL) / 2ULL;
    while (y < x) {
        x = y;
        y = (x + n / x) / 2ULL;
    }
    return (x > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)x;
}

void t3_vib_init(t3_vib_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->range_g      = T3_VIB_DEFAULT_RANGE_G;
    st->threshold_mg = T3_VIB_DEFAULT_THRESH_MG;
}

int t3_vib_set_range(t3_vib_state_t *st, int32_t range_g, uint8_t *out_thr_clamped)
{
    if (out_thr_clamped) *out_thr_clamped = 0U;
    if (!st) return -200;
    if (range_g != 2 && range_g != 4 && range_g != 8 && range_g != 16) {
        return -222;
    }
    st->range_g = (uint8_t)range_g;
    uint16_t max_thr = (uint16_t)((uint32_t)st->range_g * 1000U);
    if (st->threshold_mg > max_thr) {
        st->threshold_mg = max_thr;
        if (out_thr_clamped) *out_thr_clamped = 1U;
    }
    /* P6 cond 1: reset Q8 HPF + RMS window and drop first window after range change
     * so stepping full-scale range while streaming never emits VIB_* events. */
    st->lpf_seeded   = 0U;
    st->lpf_x_q8     = 0;
    st->lpf_y_q8     = 0;
    st->lpf_z_q8     = 0;
    st->win_sum_sq   = 0ULL;
    st->win_cnt      = 0U;
    st->win_peak_sq  = 0U;
    st->above_wins   = 0U;
    st->below_wins   = 0U;
    st->skip_windows = 1U;
    return 0;
}

int t3_vib_set_threshold(t3_vib_state_t *st, int32_t thresh_mg)
{
    if (!st) return -200;
    uint32_t max_thr = (uint32_t)(st->range_g ? st->range_g : T3_VIB_DEFAULT_RANGE_G) * 1000U;
    if (max_thr > T3_VIB_MAX_THRESH_MG) max_thr = T3_VIB_MAX_THRESH_MG;
    if (thresh_mg < (int32_t)T3_VIB_MIN_THRESH_MG || thresh_mg > (int32_t)max_thr) {
        return -222;
    }
    st->threshold_mg = (uint16_t)thresh_mg;
    return 0;
}

void t3_vib_set_enabled(t3_vib_state_t *st, uint8_t enable, uint64_t now_uptime_ms)
{
    if (!st) return;
    uint16_t saved_thr   = st->threshold_mg ? st->threshold_mg : T3_VIB_DEFAULT_THRESH_MG;
    uint8_t  saved_range = st->range_g ? st->range_g : T3_VIB_DEFAULT_RANGE_G;
    memset(st, 0, sizeof(*st));
    st->range_g      = saved_range;
    st->threshold_mg = saved_thr;
    st->enabled      = enable ? 1U : 0U;
    st->enable_ms    = now_uptime_ms;
}

int t3_vib_process_batch(t3_vib_state_t *st,
                         const t3_vib_xyz_t *samples, uint8_t count,
                         uint8_t ovrn, uint8_t blanked, uint64_t now_uptime_ms,
                         t3_vib_xyz_t *out_mean, t3_vib_events_t *out_ev)
{
    if (out_ev) memset(out_ev, 0, sizeof(*out_ev));
    if (!st || !st->enabled) return 0;

    if (ovrn) {
        st->ovrn_cnt++;
        if (out_ev && (st->last_ovrn_ev_ms == 0ULL ||
                       (now_uptime_ms - st->last_ovrn_ev_ms) >= 1000ULL)) {
            out_ev->flags    |= T3_VIB_EV_OVRN;
            out_ev->ovrn_cnt  = st->ovrn_cnt;
            out_ev->ovrn_fss  = count;
            st->last_ovrn_ev_ms = now_uptime_ms;
        }
    }

    if (!samples || count == 0U) return 0;

    int32_t sum_x = 0, sum_y = 0, sum_z = 0;
    uint16_t shock_thr = ((uint32_t)st->threshold_mg * 3U > T3_VIB_SHOCK_MIN_MG)
                             ? (uint16_t)(st->threshold_mg * 3U)
                             : (uint16_t)T3_VIB_SHOCK_MIN_MG;

    for (uint8_t i = 0; i < count; i++) {
        int32_t ax = samples[i].ax;
        int32_t ay = samples[i].ay;
        int32_t az = samples[i].az;
        sum_x += ax;
        sum_y += ay;
        sum_z += az;
        st->total_samples++;

        if (blanked) {
            /* V04-09: own haptic motor active; skip DSP & events so motor never triggers rattle */
            continue;
        }

        if (st->skip_windows > 0U) {
            /* P6 cond 1: discard full transient window after range change BEFORE seeding LPF
             * so a stale pre-switch ADC conversion sample can never poison lpf_*_q8. */
            st->win_cnt++;
            if (st->win_cnt >= T3_VIB_WIN_SAMPLES) {
                st->skip_windows--;
                st->win_cnt = 0U;
            }
            continue;
        }

        if (!st->lpf_seeded) {
            st->lpf_x_q8 = ax * 256;
            st->lpf_y_q8 = ay * 256;
            st->lpf_z_q8 = az * 256;
            st->lpf_seeded = 1U;
        } else {
            /* P4-01 / V04-10: Q8 fixed-point LPF with explicit * 256 and / 32 (no signed shift).
             * Dead zone is <= 31/256 mg (~0.12 mg) so post-tilt DC settles to <= 1 mg. */
            st->lpf_x_q8 += (ax * 256 - st->lpf_x_q8) / 32;
            st->lpf_y_q8 += (ay * 256 - st->lpf_y_q8) / 32;
            st->lpf_z_q8 += (az * 256 - st->lpf_z_q8) / 32;
        }

        int32_t hx = ax - (st->lpf_x_q8 / 256);
        int32_t hy = ay - (st->lpf_y_q8 / 256);
        int32_t hz = az - (st->lpf_z_q8 / 256);
        uint64_t sq = (uint64_t)((int64_t)hx * hx + (int64_t)hy * hy + (int64_t)hz * hz);
        uint32_t sq32 = (sq >= 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)sq;

        st->win_sum_sq += sq;
        st->win_cnt++;
        if (sq32 > st->win_peak_sq) {
            st->win_peak_sq = sq32;
        }

        if (st->win_cnt >= T3_VIB_WIN_SAMPLES) {
            uint32_t rms32 = isqrt64(st->win_sum_sq / (uint64_t)st->win_cnt);
            uint16_t rms = (rms32 > 65535U) ? 65535U : (uint16_t)rms32;
            uint32_t pk32 = isqrt64((uint64_t)st->win_peak_sq);
            uint16_t pk  = (pk32 > 65535U) ? 65535U : (uint16_t)pk32;
            st->last_rms_mg  = rms;
            st->last_peak_mg = pk;

            int is_shock = (pk >= shock_thr);
            if (is_shock && out_ev &&
                (st->last_shock_ev_ms == 0ULL || (now_uptime_ms - st->last_shock_ev_ms) >= 500ULL)) {
                out_ev->flags        |= T3_VIB_EV_SHOCK;
                out_ev->shock_peak_mg = pk;
                out_ev->shock_rms_mg  = rms;
                st->last_shock_ev_ms  = now_uptime_ms;
            }

            if (!st->active) {
                if (rms >= st->threshold_mg) {
                    if (st->above_wins < 255U) st->above_wins++;
                } else {
                    st->above_wins = 0U;
                }
                if (st->above_wins >= 2U || is_shock) {
                    st->active          = 1U;
                    st->below_wins      = 0U;
                    st->active_start_ms = now_uptime_ms;
                    st->burst_max_rms   = rms;
                    if (out_ev) {
                        out_ev->flags        |= T3_VIB_EV_START;
                        out_ev->start_rms_mg  = rms;
                        out_ev->start_peak_mg = pk;
                    }
                }
            } else {
                if (rms > st->burst_max_rms) st->burst_max_rms = rms;
                uint16_t low_thr = (uint16_t)(((uint32_t)st->threshold_mg * 3U) / 4U);
                if (rms < low_thr && !is_shock) {
                    if (st->below_wins < 255U) st->below_wins++;
                } else {
                    st->below_wins = 0U;
                }
                if (st->below_wins >= 5U) {
                    uint64_t dur = (now_uptime_ms >= st->active_start_ms)
                                       ? (now_uptime_ms - st->active_start_ms)
                                       : 0ULL;
                    st->active     = 0U;
                    st->above_wins = 0U;
                    st->below_wins = 0U;
                    if (out_ev) {
                        out_ev->flags           |= T3_VIB_EV_STOP;
                        out_ev->stop_max_rms_mg  = st->burst_max_rms;
                        out_ev->stop_dur_ms      = (dur > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)dur;
                    }
                }
            }

            st->win_sum_sq  = 0ULL;
            st->win_cnt     = 0U;
            st->win_peak_sq = 0U;
        }
    }

    if (out_mean) {
        out_mean->ax = (int16_t)(sum_x / (int32_t)count);
        out_mean->ay = (int16_t)(sum_y / (int32_t)count);
        out_mean->az = (int16_t)(sum_z / (int32_t)count);
    }
    return 1;
}

int t3_vib_format_status(const t3_vib_state_t *st, uint64_t now_uptime_ms,
                         char *buf, size_t cap)
{
    if (!st || !buf || cap == 0U) return -1;
    uint64_t elapsed_ms = (st->enabled && now_uptime_ms >= st->enable_ms)
                              ? (now_uptime_ms - st->enable_ms)
                              : 0ULL;
    uint32_t rate_hz = 0U;
    if (st->enabled && elapsed_ms >= 100ULL) {
        uint64_t r = ((uint64_t)st->total_samples * 1000ULL + (elapsed_ms / 2ULL)) / elapsed_ms;
        rate_hz = (r > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)r;
    }
    uint32_t el_u32 = (elapsed_ms > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)elapsed_ms;
    int w = snprintf(
        buf, cap,
        "STATE=%s,ACTIVE=%u,RANGE=%u,THR=%u,RMS=%u,PEAK=%u,SAMPLES=%u,ELAPSED_MS=%u,RATE_HZ=%u,OVRN=%u",
        st->enabled ? "ON" : "OFF",
        st->active ? 1U : 0U,
        (unsigned)(st->range_g ? st->range_g : T3_VIB_DEFAULT_RANGE_G),
        (unsigned)st->threshold_mg,
        (unsigned)st->last_rms_mg,
        (unsigned)st->last_peak_mg,
        (unsigned)st->total_samples,
        (unsigned)el_u32,
        (unsigned)rate_hz,
        (unsigned)st->ovrn_cnt
    );
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}
