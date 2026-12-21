/*
 * ATORCH T3 Open Firmware — Audio Capture Engine, IMA-ADPCM & T3A1 Framer (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_audio_cap.h"
#include "t3_mic.h"

#include <stdio.h>
#include <string.h>

/* Locked 80% STREAM ceiling (bytes/sec on 6E400005) from live P3 silicon gates:
 * - Raw 6E400005 benchmark (238 B, MTU=517, 1 Hz SCPI): 53,460 B/s (427.6 kbps, FULL=0).
 * - Under full concurrent load (24 MHz sys_clk + live 512-pt SPEC FFT + 1 Hz SCPI):
 *   48 kHz ADPCM (25.9 KB/s) sustained 17,565 B/s (80% = 14,052 B/s), while 24 kHz ADPCM
 *   (12,950 B/s) sustained 60 s with 0 drops, 0 missing seqs, 0 CRC errors, and HWM=12.5%.
 * Locked at 14,000 B/s: allows STREAM ADPCM up to 24 kHz; rejects 32-48 kHz ADPCM & PCM16
 * cleanly with -221 (use ONESHOT mode for 32-48 kHz / PCM16). */
#ifndef T3_AUD_STREAM_CEILING_BPS
#define T3_AUD_STREAM_CEILING_BPS 14000U
#endif

/* --- Standard IMA-ADPCM Tables (const -> flash, 0 B RAM) --- */
static const int8_t s_ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const uint16_t s_ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static inline void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* --- CRC-16/CCITT-FALSE --- */

