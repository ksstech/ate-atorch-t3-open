/*
 * ATORCH T3 Open Firmware — Runtime Serial Debug Log Level (P2b / D10)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_DBG_H
#define T3_DBG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    T3_DBG_OFF  = 0, /* quiet (default at boot and after *RST) */
    T3_DBG_ERR  = 1, /* errors and faults */
    T3_DBG_INFO = 2, /* boot and state transitions */
    T3_DBG_VERB = 3  /* verbose diagnostic trace */
} t3_dbg_level_t;

#define T3_DBG_LEVEL_MAX 3U

extern volatile uint8_t g_t3_dbg_level;

/* Lightweight runtime-gated serial log macro (zero printf formatting overhead when quiet). */
#define T3_DBG_LOG(lvl, fmt, ...)                                      \
    do {                                                               \
        if (g_t3_dbg_level >= (uint8_t)(lvl)) {                        \
            printf(fmt, ##__VA_ARGS__);                                \
        }                                                              \
    } while (0)

#ifdef __cplusplus
}
#endif

#endif /* T3_DBG_H */
