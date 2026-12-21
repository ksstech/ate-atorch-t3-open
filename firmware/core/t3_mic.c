/*
 * ATORCH T3 Open Firmware — Microphone 3-Zone Acoustic Sentinel (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_mic.h"

#include <stdio.h>
#include <string.h>

void t3_mic_init(t3_mic_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->zone        = (uint8_t)T3_MIC_ZONE_OFF;
    st->cand_zone   = (uint8_t)T3_MIC_ZONE_OFF;
    st->gain        = T3_MIC_DEFAULT_GAIN;
    st->dcc         = T3_MIC_DEFAULT_DCC;
    st->sample_rate = T3_MIC_DEFAULT_SRATE;
    st->fft_size    = T3_MIC_DEFAULT_FFT_SIZE;
    st->fft_window  = T3_MIC_DEFAULT_FFT_WIN;
    st->low_dbrel   = T3_MIC_DEFAULT_LOW_DBREL;
    st->high_dbrel  = T3_MIC_DEFAULT_HIGH_DBREL;
    st->hyst_dbrel  = T3_MIC_DEFAULT_HYST_DBREL;
    st->dwell_ms    = T3_MIC_DEFAULT_DWELL_MS;
}

void t3_mic_set_enabled(t3_mic_state_t *st, uint8_t enable, uint64_t now_uptime_ms)
{
    if (!st) return;
    uint8_t  saved_gain   = st->gain;
    uint8_t  saved_dcc    = st->dcc;
    uint8_t  saved_win    = st->fft_window;
    uint16_t saved_srate  = st->sample_rate;
    uint16_t saved_fftsz  = st->fft_size;
    int16_t  saved_low    = st->low_dbrel;
    int16_t  saved_high   = st->high_dbrel;
    int16_t  saved_hyst   = st->hyst_dbrel;
    uint32_t saved_dwell  = st->dwell_ms;
    memset(st, 0, sizeof(*st));
    st->gain        = saved_gain;
    st->dcc         = saved_dcc;
    st->fft_window  = saved_win;
    st->sample_rate = saved_srate;
    st->fft_size    = saved_fftsz;
    st->low_dbrel   = saved_low;
    st->high_dbrel  = saved_high;
    st->hyst_dbrel  = saved_hyst;
    st->dwell_ms    = saved_dwell;
    st->enabled     = enable ? 1U : 0U;
    st->zone        = (uint8_t)T3_MIC_ZONE_OFF;
    st->cand_zone   = (uint8_t)T3_MIC_ZONE_OFF;
    st->enable_ms   = now_uptime_ms;
}

int t3_mic_is_valid_srate(int32_t srate)
{
    switch (srate) {
    case 8000:
    case 11025:
    case 12000:
    case 16000:
    case 22050:
    case 24000:
    case 32000:
    case 44100:
    case 48000:
        return 1;
    default:
        return 0;
    }
}

int t3_mic_set_gain(t3_mic_state_t *st, int32_t gain, uint64_t now_uptime_ms)
{
    if (!st) return -200;
    if (gain < T3_MIC_MIN_GAIN || gain > T3_MIC_MAX_GAIN) {
        return -222;
    }
    st->gain = (uint8_t)gain;
    if (st->enabled) {
        /* P6 cond 3: re-seed zone after settle time with zero transition event */
        st->seeded        = 0U;
        st->enable_ms     = now_uptime_ms;
        st->cand_since_ms = 0ULL;
    }
    return 0;
}

int t3_mic_set_srate(t3_mic_state_t *st, int32_t srate, uint64_t now_uptime_ms)
{
    if (!st) return -200;
    if (!t3_mic_is_valid_srate(srate)) {
        return -222;
    }
    st->sample_rate = (uint16_t)srate;
    if (st->enabled) {
        /* C2: re-seed zone after ADC rate-switch settle time with zero MIC_* event */
        st->seeded        = 0U;
        st->enable_ms     = now_uptime_ms;
        st->cand_zone     = (uint8_t)T3_MIC_ZONE_OFF;
        st->cand_since_ms = 0ULL;
    }
    return 0;
}

int t3_mic_set_dcc(t3_mic_state_t *st, int32_t dcc)
{
    if (!st) return -200;
    if (dcc < T3_MIC_MIN_DCC || dcc > T3_MIC_MAX_DCC) {
        return -222;
    }
    st->dcc = (uint8_t)dcc;
    return 0;
}