uint16_t t3_crc16_ccitt_false_update(uint16_t crc, const uint8_t *data, size_t len)
{
    if (!data) return crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

uint16_t t3_crc16_ccitt_false(const uint8_t *data, size_t len)
{
    return t3_crc16_ccitt_false_update(0xFFFFU, data, len);
}

/* --- Per-packet self-contained IMA-ADPCM --- */

static uint8_t ima_encode_sample(int16_t sample, int32_t *pred, int32_t *index)
{
    int32_t step = (int32_t)s_ima_step_table[*index];
    int32_t diff = (int32_t)sample - *pred;
    uint8_t code = 0U;

    if (diff < 0) {
        code = 8U;
        diff = -diff;
    }

    int32_t vpdiff = step >> 3;
    if (diff >= step) {
        code |= 4U;
        diff -= step;
        vpdiff += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 2U;
        diff -= step;
        vpdiff += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 1U;
        vpdiff += step;
    }

    if (code & 8U) {
        *pred -= vpdiff;
    } else {
        *pred += vpdiff;
    }
    if (*pred > 32767)  *pred = 32767;
    if (*pred < -32768) *pred = -32768;

    *index += (int32_t)s_ima_index_table[code];
    if (*index < 0)  *index = 0;
    if (*index > 88) *index = 88;
    return code;
}

static int16_t ima_decode_nibble(uint8_t code, int32_t *pred, int32_t *index)
{
    int32_t step = (int32_t)s_ima_step_table[*index];
    int32_t vpdiff = step >> 3;
    if (code & 4U) vpdiff += step;
    if (code & 2U) vpdiff += (step >> 1);
    if (code & 1U) vpdiff += (step >> 2);

    if (code & 8U) {
        *pred -= vpdiff;
    } else {
        *pred += vpdiff;
    }
    if (*pred > 32767)  *pred = 32767;
    if (*pred < -32768) *pred = -32768;

    *index += (int32_t)s_ima_index_table[code & 0x0FU];
    if (*index < 0)  *index = 0;
    if (*index > 88) *index = 88;
    return (int16_t)(*pred);
}

uint16_t t3_ima_encode_block(const int16_t *pcm, uint16_t count,
                             uint8_t *out, uint16_t out_cap)
{
    if (!pcm || !out || count == 0U || count > T3_AUD_CAP_ADPCM_BLOCK_SMP) {
        return 0U;
    }
    uint16_t nibble_bytes = (uint16_t)(count / 2U); /* ceil((count - 1) / 2) */
    uint16_t total_len = (uint16_t)(4U + nibble_bytes);
    if (total_len > out_cap) {
        return 0U;
    }

    int32_t pred = (int32_t)pcm[0];
    /* Choose initial step_index from initial delta so block starts accurately without drift */
    int32_t idx = 0;
    if (count > 1U) {
        int32_t d0 = (int32_t)pcm[1] - pred;
        if (d0 < 0) d0 = -d0;
        while (idx < 88 && (int32_t)s_ima_step_table[idx] < d0) {
            idx++;
        }
        if (idx > 0) idx--;
    }

    put_le16(out, (uint16_t)(int16_t)pred);
    out[2] = (uint8_t)idx;
    out[3] = 0U;

    uint16_t out_i = 4U;
    uint16_t s = 1U;
    while (s < count) {
        uint8_t lo = ima_encode_sample(pcm[s++], &pred, &idx);
        uint8_t hi = 0U;
        if (s < count) {
            hi = ima_encode_sample(pcm[s++], &pred, &idx);
        }
        out[out_i++] = (uint8_t)((lo & 0x0FU) | ((hi & 0x0FU) << 4));
    }
    return out_i;
}

uint16_t t3_ima_decode_block(const uint8_t *in, uint16_t in_len,
                             int16_t *pcm_out, uint16_t max_samples)
{
    if (!in || !pcm_out || in_len < 4U || max_samples == 0U) {
        return 0U;
    }
    int32_t pred = (int32_t)(int16_t)get_le16(in);
    int32_t idx  = (int32_t)in[2];
    if (idx < 0)  idx = 0;
    if (idx > 88) idx = 88;

    uint16_t n = 0U;
    pcm_out[n++] = (int16_t)pred;
    for (uint16_t i = 4U; i < in_len && n < max_samples; i++) {
        uint8_t byte = in[i];
        pcm_out[n++] = ima_decode_nibble((uint8_t)(byte & 0x0FU), &pred, &idx);
        if (n < max_samples) {
            pcm_out[n++] = ima_decode_nibble((uint8_t)((byte >> 4) & 0x0FU), &pred, &idx);
        }
    }
    return n;
}

/* --- T3A1 Packet Framing --- */

uint16_t t3_aud_pack_data(uint8_t *out, uint16_t out_cap,
                          uint16_t seq, uint8_t session, uint8_t flags,
                          uint16_t sample_rate,
                          const uint8_t *payload, uint16_t payload_len)
{
    if (!out || payload_len > T3_AUD_CAP_DATA_PAYLOAD_MAX) return 0U;
    if (payload_len > 0U && !payload) return 0U;
    uint16_t total = (uint16_t)(T3_AUD_CAP_HDR_LEN + payload_len);
    if (total > out_cap) return 0U;

    out[0] = 'T';
    out[1] = '3';
    out[2] = 'A';
    out[3] = '1';
    put_le16(out + 4, seq);
    out[6] = session;
    out[7] = (uint8_t)(flags & (uint8_t)~(T3_AUD_FLAG_END | T3_AUD_FLAG_ABORT));
    put_le16(out + 8, sample_rate);
    put_le16(out + 10, payload_len);
    if (payload_len > 0U) {
        memcpy(out + T3_AUD_CAP_HDR_LEN, payload, payload_len);
    }
    uint16_t crc = t3_crc16_ccitt_false(out, 12U);
    crc = t3_crc16_ccitt_false_update(crc, out + T3_AUD_CAP_HDR_LEN, payload_len);
    put_le16(out + 12, crc);
    return total;
}

uint16_t t3_aud_pack_trailer(uint8_t out[T3_AUD_CAP_TRAILER_LEN],
                             uint16_t seq, uint8_t session, uint8_t flags,
                             uint16_t sample_rate, uint32_t total_samples)
{
    if (!out) return 0U;
    out[0] = 'T';
    out[1] = '3';
    out[2] = 'A';
    out[3] = '1';
    put_le16(out + 4, seq);
    out[6] = session;
    out[7] = (uint8_t)(flags | T3_AUD_FLAG_END);
    put_le16(out + 8, sample_rate);
    put_le16(out + 10, 4U);
    put_le32(out + T3_AUD_CAP_HDR_LEN, total_samples);
    uint16_t crc = t3_crc16_ccitt_false(out, 12U);
    crc = t3_crc16_ccitt_false_update(crc, out + T3_AUD_CAP_HDR_LEN, 4U);
    put_le16(out + 12, crc);
    return T3_AUD_CAP_TRAILER_LEN;
}

int t3_aud_verify_packet(const uint8_t *pkt, uint16_t pkt_len,
                         uint16_t *out_seq, uint8_t *out_session, uint8_t *out_flags,
                         uint16_t *out_srate, uint16_t *out_plen)
{
    if (!pkt || pkt_len < T3_AUD_CAP_HDR_LEN) return -1;
    if (pkt[0] != 'T' || pkt[1] != '3' || pkt[2] != 'A' || pkt[3] != '1') return -2;
    uint16_t plen = get_le16(pkt + 10);
    if ((uint16_t)(T3_AUD_CAP_HDR_LEN + plen) != pkt_len) return -3;
    uint16_t want_crc = get_le16(pkt + 12);
    uint16_t got_crc  = t3_crc16_ccitt_false(pkt, 12U);
    got_crc = t3_crc16_ccitt_false_update(got_crc, pkt + T3_AUD_CAP_HDR_LEN, plen);
    if (got_crc != want_crc) return -4;

    if (out_seq)     *out_seq     = get_le16(pkt + 4);
    if (out_session) *out_session = pkt[6];
    if (out_flags)   *out_flags   = pkt[7];
    if (out_srate)   *out_srate   = get_le16(pkt + 8);
    if (out_plen)    *out_plen    = plen;
    return 0;
}

/* --- Lock-Free SPSC PCM Ring --- */

void t3_pcm_ring_init(t3_pcm_ring_t *r, int16_t *backing, uint32_t cap_samples)
{
    if (!r) return;
    r->buf         = backing;
    r->cap         = cap_samples;
    r->head        = 0U;
    r->tail        = 0U;
    r->accept_isr  = 0U;
    r->overruns    = 0U;
    r->hwm         = 0U;
    r->drop_sticky = 0U;
}

/* --- Lock-Free SPSC Ping-Pong Audio Block Queue (P2 Item 6) --- */

void t3_aud_pp_init(t3_aud_pp_t *pp)
{
    if (!pp) return;
    memset(pp, 0, sizeof(*pp));
}

void t3_aud_pp_start(t3_aud_pp_t *pp)
{
    if (!pp) return;
    pp->accept_isr         = 0U;
    __asm__ volatile("" ::: "memory");
    pp->wr                 = 0U;
    pp->rd                 = 0U;
    pp->overruns           = 0U;
    pp->drop_sticky        = 0U;
    pp->hwm_samples        = 0U;
    pp->last_delivered_tag = 0U;
    pp->has_delivered      = 0U;
    __asm__ volatile("" ::: "memory");
    pp->accept_isr         = 1U;
}

void t3_aud_pp_stop(t3_aud_pp_t *pp)
{
    if (!pp) return;
    pp->accept_isr = 0U;
    __asm__ volatile("" ::: "memory");
}

uint32_t t3_aud_pp_queued_samples(const t3_aud_pp_t *pp)
{
    if (!pp) return 0U;
    uint32_t used = pp->wr - pp->rd;
    if (used > T3_AUD_PP_SLOTS) used = T3_AUD_PP_SLOTS;
    return used * T3_AUD_PP_BANK_SMP;
}

int t3_aud_pp_push_isr(t3_aud_pp_t *pp, const int16_t *pcm, uint16_t count, uint32_t bsp_seq)
{
    if (!pp || !pp->accept_isr || !pcm || count == 0U) {
        return 0;
    }
    uint32_t w = pp->wr;
    uint32_t r = pp->rd;
    uint32_t used = w - r;
    if (used >= (T3_AUD_PP_SLOTS - 1U)) {
        pp->overruns++;
        pp->drop_sticky = 1U;
        return 0;
    }
    uint32_t idx = w & (T3_AUD_PP_SLOTS - 1U);
    pp->ptr[idx]   = pcm;
    pp->count[idx] = count;
    pp->tag[idx]   = bsp_seq;
    __asm__ volatile("" ::: "memory");
    pp->wr = w + 1U;
    uint32_t smp = (used + 1U) * (uint32_t)count;
    if (smp > pp->hwm_samples) {
        pp->hwm_samples = smp;
    }
    return 1;
}

uint32_t t3_aud_pp_pop_copy(t3_aud_pp_t *pp, int16_t *out, uint16_t max_count,
                            const volatile uint32_t *bsp_wr_ptr)
{
    if (!pp || !out || max_count == 0U) return 0U;
    for (;;) {
        uint32_t r = pp->rd;
        uint32_t w = pp->wr;
        if (r == w) return 0U;
        __asm__ volatile("" ::: "memory");
        uint32_t idx = r & (T3_AUD_PP_SLOTS - 1U);
        const int16_t *src = pp->ptr[idx];
        uint16_t cnt       = pp->count[idx];
        uint32_t tag       = pp->tag[idx];
        if (cnt > max_count) cnt = max_count;

        /* Pre-copy check: BSP claims bsp_wr = seq + 1 BEFORE writing slot (seq & 15),
         * so (bsp_wr - tag) > T3_AUD_PP_SLOTS means block (tag + 16) already started
         * overwriting this bank. Discard without delivering. */
        if (bsp_wr_ptr) {
            uint32_t bw_before = *bsp_wr_ptr;
            if ((uint32_t)(bw_before - tag) > T3_AUD_PP_SLOTS) {
                pp->rd = r + 1U;
                pp->overruns++;
                pp->drop_sticky = 1U;
                continue;
            }
        }
        if (src && cnt > 0U) {
            memcpy(out, src, (size_t)cnt * sizeof(int16_t));
        }
        __asm__ volatile("" ::: "memory");
        /* Post-copy check: catch any BSP bank overwrite that preempted mid-memcpy. */
        if (bsp_wr_ptr) {
            uint32_t bw_after = *bsp_wr_ptr;
            if ((uint32_t)(bw_after - tag) > T3_AUD_PP_SLOTS) {
                pp->rd = r + 1U;
                pp->overruns++;
                pp->drop_sticky = 1U;
                continue;
            }
        }
        if (pp->has_delivered && tag != (pp->last_delivered_tag + 1U)) {
            pp->drop_sticky = 1U;
        }
        pp->last_delivered_tag = tag;
        pp->has_delivered      = 1U;
        pp->rd = r + 1U;
        return (uint32_t)cnt;
    }
}

int t3_aud_pp_gather_snapshot(const int16_t banks[T3_AUD_PP_SLOTS][T3_AUD_PP_BANK_SMP],
                              const uint16_t lens[T3_AUD_PP_SLOTS],
                              uint32_t pub_wr, uint16_t n, int16_t *out_buf,
                              uint32_t *out_oldest_seq)
{
    if (!banks || !lens || !out_buf || n == 0U || pub_wr == 0U) {
        return -1;
    }
    uint16_t rem = n;
    uint32_t oldest = pub_wr;
    uint32_t max_back = (pub_wr < (T3_AUD_PP_SLOTS - 1U)) ? pub_wr : (T3_AUD_PP_SLOTS - 1U);
    for (uint32_t k = 1U; k <= max_back && rem > 0U; k++) {
        uint32_t seq  = pub_wr - k;
        uint32_t slot = seq & (T3_AUD_PP_SLOTS - 1U);
        uint16_t blen = lens[slot];
        if (blen == 0U || blen > T3_AUD_PP_BANK_SMP) {
            return -1;
        }
        uint16_t take = (blen >= rem) ? rem : blen;
        memcpy(out_buf + (rem - take), banks[slot] + (blen - take), (size_t)take * sizeof(int16_t));
        rem = (uint16_t)(rem - take);
        oldest = seq;
    }
    if (rem != 0U) {
        return -1;
    }
    if (out_oldest_seq) {
        *out_oldest_seq = oldest;
    }
    return 0;
}

void t3_pcm_ring_start(t3_pcm_ring_t *r)
{
    if (!r || !r->buf || r->cap == 0U) return;
    r->accept_isr  = 0U;
    __asm__ volatile("" ::: "memory");
    r->head        = 0U;
    r->tail        = 0U;
    r->overruns    = 0U;
    r->hwm         = 0U;
    r->drop_sticky = 0U;
    __asm__ volatile("" ::: "memory");
    r->accept_isr  = 1U;
}

void t3_pcm_ring_stop(t3_pcm_ring_t *r)
{
    if (!r) return;
    r->accept_isr = 0U;
    __asm__ volatile("" ::: "memory");
}

uint32_t t3_pcm_ring_used(const t3_pcm_ring_t *r)
{
    if (!r) return 0U;
    return r->head - r->tail;
}

int t3_pcm_ring_push_isr(t3_pcm_ring_t *r, const int16_t *pcm, uint32_t count)
{
    if (!r || !r->accept_isr || !r->buf || !pcm || count == 0U) return 0;
    uint32_t mask = r->cap - 1U;
    uint32_t head = r->head;
    uint32_t tail = r->tail;
    uint32_t used = head - tail;
    if (count > (r->cap - used)) {
        r->overruns++;
        r->drop_sticky = 1U;
        return 0;
    }
    uint32_t idx = head & mask;
    uint32_t first = r->cap - idx;
    if (first >= count) {
        memcpy(&r->buf[idx], pcm, count * sizeof(int16_t));
    } else {
        memcpy(&r->buf[idx], pcm, first * sizeof(int16_t));
        memcpy(&r->buf[0], pcm + first, (count - first) * sizeof(int16_t));
    }
    __asm__ volatile("" ::: "memory");
    r->head = head + count;
    uint32_t new_used = used + count;
    if (new_used > r->hwm) {
        r->hwm = new_used;
    }
    return 1;
}

uint32_t t3_pcm_ring_pop(t3_pcm_ring_t *r, int16_t *out, uint32_t max_count)
{
    if (!r || !r->buf || !out || max_count == 0U) return 0U;
    uint32_t mask = r->cap - 1U;
    uint32_t head = r->head;
    uint32_t tail = r->tail;
    uint32_t avail = head - tail;
    if (avail == 0U) return 0U;
    uint32_t n = (avail < max_count) ? avail : max_count;
    uint32_t idx = tail & mask;
    uint32_t first = r->cap - idx;
    if (first >= n) {
        memcpy(out, &r->buf[idx], n * sizeof(int16_t));
    } else {
        memcpy(out, &r->buf[idx], first * sizeof(int16_t));
        memcpy(out + first, &r->buf[0], (n - first) * sizeof(int16_t));
    }
    __asm__ volatile("" ::: "memory");
    r->tail = tail + n;
    return n;
}

/* --- TX Queue with Reserved END/ABORT Slot (R3-4) --- */

void t3_aud_txq_init(t3_aud_txq_t *q, t3_aud_pkt_slot_t *slots, uint16_t cap)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->slots = slots;
    q->cap   = cap;
}

