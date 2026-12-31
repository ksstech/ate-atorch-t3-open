/*
 * ATORCH T3 Open Firmware — BLE NUS SCPI, Event Log & Audio Capture Transport
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "system/includes.h"
#include "t3_ble_scpi.h"
#include "t3_rx_ring.h"
#include "t3_scpi.h"
#include "t3_sampler.h"
#include "t3_evlog.h"
#include "t3_ui.h"
#include "t3_audio.h"
#include "t3_mem_diag.h"

extern unsigned long jiffies_msec(void);
static inline uint32_t t3_now_ms(void) { return (uint32_t)jiffies_msec(); }

/* SDK notify hooks injected in ble_rcsp_server.c (normalized by t3_ble_send_norm):
 *   Returns 0 on success, +1 on BLE_BUFFER_FULL / BLE_CMD_RET_BUSY, -1 on error/disconnected.
 */
extern int t3_ble_nus_notify(const u8 *data, u16 len);
extern int t3_ble_log_notify(const u8 *data, u16 len);
extern int t3_ble_aud_notify(const u8 *data, u16 len);

#define RX_RING_SIZE 1024U

static uint8_t      s_rx_buf[RX_RING_SIZE];
static t3_rx_ring_t s_rx_ring;

static OS_SEM s_rx_sem;
static OS_SEM s_tx_sem;

static volatile uint8_t  s_connected     = 0;
static volatile uint8_t  s_acl_denied    = 0;
static volatile uint16_t s_mtu           = 23;
static volatile uint8_t  s_nus_notify_en = 0;
static volatile uint8_t  s_log_notify_en = 0;
static volatile uint8_t  s_aud_notify_en = 0;
static volatile uint8_t  s_log_need_lf   = 0;

static volatile uint8_t  s_aud_bench_active = 0;
static volatile uint16_t s_aud_bench_len    = 238;
static volatile uint32_t s_aud_bench_start  = 0;
static volatile uint32_t s_aud_bench_end    = 0;
static volatile uint32_t s_aud_bench_dur    = 0;
static volatile uint32_t s_aud_bench_pkts   = 0;
static volatile uint32_t s_aud_bench_bytes  = 0;
static volatile uint32_t s_aud_bench_full   = 0;
static uint8_t           s_aud_bench_buf[500];
static volatile uint32_t s_rx_bytes      = 0;
static volatile uint32_t s_tx_bytes      = 0;

static t3_scpi_chan_t s_ble_chan;

/* --- btstack task callbacks (must be fast & non-blocking) --- */

int t3_ble_scpi_on_connect_ex(uint16_t con_handle, uint8_t addr_type, const uint8_t peer_le6[6])
{
    if (peer_le6 && t3_sampler_ble_acl_on_connect(addr_type, peer_le6) != 0) {
        s_acl_denied    = 1;
        s_connected     = 0;
        s_nus_notify_en = 0;
        s_log_notify_en = 0;
        s_aud_notify_en = 0;
        t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "BLE_ACL_DENY",
                             (int32_t)addr_type, (int32_t)con_handle);
        return -1;
    }
    s_acl_denied    = 0;
    s_connected     = 1;
    s_mtu           = 23;
    s_nus_notify_en = 0;
    s_log_notify_en = 0;
    s_aud_notify_en = 0;
    s_log_need_lf   = 0;
    t3_rx_ring_mark_reset(&s_rx_ring);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "BLE_CONN", (int32_t)con_handle, 0);
    os_sem_post(&s_rx_sem);
    return 0;
}

void t3_ble_scpi_on_connect(uint16_t con_handle)
{
    (void)t3_ble_scpi_on_connect_ex(con_handle, 0U, NULL);
}

void t3_ble_scpi_on_disconnect(void)
{
    s_acl_denied    = 0;
    s_connected     = 0;
    s_mtu           = 23;
    s_nus_notify_en = 0;
    s_log_notify_en = 0;
    s_aud_notify_en = 0;
    s_log_need_lf   = 0;
    /* P2-01 (C1): disarm REC ARM and trigger capture abort immediately in btstack callback,
     * closing any fast-reconnect window between UI loop ticks. Also clear D12 remote lock. */
    t3_ui_disarm_rec_reason((uint8_t)T3_REC_ARM_REASON_BLE_DISC);
    t3_ui_disarm_ota();
    t3_audio_on_ble_disconnect();
    t3_sampler_on_ble_disconnect();
    t3_sampler_ble_acl_on_disconnect();
    t3_rx_ring_mark_reset(&s_rx_ring);
    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "BLE_DISC", 0, 0);
    os_sem_post(&s_rx_sem);
    os_sem_post(&s_tx_sem);
}

