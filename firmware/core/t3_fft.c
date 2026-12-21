/*
 * ATORCH T3 Open Firmware — Integer Radix-2 DIT FFT & Acoustic Analysis (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Uses block-floating-point pure 32-bit Radix-2 DIT butterflies (zero 64-bit
 * multiplies in the inner loop, zero precision loss on quiet signals, UB-free
 * overflow guard) and 32-bit squared-magnitude peak/pool detection.
 */
#include "t3_fft.h"

#include <math.h>
#include <string.h>

/* Flash-resident half-wave Q15 cosine LUT: round(32767 * cos(pi * k / 256)), k = 0..256.
 * Shared across N = 64, 128, 256, 512 for both twiddle factors and Hann windowing (0 B RAM). */
static const int16_t k_cos_q15[257] = {
     32767,  32765,  32757,  32745,  32728,  32705,  32678,  32646,  32609,  32567,  32521,  32469,
     32412,  32351,  32285,  32213,  32137,  32057,  31971,  31880,  31785,  31685,  31580,  31470,
     31356,  31237,  31113,  30985,  30852,  30714,  30571,  30424,  30273,  30117,  29956,  29791,
     29621,  29447,  29268,  29085,  28898,  28706,  28510,  28310,  28105,  27896,  27683,  27466,
     27245,  27019,  26790,  26556,  26319,  26077,  25832,  25582,  25329,  25072,  24811,  24547,
     24279,  24007,  23731,  23452,  23170,  22884,  22594,  22301,  22005,  21705,  21403,  21096,
     20787,  20475,  20159,  19841,  19519,  19195,  18868,  18537,  18204,  17869,  17530,  17189,
     16846,  16499,  16151,  15800,  15446,  15090,  14732,  14372,  14010,  13645,  13279,  12910,
     12539,  12167,  11793,  11417,  11039,  10659,  10278,   9896,   9512,   9126,   8739,   8351,
      7962,   7571,   7179,   6786,   6393,   5998,   5602,   5205,   4808,   4410,   4011,   3612,
      3212,   2811,   2410,   2009,   1608,   1206,    804,    402,      0,   -402,   -804,  -1206,
     -1608,  -2009,  -2410,  -2811,  -3212,  -3612,  -4011,  -4410,  -4808,  -5205,  -5602,  -5998,
     -6393,  -6786,  -7179,  -7571,  -7962,  -8351,  -8739,  -9126,  -9512,  -9896, -10278, -10659,
    -11039, -11417, -11793, -12167, -12539, -12910, -13279, -13645, -14010, -14372, -14732, -15090,
    -15446, -15800, -16151, -16499, -16846, -17189, -17530, -17869, -18204, -18537, -18868, -19195,
    -19519, -19841, -20159, -20475, -20787, -21096, -21403, -21705, -22005, -22301, -22594, -22884,
    -23170, -23452, -23731, -24007, -24279, -24547, -24811, -25072, -25329, -25582, -25832, -26077,
    -26319, -26556, -26790, -27019, -27245, -27466, -27683, -27896, -28105, -28310, -28510, -28706,
    -28898, -29085, -29268, -29447, -29621, -29791, -29956, -30117, -30273, -30424, -30571, -30714,
    -30852, -30985, -31113, -31237, -31356, -31470, -31580, -31685, -31785, -31880, -31971, -32057,
    -32137, -32213, -32285, -32351, -32412, -32469, -32521, -32567, -32609, -32646, -32678, -32705,
    -32728, -32745, -32757, -32765, -32767
};

static inline int32_t fft_cos_q15(uint32_t idx512)
{
    idx512 &= 511U;
    return (idx512 <= 256U) ? (int32_t)k_cos_q15[idx512] : (int32_t)k_cos_q15[512U - idx512];
}

static inline int32_t fft_sin_q15(uint32_t idx512)
{
    /* sin(theta) = cos(theta - pi/2) */
    return fft_cos_q15((idx512 - 128U) & 511U);
}

static inline uint32_t bit_reverse(uint32_t x, uint32_t bits)
{
    uint32_t r = 0U;
    for (uint32_t i = 0U; i < bits; i++) {
        r = (r << 1) | (x & 1U);
        x >>= 1;
    }
    return r;
}

int t3_fft_is_valid_size(uint16_t n)
{
    return (n == 64U || n == 128U || n == 256U || n == 512U) ? 1 : 0;
}

const char *t3_fft_window_name(uint8_t window)
{
    return (window == (uint8_t)T3_FFT_WIN_RECT) ? "RECT" : "HANN";
}

uint8_t t3_fft_compute_dbrel(const int16_t *samples, uint16_t count)
{
    if (!samples || count == 0U) return 0U;

    int32_t sum = 0;
    for (uint16_t i = 0U; i < count; i++) {
        sum += (int32_t)samples[i];
    }
    int32_t mean = sum / (int32_t)count;

    uint64_t sum_sq = 0ULL;
    for (uint16_t i = 0U; i < count; i++) {
        int32_t v = (int32_t)samples[i] - mean;
        sum_sq += (uint64_t)((int64_t)v * (int64_t)v);
    }

    float rms = sqrtf((float)sum_sq / (float)count);
    int db = 0;
    if (rms >= 1.0f) {
        db = (int)(20.0f * log10f(rms) + 14.0f);
    }
    if (db < 0) db = 0;
    if (db > 105) db = 105;
    return (uint8_t)db;
}