int t3_aud_txq_push_data(t3_aud_txq_t *q, const uint8_t *pkt, uint16_t len)
{
    if (!q || !q->slots || q->cap == 0U || !pkt || len == 0U || len > T3_AUD_CAP_PKT_SIZE) {
        return 0;
    }
    uint16_t used = (uint16_t)(q->head - q->tail);
    if (used >= q->cap) {
        q->tx_drops++;
        q->drop_sticky = 1U;
        return 0;
    }
    uint16_t idx = (uint16_t)(q->head % q->cap);
    memcpy(q->slots[idx].data, pkt, len);
    q->slots[idx].len = (uint8_t)len;
    __asm__ volatile("" ::: "memory");
    q->head++;
    return 1;
}

void t3_aud_txq_set_trailer(t3_aud_txq_t *q, const uint8_t trailer[T3_AUD_CAP_TRAILER_LEN])
{
    if (!q || !trailer) return;
    memcpy(q->trailer_pkt, trailer, T3_AUD_CAP_TRAILER_LEN);
    __asm__ volatile("" ::: "memory");
    q->trailer_valid = 1U;
}

/* P3-01 ordering rule: the higher-priority producer (t3_audio) pushes all data
 * packets BEFORE setting trailer_valid = 1. The consumer (t3_scpi) MUST read
 * trailer_valid into a local BEFORE checking head != tail (with a compiler
 * barrier between): if trailer_valid was seen as 1, all data pushes are already
 * visible in head, so data always drains completely before the END/ABORT trailer. */
