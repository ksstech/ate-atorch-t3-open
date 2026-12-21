/*
 * ATORCH T3 Open Firmware — Dedicated Audio, FFT & Capture Owner Task (t3_audio)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Single owner of the static FFT work buffer (R2-1), .dcache_bss SPSC capture ring,
 * capture buffers, and audio IRQ wake path (R3-2).
 * Runs at priority 1 + TASK_PRIO_BASE (strictly below t3_sampler, strictly above t3_scpi & t3_ui).
 */
#ifndef T3_AUDIO_H
#define T3_AUDIO_H

#include <stddef.h>
#include <stdint.h>
#include "t3_fft.h"
#include "t3_audio_cap.h"

#ifdef __cplusplus
extern "C" {
#endif

int  t3_audio_start(void);
void t3_audio_set_spec_active(uint8_t active);
void t3_audio_invalidate_fft(void);
/* P2-01 / P3: called directly from btstack disconnect callback (non-blocking). */
void t3_audio_on_ble_disconnect(void);

/* Read cached FFT result (for t3_ui SPEC rendering, non-blocking). */
int      t3_audio_peek_fft(t3_fft_result_t *out);
uint32_t t3_audio_peek_fft_seq(void);

/* SCPI FFT query (MEAS:MIC:FREQ? / MEAS:MIC:SPEC?). */
int  t3_audio_query_fft(t3_fft_result_t *out);

/* --- P3 Audio Capture Control & Status API --- */
int     t3_audio_cap_set_mode(uint8_t mode);
uint8_t t3_audio_cap_get_mode(void);
int     t3_audio_cap_set_codec(uint8_t codec);
uint8_t t3_audio_cap_get_codec(void);
int     t3_audio_cap_set_duration(uint16_t dur_ms);
uint16_t t3_audio_cap_get_duration(void);
int     t3_audio_cap_start(void);
void    t3_audio_cap_stop(void);
/* P3-02 / P3-03: non-blocking hard abort owned by t3_audio (independent of TX pump). */
void    t3_audio_cap_hard_abort(void);
uint8_t t3_audio_cap_get_state(void); /* t3_aud_state_t */
int     t3_audio_cap_is_active(void); /* 1 if REC or SENDING (C2 lock) */
void    t3_audio_cap_get_status(t3_aud_cap_status_t *out);

/* --- Priority-4 6E400005 TX Consumer Hooks (called exclusively by t3_scpi) --- */
int      t3_audio_tx_has_pending(void);
uint16_t t3_audio_tx_peek_packet(uint8_t *out, uint16_t out_cap);
void     t3_audio_tx_consume_packet(void);

typedef struct {
    uint32_t fft_us[4];       /* measured µs for N = 64, 128, 256, 512 */
    uint32_t isr_cnt;
    uint32_t isr_last_us;
    uint32_t isr_max_us;
    uint32_t srate_last_us;
    uint32_t srate_max_us;
    uint32_t wake_cnt;
    uint32_t wake_p99_us;
    uint32_t wake_max_us;
    uint32_t wake_coalesced;
    uint32_t stack_bytes_max; /* true painted stack HWM in bytes (out of 2048 B) */
    uint32_t sys_hz;
    uint32_t cap_ring_hwm;
    uint32_t cap_overruns;
} t3_audio_diag_t;

int  t3_audio_diag_run_bench(t3_audio_diag_t *out);
void t3_audio_diag_set_wake_probe(uint8_t enable);
uint32_t t3_audio_static_ram_bytes(void);
int  t3_audio_diag_dcache_fill(uintptr_t *out_addr, uint32_t *out_len);
int  t3_audio_diag_dcache_check(uintptr_t *out_addr, uint32_t *out_len,
                                uint32_t *out_bad, uint32_t *out_first_bad);
/* P3 Gate #5 & #4: trigger forced capture drop (DROPPED_BEFORE) or immediate arm expiry. */
void t3_audio_diag_force_drop(void);
void t3_audio_diag_get_ring_stats(uint32_t *hwm, uint32_t *ovrn);

#ifdef __cplusplus
}
#endif

#endif /* T3_AUDIO_H */
