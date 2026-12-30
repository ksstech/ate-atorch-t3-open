/*
 * ATORCH T3 Open Firmware — Heap & Stack Memory Diagnostics (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_mem_diag.h"

#include <stdio.h>
#include <string.h>

static t3_mem_probe_fn s_probe_fn = NULL;

void t3_mem_probe_register(t3_mem_probe_fn fn)
{
    s_probe_fn = fn;
}

void t3_mem_probe(void)
{
    t3_mem_probe_fn fn = s_probe_fn;
    if (fn) fn();
}

int t3_mem_format_peak(const t3_mem_peak_t *m, char *buf, size_t cap)
{
    if (!m || !buf || cap == 0U) return -1;
    uint32_t peak_used = (m->floor_b > 0U && m->total_b > m->floor_b)
                             ? (m->total_b - m->floor_b)
                             : 0U;
    uint32_t port_peak = ((m->port_free_b > 0U || m->port_min_b > 0U) &&
                          m->total_b > m->port_min_b)
                             ? (m->total_b - m->port_min_b)
                             : 0U;
    unsigned same = (m->free_b > 0U && m->port_free_b == m->free_b) ? 1U : 0U;
    int w = snprintf(buf, cap,
                     "FREE=%u,FLOOR=%u,PEAK_USED=%u,TOTAL=%u,PORT_FREE=%u,PORT_MIN=%u,PORT_PEAK=%u,SAME=%u,PROBES=%u",
                     (unsigned)m->free_b, (unsigned)m->floor_b, (unsigned)peak_used,
                     (unsigned)m->total_b, (unsigned)m->port_free_b, (unsigned)m->port_min_b,
                     (unsigned)port_peak, same, (unsigned)m->probes);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

void t3_mem_sample_update(uint32_t cur_free_b, uint32_t *min_free_sampled)
{
    if (!min_free_sampled) return;
    if (*min_free_sampled == 0U || cur_free_b < *min_free_sampled) {
        *min_free_sampled = cur_free_b;
    }
}

int t3_mem_format_release(uint32_t free_b, uint32_t min_free_sampled,
                          uint32_t total_b, char *buf, size_t cap)
{
    if (!buf || cap == 0U) return -1;
    int w = snprintf(buf, cap, "%u,%u,%u",
                     (unsigned)free_b, (unsigned)min_free_sampled, (unsigned)total_b);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

int t3_mem_format_diag(const t3_mem_comp_t *m, char *buf, size_t cap)
{
    if (!m || !buf || cap == 0U) return -1;
    int w = snprintf(
        buf, cap,
        "BSS=%u,DATA=%u,DCODE=%u,HEAP_TOT=%u,HEAP_USED=%u,HEAP_FREE=%u,MIN_SAMPLED=%u,SAMPLER=%u,UI=%u,BLE=%u,SCPI=%u,EVLOG=%u,STACKS=%u",
        (unsigned)m->bss_b,
        (unsigned)m->data_b,
        (unsigned)m->dcode_b,
        (unsigned)m->heap_total_b,
        (unsigned)m->heap_used_b,
        (unsigned)m->heap_free_b,
        (unsigned)m->min_free_sampled,
        (unsigned)m->sampler_b,
        (unsigned)m->ui_b,
        (unsigned)m->ble_b,
        (unsigned)m->scpi_b,
        (unsigned)m->evlog_b,
        (unsigned)m->stacks_b
    );
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

/* --- Per-task stack HWM storage (4 * 8 B = 32 B on 32-bit target <= 64 B) --- */

#define T3_STK_F_REG   0x01U
#define T3_STK_F_SAT   0x02U
#define T3_STK_F_LEAF  0x04U
#define T3_STK_F_CSW   0x08U
#define T3_STK_F_BOUND 0x10U

typedef struct {
    uintptr_t stk_top;   /* exact stack top (StkBottom + size_b on BR35, anchor on host) */
    uint16_t  hwm_bytes; /* monotonic max used bytes */
    uint8_t   flags;
    uint8_t   rsv;
} t3_stack_slot_t;

