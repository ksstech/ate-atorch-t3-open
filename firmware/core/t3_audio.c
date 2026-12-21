/*
 * ATORCH T3 Open Firmware — Dedicated Audio, FFT & Capture Owner Task (t3_audio)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "system/includes.h"
#include "t3_audio.h"
#include "t3_sampler.h"
#include "t3_mic.h"
#include "t3_bsp.h"
#include "t3_ui.h"
#include "t3_ble_scpi.h"
#include "t3_evlog.h"

#include <stdlib.h>
#include <string.h>

extern unsigned long jiffies_msec(void);
extern unsigned long jiffies_usec(void);
extern int jiffies_usec2offset(unsigned long begin, unsigned long end);

/* Static BSS buffers owned exclusively by t3_audio (zero multi-task races — R2-1) */
static t3_fft_work_t   s_fft_work;
static int16_t         s_fft_pcm[T3_FFT_MAX_N];
static t3_fft_result_t s_fft_res;
static uint32_t        s_fft_res_ms    = 0;
static uint32_t        s_last_snap_seq = 0;

/* C-P2-1 / B-1: Encoder scratch placed in BR35 locked D-cache SRAM (.dcache_bss, ways 1..3).
 * The 8,192 B 16-bank audio ping-pong pool lives in t3_bsp.c (.dcache_bss) and is also the
 * target of DIAG:DCAChe:FILL/CHECk (removing the former unused s_cap_dcache_buf saves 4 KiB). */
static int16_t s_cap_blk_pcm[T3_AUD_CAP_ADPCM_BLOCK_SMP]
    __attribute__((section(".dcache_bss"), aligned(4)));
static uint8_t s_cap_enc_tmp[T3_AUD_CAP_DATA_PAYLOAD_MAX]
    __attribute__((section(".dcache_bss"), aligned(4)));
static uint8_t s_cap_pkt_tmp[T3_AUD_CAP_PKT_SIZE]
    __attribute__((section(".dcache_bss"), aligned(4)));
static int16_t s_cap_drain_tmp[256]
    __attribute__((section(".dcache_bss"), aligned(4)));
static uint8_t s_tx_peek_buf[T3_AUD_CAP_PKT_SIZE]
    __attribute__((section(".dcache_bss"), aligned(4)));

static OS_MUTEX s_fft_res_mutex;
static OS_MUTEX s_cap_mutex;
static OS_SEM   s_audio_sem;
static OS_SEM   s_fft_done_sem;

static volatile uint8_t  s_inited          = 0;
static volatile uint8_t  s_spec_active     = 0;
static volatile uint8_t  s_fft_on_demand   = 0;
static volatile uint8_t  s_ble_disc_abort  = 0;
static volatile uint8_t  s_cap_hard_abort  = 0;
static volatile int      s_fft_demand_rc   = -200;

/* --- P3 Capture Session State (owned by t3_audio; config guarded by s_cap_mutex) --- */
static t3_aud_pp_t      s_cap_pp; /* P2 Item 6: zero-copy ISR ping-pong block handoff */
static t3_aud_cap_cfg_t s_cap_cfg;
static volatile uint8_t s_cap_state        = (uint8_t)T3_AUD_STATE_IDLE;
static volatile uint8_t s_cap_stop_req     = 0U;
static volatile uint8_t s_cap_tx_done      = 0U;
static uint32_t         s_cap_stop_deadline_ms = 0U;
static uint8_t          s_cap_session      = 0U; /* increments 1..255 wrapping */
static uint16_t         s_cap_seq          = 0U;
static uint16_t         s_cap_srate        = T3_MIC_DEFAULT_SRATE;
static uint8_t          s_cap_active_mode  = (uint8_t)T3_AUD_MODE_ONESHOT;
static uint8_t          s_cap_active_codec = (uint8_t)T3_AUD_CODEC_ADPCM;
static uint8_t          s_cap_aborted      = 0U;
static uint8_t          s_cap_sent_first   = 0U;
static uint32_t         s_cap_start_ms     = 0U;
static uint32_t         s_cap_xfer_start_ms = 0U;
static uint32_t         s_cap_last_xfer_ms = 0U;
static uint32_t         s_cap_target_smp   = 0U;
static uint32_t         s_cap_samples_done = 0U;
static uint32_t         s_cap_bytes_done   = 0U;
static uint32_t         s_cap_drops        = 0U;
static uint16_t         s_cap_blk_fill     = 0U;

/* ONESHOT heap buffer (allocated only while ONESHOT active; <= 53,248 B) */
static uint8_t         *s_oneshot_buf      = NULL;
static uint32_t         s_oneshot_cap      = 0U;
static uint32_t         s_oneshot_len      = 0U;
static uint32_t         s_oneshot_tx_off   = 0U;
static uint8_t          s_oneshot_tx_trail = 0U;
static uint8_t          s_oneshot_tx_sent_start = 0U;

/* STREAM TX packet queue (allocated only while STREAM active; 16 * 238 B + reserved trailer) */
static t3_aud_pkt_slot_t *s_stream_slots   = NULL;
static t3_aud_txq_t       s_stream_txq;
/* Peeked packet cache metadata for t3_scpi Priority-4 non-blocking retry on BLE_BUFFER_FULL */
static uint16_t         s_tx_peek_len      = 0U;
static uint8_t          s_tx_peek_is_trail = 0U;

#define WAKE_RING_CAP    128U
#define STACK_PAINT_WDS  384U
#define STACK_PAINT_PAT  0xA5A5A5A5UL
static volatile uint8_t   s_wake_probe_en   = 0;
static volatile uint8_t   s_bench_req       = 0;
static OS_SEM             s_bench_done_sem;
static uint32_t           s_bench_us[4]     = {0};
static uint32_t           s_wake_ring[WAKE_RING_CAP];
static volatile uint32_t  s_wake_cnt        = 0;
static volatile uint32_t  s_wake_max_us     = 0;
static volatile uint32_t  s_irq_coalesced   = 0;
static volatile uint32_t  s_stack_bytes_max = 0;
static volatile uintptr_t s_sp_base         = 0;
static volatile uintptr_t s_paint_lo        = 0;
static volatile uintptr_t s_paint_hi        = 0;