int t3_mic_set_fft_size(t3_mic_state_t *st, int32_t fft_size)
{
    if (!st) return -200;
    if (fft_size != 64 && fft_size != 128 && fft_size != 256 && fft_size != 512) {
        return -222;
    }
    st->fft_size = (uint16_t)fft_size;
    return 0;
}

int t3_mic_set_fft_window(t3_mic_state_t *st, uint8_t win)
{
    if (!st) return -200;
    if (win > 1U) {
        return -222;
    }
    st->fft_window = win;
    return 0;
}

int t3_mic_set_low(t3_mic_state_t *st, int32_t low_dbrel)
{
    if (!st) return -200;
    if (low_dbrel < T3_MIC_MIN_LEVEL_DBREL || low_dbrel >= T3_MIC_MAX_LEVEL_DBREL) {
        return -222;
    }
    if (low_dbrel >= (int32_t)st->high_dbrel) {
        return -221;
    }
    st->low_dbrel = (int16_t)low_dbrel;
    return 0;
}

int t3_mic_set_high(t3_mic_state_t *st, int32_t high_dbrel)
{
    if (!st) return -200;
    if (high_dbrel <= T3_MIC_MIN_LEVEL_DBREL || high_dbrel > T3_MIC_MAX_LEVEL_DBREL) {
        return -222;
    }
    if (high_dbrel <= (int32_t)st->low_dbrel) {
        return -221;
    }
    st->high_dbrel = (int16_t)high_dbrel;
    return 0;
}

int t3_mic_set_hyst(t3_mic_state_t *st, int32_t hyst_dbrel)
{
    if (!st) return -200;
    if (hyst_dbrel < 0 || hyst_dbrel > T3_MIC_MAX_HYST_DBREL) {
        return -222;
    }
    st->hyst_dbrel = (int16_t)hyst_dbrel;
    return 0;
}

int t3_mic_set_dwell(t3_mic_state_t *st, int32_t dwell_ms)
{
    if (!st) return -200;
    if (dwell_ms < 0 || dwell_ms > (int32_t)T3_MIC_MAX_DWELL_MS) {
        return -222;
    }
    st->dwell_ms = (uint32_t)dwell_ms;
    return 0;
}

static uint8_t classify_initial(const t3_mic_state_t *st, int32_t lvl)
{
    if (lvl < (int32_t)st->low_dbrel)  return (uint8_t)T3_MIC_ZONE_LOW;
    if (lvl > (int32_t)st->high_dbrel) return (uint8_t)T3_MIC_ZONE_HIGH;
    return (uint8_t)T3_MIC_ZONE_MID;
}

static uint8_t classify_hyst(const t3_mic_state_t *st, int32_t lvl)
{
    int32_t lo = (int32_t)st->low_dbrel;
    int32_t hi = (int32_t)st->high_dbrel;
    int32_t hy = (int32_t)st->hyst_dbrel;

    switch (st->zone) {
    case T3_MIC_ZONE_LOW:
        if (lvl > hi + hy)  return (uint8_t)T3_MIC_ZONE_HIGH;
        if (lvl >= lo + hy) return (uint8_t)T3_MIC_ZONE_MID;
        return (uint8_t)T3_MIC_ZONE_LOW;
    case T3_MIC_ZONE_MID:
        if (lvl < lo - hy)  return (uint8_t)T3_MIC_ZONE_LOW;
        if (lvl > hi + hy)  return (uint8_t)T3_MIC_ZONE_HIGH;
        return (uint8_t)T3_MIC_ZONE_MID;
    case T3_MIC_ZONE_HIGH:
        if (lvl < lo - hy)  return (uint8_t)T3_MIC_ZONE_LOW;
        if (lvl <= hi - hy) return (uint8_t)T3_MIC_ZONE_MID;
        return (uint8_t)T3_MIC_ZONE_HIGH;
    default:
        return classify_initial(st, lvl);
    }
}

