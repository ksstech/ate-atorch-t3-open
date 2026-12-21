/*
 * ATORCH T3 Open Firmware — Heap & Component Memory Diagnostics (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_mem_diag.h"

#include <stdio.h>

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