static volatile uint8_t       s_irq_pending = 0;
static volatile unsigned long s_last_irq_us = 0UL;

/* Called from hardware audio DMA IRQ (IRQ_AUDIO_IDX=89).
 * P2 Item 6 / B-1: zero-copy bank pointer + sequence-tag push + os_sem_post ONLY. */
static void audio_irq_hook(unsigned long irq_us, const s16 *pcm, u16 count, u32 seq)
{
    uint8_t cap_rec = (s_cap_state == (uint8_t)T3_AUD_STATE_REC) ? 1U : 0U;
    if (cap_rec && pcm && count > 0U) {
        (void)t3_aud_pp_push_isr(&s_cap_pp, pcm, count, seq);
    }

    uint8_t want_wake = (s_spec_active || cap_rec) ? 1U : 0U;
    if (s_wake_probe_en) {
        want_wake = 1U;
    }
    if (want_wake) {
        if (s_irq_pending == 0U) {
            s_last_irq_us = irq_us;
            s_irq_pending = 1U;
            os_sem_post(&s_audio_sem);
        } else {
            s_irq_coalesced++;
        }
    }
}

static __attribute__((noinline)) void audio_stack_paint(void)
{
    volatile uint32_t guard[STACK_PAINT_WDS];
    for (uint32_t i = 0U; i < STACK_PAINT_WDS; i++) {
        guard[i] = STACK_PAINT_PAT;
    }
    uintptr_t a = (uintptr_t)&guard[0];
    uintptr_t b = (uintptr_t)&guard[STACK_PAINT_WDS - 1U];
    s_paint_lo = (a < b) ? a : b;
    s_paint_hi = (a < b) ? b : a;
}

static __attribute__((noinline)) void audio_stack_measure(void)
{
    volatile uint32_t top_marker = 0;
    uintptr_t lo = s_paint_lo;
    uintptr_t hi = (uintptr_t)&top_marker;
    if (lo == 0U || hi <= lo + 32U) {
        return;
    }
    uintptr_t limit = hi - 32U;
    volatile const uint32_t *p = (volatile const uint32_t *)lo;
    uintptr_t cur = lo;
    while (cur < limit) {
        if (*p != STACK_PAINT_PAT) {
            break;
        }
        p++;
        cur += sizeof(uint32_t);
    }
    uintptr_t top = s_sp_base + 96U;
    if (top > cur) {
        uint32_t used = (uint32_t)(top - cur);
        if (used > s_stack_bytes_max) {
            s_stack_bytes_max = used;
        }
    }
}

/* --- Capture encoding & lifecycle helpers (called exclusively inside t3_audio) --- */

static uint16_t encode_block_to_payload(const int16_t *pcm, uint16_t cnt, uint8_t codec,
                                        uint8_t *out, uint16_t out_cap)
{
    if (cnt == 0U) return 0U;
    if (codec == (uint8_t)T3_AUD_CODEC_ADPCM) {
        return t3_ima_encode_block(pcm, cnt, out, out_cap);
    }
    uint16_t need = (uint16_t)(cnt * 2U);
    if (need > out_cap) return 0U;
    for (uint16_t i = 0U; i < cnt; i++) {
        uint16_t u = (uint16_t)pcm[i];
        out[i * 2U]      = (uint8_t)(u & 0xFFU);
        out[i * 2U + 1U] = (uint8_t)((u >> 8) & 0xFFU);
    }
    return need;
}

static void emit_block(const int16_t *pcm, uint16_t cnt)
{
    if (cnt == 0U) return;
    uint16_t plen = encode_block_to_payload(pcm, cnt, s_cap_active_codec,
                                            s_cap_enc_tmp, sizeof(s_cap_enc_tmp));
    if (plen == 0U) return;

    if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        if (s_oneshot_buf && (s_oneshot_len + plen) <= s_oneshot_cap) {
            memcpy(s_oneshot_buf + s_oneshot_len, s_cap_enc_tmp, plen);
            s_oneshot_len    += plen;
            s_cap_bytes_done  = s_oneshot_len;
            s_cap_samples_done += cnt;
        }
    } else {
        uint8_t flags = (s_cap_active_codec == (uint8_t)T3_AUD_CODEC_ADPCM)
                            ? T3_AUD_FLAG_CODEC_ADPCM : 0U;
        if (!s_cap_sent_first) {
            flags |= T3_AUD_FLAG_START;
            s_cap_sent_first = 1U;
        }
        if (s_cap_pp.drop_sticky || s_stream_txq.drop_sticky) {
            flags |= T3_AUD_FLAG_DROPPED_BEFORE;
            s_cap_pp.drop_sticky     = 0U;
            s_stream_txq.drop_sticky = 0U;
        }
        uint16_t pkt_len = t3_aud_pack_data(s_cap_pkt_tmp, sizeof(s_cap_pkt_tmp),
                                            s_cap_seq++, s_cap_session, flags,
                                            s_cap_srate, s_cap_enc_tmp, plen);
        if (pkt_len > 0U) {
            if (t3_aud_txq_push_data(&s_stream_txq, s_cap_pkt_tmp, pkt_len)) {
                s_cap_bytes_done += pkt_len;
                t3_ble_scpi_wake_tx();
            }
            s_cap_samples_done += cnt;
            s_cap_drops = s_cap_pp.overruns + s_stream_txq.tx_drops;
        }
    }
}