void t3_ble_scpi_on_mtu(uint16_t mtu)
{
    if (mtu < 23U) mtu = 23U;
    if (mtu > 517U) mtu = 517U;
    s_mtu = mtu;
}

void t3_ble_scpi_on_cccd(uint8_t enabled)
{
    if (s_acl_denied) return;
    s_nus_notify_en = enabled ? 1U : 0U;
}

void t3_ble_scpi_on_log_cccd(uint8_t enabled)
{
    if (s_acl_denied) return;
    s_log_notify_en = enabled ? 1U : 0U;
    if (s_log_notify_en) {
        os_sem_post(&s_rx_sem);
    }
}

void t3_ble_scpi_on_aud_cccd(uint8_t enabled)
{
    if (s_acl_denied) return;
    s_aud_notify_en = enabled ? 1U : 0U;
    if (s_aud_notify_en) {
        os_sem_post(&s_rx_sem);
    } else if (t3_audio_cap_is_active()) {
        /* P3-03: CCCD disabled while connected -> hard-abort capture immediately
         * so ONESHOT/STREAM cannot wedge in SENDING or drop endlessly. */
        t3_audio_cap_hard_abort();
    }
}

void t3_ble_scpi_wake_tx(void)
{
    os_sem_post(&s_rx_sem);
}

uint8_t t3_ble_scpi_aud_ready(uint16_t *out_mtu)
{
    if (out_mtu) *out_mtu = s_mtu;
    return (s_connected && s_aud_notify_en) ? 1U : 0U;
}

void t3_ble_scpi_on_rx(const uint8_t *data, uint16_t len)
{
    if (s_acl_denied || !data || len == 0) return;
    size_t pushed = t3_rx_ring_push(&s_rx_ring, data, len);
    s_rx_bytes += (uint32_t)pushed;
    os_sem_post(&s_rx_sem);
}

void t3_ble_scpi_on_can_send(void)
{
    os_sem_post(&s_tx_sem);
}

static inline uint16_t att_payload_max(void)
{
    return (uint16_t)(s_mtu - 3U); /* s_mtu is always >= 23 */
}

/* --- MTU-chunked BLE NUS TX write callback for ksstech/scpi --- */
static int ble_nus_write(const void *data, int len, void *ud)
{
    (void)ud;
    if (!data || len <= 0) return 0;

    const uint8_t *p = (const uint8_t *)data;
    int left = len;

    while (left > 0) {
        if (!s_connected || !s_nus_notify_en) {
            break;
        }
        uint16_t chunk_max = att_payload_max();
        if (chunk_max > 244U) {
            chunk_max = 244U; /* safe BLE 4.2/5.0 PDU-friendly chunk cap */
        }
        uint16_t n = (left > (int)chunk_max) ? chunk_max : (uint16_t)left;

        int rc = -1;
        uint32_t start_ms = t3_now_ms();
        for (;;) {
            rc = t3_ble_nus_notify(p, n);
            if (rc == 0) {
                s_tx_bytes += n;
                break;
            }
            if (rc < 0 || !s_connected || !s_nus_notify_en) {
                return len; /* disconnected / disabled */
            }
            if ((t3_now_ms() - start_ms) > 500U) {
                return len; /* peer stalled; drop remainder safely */
            }
            os_sem_pend(&s_tx_sem, 2); /* 20 ms max wait per retry */
        }

        p    += n;
        left -= (int)n;
    }
    return len;
}

