/*
 * ATORCH T3 Open Firmware — Audio Capture Engine, IMA-ADPCM & T3A1 Framer (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Pure C99 host-testable core for v0.5 P3:
 *   - CRC-16/CCITT-FALSE ("123456789" -> 0x29B1)
 *   - Per-packet self-contained IMA-ADPCM encoder & decoder (4 B block header + nibbles)
 *   - T3A1 14-byte packet framing (u16 seq, session 1..255, flags, END/ABORT 4 B trailer)
 *   - Lock-free 4,096-sample SPSC PCM ring (drain-all-per-wake, HWM, overrun tracking)
 *   - Capture session config, C1/C2/C3/C6/C7 validation, ONESHOT + STREAM packet state
 */
#ifndef T3_AUDIO_CAP_H
#define T3_AUDIO_CAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Locked C3 ONESHOT buffer cap from P2 Release silicon floor (91,904 B -> 52 KiB) */
#define T3_AUD_CAP_MAX_BYTES         53248U
#define T3_AUD_CAP_MIN_HEAP_FREE     32768U
#define T3_AUD_CAP_RING_SAMPLES      4096U  /* 8,192 B (placed in BR35 .dcache_bss) */

/* Duration & safety bounds */
#define T3_AUD_CAP_MIN_DUR_MS        500U
#define T3_AUD_CAP_MAX_DUR_MS        15000U
#define T3_AUD_CAP_DEFAULT_DUR_MS    5000U
#define T3_AUD_CAP_STREAM_MAX_MS     300000U /* 5-minute STREAM safety ceiling (R2-4) */

/* T3A1 framing constants (single-DLE-PDU 238 B default = 14 B hdr + 224 B payload) */
#define T3_AUD_CAP_HDR_LEN           14U
#define T3_AUD_CAP_DATA_PAYLOAD_MAX  224U
#define T3_AUD_CAP_PKT_SIZE          (T3_AUD_CAP_HDR_LEN + T3_AUD_CAP_DATA_PAYLOAD_MAX) /* 238 B */
#define T3_AUD_CAP_TRAILER_LEN       (T3_AUD_CAP_HDR_LEN + 4U)                          /* 18 B */

/* Samples per full 224 B payload:
 *   ADPCM: 4 B header (1st sample + step_index) + 220 B nibbles (440 samples) = 441 samples
 *   PCM16: 224 / 2 = 112 samples */
#define T3_AUD_CAP_ADPCM_BLOCK_SMP   441U
#define T3_AUD_CAP_PCM16_BLOCK_SMP   112U

/* Reserved STREAM TX packet ring depth (allocated only while STREAM active) */
#define T3_AUD_CAP_TX_Q_CAP          16U

/* T3A1 flags byte */
#define T3_AUD_FLAG_START            (1U << 0)
#define T3_AUD_FLAG_END              (1U << 1)
#define T3_AUD_FLAG_ABORT            (1U << 2)
#define T3_AUD_FLAG_DROPPED_BEFORE   (1U << 3)
#define T3_AUD_FLAG_CODEC_ADPCM      (1U << 7)

typedef enum {
    T3_AUD_MODE_ONESHOT = 0,
    T3_AUD_MODE_STREAM  = 1
} t3_aud_mode_t;

typedef enum {
    T3_AUD_CODEC_PCM16  = 0,
    T3_AUD_CODEC_ADPCM  = 1
} t3_aud_codec_t;

typedef enum {
    T3_AUD_STATE_IDLE    = 0,
    T3_AUD_STATE_REC     = 1,
    T3_AUD_STATE_SENDING = 2
} t3_aud_state_t;

typedef struct {
    int16_t          *buf;
    uint32_t          cap;        /* power-of-2 samples (4096) */
    volatile uint32_t head;       /* written only by ISR producer */
    volatile uint32_t tail;       /* written only by t3_audio consumer */
    volatile uint8_t  accept_isr; /* stop/start fence: ISR writes only when 1 */
    volatile uint32_t overruns;   /* dropped ISR blocks */
    volatile uint32_t hwm;        /* peak sample occupancy */
    volatile uint8_t  drop_sticky;/* set on overrun; cleared when emitted in T3A1 */
} t3_pcm_ring_t;

typedef struct {
    uint8_t  len;
    uint8_t  data[T3_AUD_CAP_PKT_SIZE];
} t3_aud_pkt_slot_t;

