/*
 * ATORCH T3 Open Firmware — XIP SCPI Help Document & Word-Wrapped Formatter
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_HELP_H
#define T3_HELP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_HELP_TOPIC_COUNT  9U
#define T3_HELP_COLS         37U
#define T3_HELP_LINE_STRIDE  (T3_HELP_COLS + 1U) /* 38 B incl. NUL */
#define T3_HELP_MAX_LINES    96U

/* Line style tags for 5x7 color-coded UI rendering */
enum {
    T3_HELP_STY_BODY = 0,
    T3_HELP_STY_HEAD = 1,
    T3_HELP_STY_CODE = 2,
    T3_HELP_STY_BOLD = 3
};

typedef uint8_t (*t3_help_diag_fn)(void *ctx);
typedef void    (*t3_help_lock_fn)(void *ctx);

/* Initialize XIP HTML help index (vHelpAscii(true) + dynamic "diag" section callback).
 * lock_fn/unlock_fn serialize xHelpBlocks() across t3_ui and scpi_task. */
int  t3_help_init(t3_help_diag_fn diag_fn, t3_help_lock_fn lock_fn,
                  t3_help_lock_fn unlock_fn, void *ctx);

int  t3_help_topic_count(void);
int  t3_help_topic_info(int idx, char *id_out, size_t id_cap,
                        char *title_out, size_t title_cap);
int  t3_help_find_idx(const char *id_or_title);

/* Render topic into caller-provided line buffer (returns line count 0..max_lines, or -1). */
int  t3_help_render_topic(int topic_idx,
                          char (*out_lines)[T3_HELP_LINE_STRIDE],
                          uint8_t *out_styles,
                          uint8_t max_lines,
                          uint8_t cols);

/* Single-line PyVISA-safe SCPI formatters (<= 250 chars). */
int  t3_help_format_topics(char *buf, size_t cap);
int  t3_help_query_topic(const char *topic, int32_t start_line, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_HELP_H */

