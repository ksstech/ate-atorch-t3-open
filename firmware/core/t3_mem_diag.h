/*
 * ATORCH T3 Open Firmware — Heap & Component Memory Diagnostics (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_MEM_DIAG_H
#define T3_MEM_DIAG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Update 1 Hz sampled minimum free heap (initializes on first non-zero sample) */
void t3_mem_sample_update(uint32_t cur_free_b, uint32_t *min_free_sampled);

/* Release format for SYST:DIAG:MEM?: "<free_b>,<min_free_sampled>,<total_b>" */
int t3_mem_format_release(uint32_t free_b, uint32_t min_free_sampled,
                          uint32_t total_b, char *buf, size_t cap);

typedef struct {
    uint32_t bss_b;
    uint32_t data_b;
    uint32_t dcode_b;
    uint32_t heap_total_b;
    uint32_t heap_used_b;
    uint32_t heap_free_b;
    uint32_t min_free_sampled;
    uint32_t sampler_b;
    uint32_t ui_b;
    uint32_t ble_b;
    uint32_t scpi_b;
    uint32_t evlog_b;
    uint32_t stacks_b;
} t3_mem_comp_t;

/* DIAGS format for DIAG:MEM? */
int t3_mem_format_diag(const t3_mem_comp_t *m, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_MEM_DIAG_H */
