// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
// graph_view.h — Layer 2: interactive viewport (Live/Hold/Zoom/Pan/Cursor), scaling, 64-bit Y-map & dash
#ifndef GRAPH_VIEW_H
#define GRAPH_VIEW_H

#ifndef GRAPH_VIEW_NO_RING
#include "graph_ring.h"
#endif

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define graphYCOL_INVALID 0xFFU

typedef enum {
    graphSCALE_ZERO_TOP = 0, // [0 .. max(maxVal, minSpan)] (unipolar instrument telemetry style)
    graphSCALE_PAD_AUTO = 1, // [minVal - 12.5% .. maxVal + 12.5%] (oscilloscope / T3 style)
} graph_scale_mode_e;

#ifndef GRAPH_VIEW_NO_RING
typedef enum {
    graphKEY_ZOOM_OUT = 0, // Longer period
    graphKEY_ZOOM_IN  = 1, // Shorter period
    graphKEY_LEFT     = 2, // Cursor older / auto-pause + pan
    graphKEY_RIGHT    = 3, // Cursor newer / pan
    graphKEY_HOLD     = 4, // Toggle LIVE <-> HOLD
    graphKEY_BACK     = 5, // Exit HOLD -> LIVE, or return true (exit screen)
} graph_key_e;

typedef struct {
    const uint32_t *pu32Wins_ms;       // Ascending caller window table (e.g. {5000,15000,30000,60000,300000})
    uint8_t         u8WinCount;
    uint8_t         u8WinIdx;
    uint16_t        u16PlotCols;       // Horizontal trace width in pixels (e.g. 160, 240, 300)
    bool            bPaused;
    uint32_t        u32ViewRightAge_ms;
    uint32_t        u32CursorAge_ms;
    uint16_t        u16CursorCol;
    bool            bAtStartLimit;
    bool            bAtEndLimit;
    graph_ring_t   *psFreeze;          // Optional pre-initialized caller-owned freeze ring (NULL = live-only)
} graph_view_t;

void                vGraphViewInit(graph_view_t *psV, graph_ring_t *psFreeze,
                                   const uint32_t *pu32Wins_ms, uint8_t u8WinCount,
                                   uint8_t u8DefaultIdx, uint16_t u16PlotCols);
bool                bGraphViewSetWindow_ms(graph_view_t *psV, uint32_t u32Win_ms);
uint32_t            u32GraphViewWin_ms(const graph_view_t *psV);
// Returns true if the caller should exit the graph screen (graphKEY_BACK while already LIVE).
bool                bGraphViewHandleKey(graph_view_t *psV, const graph_ring_t *psLive,
                                        graph_key_e eKey, uint8_t u8StepCols);
const graph_ring_t *psGraphViewSource(const graph_view_t *psV, const graph_ring_t *psLive);
void                vGraphViewQueryCursor(const graph_view_t *psV, const graph_ring_t *psLive,
                                          graph_col_t *psOut);
#endif // GRAPH_VIEW_NO_RING

// Compute scaled Y-axis [i32Lo .. i32Hi] from observed [i32Min .. i32Max].
void    vGraphComputeRange(graph_scale_mode_e eMode, int32_t i32Min, int32_t i32Max,
                           int32_t i32MinSpan, int32_t *pi32Lo, int32_t *pi32Hi);

// Overflow-free integer Y-mapper across full int32_t range with zero 64-bit division.
// Maps i32Val in [i32Lo .. i32Hi] onto [i16Top_px + 1 .. i16Top_px + i16H_px - 2].
int16_t i16GraphMapY(int32_t i32Val, int32_t i32Lo, int32_t i32Hi,
                     int16_t i16Top_px, int16_t i16H_px);

// Coincident flat-trace alternating 4-px dash helper (true = draw channel u8Ch at column i16X_px).
bool    bGraphDashVisible(const uint8_t *pu8ColYs, uint8_t u8NumCh, uint8_t u8Ch, int16_t i16X_px);

#ifdef __cplusplus
}
#endif

#endif // GRAPH_VIEW_H