int t3_fft_compute(const int16_t *samples,
                   uint16_t n,
                   uint16_t sample_rate,
                   uint8_t window,
                   t3_fft_work_t *work,
                   t3_fft_result_t *out)
{
    if (!samples || !work || !out || sample_rate == 0U || !t3_fft_is_valid_size(n)) {
        return -1;
    }

    uint32_t log2n = 6U;
    if (n == 128U)      log2n = 7U;
    else if (n == 256U) log2n = 8U;
    else if (n == 512U) log2n = 9U;

    /* 1. Compute DC mean */
    int32_t sum = 0;
    for (uint16_t i = 0U; i < n; i++) {
        sum += (int32_t)samples[i];
    }
    int32_t mean = sum / (int32_t)n;

    uint32_t win_step = 512U / (uint32_t)n;
    int use_hann = (window == (uint8_t)T3_FFT_WIN_HANN);

    /* 2. Remove DC, apply optional Q15 Hann window, and bit-reverse into work buffers.
     * Pre-shift by 1 bit only if any sample exceeds +-16383 so block-FP stays UB-free. */
    int32_t max_abs = 0;
    for (uint32_t i = 0U; i < (uint32_t)n; i++) {
        int32_t v = (int32_t)samples[i] - mean;

        if (use_hann) {
            int32_t w_q15 = (32767 - fft_cos_q15(i * win_step)) >> 1;
            /* |v| <= 65535, w_q15 <= 32767 -> clamp v to [-32767, 32767] for pure 32-bit mul */
            if (v >  32767) v =  32767;
            if (v < -32767) v = -32767;
            v = (v * w_q15) >> 15;
        }
        int32_t av = (v < 0) ? -v : v;
        if (av > max_abs) max_abs = av;

        uint32_t rev = bit_reverse(i, log2n);
        work->re[rev] = v;
        work->im[rev] = 0;
    }

    /* 3. Block-floating-point pure 32-bit Radix-2 DIT butterflies.
     * Before each stage, if max(|re|,|im|) > 16383, right-shift the array by 1 (tracking
     * block_shift). Because each stage can grow complex magnitude by at most 2x, one
     * conditional shift per stage keeps complex magnitude <= 32767 after the shift, so
     * |wr*vr +- wi*vi| <= 32767 * 32767 = 1.07e9 < INT32_MAX (UB-free 32-bit multiplies). */
    uint32_t block_shift = 0U;
    for (uint32_t len = 2U; len <= (uint32_t)n; len <<= 1) {
        if (max_abs > 16383) {
            for (uint32_t k = 0U; k < (uint32_t)n; k++) {
                work->re[k] >>= 1;
                work->im[k] >>= 1;
            }
            block_shift++;
        }
        max_abs = 0;
        uint32_t half = len >> 1;
        uint32_t tw_step = 512U / len;

        /* Outer loop over twiddle index j hoists cos/sin lookup out of base loop */
        for (uint32_t j = 0U; j < half; j++) {
            uint32_t ang = j * tw_step;
            int32_t wr = fft_cos_q15(ang);
            int32_t wi = -fft_sin_q15(ang); /* exp(-j * 2*pi*j/len) */

            for (uint32_t base = 0U; base < (uint32_t)n; base += len) {
                uint32_t i0 = base + j;
                uint32_t i1 = i0 + half;
                int32_t ur = work->re[i0];
                int32_t ui = work->im[i0];
                int32_t vr = work->re[i1];
                int32_t vi = work->im[i1];

                int32_t tr = (wr * vr - wi * vi) >> 15;
                int32_t ti = (wr * vi + wi * vr) >> 15;

                int32_t nr0 = ur + tr;
                int32_t ni0 = ui + ti;
                int32_t nr1 = ur - tr;
                int32_t ni1 = ui - ti;

                work->re[i0] = nr0;
                work->im[i0] = ni0;
                work->re[i1] = nr1;
                work->im[i1] = ni1;

                int32_t a0 = (nr0 < 0) ? -nr0 : nr0;
                int32_t a1 = (ni0 < 0) ? -ni0 : ni0;
                int32_t a2 = (nr1 < 0) ? -nr1 : nr1;
                int32_t a3 = (ni1 < 0) ? -ni1 : ni1;
                if (a0 > max_abs) max_abs = a0;
                if (a1 > max_abs) max_abs = a1;
                if (a2 > max_abs) max_abs = a2;
                if (a3 > max_abs) max_abs = a3;
            }
        }
    }

    /* Final right-shift if any bin exceeds 32767 so re*re + im*im fits in uint32_t */
    if (max_abs > 32767) {
        for (uint32_t k = 0U; k <= (uint32_t)(n >> 1); k++) {
            work->re[k] >>= 1;
            work->im[k] >>= 1;
        }
        block_shift++;
    }

    /* 4. Squared magnitudes (pure 32-bit uint32_t, zero sqrtf in 256-bin scan) */
    uint16_t half_n = (uint16_t)(n >> 1);
    float scale = ((use_hann ? 4.0f : 2.0f) * (float)(1U << block_shift)) / (float)n;
    work->mag_scale = scale;

    uint16_t peak_bin = 0U;
    uint32_t peak_sq = 0U;
    for (uint16_t k = 1U; k <= half_n; k++) {
        int32_t r = work->re[k];
        int32_t im = work->im[k];
        uint32_t sq = (uint32_t)(r * r) + (uint32_t)(im * im);
        work->mag_sq[k] = sq;
        if (k < half_n && sq > peak_sq) {
            peak_sq = sq;
            peak_bin = k;
        }
    }

    /* 5. Parabolic interpolation around peak bin (only 3 sqrtf calls total!) */
    uint32_t peak_hz_deci = 0U;
    float peak_mag = (peak_sq > 0U) ? (sqrtf((float)peak_sq) * scale) : 0.0f;
    if (peak_bin > 0U && peak_mag >= 4.0f) {
        float delta = 0.0f;
        if (peak_bin > 1U && peak_bin + 1U < half_n) {
            float a = sqrtf((float)work->mag_sq[peak_bin - 1U]);
            float b = sqrtf((float)work->mag_sq[peak_bin]);
            float c = sqrtf((float)work->mag_sq[peak_bin + 1U]);
            float denom = a - 2.0f * b + c;
            if (denom < -1e-6f || denom > 1e-6f) {
                delta = 0.5f * (a - c) / denom;
                if (delta < -0.5f) delta = -0.5f;
                if (delta >  0.5f) delta =  0.5f;
            }
        }
        float hz = ((float)peak_bin + delta) * (float)sample_rate / (float)n;
        if (hz < 0.0f) hz = 0.0f;
        peak_hz_deci = (uint32_t)(hz * 10.0f + 0.5f);
    } else {
        peak_bin = 0U;
    }

    /* 6. Map positive bins 1..N/2 into 64 display columns (0..100 log scale) using fast
     * integer log2 (clz + 4-bit fractional LUT -> ~0.1 dB accuracy, zero libm calls). */
    static const uint8_t k_log2_frac16[16] = {
          0,  22,  43,  64,  82, 100, 117, 133,
        149, 164, 178, 192, 206, 219, 231, 244
    };
    int32_t offset_q8 = (int32_t)((32.0f * log10f(scale) - 10.0f) * 256.0f);
    uint8_t bins64[T3_FFT_BINS_DISPLAY];
    for (uint32_t b = 0U; b < T3_FFT_BINS_DISPLAY; b++) {
        uint32_t sq = 0U;
        if (half_n >= T3_FFT_BINS_DISPLAY) {
            uint32_t stride = (uint32_t)half_n / T3_FFT_BINS_DISPLAY;
            uint32_t k0 = 1U + b * stride;
            for (uint32_t j = 0U; j < stride; j++) {
                uint32_t k = k0 + j;
                if (k <= (uint32_t)half_n && work->mag_sq[k] > sq) {
                    sq = work->mag_sq[k];
                }
            }
        } else {
            uint32_t k = 1U + (b >> 1);
            if (k > (uint32_t)half_n) k = (uint32_t)half_n;
            sq = work->mag_sq[k];
        }

        int32_t pct = 0;
        if (sq > 0U) {
            uint32_t msb = 31U - (uint32_t)__builtin_clz(sq);
            uint32_t frac = (msb >= 4U) ? ((sq >> (msb - 4U)) & 0x0FU)
                                        : ((sq << (4U - msb)) & 0x0FU);
            int32_t log2_q8 = (int32_t)((msb << 8) + (uint32_t)k_log2_frac16[frac]);
            /* 16 * log10(2) = 4.81648 -> (log2_q8 * 1233) >> 8 gives 4.8164 * log2 in Q8 */
            pct = (((log2_q8 * 1233) >> 8) + offset_q8) >> 8;
        }
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        bins64[b] = (uint8_t)pct;
    }

    out->seq++;
    out->peak_hz_deci = peak_hz_deci;
    out->fft_size     = n;
    out->sample_rate  = sample_rate;
    out->window       = use_hann ? (uint8_t)T3_FFT_WIN_HANN : (uint8_t)T3_FFT_WIN_RECT;
    out->valid        = 1U;
    memcpy(out->bins64, bins64, sizeof(out->bins64));
    return 0;
}

void t3_fft_bins64_to_32(const uint8_t bins64[T3_FFT_BINS_DISPLAY],
                         uint8_t bins32[T3_FFT_BINS_SCPI])
{
    if (!bins64 || !bins32) return;
    for (uint32_t i = 0U; i < T3_FFT_BINS_SCPI; i++) {
        uint8_t a = bins64[i * 2U];
        uint8_t b = bins64[i * 2U + 1U];
        bins32[i] = (a >= b) ? a : b;
    }
}
