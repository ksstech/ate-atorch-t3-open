/*
 * ATORCH T3 Open Firmware — MPSC Event / Syslog Ring Buffer (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_evlog.h"
#include "t3_time.h"

#include <stdio.h>
#include <string.h>

#define EVLOG_MASK (T3_EVLOG_CAP - 1U)

static inline void ev_lock(t3_evlog_t *q)
{
    if (q->lock_fn) q->lock_fn(q->lock_ctx);
}

static inline void ev_unlock(t3_evlog_t *q)
{
    if (q->unlock_fn) q->unlock_fn(q->lock_ctx);
}

static void sanitize_tag(char dst[T3_EVLOG_TAG_MAX], const char *src)
{
    size_t i = 0;
    if (!src || src[0] == '\0') {
        memcpy(dst, "EVENT", 6);
        return;
    }
    while (src[i] != '\0' && i < (T3_EVLOG_TAG_MAX - 1U)) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x21U || c > 0x7EU || c == ',') {
            dst[i] = '_';
        } else {
            dst[i] = (char)c;
        }
        i++;
    }
    dst[i] = '\0';
}

static void fill_drop_entry_locked(const t3_evlog_t *q, t3_evlog_entry_t *out)
{
    out->ts_ms  = q->drop_ts_ms;
    out->synced = q->drop_synced ? 1U : 0U;
    out->sev    = (uint8_t)T3_EVSEV_WARN;
    out->src    = (uint8_t)T3_EVSRC_SYS;
    out->v1     = (q->pending_drops > 0x7FFFFFFFU) ? 0x7FFFFFFF : (int32_t)q->pending_drops;
    out->v2     = 0;
    memcpy(out->tag, "EVLOG_DROP", 11);
}

void t3_evlog_init(t3_evlog_t *q, t3_evlog_lock_fn lock_fn,
                   t3_evlog_lock_fn unlock_fn, void *lock_ctx)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->lock_fn   = lock_fn;
    q->unlock_fn = unlock_fn;
    q->lock_ctx  = lock_ctx;
}

void t3_evlog_clear(t3_evlog_t *q)
{
    if (!q) return;
    ev_lock(q);
    q->head          = 0U;
    q->tail          = 0U;
    q->pending_drops = 0U;
    q->total_drops   = 0U;
    q->drop_ts_ms    = 0ULL;
    q->drop_synced   = 0U;
    q->clear_gen++;
    ev_unlock(q);
}

int t3_evlog_push(t3_evlog_t *q, uint64_t ts_ms, uint8_t synced,
                  uint8_t sev, uint8_t src, const char *tag,
                  int32_t v1, int32_t v2)
{
    if (!q) return -1;
    ev_lock(q);

    int evicted = 0;
    if ((uint32_t)(q->head - q->tail) >= T3_EVLOG_CAP) {
        /* Overwrite-oldest: record drop timestamp from the evicted slot itself */
        const t3_evlog_entry_t *old = &q->slots[q->tail & EVLOG_MASK];
        q->drop_ts_ms  = old->ts_ms;
        q->drop_synced = old->synced ? 1U : 0U;
        q->tail++;
        q->pending_drops++;
        q->total_drops++;
        evicted = 1;
    }

    t3_evlog_entry_t *slot = &q->slots[q->head & EVLOG_MASK];
    slot->ts_ms  = ts_ms;
    slot->synced = synced ? 1U : 0U;
    slot->sev    = (sev <= 7U) ? sev : (uint8_t)T3_EVSEV_INFO;
    slot->src    = (src <= (uint8_t)T3_EVSRC_MIC) ? src : (uint8_t)T3_EVSRC_SYS;
    slot->v1     = v1;
    slot->v2     = v2;
    sanitize_tag(slot->tag, tag);
    q->head++;

    ev_unlock(q);
    return evicted;
}