uint16_t t3_aud_txq_pop(t3_aud_txq_t *q, uint8_t *out, uint16_t out_cap, uint8_t *out_is_trailer)
{
    if (out_is_trailer) *out_is_trailer = 0U;
    if (!q || !out) return 0U;

    uint8_t tv = q->trailer_valid;
    __asm__ volatile("" ::: "memory");

    if (q->slots && q->cap > 0U && q->head != q->tail) {
        uint16_t idx = (uint16_t)(q->tail % q->cap);
        uint16_t len = (uint16_t)q->slots[idx].len;
        if (len > out_cap) return 0U;
        memcpy(out, q->slots[idx].data, len);
        __asm__ volatile("" ::: "memory");
        q->tail++;
        return len;
    }

    if (tv) {
        if (out_cap < T3_AUD_CAP_TRAILER_LEN) return 0U;
        memcpy(out, q->trailer_pkt, T3_AUD_CAP_TRAILER_LEN);
        q->trailer_valid = 0U;
        if (out_is_trailer) *out_is_trailer = 1U;
        return T3_AUD_CAP_TRAILER_LEN;
    }
    return 0U;
}

/* --- Config & C1/C2/C3/C6/C7 Validation Helpers --- */

void t3_aud_cap_cfg_init(t3_aud_cap_cfg_t *cfg)
{
    if (!cfg) return;
    cfg->mode        = (uint8_t)T3_AUD_MODE_ONESHOT;
    cfg->codec       = (uint8_t)T3_AUD_CODEC_ADPCM;
    cfg->duration_ms = T3_AUD_CAP_DEFAULT_DUR_MS;
}