static void finish_recording_to_sending(uint8_t aborted)
{
    t3_aud_pp_stop(&s_cap_pp);
    /* Flush any residual samples in s_cap_blk_pcm */
    if (s_cap_blk_fill > 0U) {
        emit_block(s_cap_blk_pcm, s_cap_blk_fill);
        s_cap_blk_fill = 0U;
    }
    s_cap_aborted = aborted;
    s_cap_drops   = s_cap_pp.overruns + s_stream_txq.tx_drops;

    if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        /* R3-1: transition REC -> SENDING only after capture completes; start TX at seq=0 */
        s_oneshot_tx_off        = 0U;
        s_oneshot_tx_trail      = 0U;
        s_oneshot_tx_sent_start = 0U;
        s_cap_seq               = 0U;
        s_cap_xfer_start_ms     = (uint32_t)jiffies_msec();
        s_cap_tx_done           = 0U;
        s_tx_peek_len           = 0U;
        s_cap_state             = (uint8_t)T3_AUD_STATE_SENDING;
        t3_ble_scpi_wake_tx();
    } else {
        /* R3-4: place END/ABORT trailer into dedicated reserved slot (never dropped) */
        uint8_t tflags = T3_AUD_FLAG_END | (aborted ? T3_AUD_FLAG_ABORT : 0U);
        if (s_cap_active_codec == (uint8_t)T3_AUD_CODEC_ADPCM) {
            tflags |= T3_AUD_FLAG_CODEC_ADPCM;
        }
        if (s_cap_pp.drop_sticky || s_stream_txq.drop_sticky) {
            tflags |= T3_AUD_FLAG_DROPPED_BEFORE;
            s_cap_pp.drop_sticky     = 0U;
            s_stream_txq.drop_sticky = 0U;
        }
        uint8_t trail[T3_AUD_CAP_TRAILER_LEN];
        t3_aud_pack_trailer(trail, s_cap_seq++, s_cap_session, tflags,
                            s_cap_srate, s_cap_samples_done);
        t3_aud_txq_set_trailer(&s_stream_txq, trail);
        s_cap_xfer_start_ms = s_cap_start_ms;
        s_cap_tx_done       = 0U;
        s_cap_stop_deadline_ms = (uint32_t)jiffies_msec() + 2000U;
        s_cap_state         = (uint8_t)T3_AUD_STATE_SENDING;
        t3_ble_scpi_wake_tx();
    }
}

static void cleanup_capture_to_idle(uint8_t ble_disconnected)
{
    t3_aud_pp_stop(&s_cap_pp);
    os_mutex_pend(&s_cap_mutex, 0);
    s_cap_state = (uint8_t)T3_AUD_STATE_IDLE;
    __asm__ volatile("" ::: "memory");

    uint32_t now_ms = (uint32_t)jiffies_msec();
    if (!ble_disconnected && s_cap_xfer_start_ms > 0U) {
        s_cap_last_xfer_ms = now_ms - s_cap_xfer_start_ms;
    }
    s_cap_drops = s_cap_pp.overruns + s_stream_txq.tx_drops;

    if (s_oneshot_buf) {
        free(s_oneshot_buf);
        s_oneshot_buf = NULL;
    }
    if (s_stream_slots) {
        free(s_stream_slots);
        s_stream_slots = NULL;
    }
    t3_aud_txq_init(&s_stream_txq, NULL, 0U);
    s_oneshot_cap  = 0U;
    s_oneshot_len  = 0U;
    s_cap_blk_fill = 0U;
    s_tx_peek_len  = 0U;
    s_cap_stop_req = 0U;
    s_cap_tx_done  = 0U;
    s_cap_stop_deadline_ms = 0U;
    uint32_t smp_done = s_cap_samples_done;
    int32_t v2 = ble_disconnected ? -1 : (int32_t)s_cap_last_xfer_ms;
    os_mutex_post(&s_cap_mutex);

    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "AUDCAP_STOP",
                               (int32_t)smp_done, v2);
}

/* Drain all queued ping-pong banks until empty (P1-R2 carried rule). */
static void drain_capture_ring_all(void)
{
    uint16_t blk_sz = (s_cap_active_codec == (uint8_t)T3_AUD_CODEC_ADPCM)
                          ? T3_AUD_CAP_ADPCM_BLOCK_SMP
                          : T3_AUD_CAP_PCM16_BLOCK_SMP;
    const volatile u32 *bsp_wr = t3_bsp_audio_pp_wr_ptr();
    uint32_t got;
    while ((got = t3_aud_pp_pop_copy(&s_cap_pp, s_cap_drain_tmp, 256U, bsp_wr)) > 0U) {
        uint32_t off = 0U;
        while (off < got) {
            uint32_t rem_target = (s_cap_samples_done + s_cap_blk_fill < s_cap_target_smp)
                                      ? (s_cap_target_smp - (s_cap_samples_done + s_cap_blk_fill))
                                      : 0U;
            if (rem_target == 0U) {
                finish_recording_to_sending(0U);
                return;
            }
            uint32_t space = (uint32_t)(blk_sz - s_cap_blk_fill);
            uint32_t take  = got - off;
            if (take > space)      take = space;
            if (take > rem_target) take = rem_target;
            memcpy(&s_cap_blk_pcm[s_cap_blk_fill], &s_cap_drain_tmp[off], take * sizeof(int16_t));
            s_cap_blk_fill = (uint16_t)(s_cap_blk_fill + take);
            off += take;

            if (s_cap_blk_fill >= blk_sz) {
                emit_block(s_cap_blk_pcm, s_cap_blk_fill);
                s_cap_blk_fill = 0U;
            }
            if ((s_cap_samples_done + s_cap_blk_fill) >= s_cap_target_smp) {
                finish_recording_to_sending(0U);
                return;
            }
        }
    }
    s_cap_drops = s_cap_pp.overruns + s_stream_txq.tx_drops;
}