/* --- Dedicated "t3_scpi" RTOS task --- */
static __attribute__((noinline)) void scpi_task(void *priv)
{
    (void)priv;
    t3_scpi_chan_init(&s_ble_chan, 0, ble_nus_write, NULL);
    t3_sampler_fs_boot_init();

    uint32_t last_log_tx_ms = t3_now_ms() - 100U;
    uint8_t  skip_pend      = 0U;
    uint8_t  aud_burst      = 0U;

    for (;;) {
        /* Wait up to 100 ms (10 ticks) unless Priority-3 audio TX has more packets ready */
        if (!skip_pend) {
            os_sem_pend(&s_rx_sem, 10);
        }
        skip_pend = 0U;

        /* Priority 1: drain all SCPI RX and send SCPI replies first */
        t3_stack_mark_sp(T3_TASK_SCPI);
        for (;;) {
            uint8_t b = 0;
            t3_rx_pop_t ev = t3_rx_ring_pop(&s_rx_ring, &b);
            if (ev == T3_RX_POP_EMPTY) {
                break;
            }
            if (ev == T3_RX_POP_RESET) {
                t3_scpi_chan_reset_rx(&s_ble_chan);
            } else if (ev == T3_RX_POP_OVERFLOW) {
                t3_scpi_chan_reset_rx(&s_ble_chan);
                vScpiError(&s_ble_chan.ctx, -363, NULL);
            } else {
                t3_scpi_chan_feed(&s_ble_chan, &b, 1);
            }
        }

        t3_sampler_ota_poll();

        /* Priority 2: rate-limited (<= 10 notifies/s, 1 per turn) 6E400004 event log notify.
         * Peek -> notify -> consume-on-success guarantees zero transport drops on BLE_BUFFER_FULL. */
        uint32_t now_ms = t3_now_ms();
        if (s_connected && s_log_notify_en && (uint32_t)(now_ms - last_log_tx_ms) >= 100U) {
            if (s_log_need_lf) {
                /* P3-03: flush lone LF after a truncated 23-byte MTU multi-chunk abort
                 * so the next valid event line is never glued to the broken fragment. */
                static const u8 lf = '\n';
                if (t3_ble_log_notify(&lf, 1U) == 0) {
                    s_log_need_lf = 0;
                    s_tx_bytes += 1U;
                    last_log_tx_ms = now_ms;
                }
            } else {
                t3_evlog_entry_t ev;
                t3_evlog_peek_tok_t tok;
                if (t3_sampler_evlog_peek(&ev, &tok)) {
                    char line[T3_EVLOG_LINE_MAX];
                    int n = t3_evlog_format_line(&ev, line, sizeof(line) - 1U);
                    if (n > 0) {
                        line[n++] = '\n';
                        uint16_t max_len = att_payload_max();
                        if ((uint16_t)n <= max_len) {
                            int rc = t3_ble_log_notify((const u8 *)line, (u16)n);
                            if (rc == 0) {
                                t3_sampler_evlog_consume(&tok, 1U);
                                s_tx_bytes += (uint32_t)n;
                                last_log_tx_ms = now_ms;
                            }
                        } else {
                            /* Multi-chunk notify only if peer kept 23 B MTU: probe chunk 0 first
                             * non-blockingly so BLE_BUFFER_FULL never stalls or splits the line. */
                            int rc0 = t3_ble_log_notify((const u8 *)line, max_len);
                            if (rc0 == 0) {
                                s_tx_bytes += max_len;
                                int off = (int)max_len;
                                uint32_t t0 = t3_now_ms();
                                while (off < n && s_connected && s_log_notify_en) {
                                    uint16_t chunk = (uint16_t)((n - off > (int)max_len) ? max_len : (n - off));
                                    int rc = t3_ble_log_notify((const u8 *)(line + off), chunk);
                                    if (rc == 0) {
                                        off += (int)chunk;
                                        s_tx_bytes += chunk;
                                    } else if (rc < 0 || (uint32_t)(t3_now_ms() - t0) > 200U) {
                                        break;
                                    } else {
                                        os_sem_pend(&s_tx_sem, 2);
                                    }
                                }
                                uint8_t delivered = (off >= n) ? 1U : 0U;
                                if (!delivered) {
                                    s_log_need_lf = 1;
                                }
                                t3_sampler_evlog_consume(&tok, delivered);
                                last_log_tx_ms = now_ms;
                            }
                        }
                    } else {
                        t3_sampler_evlog_consume(&tok, 0U); /* unformattable entry guard */
                    }
                }
            }
        }

        /* Priority 3: 6E400005 Audio TX (yields to Priorities 1-2 between every packet,
         * and always yields >= 1 OS tick per 4-packet burst or on BLE_BUFFER_FULL so
         * lower-priority tasks, UI, and the WDT kicker never starve). */
        if (s_connected && s_aud_notify_en && t3_audio_tx_has_pending()) {
            uint8_t apkt[T3_AUD_CAP_PKT_SIZE];
            uint16_t alen = t3_audio_tx_peek_packet(apkt, (uint16_t)sizeof(apkt));
            if (alen > 0U) {
                int rc = t3_ble_aud_notify(apkt, alen);
                if (rc == 0) {
                    t3_audio_tx_consume_packet();
                    s_tx_bytes += alen;
                    if (t3_audio_tx_has_pending()) {
                        aud_burst++;
                        if (aud_burst >= 4U) {
                            aud_burst = 0U;
                            os_time_dly(1); /* guaranteed 10 ms yield for UI/WDT/btstack */
                        }
                        skip_pend = 1U;
                    } else {
                        aud_burst = 0U;
                    }
                } else if (rc > 0) {
                    /* BLE TX cbuf full: guaranteed 10 ms yield so btstack drains cbuf
                     * and Priority-1 SCPI replies always retain TX headroom. */
                    aud_burst = 0U;
                    os_time_dly(1);
                    skip_pend = 1U;
                } else {
                    /* P3-03: notify returned < 0 (CCCD off / link error) -> hard-abort capture. */
                    aud_burst = 0U;
                    t3_audio_cap_hard_abort();
                }
            }
        } else if (t3_audio_cap_is_active() && (!s_connected || !s_aud_notify_en)) {
            /* P3-03 defensive guard: if CCCD/link dropped while capture active, hard-abort. */
            aud_burst = 0U;
            t3_audio_cap_hard_abort();
        }
        else if (s_aud_bench_active) {
            uint32_t b_now = t3_now_ms();
            if (!s_connected || !s_aud_notify_en || (uint32_t)(b_now - s_aud_bench_start) >= s_aud_bench_dur) {
                s_aud_bench_end    = b_now;
                s_aud_bench_active = 0U;
                aud_burst          = 0U;
            } else {
                uint16_t plen = s_aud_bench_len;
                uint16_t max_p = att_payload_max();
                if (plen > max_p) plen = max_p;
                if (plen > sizeof(s_aud_bench_buf)) plen = (uint16_t)sizeof(s_aud_bench_buf);
                /* Stamp seq in bytes 0..3 so receiver can verify zero dropped packets */
                uint32_t seq = s_aud_bench_pkts;
                s_aud_bench_buf[0] = (uint8_t)(seq & 0xFFU);
                s_aud_bench_buf[1] = (uint8_t)((seq >> 8) & 0xFFU);
                s_aud_bench_buf[2] = (uint8_t)((seq >> 16) & 0xFFU);
                s_aud_bench_buf[3] = (uint8_t)((seq >> 24) & 0xFFU);
                int rc = t3_ble_aud_notify(s_aud_bench_buf, plen);
                if (rc == 0) {
                    s_aud_bench_pkts++;
                    s_aud_bench_bytes += plen;
                    s_tx_bytes += plen;
                    aud_burst++;
                    if (aud_burst >= 4U) {
                        aud_burst = 0U;
                        os_time_dly(1); /* guaranteed 10 ms yield for UI/WDT/btstack */
                    }
                    skip_pend = 1U;
                } else if (rc > 0) {
                    s_aud_bench_full++;
                    aud_burst = 0U;
                    os_time_dly(1); /* guaranteed 10 ms yield on BLE_BUFFER_FULL */
                    skip_pend = 1U;
                } else {
                    s_aud_bench_end    = b_now;
                    s_aud_bench_active = 0U;
                    aud_burst          = 0U;
                }
            }
        }
        else {
            aud_burst = 0U;
            /* Priority 4: async LittleFS logger flush (runs even when BLE is disconnected;
             * skipped during active audio capture or benchmark to avoid erase latency). */
            if (!t3_audio_cap_is_active()) {
                t3_sampler_fs_flush_tick(t3_now_ms());
            }
        }
    }
}