/* TX queue with dedicated reserved END/ABORT trailer slot (R3-4: never dropped). */
typedef struct {
    t3_aud_pkt_slot_t *slots;     /* T3_AUD_CAP_TX_Q_CAP slots when STREAM active */
    uint16_t           cap;
    volatile uint16_t  head;
    volatile uint16_t  tail;
    volatile uint32_t  tx_drops;
    volatile uint8_t   drop_sticky;
    volatile uint8_t   trailer_valid;
    uint8_t            trailer_pkt[T3_AUD_CAP_TRAILER_LEN];
} t3_aud_txq_t;

typedef struct {
    uint8_t  mode;        /* t3_aud_mode_t */
    uint8_t  codec;       /* t3_aud_codec_t */
    uint16_t duration_ms; /* 500..15000 (ONESHOT only) */
} t3_aud_cap_cfg_t;

typedef struct {
    uint8_t  state;       /* t3_aud_state_t */
    uint8_t  mode;
    uint8_t  codec;
    uint16_t sample_rate;
    uint8_t  armed;
    uint32_t arm_rem_sec;
    uint32_t bytes_done;
    uint32_t samples_done;
    uint32_t drops;
    uint32_t xfer_ms;
} t3_aud_cap_status_t;

/* --- CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no ref, xorout 0x0000) --- */
uint16_t t3_crc16_ccitt_false(const uint8_t *data, size_t len);
uint16_t t3_crc16_ccitt_false_update(uint16_t crc, const uint8_t *data, size_t len);

/* --- Per-packet self-contained IMA-ADPCM --- */
/* Encodes count samples (1..441) into out (must hold >= 4 + count/2 bytes).
 * Returns encoded byte length, or 0 on invalid arguments. */
uint16_t t3_ima_encode_block(const int16_t *pcm, uint16_t count,
                             uint8_t *out, uint16_t out_cap);

/* Decodes a self-contained IMA-ADPCM packet payload (len >= 4) into pcm_out.
 * Returns number of decoded samples (1 + (len - 4) * 2), clamped to max_samples. */
uint16_t t3_ima_decode_block(const uint8_t *in, uint16_t in_len,
                             int16_t *pcm_out, uint16_t max_samples);

/* --- T3A1 Packet Framing --- */
/* Build a T3A1 data packet (hdr 14 B + payload). Returns total bytes, or 0 on error. */
uint16_t t3_aud_pack_data(uint8_t *out, uint16_t out_cap,
                          uint16_t seq, uint8_t session, uint8_t flags,
                          uint16_t sample_rate,
                          const uint8_t *payload, uint16_t payload_len);

/* Build a T3A1 END or ABORT control trailer (strictly 14 B hdr + 4 B total_samples LE). */
uint16_t t3_aud_pack_trailer(uint8_t out[T3_AUD_CAP_TRAILER_LEN],
                             uint16_t seq, uint8_t session, uint8_t flags,
                             uint16_t sample_rate, uint32_t total_samples);

/* Validate CRC and header of a received T3A1 packet (for host tests). Returns 0 if valid. */
int t3_aud_verify_packet(const uint8_t *pkt, uint16_t pkt_len,
                         uint16_t *out_seq, uint8_t *out_session, uint8_t *out_flags,
                         uint16_t *out_srate, uint16_t *out_plen);

/* --- SPSC PCM Capture Ring --- */
void     t3_pcm_ring_init(t3_pcm_ring_t *r, int16_t *backing, uint32_t cap_samples);
void     t3_pcm_ring_start(t3_pcm_ring_t *r);
void     t3_pcm_ring_stop(t3_pcm_ring_t *r);
uint32_t t3_pcm_ring_used(const t3_pcm_ring_t *r);
/* Called from ISR producer only when accept_isr==1. Returns 1 if pushed, 0 if dropped/stopped. */
int      t3_pcm_ring_push_isr(t3_pcm_ring_t *r, const int16_t *pcm, uint32_t count);
/* Called from t3_audio consumer (loop until returns 0 to drain whole ring per wake). */
uint32_t t3_pcm_ring_pop(t3_pcm_ring_t *r, int16_t *out, uint32_t max_count);

/* --- Lock-Free SPSC Ping-Pong Audio Block Queue (P2 Item 6 / B-1) --- */
/* 16 rotating banks in CPU-written locked D-cache SRAM (.dcache_bss: 16 x 256 = 4,096 smp,
 * 8,192 B, 85.3 ms @ 48 kHz / 256 ms @ 16 kHz; max 15 queued = 3,840 smp = 80.0 ms @ 48 kHz).
 * Each queued entry records the BSP monotonic block sequence (tag). Before and after memcpy,
 * pop_copy checks (*bsp_wr_ptr - tag) > T3_AUD_PP_SLOTS so any bank overwritten or torn while
 * the consumer stalled is dropped, counted in overruns, and NEVER delivered. */
#define T3_AUD_PP_SLOTS      16U
#define T3_AUD_PP_BANK_SMP   256U