/* Compute one FFT frame inside t3_audio using current MIC config. */
static int compute_fft_once(uint8_t allow_same_seq)
{
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);
    if (!mic.enabled) {
        return -221;
    }

    uint16_t n = mic.fft_size;
    if (!t3_fft_is_valid_size(n)) {
        n = T3_MIC_DEFAULT_FFT_SIZE;
    }

    u32 seq = 0;
    if (t3_bsp_audio_get_snapshot(s_fft_pcm, n, &seq) != 0) {
        return -221;
    }
    if (!allow_same_seq && seq == s_last_snap_seq && s_fft_res.valid &&
        s_fft_res.fft_size == n && s_fft_res.sample_rate == mic.sample_rate &&
        s_fft_res.window == mic.fft_window) {
        return 0;
    }

    t3_fft_result_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.seq = s_fft_res.seq;

    if (t3_fft_compute(s_fft_pcm, n, mic.sample_rate, mic.fft_window, &s_fft_work, &tmp) != 0) {
        return -200;
    }

    os_mutex_pend(&s_fft_res_mutex, 0);
    s_fft_res       = tmp;
    s_fft_res_ms    = (uint32_t)jiffies_msec();
    s_last_snap_seq = seq;
    os_mutex_post(&s_fft_res_mutex);
    return 0;
}

static void audio_task(void *priv)
{
    (void)priv;
    volatile uint32_t stack_entry_anchor = 0;
    s_sp_base = (uintptr_t)&stack_entry_anchor;
    audio_stack_paint();
    uint32_t last_spec_ms = 0;

    for (;;) {
        uint32_t tmo = t3_audio_pend_ticks(s_cap_state);
        (void)os_sem_pend(&s_audio_sem, (int)tmo);

        if (s_irq_pending) {
            unsigned long t_irq = s_last_irq_us;
            __asm__ volatile("" ::: "memory");
            s_irq_pending = 0U;
            int du = jiffies_usec2offset(t_irq, jiffies_usec());
            if (du >= 0) {
                uint32_t wake_us = (uint32_t)du;
                uint32_t idx = s_wake_cnt;
                s_wake_ring[idx & (WAKE_RING_CAP - 1U)] = wake_us;
                s_wake_cnt = idx + 1U;
                if (wake_us > s_wake_max_us) {
                    s_wake_max_us = wake_us;
                }
            }
        }

        /* P2-01 / P3-02 / P3-03: immediate capture hard-abort on BLE disconnect,
         * *RST, audio CCCD off, or fatal notify error (never waits for t3_scpi TX pump). */
        if (s_ble_disc_abort || s_cap_hard_abort) {
            uint8_t is_disc = s_ble_disc_abort;
            s_ble_disc_abort = 0U;
            s_cap_hard_abort = 0U;
            if (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) {
                cleanup_capture_to_idle(is_disc);
            }
        }

        /* P3 capture consumer (always drains whole ring before any SPEC FFT!) */
        if (s_cap_state == (uint8_t)T3_AUD_STATE_REC) {
            drain_capture_ring_all();

            if (s_cap_state == (uint8_t)T3_AUD_STATE_REC) {
                uint32_t now_ms = (uint32_t)jiffies_msec();
                if (s_cap_stop_req) {
                    s_cap_stop_req = 0U;
                    finish_recording_to_sending(0U);
                } else if (!t3_ui_is_rec_armed(NULL)) {
                    /* C1 / R2-4: 30-min arm expiry mid-capture -> abort cleanly with END|ABORT */
                    finish_recording_to_sending(1U);
                } else if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_STREAM &&
                           (uint32_t)(now_ms - s_cap_start_ms) >= T3_AUD_CAP_STREAM_MAX_MS) {
                    /* R2-4: 300 s STREAM safety ceiling */
                    finish_recording_to_sending(0U);
                }
            }
        } else if (s_cap_state == (uint8_t)T3_AUD_STATE_SENDING) {
            uint32_t now_ms = (uint32_t)jiffies_msec();
            if (s_cap_tx_done) {
                cleanup_capture_to_idle(0U);
            } else if (s_cap_stop_req) {
                /* P3-04: STOP during SENDING emits END|ABORT (ONESHOT) or flushes queued
                 * trailer (STREAM) under a 2 s hard-abort deadline so SENDING never hangs. */
                s_cap_stop_req = 0U;
                if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT && !s_cap_aborted) {
                    os_mutex_pend(&s_cap_mutex, 0);
                    s_cap_aborted    = 1U;
                    s_oneshot_tx_off = s_oneshot_len;
                    if (!s_tx_peek_is_trail) {
                        s_tx_peek_len = 0U;
                    }
                    os_mutex_post(&s_cap_mutex);
                }
                if (s_cap_stop_deadline_ms == 0U) {
                    s_cap_stop_deadline_ms = now_ms + 2000U;
                }
                t3_ble_scpi_wake_tx();
            } else if (!t3_ui_is_rec_armed(NULL) &&
                       s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT &&
                       !s_cap_aborted) {
                os_mutex_pend(&s_cap_mutex, 0);
                s_cap_aborted    = 1U;
                s_oneshot_tx_off = s_oneshot_len;
                if (!s_tx_peek_is_trail) {
                    s_tx_peek_len = 0U;
                }
                os_mutex_post(&s_cap_mutex);
                if (s_cap_stop_deadline_ms == 0U) {
                    s_cap_stop_deadline_ms = now_ms + 2000U;
                }
                t3_ble_scpi_wake_tx();
            } else if (s_cap_stop_deadline_ms != 0U &&
                       (int32_t)(now_ms - s_cap_stop_deadline_ms) >= 0) {
                cleanup_capture_to_idle(0U);
            }
        }

        if (s_bench_req) {
            s_bench_req = 0U;
            u32 seq = 0;
            if (t3_bsp_audio_get_snapshot(s_fft_pcm, T3_FFT_MAX_N, &seq) != 0) {
                for (uint16_t i = 0; i < T3_FFT_MAX_N; i++) {
                    s_fft_pcm[i] = ((i & 15U) < 8U) ? 8000 : -8000;
                }
            }
            static const uint16_t k_sizes[4] = {64U, 128U, 256U, 512U};
            t3_fft_result_t bench_res;
            memset(&bench_res, 0, sizeof(bench_res));
            for (int si = 0; si < 4; si++) {
                unsigned long t0 = jiffies_usec();
                (void)t3_fft_compute(s_fft_pcm, k_sizes[si], 48000U,
                                     (uint8_t)T3_FFT_WIN_HANN, &s_fft_work, &bench_res);
                int du = jiffies_usec2offset(t0, jiffies_usec());
                s_bench_us[si] = (du >= 0) ? (uint32_t)du : 0U;
            }
            audio_stack_measure();
            os_sem_post(&s_bench_done_sem);
        }

        if (s_fft_on_demand) {
            s_fft_on_demand = 0U;
            s_fft_demand_rc = compute_fft_once(1U);
            os_sem_post(&s_fft_done_sem);
        }

        uint8_t run_spec = s_spec_active;
        if (s_wake_probe_en) {
            run_spec = 1U;
        }
        if (run_spec) {
            uint32_t now_ms = (uint32_t)jiffies_msec();
            /* Match SPEC FFT cadence to on-screen ~5 Hz refresh while capture is active
             * (avoids wasting 20 Hz FFT CPU at 24 MHz sys_clk that UI cannot draw anyway);
             * back off further to 250 ms if capture ring HWM > 50% (P1-R2 carried rule). */
            uint32_t spec_period = 50U;
            if (s_cap_state == (uint8_t)T3_AUD_STATE_REC) {
                spec_period = (s_cap_pp.hwm_samples > ((T3_AUD_PP_SLOTS * 256U) / 2U)) ? 250U : 200U;
            }
            if ((uint32_t)(now_ms - last_spec_ms) >= spec_period) {
                last_spec_ms = now_ms;
                (void)compute_fft_once(0U);
                audio_stack_measure();
            }
        }
    }
}