static void scpi_task_entry(void *priv)
{
    volatile uint32_t anchor = 0U;
    t3_stack_task_register(T3_TASK_SCPI, (uintptr_t)&anchor);
    __asm__ volatile("" ::: "memory");
    scpi_task(priv);
}

int t3_ble_scpi_start(void)
{
    t3_rx_ring_init(&s_rx_ring, s_rx_buf, RX_RING_SIZE);
    os_sem_create(&s_rx_sem, 0);
    os_sem_create(&s_tx_sem, 0);
    return task_create(scpi_task_entry, NULL, "t3_scpi");
}

int t3_ble_scpi_get_link_info(t3_ble_link_info_t *out)
{
    if (!out) return -1;
    out->connected = (s_connected != 0);
    out->mtu       = s_mtu;
    out->notify_en = (s_nus_notify_en != 0);
    return 0;
}

uint32_t t3_ble_scpi_get_rx_bytes(void) { return s_rx_bytes; }
uint32_t t3_ble_scpi_get_tx_bytes(void) { return s_tx_bytes; }

extern void t3_ble_force_disconnect(void);

void t3_ble_scpi_quiesce_disconnect(uint32_t timeout_ms)
{
    if (s_connected) {
        t3_ble_force_disconnect();
        uint32_t loops = (timeout_ms + 19U) / 20U;
        for (uint32_t i = 0U; i < loops && s_connected; i++) {
            os_time_dly(2);
        }
    }
}