int t3_evlog_peek(t3_evlog_t *q, t3_evlog_entry_t *out, t3_evlog_peek_tok_t *tok)
{
    if (!q || !out) return 0;
    int got = 0;
    ev_lock(q);
    if (q->pending_drops > 0U) {
        fill_drop_entry_locked(q, out);
        if (tok) {
            tok->is_drop     = 1U;
            tok->tail_seq    = 0U;
            tok->shown_drops = q->pending_drops;
            tok->clear_gen   = q->clear_gen;
        }
        got = 1;
    } else if (q->head != q->tail) {
        *out = q->slots[q->tail & EVLOG_MASK];
        if (tok) {
            tok->is_drop     = 0U;
            tok->tail_seq    = q->tail;
            tok->shown_drops = 0U;
            tok->clear_gen   = q->clear_gen;
        }
        got = 1;
    }
    ev_unlock(q);
    return got;
}

void t3_evlog_consume(t3_evlog_t *q, const t3_evlog_peek_tok_t *tok, uint8_t delivered)
{
    if (!q || !tok) return;
    ev_lock(q);
    if (tok->clear_gen == q->clear_gen) {
        if (tok->is_drop) {
            if (delivered) {
                if (q->pending_drops >= tok->shown_drops) {
                    q->pending_drops -= tok->shown_drops;
                } else {
                    q->pending_drops = 0U;
                }
            }
            /* P6-05: if !delivered (aborted 23B-MTU multi-chunk), retain pending_drops for resend */
        } else if (q->head != q->tail && q->tail == tok->tail_seq) {
            if (!delivered) {
                /* Folded P5 nit: count aborted 23B-MTU multi-chunk delivery as a drop
                 * with the slot's own timestamp so it surfaces as EVLOG_DROP,1. */
                const t3_evlog_entry_t *lost = &q->slots[q->tail & EVLOG_MASK];
                q->drop_ts_ms  = lost->ts_ms;
                q->drop_synced = lost->synced ? 1U : 0U;
                q->pending_drops++;
                q->total_drops++;
            }
            q->tail++;
        } else if (q->tail != tok->tail_seq && delivered) {
            /* Producer evicted our peeked slot while BLE notify was in flight,
             * and the notify succeeded: cancel the double-counted drop for this slot. */
            if (q->pending_drops > 0U) q->pending_drops--;
            if (q->total_drops > 0U)   q->total_drops--;
        }
    }
    ev_unlock(q);
}

int t3_evlog_pop(t3_evlog_t *q, t3_evlog_entry_t *out)
{
    if (!q || !out) return 0;
    int got = 0;
    ev_lock(q);
    if (q->pending_drops > 0U) {
        fill_drop_entry_locked(q, out);
        q->pending_drops = 0U;
        got = 1;
    } else if (q->head != q->tail) {
        *out = q->slots[q->tail & EVLOG_MASK];
        q->tail++;
        got = 1;
    }
    ev_unlock(q);
    return got;
}

void t3_evlog_stats(t3_evlog_t *q, uint32_t *out_queued, uint32_t *out_total_drops)
{
    if (!q) return;
    ev_lock(q);
    uint32_t queued = (uint32_t)(q->head - q->tail);
    if (q->pending_drops > 0U) {
        queued++;
    }
    uint32_t td = q->total_drops;
    ev_unlock(q);
    if (out_queued) *out_queued = queued;
    if (out_total_drops) *out_total_drops = td;
}

static const char *t3_evlog_src_name(uint8_t src)
{
    switch (src) {
    case T3_EVSRC_SYS: return "SYS";
    case T3_EVSRC_PWR: return "PWR";
    case T3_EVSRC_VIB: return "VIB";
    case T3_EVSRC_MIC: return "MIC";
    default:           return "SYS";
    }
}

int t3_evlog_format_line(const t3_evlog_entry_t *ev, char *buf, size_t cap)
{
    if (!ev || !buf || cap == 0U) return -1;
    char tbuf[24];
    if (t3_time_format_u64(ev->ts_ms, tbuf, sizeof(tbuf)) < 0) return -1;
    int w = snprintf(buf, cap, "%s,%u,%u,%s,%s,%ld,%ld",
                     tbuf,
                     ev->synced ? 1U : 0U,
                     (unsigned)(ev->sev <= 7U ? ev->sev : 6U),
                     t3_evlog_src_name(ev->src),
                     ev->tag[0] ? ev->tag : "EVENT",
                     (long)ev->v1,
                     (long)ev->v2);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}
