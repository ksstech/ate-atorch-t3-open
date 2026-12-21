/*
 * ATORCH T3 Open Firmware — Integer Radix-2 DIT FFT & Acoustic Analysis (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Pure C99, zero SDK dependencies, host-testable.
 * Supports N = 64, 128, 256, 512 with RECT or HANN Q15 windowing (flash const LUT).
 */
#ifndef T3_FFT_H
#define T3_FFT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_FFT_MAX_N        512U
#define T3_FFT_BINS_DISPLAY 64U
#define T3_FFT_BINS_SCPI    32U

typedef enum {
    T3_FFT_WIN_RECT = 0,
    T3_FFT_WIN_HANN = 1
} t3_fft_window_t;

/* Scratch workspace owned exclusively by a single caller (t3_audio task on MCU). */
typedef struct {
    int32_t  re[T3_FFT_MAX_N];
    int32_t  im[T3_FFT_MAX_N];
    uint32_t mag_sq[T3_FFT_MAX_N / 2U + 1U]; /* unscaled squared magnitudes */
    float    mag_scale;                      /* amplitude = sqrt(mag_sq[k]) * mag_scale */
} t3_fft_work_t;

/* Published immutable-copy snapshot of one FFT frame. */
typedef struct {
    uint32_t seq;                          /* monotonic frame sequence number */
    uint32_t peak_hz_deci;                 /* dominant frequency in 0.1 Hz units */
    uint16_t fft_size;                     /* 64 | 128 | 256 | 512 */
    uint16_t sample_rate;                  /* Hz (8000..48000) */
    uint8_t  window;                       /* t3_fft_window_t */
    uint8_t  valid;                        /* 1 once populated */
    uint8_t  bins64[T3_FFT_BINS_DISPLAY];  /* normalized 0..100 across 0..Fs/2 */
} t3_fft_result_t;

int t3_fft_is_valid_size(uint16_t n);
const char *t3_fft_window_name(uint8_t window);

/* Un-decimated DC-removed RMS dBrel (0..105), scale-matched to v0.4 formula:
 *   db = clamp(0, 105, (int)(20*log10(rms) + 14)) */
uint8_t t3_fft_compute_dbrel(const int16_t *samples, uint16_t count);

/* Execute integer Radix-2 DIT FFT + window + magnitudes + 64-bin spectrum + parabolic peak Hz.
 * Returns 0 on success, -1 on invalid parameters. */
int t3_fft_compute(const int16_t *samples,
                   uint16_t n,
                   uint16_t sample_rate,
                   uint8_t window,
                   t3_fft_work_t *work,
                   t3_fft_result_t *out);

/* Down-pool 64 display bins to 32 SCPI CSV bins (max-pooling preserves narrowband tones). */
void t3_fft_bins64_to_32(const uint8_t bins64[T3_FFT_BINS_DISPLAY],
                         uint8_t bins32[T3_FFT_BINS_SCPI]);

#ifdef __cplusplus
}
#endif

#endif /* T3_FFT_H */
