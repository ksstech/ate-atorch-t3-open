/*
 * ATORCH T3 Open Firmware — Microphone 3-Zone Acoustic Sentinel (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Design & privacy notes (V04-08, V04-14, V05 C1/C9):
 *   - Opt-in only: defaults OFF at boot and on *RST; never persisted to NVM.
 *   - No raw audio leaves the device unless capture is armed on the device and started.
 *   - Un-decimated full-band RMS at configured sample rate (8..48 kHz), scale-matched
 *     to v0.4 relative digital metric (dBrel, 0..105).
 */
#ifndef T3_MIC_H
#define T3_MIC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_MIC_MIN_LEVEL_DBREL    0
#define T3_MIC_MAX_LEVEL_DBREL    105
#define T3_MIC_DEFAULT_LOW_DBREL  40
#define T3_MIC_DEFAULT_HIGH_DBREL 70
#define T3_MIC_DEFAULT_HYST_DBREL 2
#define T3_MIC_MAX_HYST_DBREL     20
#define T3_MIC_DEFAULT_DWELL_MS   300U
#define T3_MIC_MAX_DWELL_MS       10000U
#define T3_MIC_MIN_GAIN           0
#define T3_MIC_MAX_GAIN           5     /* BR35 hw: 0..5 analog PGA (ADA_CON1[26:24]) */
#define T3_MIC_DEFAULT_GAIN       5     /* PGA 5 (matches P5 clamped hw state) */
#define T3_MIC_DEFAULT_SRATE      16000U
#define T3_MIC_MIN_DCC            0
#define T3_MIC_MAX_DCC            15    /* BR35 hw: ADC_CON1[19:16] DC-blocker */
#define T3_MIC_DEFAULT_DCC        8
#define T3_MIC_DEFAULT_FFT_SIZE   256U
#define T3_MIC_DEFAULT_FFT_WIN    1U    /* T3_FFT_WIN_HANN */
#define T3_MIC_SETTLE_MS          400U  /* cover analog PGA/SRATe + DCC settle transient */

typedef enum {
    T3_MIC_ZONE_OFF  = 0,
    T3_MIC_ZONE_LOW  = 1,
    T3_MIC_ZONE_MID  = 2,
    T3_MIC_ZONE_HIGH = 3
} t3_mic_zone_t;

typedef struct {
    uint8_t  changed;     /* 1 if zone transitioned on this sample */
    uint8_t  prev_zone;   /* t3_mic_zone_t before transition */
    uint8_t  new_zone;    /* t3_mic_zone_t after transition */
    uint8_t  level_dbrel; /* scalar level at transition */
    int32_t  bound_dbrel; /* crossed threshold bound (low or high) */
} t3_mic_event_t;

typedef struct {
    uint8_t  enabled;
    uint8_t  seeded;
    uint8_t  zone;        /* current confirmed t3_mic_zone_t */
    uint8_t  cand_zone;   /* pending candidate zone during dwell */
    uint8_t  last_dbrel;
    uint8_t  gain;        /* BR35 analog PGA index 0..5 (ADA_CON1[26:24]) */
    uint8_t  dcc;         /* BR35 DC-blocker high-pass level 0..15 (ADC_CON1[19:16]) */
    uint8_t  fft_window;  /* 0=RECT, 1=HANN */
    uint16_t sample_rate; /* 8000..48000 Hz (u16-safe BR35 native LUT rates) */
    uint16_t fft_size;    /* 64 | 128 | 256 | 512 */
    int16_t  low_dbrel;
    int16_t  high_dbrel;
    int16_t  hyst_dbrel;
    uint32_t dwell_ms;
    uint32_t transitions;
    uint64_t enable_ms;
    uint64_t cand_since_ms;
} t3_mic_state_t;

void t3_mic_init(t3_mic_state_t *st);
void t3_mic_set_enabled(t3_mic_state_t *st, uint8_t enable, uint64_t now_uptime_ms);

int  t3_mic_is_valid_srate(int32_t srate);
int  t3_mic_set_gain(t3_mic_state_t *st, int32_t gain, uint64_t now_uptime_ms);
int  t3_mic_set_srate(t3_mic_state_t *st, int32_t srate, uint64_t now_uptime_ms);
int  t3_mic_set_dcc(t3_mic_state_t *st, int32_t dcc);
int  t3_mic_set_fft_size(t3_mic_state_t *st, int32_t fft_size);
int  t3_mic_set_fft_window(t3_mic_state_t *st, uint8_t win);
int  t3_mic_set_low(t3_mic_state_t *st, int32_t low_dbrel);
int  t3_mic_set_high(t3_mic_state_t *st, int32_t high_dbrel);
int  t3_mic_set_hyst(t3_mic_state_t *st, int32_t hyst_dbrel);
int  t3_mic_set_dwell(t3_mic_state_t *st, int32_t dwell_ms);

/* Feed one scalar dBrel measurement at monotonic uptime now_uptime_ms.
 * Populates *out_ev (optional) when a confirmed zone transition occurs.
 * Returns 1 if a zone transition occurred, 0 otherwise. */
int  t3_mic_update(t3_mic_state_t *st, uint8_t level_dbrel, uint64_t now_uptime_ms,
                   t3_mic_event_t *out_ev);

const char *t3_mic_zone_name(uint8_t zone);

int  t3_mic_format_status(const t3_mic_state_t *st, char *buf, size_t cap);

/* Local-only volatile REC ARM state machine (C1, P2-01; pure C99 host-testable). */
#define T3_REC_ARM_TIMEOUT_MS 1800000U /* 30 minutes */

typedef enum {
    T3_REC_ARM_REASON_TAP      = 0, /* on-device CFG_AUD Row 0 tap */
    T3_REC_ARM_REASON_BLE_DISC = 1, /* BLE disconnect callback */
    T3_REC_ARM_REASON_RST      = 2, /* SCPI *RST */
    T3_REC_ARM_REASON_EXPIRY   = 3  /* 30-minute auto-expiry */
} t3_rec_arm_reason_t;

typedef struct {
    uint8_t  armed;
    uint32_t armed_ms;
} t3_rec_arm_t;

void    t3_rec_arm_init(t3_rec_arm_t *st);
/* Transition 0->1. Returns 1 if newly armed, 0 if already armed. */
int     t3_rec_arm_set(t3_rec_arm_t *st, uint32_t now_ms);
/* Transition 1->0. Returns 1 if newly disarmed, 0 if already disarmed. */
int     t3_rec_arm_disarm(t3_rec_arm_t *st);
/* Check armed state and 30-min timeout. Sets *out_expired=1 ONLY on the exact
 * transition from armed->expired so callers log REC_DISARM(v2=3) once. */
uint8_t t3_rec_arm_check(t3_rec_arm_t *st, uint32_t now_ms, uint32_t *out_rem_sec,
                         uint8_t *out_expired);

#ifdef __cplusplus
}
#endif

#endif /* T3_MIC_H */