int t3_audio_start(void)
{
    if (s_inited) return 0;
    os_mutex_create(&s_fft_res_mutex);
    os_mutex_create(&s_cap_mutex);
    os_sem_create(&s_audio_sem, 0);
    os_sem_create(&s_fft_done_sem, 0);
    os_sem_create(&s_bench_done_sem, 0);
    memset(&s_fft_res, 0, sizeof(s_fft_res));
    t3_aud_pp_init(&s_cap_pp);
    t3_aud_cap_cfg_init(&s_cap_cfg);
    t3_aud_txq_init(&s_stream_txq, NULL, 0U);
    s_inited = 1U;
    t3_bsp_audio_set_irq_hook(audio_irq_hook);
    return task_create(audio_task, NULL, "t3_audio");
}

void t3_audio_set_spec_active(uint8_t active)
{
    s_spec_active = active ? 1U : 0U;
    if (s_spec_active && s_inited) {
        os_sem_post(&s_audio_sem);
    }
}

void t3_audio_on_ble_disconnect(void)
{
    s_ble_disc_abort = 1U;
    if (s_inited) {
        os_sem_post(&s_audio_sem);
    }
}

void t3_audio_invalidate_fft(void)
{
    if (!s_inited) return;
    os_mutex_pend(&s_fft_res_mutex, 0);
    s_fft_res.valid = 0U;
    s_last_snap_seq = 0U;
    os_mutex_post(&s_fft_res_mutex);
}

int t3_audio_peek_fft(t3_fft_result_t *out)
{
    if (!out || !s_inited) return -1;
    os_mutex_pend(&s_fft_res_mutex, 0);
    int ok = (s_fft_res.valid != 0U) ? 0 : -1;
    if (ok == 0) {
        *out = s_fft_res;
    }
    os_mutex_post(&s_fft_res_mutex);
    return ok;
}

uint32_t t3_audio_peek_fft_seq(void)
{
    if (!s_inited) return 0U;
    os_mutex_pend(&s_fft_res_mutex, 0);
    uint32_t seq = (s_fft_res.valid != 0U) ? s_fft_res.seq : 0U;
    os_mutex_post(&s_fft_res_mutex);
    return seq;
}

int t3_audio_query_fft(t3_fft_result_t *out)
{
    if (!out || !s_inited) return -200;

    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);
    if (!mic.enabled) {
        return -221;
    }

    if (s_spec_active) {
        uint32_t now_ms = (uint32_t)jiffies_msec();
        os_mutex_pend(&s_fft_res_mutex, 0);
        if (s_fft_res.valid &&
            s_fft_res.fft_size == mic.fft_size &&
            s_fft_res.sample_rate == mic.sample_rate &&
            s_fft_res.window == mic.fft_window &&
            (uint32_t)(now_ms - s_fft_res_ms) <= 250U) {
            *out = s_fft_res;
            os_mutex_post(&s_fft_res_mutex);
            return 0;
        }
        os_mutex_post(&s_fft_res_mutex);
    }

    os_sem_set(&s_fft_done_sem, 0);
    s_fft_demand_rc = -200;
    s_fft_on_demand = 1U;
    os_sem_post(&s_audio_sem);

    if (os_sem_pend(&s_fft_done_sem, 10) != 0) {
        return -200;
    }
    int rc = s_fft_demand_rc;
    if (rc != 0) {
        return rc;
    }

    os_mutex_pend(&s_fft_res_mutex, 0);
    int valid = (s_fft_res.valid != 0U);
    if (valid) {
        *out = s_fft_res;
    }
    os_mutex_post(&s_fft_res_mutex);
    return valid ? 0 : -221;
}

/* --- P3 Audio Capture Public Control API --- */

int t3_audio_cap_set_mode(uint8_t mode)
{
    if (mode > (uint8_t)T3_AUD_MODE_STREAM) return -224;
    if (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) return -221;
    os_mutex_pend(&s_cap_mutex, 0);
    s_cap_cfg.mode = mode;
    os_mutex_post(&s_cap_mutex);
    return 0;
}

uint8_t t3_audio_cap_get_mode(void) { return s_cap_cfg.mode; }

int t3_audio_cap_set_codec(uint8_t codec)
{
    if (codec > (uint8_t)T3_AUD_CODEC_ADPCM) return -224;
    if (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) return -221;
    os_mutex_pend(&s_cap_mutex, 0);
    s_cap_cfg.codec = codec;
    os_mutex_post(&s_cap_mutex);
    return 0;
}

