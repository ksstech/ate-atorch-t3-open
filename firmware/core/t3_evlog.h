/*
 * ATORCH T3 Open Firmware — MPSC Event / Syslog Ring Buffer (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Threading contract:
 *   - Multi-producer, single-consumer: t3_evlog_peek() + t3_evlog_consume() is
 *     only safe because EVERY consumer (the 6E400004 notify pump and SYST:LOG:POP?
 *     / SYST:LOG:CLEar) executes exclusively inside the single "t3_scpi" task.
 *   - Lock/unlock hooks protect ring indices & drop counters. On AC707N firmware
 *     the hooks wrap SDK spin_lock() / spin_unlock() (IRQ-safe, non-blocking).
 *     No ISR calls t3_evlog_push().
 *   - Overflow policy: circular overwrite-oldest (flight-recorder semantics).
 *     When full, t3_evlog_push() evicts the oldest unread slot (tail++),
 *     records drop_ts_ms/drop_synced from the evicted slot, increments
 *     pending_drops/total_drops, and retains the newest 64 events. On drain
 *     (peek/pop), one synthetic EVLOG_DROP,<n>,0 marker is emitted FIRST before
 *     the surviving oldest slot.
 *   - Token-checked peek + consume: t3_evlog_peek() returns a t3_evlog_peek_tok_t;
 *     if a producer evicts the peeked slot while BLE notify is in flight,
 *     t3_evlog_consume() avoids double-advancing tail and (when delivered==1)
 *     decrements pending_drops/total_drops by 1 so delivered events are never
 *     double-counted as dropped.
 */
#ifndef T3_EVLOG_H
#define T3_EVLOG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_EVLOG_CAP       64U
#define T3_EVLOG_TAG_MAX   12U
#define T3_EVLOG_LINE_MAX  128U

/* RFC 5424 severity codes (0..7) */
typedef enum {
    T3_EVSEV_EMERG  = 0,
    T3_EVSEV_ALERT  = 1,
    T3_EVSEV_CRIT   = 2,
    T3_EVSEV_ERR    = 3,
    T3_EVSEV_WARN   = 4,
    T3_EVSEV_NOTICE = 5,
    T3_EVSEV_INFO   = 6,
    T3_EVSEV_DEBUG  = 7
} t3_evlog_sev_t;

typedef enum {
    T3_EVSRC_SYS = 0,
    T3_EVSRC_PWR = 1,
    T3_EVSRC_VIB = 2,
    T3_EVSRC_MIC = 3
} t3_evlog_src_t;

typedef struct {
    uint64_t ts_ms;                  /* UTC epoch ms if synced==1, else uptime ms */
    int32_t  v1;
    int32_t  v2;
    uint8_t  synced;                 /* 0 = uptime ms, 1 = UTC epoch ms */
    uint8_t  sev;                    /* RFC 5424 0..7 */
    uint8_t  src;                    /* T3_EVSRC_* */
    char     tag[T3_EVLOG_TAG_MAX];  /* NUL-terminated short ASCII tag */
} t3_evlog_entry_t;

typedef void (*t3_evlog_lock_fn)(void *ctx);

typedef struct {
    t3_evlog_entry_t slots[T3_EVLOG_CAP];
    uint32_t         head;
    uint32_t         tail;
    uint32_t         pending_drops;
    uint32_t         total_drops;
    uint32_t         clear_gen;
    uint64_t         drop_ts_ms;
    uint8_t          drop_synced;
    t3_evlog_lock_fn lock_fn;
    t3_evlog_lock_fn unlock_fn;
    void            *lock_ctx;
} t3_evlog_t;

typedef struct {
    uint8_t  is_drop;
    uint32_t tail_seq;
    uint32_t shown_drops;
    uint32_t clear_gen;
} t3_evlog_peek_tok_t;

void t3_evlog_init(t3_evlog_t *q, t3_evlog_lock_fn lock_fn,
                   t3_evlog_lock_fn unlock_fn, void *lock_ctx);

void t3_evlog_clear(t3_evlog_t *q);

/* Push an event (circular overwrite-oldest on full).
 * Returns 0 if enqueued with free space, 1 if the oldest slot was overwritten, -1 on NULL q. */
int t3_evlog_push(t3_evlog_t *q, uint64_t ts_ms, uint8_t synced,
                  uint8_t sev, uint8_t src, const char *tag,
                  int32_t v1, int32_t v2);

/* Peek next event without consuming (synthesizes EVLOG_DROP first when pending_drops > 0).
 * Populates *tok (optional) for race-free t3_evlog_consume().
 * Returns 1 if an event was copied to *out, 0 if empty. */
int t3_evlog_peek(t3_evlog_t *q, t3_evlog_entry_t *out, t3_evlog_peek_tok_t *tok);

/* Consume previously peeked event using token from t3_evlog_peek().
 * Set delivered=1 when transport confirmed transmission, 0 if discarding an aborted entry. */
void t3_evlog_consume(t3_evlog_t *q, const t3_evlog_peek_tok_t *tok, uint8_t delivered);

/* Atomic peek + consume. Returns 1 if popped into *out, 0 if empty. */
int t3_evlog_pop(t3_evlog_t *q, t3_evlog_entry_t *out);

/* Query current queued count (incl. pending EVLOG_DROP if any) and cumulative drops. */
void t3_evlog_stats(t3_evlog_t *q, uint32_t *out_queued, uint32_t *out_total_drops);

/* Format without trailing newline: "<ts_ms>,<synced>,<sev>,<src>,<tag>,<v1>,<v2>"
 * Uses t3_time_format_u64() (zero %llu reliance). Returns length or -1 on truncation. */
int t3_evlog_format_line(const t3_evlog_entry_t *ev, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_EVLOG_H */
