/*
 * ATORCH T3 Open Firmware — Heap & Stack Memory Diagnostics (Pure C99)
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

/* Event-driven heap floor probe: call right after large allocations (OTA, audio).
 * The owner (sampler) registers the hook; host builds leave it NULL (no-op). */
typedef void (*t3_mem_probe_fn)(void);
void t3_mem_probe_register(t3_mem_probe_fn fn);
void t3_mem_probe(void);

typedef struct {
    uint32_t free_b;      /* current free (memory_get_size(P_MEMORY_UNUSED)) */
    uint32_t floor_b;     /* lowest free since boot (1 Hz samples + probes; not reset by *RST) */
    uint32_t total_b;     /* heap total */
    uint32_t port_free_b; /* xPortGetFreeHeapSize() */
    uint32_t port_min_b;  /* xPortGetMinimumEverFreeHeapSize() (allocator-exact if same heap) */
    uint32_t probes;      /* event probe count */
} t3_mem_peak_t;

/* "FREE=..,FLOOR=..,PEAK_USED=..,TOTAL=..,PORT_FREE=..,PORT_MIN=..,PORT_PEAK=..,SAME=0|1,PROBES=.." */
int t3_mem_format_peak(const t3_mem_peak_t *m, char *buf, size_t cap);

/* --- Per-task stack high-water-mark diagnostics (BR35 MMU-safe) --- */
#define T3_STACK_PAINT_PAT      0xA5A5A5A5UL
#define T3_STACK_MARGIN_WDS     128U

/* Configured task stack sizes in 32-bit words (apply_f1_overlay.py task_info_table) */
#define T3_STACK_SAMPLER_WDS    1024U
#define T3_STACK_AUDIO_WDS      512U
#define T3_STACK_SCPI_WDS       1536U
#define T3_STACK_UI_WDS         1024U

typedef enum {
    T3_TASK_SAMPLER = 0,
    T3_TASK_AUDIO   = 1,
    T3_TASK_SCPI    = 2,
    T3_TASK_UI      = 3,
    T3_TASK_COUNT   = 4
} t3_task_id_t;

typedef struct {
    uint32_t used_b;    /* monotonic peak used bytes (max of kernel CSW HWM and 0-CSW paint-scan) */
    uint32_t free_b;    /* remaining bytes (size_b - used_b) */
    uint32_t size_b;    /* configured stack size (bytes) */
    uint8_t  painted;   /* 1 if task registered or kernel CSW synced, else 0 */
    uint8_t  saturated; /* 1 if lowest painted word changed or used_b >= size_b - 64 */
} t3_stack_stat_t;

/* Optional RTOS bridge registered by target firmware (NULL in host builds).
 * On BR35, OSCtxSw2 dynamically unmaps sleeping tasks' stack pages below SP and
 * returns them to pmalloc; reading another task's virtual stack faults the MMU,
 * startup paint below SP is lost when pmalloc recycles freed pages, and allocating
 * a large paint array inside a live task loop pushes SP near stack overflow.
 * The bridge pairs kernel CSW HWM (task_info max_wd * 4 + TCB saved SP, zero
 * cross-task stack reads) with zero-allocation intra-task SP watermarks. */
typedef struct {
    int  (*bind_self)(t3_task_id_t id, uint16_t size_words,
                      uintptr_t *out_stk_top);
    void (*sync_all)(void);
} t3_stack_os_ops_t;

void t3_stack_set_os_ops(const t3_stack_os_ops_t *ops);
void t3_stack_reset_slots(void);

/* Call once from a minimal-frame task entry wrapper BEFORE calling the noinline task body. */
void t3_stack_task_register(t3_task_id_t id, uintptr_t fallback_anchor);

/* Zero-allocation live SP watermark (call from deep leaf functions inside task `id`). */
void t3_stack_mark_sp(t3_task_id_t id);

/* Monotonically record a measured stack depth for task `id` (from CSW HWM or SP mark). */
void t3_stack_record_hwm(t3_task_id_t id, uint32_t used_b, uint8_t saturated, uint8_t from_leaf);

/* Pure-C99 buffer scanner (host-testable with fake painted stack arrays). */
void t3_stack_scan_buf(const uint32_t *paint_lo, uint16_t paint_words,
                       uintptr_t anchor, uint16_t size_words,
                       t3_stack_stat_t *out);

/* Read-only live query of one or all tasks (safe from t3_scpi; never touches other stacks). */
void t3_stack_scan_task(t3_task_id_t id, t3_stack_stat_t *out);
void t3_stack_scan_all(t3_stack_stat_t out[T3_TASK_COUNT]);

/* "SAMPLER=u/f/s/sat,AUDIO=u/f/s/sat,SCPI=u/f/s/sat,UI=u/f/s/sat" */
int t3_stack_format_all(const t3_stack_stat_t stats[T3_TASK_COUNT],
                        char *buf, size_t cap);

uint32_t t3_stack_static_ram_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_MEM_DIAG_H */