uint8_t t3_audio_cap_get_codec(void) { return s_cap_cfg.codec; }

int t3_audio_cap_set_duration(uint16_t dur_ms)
{
    if (dur_ms < T3_AUD_CAP_MIN_DUR_MS || dur_ms > T3_AUD_CAP_MAX_DUR_MS) return -222;
    if (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) return -221;
    os_mutex_pend(&s_cap_mutex, 0);
    if (s_cap_cfg.mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        t3_mic_state_t mic;
        t3_sampler_mic_get_info(&mic);
        uint32_t need = t3_aud_cap_oneshot_bytes(mic.sample_rate, s_cap_cfg.codec, dur_ms);
        if (need == 0U || need > T3_AUD_CAP_MAX_BYTES) {
            os_mutex_post(&s_cap_mutex);
            return -222;
        }
    }
    s_cap_cfg.duration_ms = dur_ms;
    os_mutex_post(&s_cap_mutex);
    return 0;
}

uint16_t t3_audio_cap_get_duration(void) { return s_cap_cfg.duration_ms; }

uint8_t t3_audio_cap_get_state(void) { return s_cap_state; }
int     t3_audio_cap_is_active(void) { return (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) ? 1 : 0; }

int t3_audio_cap_start(void)
{
    if (!s_inited) return -200;
    /* N6 lock order: acquire s_cfg_mutex BEFORE s_cap_mutex so no UI/SCPI MIC setter
     * can pass its C2 lock check and mutate SRATe/GAIN/FFT:SIZE/STATe after REC starts.
     * Confirmed: no path acquires s_cfg_mutex while holding s_cap_mutex. */
    t3_sampler_cfg_lock();
    os_mutex_pend(&s_cap_mutex, 0);
    if (s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) {
        os_mutex_post(&s_cap_mutex);
        t3_sampler_cfg_unlock();
        return -221;
    }

    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);
    uint8_t  armed   = t3_ui_is_rec_armed(NULL);
    uint16_t ble_mtu = 23U;
    uint8_t  aud_rdy = t3_ble_scpi_aud_ready(&ble_mtu);
    uint32_t free_hp = (uint32_t)memory_get_size(P_MEMORY_UNUSED);

    uint32_t alloc_bytes = 0U, target_smp = 0U;
    int rc = t3_aud_cap_validate_start(&s_cap_cfg, mic.enabled, mic.sample_rate,
                                       armed, aud_rdy, ble_mtu, free_hp,
                                       t3_aud_cap_stream_ceiling_bps(),
                                       &alloc_bytes, &target_smp);
    if (rc != 0) {
        os_mutex_post(&s_cap_mutex);
        t3_sampler_cfg_unlock();
        return rc;
    }

    /* Allocate dynamic capture buffer and re-verify hard 32 KiB heap floor (C3) */
    if (s_cap_cfg.mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        uint8_t *buf = (uint8_t *)malloc(alloc_bytes);
        if (!buf) {
            os_mutex_post(&s_cap_mutex);
            t3_sampler_cfg_unlock();
            return -200;
        }
        if ((uint32_t)memory_get_size(P_MEMORY_UNUSED) < T3_AUD_CAP_MIN_HEAP_FREE) {
            free(buf);
            os_mutex_post(&s_cap_mutex);
            t3_sampler_cfg_unlock();
            return -200;
        }
        s_oneshot_buf = buf;
        s_oneshot_cap = alloc_bytes;
        s_oneshot_len = 0U;
    } else {
        t3_aud_pkt_slot_t *slots = (t3_aud_pkt_slot_t *)malloc(alloc_bytes);
        if (!slots) {
            os_mutex_post(&s_cap_mutex);
            t3_sampler_cfg_unlock();
            return -200;
        }
        if ((uint32_t)memory_get_size(P_MEMORY_UNUSED) < T3_AUD_CAP_MIN_HEAP_FREE) {
            free(slots);
            os_mutex_post(&s_cap_mutex);
            t3_sampler_cfg_unlock();
            return -200;
        }
        s_stream_slots = slots;
        t3_aud_txq_init(&s_stream_txq, s_stream_slots, T3_AUD_CAP_TX_Q_CAP);
    }

    s_cap_session = (s_cap_session >= 255U) ? 1U : (uint8_t)(s_cap_session + 1U);
    s_cap_seq          = 0U;
    s_cap_srate        = mic.sample_rate;
    s_cap_active_mode  = s_cap_cfg.mode;
    s_cap_active_codec = s_cap_cfg.codec;
    s_cap_aborted      = 0U;
    s_cap_sent_first   = 0U;
    s_cap_target_smp   = target_smp;
    s_cap_samples_done = 0U;
    s_cap_bytes_done   = 0U;
    s_cap_drops        = 0U;
    s_cap_blk_fill     = 0U;
    s_cap_stop_req     = 0U;
    s_cap_tx_done      = 0U;
    s_cap_stop_deadline_ms = 0U;
    s_tx_peek_len      = 0U;
    s_cap_last_xfer_ms = 0U;
    s_cap_xfer_start_ms = 0U;
    s_cap_start_ms     = (uint32_t)jiffies_msec();

    t3_aud_pp_start(&s_cap_pp);
    s_cap_state = (uint8_t)T3_AUD_STATE_REC;
    os_mutex_post(&s_cap_mutex);
    t3_sampler_cfg_unlock();

    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "AUDCAP_STRT",
                               (int32_t)s_cap_srate, (int32_t)s_cap_active_mode);
    os_sem_post(&s_audio_sem);

    /* C1 tactile alert (150 ms blocking haptic with blank_vib=1): run OUTSIDE
     * s_cap_mutex and s_cfg_mutex so t3_audio and UI config writers are never blocked. */
    t3_bsp_motor_buzz_ex(150U, 75U, 1U);
    return 0;
}