static volatile t3_stack_slot_t s_stack_slots[T3_TASK_COUNT];
static const t3_stack_os_ops_t *s_os_ops = NULL;
#if UINTPTR_MAX == 0xFFFFFFFFUL
_Static_assert(sizeof(s_stack_slots) <= 64U, "stack HWM static RAM exceeds 64 B budget");
#endif

static const uint16_t k_task_size_wds[T3_TASK_COUNT] = {
    T3_STACK_SAMPLER_WDS,
    T3_STACK_AUDIO_WDS,
    T3_STACK_SCPI_WDS,
    T3_STACK_UI_WDS,
};

void t3_stack_set_os_ops(const t3_stack_os_ops_t *ops)
{
    s_os_ops = ops;
}

void t3_stack_reset_slots(void)
{
    memset((void *)s_stack_slots, 0, sizeof(s_stack_slots));
}

static void stack_try_bind_self(t3_task_id_t id, uintptr_t fallback_anchor)
{
    if ((unsigned)id >= (unsigned)T3_TASK_COUNT) return;
    uintptr_t top = fallback_anchor;
    uint8_t bound = 0U;
    const t3_stack_os_ops_t *ops = s_os_ops;
    if (ops && ops->bind_self) {
        uintptr_t os_top = 0U;
        if (ops->bind_self(id, k_task_size_wds[id], &os_top) == 0 && os_top != 0U) {
            top   = os_top;
            bound = 1U;
        }
    }
    if (top != 0U) {
        s_stack_slots[id].stk_top = top;
    }
    __asm__ volatile("" ::: "memory");
    s_stack_slots[id].flags |= (uint8_t)(T3_STK_F_REG | (bound ? T3_STK_F_BOUND : 0U));
}

void t3_stack_task_register(t3_task_id_t id, uintptr_t fallback_anchor)
{
    stack_try_bind_self(id, fallback_anchor);
}

void t3_stack_record_hwm(t3_task_id_t id, uint32_t used_b, uint8_t saturated, uint8_t from_leaf)
{
    if ((unsigned)id >= (unsigned)T3_TASK_COUNT) return;
    uint32_t size_b = (uint32_t)k_task_size_wds[id] * (uint32_t)sizeof(uint32_t);
    if (used_b > size_b) used_b = size_b;
    uint16_t u16 = (used_b > 0xFFFFU) ? 0xFFFFU : (uint16_t)used_b;
    if (u16 > s_stack_slots[id].hwm_bytes) {
        s_stack_slots[id].hwm_bytes = u16;
    }
    uint8_t fl = s_stack_slots[id].flags;
    if (saturated) fl |= T3_STK_F_SAT;
    fl |= from_leaf ? T3_STK_F_LEAF : T3_STK_F_CSW;
    s_stack_slots[id].flags = fl;
}

void t3_stack_mark_sp(t3_task_id_t id)
{
    if ((unsigned)id >= (unsigned)T3_TASK_COUNT) return;
    const t3_stack_os_ops_t *ops = s_os_ops;
    if (ops && ops->bind_self && !(s_stack_slots[id].flags & T3_STK_F_BOUND)) {
        stack_try_bind_self(id, s_stack_slots[id].stk_top);
    }
    uintptr_t top = s_stack_slots[id].stk_top;
    if (top == 0U) return;
    volatile uintptr_t sp_here = 0U;
    uintptr_t cur = (uintptr_t)&sp_here;
    if (top > cur) {
        uintptr_t diff = top - cur;
        uint32_t size_b = (uint32_t)k_task_size_wds[id] * (uint32_t)sizeof(uint32_t);
        if (diff <= (uintptr_t)size_b) {
            t3_stack_record_hwm(id, (uint32_t)diff, 0U, 1U);
        }
    }
}

