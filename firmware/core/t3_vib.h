/*
 * ATORCH T3 Open Firmware — 400 Hz SC7A20 Vibration / Rattle Monitor (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * DSP & state machine notes (V04-03, V04-09, V04-10, P4-01):
 *   - 1-pole IIR high-pass per axis in Q8 fixed-point (1/256 mg) using explicit
 *     integer multiply (* 256) and division (/ 32), never signed bit-shifts.
 *     Removes static gravity regardless of unit orientation with <= 0.12 mg dead zone.
 *   - SC7A20 at 400 Hz ODR has no analog anti-alias filter; energy above 200 Hz
 *     folds. Only RMS/peak magnitude and rattle events are reported (no frequency).
 *   - Computes batch mean (ax, ay, az) for orientation auto-rotation while FIFO
 *     mode is active so the separate 5 Hz single-sample read is skipped.
 *   - Supports motor-buzz blanking: skips DSP/events while own haptic motor runs.
 */
#ifndef T3_VIB_H
#define T3_VIB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_VIB_MIN_THRESH_MG      10U
#define T3_VIB_MAX_THRESH_MG      16000U
#define T3_VIB_DEFAULT_THRESH_MG  80U
#define T3_VIB_DEFAULT_RANGE_G    2U
#define T3_VIB_SHOCK_MIN_MG       400U
#define T3_VIB_WIN_SAMPLES        40U   /* 100 ms @ 400 Hz */

#define T3_VIB_EV_START  (1U << 0)
#define T3_VIB_EV_STOP   (1U << 1)
#define T3_VIB_EV_SHOCK  (1U << 2)
#define T3_VIB_EV_OVRN   (1U << 3)

typedef struct {
    int16_t ax;
    int16_t ay;
    int16_t az;
} t3_vib_xyz_t;

typedef struct {
    uint8_t  flags;
    uint16_t start_rms_mg;
    uint16_t start_peak_mg;
    uint16_t stop_max_rms_mg;
    uint32_t stop_dur_ms;
    uint16_t shock_peak_mg;
    uint16_t shock_rms_mg;
    uint32_t ovrn_cnt;
    uint8_t  ovrn_fss;
} t3_vib_events_t;

typedef struct {
    uint8_t  enabled;
    uint8_t  active;
    uint8_t  lpf_seeded;
    uint8_t  above_wins;
    uint8_t  below_wins;
    uint8_t  range_g;       /* active SC7A20 full scale: 2, 4, 8, or 16 g */
    uint8_t  skip_windows;  /* windows dropped after range change (no false VIB_*) */
    uint16_t threshold_mg;
    uint16_t last_rms_mg;
    uint16_t last_peak_mg;
    uint16_t burst_max_rms;
    int32_t  lpf_x_q8;
    int32_t  lpf_y_q8;
    int32_t  lpf_z_q8;
    uint64_t win_sum_sq;
    uint32_t win_peak_sq;
    uint16_t win_cnt;
    uint32_t total_samples;
    uint32_t ovrn_cnt;
    uint64_t enable_ms;
    uint64_t active_start_ms;
    uint64_t last_shock_ev_ms;
    uint64_t last_ovrn_ev_ms;
} t3_vib_state_t;

void t3_vib_init(t3_vib_state_t *st);
int  t3_vib_set_range(t3_vib_state_t *st, int32_t range_g, uint8_t *out_thr_clamped);
int  t3_vib_set_threshold(t3_vib_state_t *st, int32_t thresh_mg);
void t3_vib_set_enabled(t3_vib_state_t *st, uint8_t enable, uint64_t now_uptime_ms);

/* Process a drained SC7A20 FIFO batch (0..32 samples).
 * Outputs batch mean in *out_mean (if count > 0) and any triggered events in *out_ev.
 * Returns 1 if *out_mean was populated, 0 otherwise. */
int t3_vib_process_batch(t3_vib_state_t *st,
                         const t3_vib_xyz_t *samples, uint8_t count,
                         uint8_t ovrn, uint8_t blanked, uint64_t now_uptime_ms,
                         t3_vib_xyz_t *out_mean, t3_vib_events_t *out_ev);

int t3_vib_format_status(const t3_vib_state_t *st, uint64_t now_uptime_ms,
                         char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_VIB_H */