void t3_audio_cap_stop(void)
{
    if (!s_inited || s_cap_state == (uint8_t)T3_AUD_STATE_IDLE) return;
    s_cap_stop_req = 1U;
    os_sem_post(&s_audio_sem);
}

void t3_audio_cap_hard_abort(void)
{
    s_cap_hard_abort = 1U;
    if (s_inited) {
        os_sem_post(&s_audio_sem);
    }
}

void t3_audio_cap_get_status(t3_aud_cap_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);
    uint32_t rem_s = 0U;
    out->armed       = t3_ui_is_rec_armed(&rem_s);
    out->arm_rem_sec = rem_s;
    out->state       = s_cap_state;
    out->mode        = (out->state == (uint8_t)T3_AUD_STATE_IDLE) ? s_cap_cfg.mode : s_cap_active_mode;
    out->codec       = (out->state == (uint8_t)T3_AUD_STATE_IDLE) ? s_cap_cfg.codec : s_cap_active_codec;
    out->sample_rate = (out->state == (uint8_t)T3_AUD_STATE_IDLE) ? mic.sample_rate : s_cap_srate;
    out->bytes_done  = s_cap_bytes_done;
    out->samples_done = s_cap_samples_done;
    out->drops       = s_cap_drops;
    out->xfer_ms     = s_cap_last_xfer_ms;
}

/* --- Priority-4 6E400005 TX Consumer Hooks (called exclusively by t3_scpi) --- */

int t3_audio_tx_has_pending(void)
{
    if (s_tx_peek_len > 0U) return 1;
    uint8_t st = s_cap_state;
    if (st == (uint8_t)T3_AUD_STATE_IDLE) return 0;
    if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        return (st == (uint8_t)T3_AUD_STATE_SENDING && !s_cap_tx_done) ? 1 : 0;
    }
    return (s_stream_txq.head != s_stream_txq.tail || s_stream_txq.trailer_valid) ? 1 : 0;
}

uint16_t t3_audio_tx_peek_packet(uint8_t *out, uint16_t out_cap)
{
    if (!out || out_cap < T3_AUD_CAP_TRAILER_LEN || !s_inited) return 0U;
    os_mutex_pend(&s_cap_mutex, 0);
    if (s_tx_peek_len > 0U) {
        uint16_t len = (s_tx_peek_len <= out_cap) ? s_tx_peek_len : 0U;
        if (len > 0U) {
            memcpy(out, s_tx_peek_buf, len);
        }
        os_mutex_post(&s_cap_mutex);
        return len;
    }
    uint8_t st = s_cap_state;
    if (st == (uint8_t)T3_AUD_STATE_IDLE || s_cap_tx_done) {
        os_mutex_post(&s_cap_mutex);
        return 0U;
    }

    if (s_cap_active_mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        if (st != (uint8_t)T3_AUD_STATE_SENDING || !s_oneshot_buf) {
            os_mutex_post(&s_cap_mutex);
            return 0U;
        }
        if (s_oneshot_tx_off < s_oneshot_len) {
            uint32_t rem = s_oneshot_len - s_oneshot_tx_off;
            uint16_t chunk = (rem > T3_AUD_CAP_DATA_PAYLOAD_MAX)
                                 ? (uint16_t)T3_AUD_CAP_DATA_PAYLOAD_MAX
                                 : (uint16_t)rem;
            uint8_t flags = (s_cap_active_codec == (uint8_t)T3_AUD_CODEC_ADPCM)
                                ? T3_AUD_FLAG_CODEC_ADPCM : 0U;
            if (!s_oneshot_tx_sent_start) {
                flags |= T3_AUD_FLAG_START;
                s_oneshot_tx_sent_start = 1U;
            }
            if (s_cap_pp.drop_sticky) {
                flags |= T3_AUD_FLAG_DROPPED_BEFORE;
                s_cap_pp.drop_sticky = 0U;
            }
            s_tx_peek_len = t3_aud_pack_data(s_tx_peek_buf, sizeof(s_tx_peek_buf),
                                             s_cap_seq++, s_cap_session, flags,
                                             s_cap_srate,
                                             s_oneshot_buf + s_oneshot_tx_off, chunk);
            s_oneshot_tx_off += chunk;
            s_tx_peek_is_trail = 0U;
        } else if (!s_oneshot_tx_trail) {
            uint8_t tflags = T3_AUD_FLAG_END | (s_cap_aborted ? T3_AUD_FLAG_ABORT : 0U);
            if (s_cap_active_codec == (uint8_t)T3_AUD_CODEC_ADPCM) {
                tflags |= T3_AUD_FLAG_CODEC_ADPCM;
            }
            s_tx_peek_len = t3_aud_pack_trailer(s_tx_peek_buf, s_cap_seq++, s_cap_session,
                                                tflags, s_cap_srate, s_cap_samples_done);
            s_oneshot_tx_trail = 1U;
            s_tx_peek_is_trail = 1U;
        }
    } else {
        uint8_t is_tr = 0U;
        s_tx_peek_len = t3_aud_txq_pop(&s_stream_txq, s_tx_peek_buf, sizeof(s_tx_peek_buf), &is_tr);
        s_tx_peek_is_trail = is_tr;
    }

    uint16_t ret = 0U;
    if (s_tx_peek_len > 0U && s_tx_peek_len <= out_cap) {
        memcpy(out, s_tx_peek_buf, s_tx_peek_len);
        ret = s_tx_peek_len;
    }
    os_mutex_post(&s_cap_mutex);
    return ret;
}

void t3_audio_tx_consume_packet(void)
{
    if (!s_inited) return;
    os_mutex_pend(&s_cap_mutex, 0);
    uint8_t was_trail = s_tx_peek_is_trail;
    s_tx_peek_len      = 0U;
    s_tx_peek_is_trail = 0U;
    if (was_trail) {
        s_cap_tx_done = 1U;
    }
    os_mutex_post(&s_cap_mutex);
    if (was_trail) {
        os_sem_post(&s_audio_sem);
    }
}