uint32_t t3_aud_cap_oneshot_bytes(uint16_t srate, uint8_t codec, uint16_t dur_ms)
{
    if (srate == 0U || dur_ms == 0U) return 0U;
    uint32_t total_smp = (uint32_t)(((uint64_t)srate * (uint64_t)dur_ms + 999ULL) / 1000ULL);
    if (codec == (uint8_t)T3_AUD_CODEC_ADPCM) {
        uint32_t full_blks = total_smp / T3_AUD_CAP_ADPCM_BLOCK_SMP;
        uint32_t rem_smp   = total_smp % T3_AUD_CAP_ADPCM_BLOCK_SMP;
        uint32_t bytes     = full_blks * T3_AUD_CAP_DATA_PAYLOAD_MAX;
        if (rem_smp > 0U) {
            bytes += 4U + (rem_smp / 2U);
        }
        return bytes;
    }
    return total_smp * 2U;
}

static uint32_t t3_aud_cap_stream_bps(uint16_t srate, uint8_t codec)
{
    if (codec == (uint8_t)T3_AUD_CODEC_ADPCM) {
        return (uint32_t)(((uint64_t)srate * (uint64_t)T3_AUD_CAP_PKT_SIZE +
                           (T3_AUD_CAP_ADPCM_BLOCK_SMP - 1U)) /
                          (uint64_t)T3_AUD_CAP_ADPCM_BLOCK_SMP);
    }
    return (uint32_t)(((uint64_t)srate * (uint64_t)T3_AUD_CAP_PKT_SIZE +
                       (T3_AUD_CAP_PCM16_BLOCK_SMP - 1U)) /
                      (uint64_t)T3_AUD_CAP_PCM16_BLOCK_SMP);
}