typedef struct {
    const int16_t    *ptr[T3_AUD_PP_SLOTS];
    uint16_t          count[T3_AUD_PP_SLOTS];
    uint32_t          tag[T3_AUD_PP_SLOTS];
    volatile uint32_t wr;
    volatile uint32_t rd;
    volatile uint8_t  accept_isr;
    volatile uint32_t overruns;
    volatile uint8_t  drop_sticky;
    volatile uint32_t hwm_samples;
    uint32_t          last_delivered_tag;
    uint8_t           has_delivered;
} t3_aud_pp_t;

void     t3_aud_pp_init(t3_aud_pp_t *pp);
void     t3_aud_pp_start(t3_aud_pp_t *pp);
void     t3_aud_pp_stop(t3_aud_pp_t *pp);
uint32_t t3_aud_pp_queued_samples(const t3_aud_pp_t *pp);
/* ISR-only zero-copy slot handoff (pointer+len+seq tag only, no memcpy). Returns 1 if queued. */
int      t3_aud_pp_push_isr(t3_aud_pp_t *pp, const int16_t *pcm, uint16_t count, uint32_t bsp_seq);
/* Task-only consumer: copies oldest non-overwritten bank into out; drops overwritten/torn banks. */
uint32_t t3_aud_pp_pop_copy(t3_aud_pp_t *pp, int16_t *out, uint16_t max_count,
                            const volatile uint32_t *bsp_wr_ptr);
/* Pure-C99 contiguous snapshot gather across variable-length (partial or full) rotating banks.
 * Copies the latest n contiguous samples into out_buf without repeating samples when copy_n < 256.
 * Returns 0 on success (writing oldest bank sequence used into *out_oldest_seq), or -1 if
 * fewer than n contiguous samples are available inside the safe window. */
int      t3_aud_pp_gather_snapshot(const int16_t banks[T3_AUD_PP_SLOTS][T3_AUD_PP_BANK_SMP],
                                   const uint16_t lens[T3_AUD_PP_SLOTS],
                                   uint32_t pub_wr, uint16_t n, int16_t *out_buf,
                                   uint32_t *out_oldest_seq);

/* P2 Item 7: Event-driven audio_task semaphore timeout (OS ticks, 1 tick = 10 ms).
 * IDLE sleeps indefinitely (0 = event-driven only, 0 idle polls/s); REC/SENDING use
 * 20 ticks (200 ms) solely for arm-expiry / 300 s ceiling / 2 s stop-deadline guards. */
static inline uint32_t t3_audio_pend_ticks(uint8_t cap_state)
{
    return (cap_state == (uint8_t)T3_AUD_STATE_IDLE) ? 0U : 20U;
}

/* --- TX Queue with Reserved END/ABORT Slot (R3-4) --- */
void t3_aud_txq_init(t3_aud_txq_t *q, t3_aud_pkt_slot_t *slots, uint16_t cap);
int  t3_aud_txq_push_data(t3_aud_txq_t *q, const uint8_t *pkt, uint16_t len);
void t3_aud_txq_set_trailer(t3_aud_txq_t *q, const uint8_t trailer[T3_AUD_CAP_TRAILER_LEN]);
/* Pop next packet (data first, then reserved trailer once data drained). Returns len or 0. */
uint16_t t3_aud_txq_pop(t3_aud_txq_t *q, uint8_t *out, uint16_t out_cap, uint8_t *out_is_trailer);

/* --- Config & C1/C2/C3/C6/C7 Validation Helpers --- */
void     t3_aud_cap_cfg_init(t3_aud_cap_cfg_t *cfg);
uint32_t t3_aud_cap_oneshot_bytes(uint16_t srate, uint8_t codec, uint16_t dur_ms);
uint32_t t3_aud_cap_stream_ceiling_bps(void);

/* Validate all start preconditions (C1 arm, C6 MTU, C7 stream ceiling, C3 ONESHOT cap & heap).
 * Returns 0 on OK, or SCPI error code (-221, -222, -200). */
int t3_aud_cap_validate_start(const t3_aud_cap_cfg_t *cfg,
                              uint8_t mic_enabled,
                              uint16_t srate,
                              uint8_t armed,
                              uint8_t aud_cccd_en,
                              uint16_t ble_mtu,
                              uint32_t free_heap_bytes,
                              uint32_t stream_ceiling_bps,
                              uint32_t *out_alloc_bytes,
                              uint32_t *out_target_samples);

const char *t3_aud_mode_name(uint8_t mode);
const char *t3_aud_codec_name(uint8_t codec);
int t3_aud_format_status(const t3_aud_cap_status_t *st, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_AUDIO_CAP_H */