void t3_audio_diag_force_drop(void)
{
    s_cap_pp.overruns++;
    s_cap_pp.drop_sticky = 1U;
    s_cap_drops = s_cap_pp.overruns + s_stream_txq.tx_drops;
}

void t3_audio_diag_get_ring_stats(uint32_t *hwm, uint32_t *ovrn)
{
    if (hwm)  *hwm  = s_cap_pp.hwm_samples;
    if (ovrn) *ovrn = s_cap_pp.overruns;
}

static inline uint32_t dcache_pat(uint32_t idx)
{
    return 0xA55A0000UL ^ (idx * 0x01010001UL);
}

int t3_audio_diag_dcache_fill(uintptr_t *out_addr, uint32_t *out_len)
{
    t3_sampler_cfg_lock();
    if (t3_bsp_audio_is_running() || s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) {
        t3_sampler_cfg_unlock();
        return -221;
    }
    void *pool = NULL;
    u32 pool_len = 0U;
    t3_bsp_audio_get_dcache_pool(&pool, &pool_len);
    volatile uint32_t *w = (volatile uint32_t *)pool;
    const uint32_t n_words = pool ? (pool_len / (uint32_t)sizeof(uint32_t)) : 0U;
    for (uint32_t i = 0U; i < n_words; i++) {
        w[i] = dcache_pat(i);
    }
    t3_sampler_cfg_unlock();
    if (out_addr) *out_addr = (uintptr_t)pool;
    if (out_len)  *out_len  = pool_len;
    return 0;
}

int t3_audio_diag_dcache_check(uintptr_t *out_addr, uint32_t *out_len,
                               uint32_t *out_bad, uint32_t *out_first_bad)
{
    t3_sampler_cfg_lock();
    if (t3_bsp_audio_is_running() || s_cap_state != (uint8_t)T3_AUD_STATE_IDLE) {
        t3_sampler_cfg_unlock();
        return -221;
    }
    void *pool = NULL;
    u32 pool_len = 0U;
    t3_bsp_audio_get_dcache_pool(&pool, &pool_len);
    const volatile uint32_t *w = (const volatile uint32_t *)pool;
    const uint32_t n_words = pool ? (pool_len / (uint32_t)sizeof(uint32_t)) : 0U;
    uint32_t bad = 0U;
    uint32_t first = 0xFFFFFFFFUL;
    for (uint32_t i = 0U; i < n_words; i++) {
        if (w[i] != dcache_pat(i)) {
            if (bad == 0U) first = i;
            bad++;
        }
    }
    t3_sampler_cfg_unlock();
    if (out_addr)      *out_addr      = (uintptr_t)pool;
    if (out_len)       *out_len       = pool_len;
    if (out_bad)       *out_bad       = bad;
    if (out_first_bad) *out_first_bad = first;
    return 0;
}

static uint32_t compute_p99_wake(void)
{
    uint32_t cnt = s_wake_cnt;
    if (cnt == 0U) return 0U;
    uint32_t n = (cnt < WAKE_RING_CAP) ? cnt : WAKE_RING_CAP;
    uint32_t tmp[WAKE_RING_CAP];
    for (uint32_t i = 0U; i < n; i++) {
        tmp[i] = s_wake_ring[i];
    }
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t key = tmp[i];
        int j = (int)i - 1;
        while (j >= 0 && tmp[j] > key) {
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }
    uint32_t idx = (n * 99U) / 100U;
    if (idx >= n) idx = n - 1U;
    return tmp[idx];
}

void t3_audio_diag_set_wake_probe(uint8_t enable)
{
    if (enable) {
        s_wake_cnt      = 0U;
        s_wake_max_us   = 0U;
        s_irq_coalesced = 0U;
        s_irq_pending   = 0U;
        t3_bsp_audio_reset_diag_stats();
    }
    s_wake_probe_en = enable ? 1U : 0U;
    if (enable && s_inited) {
        os_sem_post(&s_audio_sem);
    }
}

static void t3_audio_diag_get_stats(t3_audio_diag_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    u32 icnt = 0, ilast = 0, imax = 0, srlast = 0, srmax = 0, syshz = 0;
    t3_bsp_audio_get_diag_stats(&icnt, &ilast, &imax, &srlast, &srmax, &syshz);
    out->isr_cnt         = icnt;
    out->isr_last_us     = ilast;
    out->isr_max_us      = imax;
    out->srate_last_us   = srlast;
    out->srate_max_us    = srmax;
    out->sys_hz          = syshz;
    out->wake_cnt        = s_wake_cnt;
    out->wake_p99_us     = compute_p99_wake();
    out->wake_max_us     = s_wake_max_us;
    out->wake_coalesced  = s_irq_coalesced;
    out->stack_bytes_max = s_stack_bytes_max;
    out->cap_ring_hwm    = s_cap_pp.hwm_samples;
    out->cap_overruns    = s_cap_pp.overruns;
    for (int i = 0; i < 4; i++) {
        out->fft_us[i] = s_bench_us[i];
    }
}

int t3_audio_diag_run_bench(t3_audio_diag_t *out)
{
    if (!out || !s_inited) return -200;
    os_sem_set(&s_bench_done_sem, 0);
    s_bench_req = 1U;
    os_sem_post(&s_audio_sem);
    if (os_sem_pend(&s_bench_done_sem, 50) != 0) {
        return -200;
    }
    t3_audio_diag_get_stats(out);
    return 0;
}

uint32_t t3_audio_static_ram_bytes(void)
{
    return (uint32_t)(sizeof(s_fft_work) + sizeof(s_fft_pcm) + sizeof(s_fft_res) +
                      sizeof(s_fft_res_mutex) + sizeof(s_cap_mutex) +
                      sizeof(s_audio_sem) + sizeof(s_fft_done_sem) +
                      sizeof(s_tx_peek_buf) + sizeof(s_bench_done_sem) +
                      sizeof(s_bench_us) + sizeof(s_wake_ring));
}