uint32_t t3_aud_cap_stream_ceiling_bps(void)
{
    return (uint32_t)T3_AUD_STREAM_CEILING_BPS;
}

int t3_aud_cap_validate_start(const t3_aud_cap_cfg_t *cfg,
                              uint8_t mic_enabled,
                              uint16_t srate,
                              uint8_t armed,
                              uint8_t aud_cccd_en,
                              uint16_t ble_mtu,
                              uint32_t free_heap_bytes,
                              uint32_t stream_ceiling_bps,
                              uint32_t *out_alloc_bytes,
                              uint32_t *out_target_samples)
{
    if (!cfg || !t3_mic_is_valid_srate((int32_t)srate)) return -222;
    /* C1: local REC ARM required; MIC must be enabled; 6E400005 CCCD must be subscribed */
    if (!armed || !mic_enabled || !aud_cccd_en) return -221;
    /* C6: no 23 B MTU fragmentation -> (mtu - 3) >= T3_AUD_CAP_PKT_SIZE */
    if (ble_mtu < (uint16_t)(T3_AUD_CAP_PKT_SIZE + 3U)) return -221;

    if (cfg->mode == (uint8_t)T3_AUD_MODE_ONESHOT) {
        if (cfg->duration_ms < T3_AUD_CAP_MIN_DUR_MS || cfg->duration_ms > T3_AUD_CAP_MAX_DUR_MS) {
            return -222;
        }
        uint32_t need_bytes = t3_aud_cap_oneshot_bytes(srate, cfg->codec, cfg->duration_ms);
        if (need_bytes == 0U || need_bytes > T3_AUD_CAP_MAX_BYTES) {
            return -222;
        }
        /* C3: runtime free heap after alloc must stay >= 32 KiB */
        if (free_heap_bytes < need_bytes + T3_AUD_CAP_MIN_HEAP_FREE) {
            return -200;
        }
        if (out_alloc_bytes) *out_alloc_bytes = need_bytes;
        if (out_target_samples) {
            *out_target_samples = (uint32_t)(((uint64_t)srate * (uint64_t)cfg->duration_ms) / 1000ULL);
        }
        return 0;
    }

    /* STREAM mode (C7, R2-4) */
    uint32_t bps = t3_aud_cap_stream_bps(srate, cfg->codec);
    if (stream_ceiling_bps > 0U && bps > stream_ceiling_bps) {
        return -221;
    }
    uint32_t q_bytes = (uint32_t)(T3_AUD_CAP_TX_Q_CAP * sizeof(t3_aud_pkt_slot_t));
    if (free_heap_bytes < q_bytes + T3_AUD_CAP_MIN_HEAP_FREE) {
        return -200;
    }
    if (out_alloc_bytes) *out_alloc_bytes = q_bytes;
    if (out_target_samples) {
        /* 300 s safety ceiling in samples (R2-4) */
        *out_target_samples = (uint32_t)(((uint64_t)srate * (uint64_t)T3_AUD_CAP_STREAM_MAX_MS) / 1000ULL);
    }
    return 0;
}

static const char *t3_aud_state_name(uint8_t state)
{
    switch (state) {
    case T3_AUD_STATE_REC:     return "REC";
    case T3_AUD_STATE_SENDING: return "SENDING";
    default:                   return "IDLE";
    }
}

const char *t3_aud_mode_name(uint8_t mode)
{
    return (mode == (uint8_t)T3_AUD_MODE_STREAM) ? "STREAM" : "ONESHOT";
}

const char *t3_aud_codec_name(uint8_t codec)
{
    return (codec == (uint8_t)T3_AUD_CODEC_ADPCM) ? "ADPCM" : "PCM16";
}

int t3_aud_format_status(const t3_aud_cap_status_t *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0U) return -1;
    int w = snprintf(
        buf, cap,
        "%s,%s,%s,%u,%u,%u,%u,%u,%u,%u",
        t3_aud_state_name(st->state),
        t3_aud_mode_name(st->mode),
        t3_aud_codec_name(st->codec),
        (unsigned)st->sample_rate,
        (unsigned)(st->armed ? 1U : 0U),
        (unsigned)st->arm_rem_sec,
        (unsigned)st->bytes_done,
        (unsigned)st->samples_done,
        (unsigned)st->drops,
        (unsigned)st->xfer_ms
    );
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}