void t3_stack_scan_buf(const uint32_t *paint_lo, uint16_t paint_words,
                       uintptr_t anchor, uint16_t size_words,
                       t3_stack_stat_t *out)
{
    if (!out) return;
    uint32_t size_b = (uint32_t)size_words * (uint32_t)sizeof(uint32_t);
    out->used_b    = 0U;
    out->free_b    = 0U;
    out->size_b    = size_b;
    out->painted   = 0U;
    out->saturated = 0U;
    if (!paint_lo || paint_words == 0U) {
        return;
    }
    out->painted = 1U;
    const volatile uint32_t *p = (const volatile uint32_t *)paint_lo;
    uint32_t untouched = 0U;
    while (untouched < (uint32_t)paint_words) {
        if (p[untouched] != T3_STACK_PAINT_PAT) {
            break;
        }
        untouched++;
    }
    out->free_b    = untouched * (uint32_t)sizeof(uint32_t);
    out->saturated = (untouched == 0U) ? 1U : 0U;
    uintptr_t first_changed = (uintptr_t)paint_lo + (uintptr_t)out->free_b;
    if (anchor > first_changed) {
        uintptr_t diff = anchor - first_changed;
        uint32_t used = (diff > (uintptr_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)diff;
        if (size_b > 0U && used > size_b) {
            used = size_b;
        }
        out->used_b = used;
    }
}

static void stack_export_slot(t3_task_id_t id, t3_stack_stat_t *out)
{
    uint32_t size_b = (uint32_t)k_task_size_wds[id] * (uint32_t)sizeof(uint32_t);
    uint8_t  fl     = s_stack_slots[id].flags;
    uint32_t used_b = s_stack_slots[id].hwm_bytes;
    if (used_b > size_b) used_b = size_b;
    out->size_b    = size_b;
    out->painted   = (fl & (T3_STK_F_REG | T3_STK_F_CSW)) ? 1U : 0U;
    out->used_b    = used_b;
    out->free_b    = (out->painted && size_b > used_b) ? (size_b - used_b) : 0U;
    out->saturated = ((fl & T3_STK_F_SAT) || (out->painted && (used_b + 64U >= size_b))) ? 1U : 0U;
}

void t3_stack_scan_task(t3_task_id_t id, t3_stack_stat_t *out)
{
    if (!out) return;
    if ((unsigned)id >= (unsigned)T3_TASK_COUNT) {
        memset(out, 0, sizeof(*out));
        return;
    }
    const t3_stack_os_ops_t *ops = s_os_ops;
    if (ops && ops->sync_all) {
        ops->sync_all();
    }
    stack_export_slot(id, out);
}

void t3_stack_scan_all(t3_stack_stat_t out[T3_TASK_COUNT])
{
    if (!out) return;
    const t3_stack_os_ops_t *ops = s_os_ops;
    if (ops && ops->sync_all) {
        ops->sync_all();
    }
    for (int i = 0; i < (int)T3_TASK_COUNT; i++) {
        stack_export_slot((t3_task_id_t)i, &out[i]);
    }
}

int t3_stack_format_all(const t3_stack_stat_t stats[T3_TASK_COUNT],
                        char *buf, size_t cap)
{
    if (!stats || !buf || cap == 0U) return -1;
    int w = snprintf(buf, cap,
                     "SAMPLER=%u/%u/%u/%u,AUDIO=%u/%u/%u/%u,SCPI=%u/%u/%u/%u,UI=%u/%u/%u/%u",
                     (unsigned)stats[T3_TASK_SAMPLER].used_b,
                     (unsigned)stats[T3_TASK_SAMPLER].free_b,
                     (unsigned)stats[T3_TASK_SAMPLER].size_b,
                     (unsigned)stats[T3_TASK_SAMPLER].saturated,
                     (unsigned)stats[T3_TASK_AUDIO].used_b,
                     (unsigned)stats[T3_TASK_AUDIO].free_b,
                     (unsigned)stats[T3_TASK_AUDIO].size_b,
                     (unsigned)stats[T3_TASK_AUDIO].saturated,
                     (unsigned)stats[T3_TASK_SCPI].used_b,
                     (unsigned)stats[T3_TASK_SCPI].free_b,
                     (unsigned)stats[T3_TASK_SCPI].size_b,
                     (unsigned)stats[T3_TASK_SCPI].saturated,
                     (unsigned)stats[T3_TASK_UI].used_b,
                     (unsigned)stats[T3_TASK_UI].free_b,
                     (unsigned)stats[T3_TASK_UI].size_b,
                     (unsigned)stats[T3_TASK_UI].saturated);
    return (w < 0 || (size_t)w >= cap) ? -1 : w;
}

uint32_t t3_stack_static_ram_bytes(void)
{
    return (uint32_t)sizeof(s_stack_slots);
}