int t3_ble_scpi_diag_aud_bench_start(uint16_t pkt_len, uint16_t dur_ms)
{
    if (!s_connected || !s_aud_notify_en) return -221;
    if (pkt_len < 20U || pkt_len > sizeof(s_aud_bench_buf)) return -222;
    if (dur_ms < 500U || dur_ms > 30000U) return -222;
    uint16_t max_p = att_payload_max();
    if (pkt_len > max_p) return -221;
    for (uint16_t i = 0U; i < pkt_len; i++) {
        s_aud_bench_buf[i] = (uint8_t)(i & 0xFFU);
    }
    s_aud_bench_len    = pkt_len;
    s_aud_bench_dur    = dur_ms;
    s_aud_bench_pkts   = 0U;
    s_aud_bench_bytes  = 0U;
    s_aud_bench_full   = 0U;
    s_aud_bench_start  = t3_now_ms();
    s_aud_bench_end    = s_aud_bench_start;
    s_aud_bench_active = 1U;
    os_sem_post(&s_rx_sem);
    return 0;
}

void t3_ble_scpi_diag_aud_bench_abort(void)
{
    if (s_aud_bench_active) {
        s_aud_bench_end    = t3_now_ms();
        s_aud_bench_active = 0U;
    }
}

uint8_t t3_ble_scpi_diag_aud_bench_is_active(void)
{
    return s_aud_bench_active ? 1U : 0U;
}

int t3_ble_scpi_diag_aud_bench_status(char *buf, size_t cap)
{
    if (!buf || cap == 0U) return -200;
    uint8_t act = s_aud_bench_active;
    uint32_t dt = act ? (t3_now_ms() - s_aud_bench_start) : (s_aud_bench_end - s_aud_bench_start);
    uint32_t bytes = s_aud_bench_bytes;
    uint32_t kbps_x10 = (dt > 0U) ? (uint32_t)(((uint64_t)bytes * 80ULL) / (uint64_t)dt) : 0U;
    int w = snprintf(buf, cap,
                     "ACT=%u,MTU=%u,LEN=%u,PKTS=%u,BYTES=%u,MS=%u,KBPS=%u.%u,FULL=%u",
                     (unsigned)act, (unsigned)s_mtu, (unsigned)s_aud_bench_len,
                     (unsigned)s_aud_bench_pkts, (unsigned)bytes, (unsigned)dt,
                     (unsigned)(kbps_x10 / 10U), (unsigned)(kbps_x10 % 10U),
                     (unsigned)s_aud_bench_full);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

uint32_t t3_ble_scpi_static_ram_bytes(void)
{
    return (uint32_t)(sizeof(s_rx_buf) + sizeof(s_rx_ring) +
                      sizeof(s_rx_sem) + sizeof(s_tx_sem));
}