int t3_mic_update(t3_mic_state_t *st, uint8_t level_dbrel, uint64_t now_uptime_ms,
                  t3_mic_event_t *out_ev)
{
    if (out_ev) memset(out_ev, 0, sizeof(*out_ev));
    if (!st || !st->enabled) return 0;

    if (level_dbrel > (uint8_t)T3_MIC_MAX_LEVEL_DBREL) {
        level_dbrel = (uint8_t)T3_MIC_MAX_LEVEL_DBREL;
    }
    st->last_dbrel = level_dbrel;

    /* Ignore brief ADC turn-on bias settle transient before seeding initial zone */
    if (!st->seeded) {
        if (now_uptime_ms >= st->enable_ms &&
            (now_uptime_ms - st->enable_ms) < (uint64_t)T3_MIC_SETTLE_MS) {
            return 0;
        }
        uint8_t z0 = classify_initial(st, (int32_t)level_dbrel);
        st->zone      = z0;
        st->cand_zone = z0;
        st->seeded    = 1U;
        return 0;
    }

    uint8_t cand = classify_hyst(st, (int32_t)level_dbrel);
    if (cand == st->zone) {
        st->cand_zone     = st->zone;
        st->cand_since_ms = 0ULL;
        return 0;
    }

    if (cand != st->cand_zone) {
        st->cand_zone     = cand;
        st->cand_since_ms = now_uptime_ms;
    }

    uint64_t held_ms = (now_uptime_ms >= st->cand_since_ms)
                           ? (now_uptime_ms - st->cand_since_ms)
                           : 0ULL;
    if (held_ms >= (uint64_t)st->dwell_ms) {
        uint8_t prev = st->zone;
        st->zone          = cand;
        st->cand_zone     = cand;
        st->cand_since_ms = 0ULL;
        st->transitions++;
        if (out_ev) {
            out_ev->changed     = 1U;
            out_ev->prev_zone   = prev;
            out_ev->new_zone    = cand;
            out_ev->level_dbrel = level_dbrel;
            if (cand == (uint8_t)T3_MIC_ZONE_LOW ||
                (cand == (uint8_t)T3_MIC_ZONE_MID && prev == (uint8_t)T3_MIC_ZONE_LOW)) {
                out_ev->bound_dbrel = (int32_t)st->low_dbrel;
            } else {
                out_ev->bound_dbrel = (int32_t)st->high_dbrel;
            }
        }
        return 1;
    }
    return 0;
}

const char *t3_mic_zone_name(uint8_t zone)
{
    switch (zone) {
    case T3_MIC_ZONE_LOW:  return "LOW";
    case T3_MIC_ZONE_MID:  return "MID";
    case T3_MIC_ZONE_HIGH: return "HIGH";
    default:               return "OFF";
    }
}

int t3_mic_format_status(const t3_mic_state_t *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0U) return -1;
    int w = snprintf(
        buf, cap,
        "STATE=%s,ZONE=%s,LEV=%u,GAIN=%u,LOW=%d,HIGH=%d,HYST=%d,DWELL=%u,TRANS=%u,SR=%u,DCC=%u,FFT=%u/%s",
        st->enabled ? "ON" : "OFF",
        st->enabled ? t3_mic_zone_name(st->zone) : "OFF",
        (unsigned)st->last_dbrel,
        (unsigned)st->gain,
        (int)st->low_dbrel,
        (int)st->high_dbrel,
        (int)st->hyst_dbrel,
        (unsigned)st->dwell_ms,
        (unsigned)st->transitions,
        (unsigned)st->sample_rate,
        (unsigned)st->dcc,
        (unsigned)st->fft_size,
        (st->fft_window == 0U) ? "RECT" : "HANN"
    );
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

void t3_rec_arm_init(t3_rec_arm_t *st)
{
    if (!st) return;
    st->armed    = 0U;
    st->armed_ms = 0U;
}

int t3_rec_arm_set(t3_rec_arm_t *st, uint32_t now_ms)
{
    if (!st) return 0;
    if (st->armed) {
        st->armed_ms = now_ms;
        return 0;
    }
    st->armed    = 1U;
    st->armed_ms = now_ms;
    return 1;
}

int t3_rec_arm_disarm(t3_rec_arm_t *st)
{
    if (!st || !st->armed) return 0;
    st->armed    = 0U;
    st->armed_ms = 0U;
    return 1;
}

uint8_t t3_rec_arm_check(t3_rec_arm_t *st, uint32_t now_ms, uint32_t *out_rem_sec,
                         uint8_t *out_expired)
{
    if (out_expired) *out_expired = 0U;
    if (!st || !st->armed) {
        if (out_rem_sec) *out_rem_sec = 0U;
        return 0U;
    }
    uint32_t elapsed = now_ms - st->armed_ms;
    if (elapsed >= T3_REC_ARM_TIMEOUT_MS) {
        st->armed    = 0U;
        st->armed_ms = 0U;
        if (out_rem_sec) *out_rem_sec = 0U;
        if (out_expired) *out_expired = 1U;
        return 0U;
    }
    if (out_rem_sec) {
        *out_rem_sec = (T3_REC_ARM_TIMEOUT_MS - elapsed) / 1000U;
    }
    return 1U;
}
