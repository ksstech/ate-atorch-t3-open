// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
// graph_view.c — Layer 2: interactive viewport, scaling, overflow-free Y-map & coincident dash
#include "graph_view.h"

#include <limits.h>
#include <string.h>

#ifndef GRAPH_VIEW_NO_RING
static void vUpdateCursorCol(graph_view_t *psV)
{
    uint32_t u32Win_ms = u32GraphViewWin_ms(psV);
    if (u32Win_ms == 0U) u32Win_ms = 1U;
    uint32_t u32MaxCol = (psV->u16PlotCols > 1U) ? (uint32_t)(psV->u16PlotCols - 1U) : 1U;
    uint32_t u32RelFromRight = (psV->u32CursorAge_ms >= psV->u32ViewRightAge_ms)
                                   ? (psV->u32CursorAge_ms - psV->u32ViewRightAge_ms)
                                   : 0U;
    if (u32RelFromRight > u32Win_ms) {
        u32RelFromRight = u32Win_ms;
    }
    // Scale down before multiply if u32RelFromRight * u32MaxCol could overflow uint32_t
    uint32_t u32Num = u32RelFromRight;
    uint32_t u32Den = u32Win_ms;
    while (u32Den > 0x000FFFFFU) {
        u32Den >>= 1U;
        u32Num >>= 1U;
    }
    uint32_t u32ColFromRight = (u32Den > 0U) ? ((u32Num * u32MaxCol + (u32Den / 2U)) / u32Den) : 0U;
    if (u32ColFromRight > u32MaxCol) u32ColFromRight = u32MaxCol;
    psV->u16CursorCol = (uint16_t)(u32MaxCol - u32ColFromRight);
}

static void vClampViewportAroundCursor(graph_view_t *psV, uint32_t u32MaxAge_ms)
{
    uint32_t u32Win_ms = u32GraphViewWin_ms(psV);
    if (psV->u32CursorAge_ms > u32MaxAge_ms) {
        psV->u32CursorAge_ms = u32MaxAge_ms;
    }
    uint32_t u32Half  = u32Win_ms / 2U;
    uint32_t u32Right = (psV->u32CursorAge_ms > u32Half) ? (psV->u32CursorAge_ms - u32Half) : 0U;
    uint32_t u32MaxRight = (u32MaxAge_ms > u32Win_ms) ? (u32MaxAge_ms - u32Win_ms) : 0U;
    if (u32Right > u32MaxRight) {
        u32Right = u32MaxRight;
    }
    psV->u32ViewRightAge_ms = u32Right;
    psV->bAtStartLimit      = (psV->u32CursorAge_ms >= u32MaxAge_ms);
    psV->bAtEndLimit        = (psV->u32CursorAge_ms == 0U);
    vUpdateCursorCol(psV);
}

static void vEnterPause(graph_view_t *psV, const graph_ring_t *psLive)
{
    if (psV->psFreeze && psLive) {
        (void)bGraphRingCopy(psV->psFreeze, psLive);
    }
    const graph_ring_t *psSrc = psV->psFreeze ? psV->psFreeze : psLive;
    psV->bPaused            = true;
    psV->u32ViewRightAge_ms = 0U;
    psV->u32CursorAge_ms    = 0U;
    psV->u16CursorCol       = (psV->u16PlotCols > 0U) ? (uint16_t)(psV->u16PlotCols - 1U) : 0U;
    psV->bAtEndLimit        = true;
    psV->bAtStartLimit      = (psSrc != NULL && u32GraphRingMaxAge_ms(psSrc) == 0U);
}

void vGraphViewInit(graph_view_t *psV, graph_ring_t *psFreeze,
                    const uint32_t *pu32Wins_ms, uint8_t u8WinCount,
                    uint8_t u8DefaultIdx, uint16_t u16PlotCols)
{
    if (!psV) return;
    memset(psV, 0, sizeof(*psV));
    psV->psFreeze    = psFreeze;
    psV->pu32Wins_ms = pu32Wins_ms;
    psV->u8WinCount  = u8WinCount;
    psV->u8WinIdx    = (u8WinCount > 0U && u8DefaultIdx < u8WinCount) ? u8DefaultIdx : 0U;
    psV->u16PlotCols = (u16PlotCols == 0U) ? 160U : u16PlotCols;
}

bool bGraphViewSetWindow_ms(graph_view_t *psV, uint32_t u32Win_ms)
{
    if (!psV || !psV->pu32Wins_ms) return false;
    for (uint8_t i = 0U; i < psV->u8WinCount; i++) {
        if (psV->pu32Wins_ms[i] == u32Win_ms) {
            psV->u8WinIdx = i;
            if (psV->bPaused && psV->psFreeze) {
                vClampViewportAroundCursor(psV, u32GraphRingMaxAge_ms(psV->psFreeze));
            }
            return true;
        }
    }
    return false;
}

uint32_t u32GraphViewWin_ms(const graph_view_t *psV)
{
    if (!psV || !psV->pu32Wins_ms || psV->u8WinCount == 0U) {
        return 60000U;
    }
    uint8_t u8Idx = (psV->u8WinIdx < psV->u8WinCount) ? psV->u8WinIdx : 0U;
    return psV->pu32Wins_ms[u8Idx];
}

bool bGraphViewHandleKey(graph_view_t *psV, const graph_ring_t *psLive,
                         graph_key_e eKey, uint8_t u8StepCols)
{
    if (!psV || !psLive) return false;
    if (u8StepCols == 0U) u8StepCols = 1U;

    uint32_t u32MinStep_ms = (uint32_t)psLive->sCfg.u16T1Period_ms;
    if (u32MinStep_ms == 0U) u32MinStep_ms = 1U;

    switch (eKey) {
    case graphKEY_ZOOM_OUT:
        if (psV->u8WinCount > 0U && (uint8_t)(psV->u8WinIdx + 1U) < psV->u8WinCount) {
            psV->u8WinIdx++;
        }
        if (psV->bPaused) {
            vClampViewportAroundCursor(psV, u32GraphRingMaxAge_ms(psGraphViewSource(psV, psLive)));
        }
        return false;

    case graphKEY_ZOOM_IN:
        if (psV->u8WinIdx > 0U) {
            psV->u8WinIdx--;
        }
        if (psV->bPaused) {
            vClampViewportAroundCursor(psV, u32GraphRingMaxAge_ms(psGraphViewSource(psV, psLive)));
        }
        return false;

    case graphKEY_HOLD:
        if (!psV->bPaused) {
            vEnterPause(psV, psLive);
        } else {
            psV->bPaused            = false;
            psV->u32ViewRightAge_ms = 0U;
            psV->bAtStartLimit      = false;
            psV->bAtEndLimit        = false;
        }
        return false;

    case graphKEY_BACK:
        if (psV->bPaused) {
            psV->bPaused            = false;
            psV->u32ViewRightAge_ms = 0U;
            psV->bAtStartLimit      = false;
            psV->bAtEndLimit        = false;
            return false;
        }
        return true;

    case graphKEY_LEFT: {
        if (!psV->bPaused) {
            vEnterPause(psV, psLive);
        }
        const graph_ring_t *psSrc = psGraphViewSource(psV, psLive);
        uint32_t u32Win_ms    = u32GraphViewWin_ms(psV);
        uint32_t u32MaxAge_ms = u32GraphRingMaxAge_ms(psSrc);
        uint32_t u32Step_ms   = (u32Win_ms * (uint32_t)u8StepCols) / (uint32_t)psV->u16PlotCols;
        if (u32Step_ms < u32MinStep_ms) u32Step_ms = u32MinStep_ms;

        if (psV->u32CursorAge_ms >= u32MaxAge_ms || (u32MaxAge_ms - psV->u32CursorAge_ms) <= u32Step_ms) {
            psV->u32CursorAge_ms = u32MaxAge_ms;
            psV->bAtStartLimit   = true;
        } else {
            psV->u32CursorAge_ms += u32Step_ms;
            psV->bAtStartLimit    = false;
        }
        psV->bAtEndLimit = (psV->u32CursorAge_ms == 0U);

        uint32_t u32LeftAge_ms = psV->u32ViewRightAge_ms + u32Win_ms;
        if (psV->u32CursorAge_ms > u32LeftAge_ms) {
            psV->u32ViewRightAge_ms = psV->u32CursorAge_ms - u32Win_ms;
        }
        vUpdateCursorCol(psV);
        return false;
    }

    case graphKEY_RIGHT: {
        if (!psV->bPaused) {
            return false;
        }
        uint32_t u32Win_ms  = u32GraphViewWin_ms(psV);
        uint32_t u32Step_ms = (u32Win_ms * (uint32_t)u8StepCols) / (uint32_t)psV->u16PlotCols;
        if (u32Step_ms < u32MinStep_ms) u32Step_ms = u32MinStep_ms;

        if (psV->u32CursorAge_ms <= u32Step_ms) {
            psV->u32CursorAge_ms = 0U;
            psV->bAtEndLimit     = true;
        } else {
            psV->u32CursorAge_ms -= u32Step_ms;
            psV->bAtEndLimit      = false;
        }
        psV->bAtStartLimit = false;

        if (psV->u32CursorAge_ms < psV->u32ViewRightAge_ms) {
            psV->u32ViewRightAge_ms = psV->u32CursorAge_ms;
        }
        vUpdateCursorCol(psV);
        return false;
    }
    }
    return false;
}

const graph_ring_t *psGraphViewSource(const graph_view_t *psV, const graph_ring_t *psLive)
{
    if (psV && psV->bPaused && psV->psFreeze) {
        return psV->psFreeze;
    }
    return psLive;
}

void vGraphViewQueryCursor(const graph_view_t *psV, const graph_ring_t *psLive, graph_col_t *psOut)
{
    if (!psOut) return;
    memset(psOut, 0, sizeof(*psOut));
    if (!psV || !psV->bPaused) return;
    const graph_ring_t *psSrc = psGraphViewSource(psV, psLive);
    vGraphRingQuerySpanCol(psSrc, psV->u32ViewRightAge_ms, u32GraphViewWin_ms(psV),
                           psV->u16CursorCol, psV->u16PlotCols, psOut);
}
#endif // GRAPH_VIEW_NO_RING

void vGraphComputeRange(graph_scale_mode_e eMode, int32_t i32Min, int32_t i32Max,
                        int32_t i32MinSpan, int32_t *pi32Lo, int32_t *pi32Hi)
{
    if (!pi32Lo || !pi32Hi) return;
    if (i32MinSpan < 4) i32MinSpan = 4;

    if (eMode == graphSCALE_ZERO_TOP) {
        int32_t i32Hi = (i32Max > i32MinSpan) ? i32Max : i32MinSpan;
        *pi32Lo = 0;
        *pi32Hi = i32Hi;
        return;
    }

    // graphSCALE_PAD_AUTO: [min - 12.5% .. max + 12.5%] with minSpan enforcement
    int64_t i64Span = (int64_t)i32Max - (int64_t)i32Min;
    if (i64Span < (int64_t)i32MinSpan) {
        int64_t i64Mid  = ((int64_t)i32Min + (int64_t)i32Max) / 2LL;
        int64_t i64Half = (int64_t)i32MinSpan / 2LL;
        int64_t i64Lo   = i64Mid - i64Half;
        int64_t i64Hi   = i64Lo + (int64_t)i32MinSpan;
        if (i64Lo < (int64_t)INT32_MIN) i64Lo = (int64_t)INT32_MIN;
        if (i64Hi > (int64_t)INT32_MAX) i64Hi = (int64_t)INT32_MAX;
        *pi32Lo = (int32_t)i64Lo;
        *pi32Hi = (int32_t)i64Hi;
        return;
    }
    int64_t i64Pad = i64Span >> 3; // 12.5% headroom top & bottom
    if (i64Pad < 1LL) i64Pad = 1LL;
    int64_t i64Lo = (int64_t)i32Min - i64Pad;
    int64_t i64Hi = (int64_t)i32Max + i64Pad;
    if (i64Lo < (int64_t)INT32_MIN) i64Lo = (int64_t)INT32_MIN;
    if (i64Hi > (int64_t)INT32_MAX) i64Hi = (int64_t)INT32_MAX;
    *pi32Lo = (int32_t)i64Lo;
    *pi32Hi = (int32_t)i64Hi;
}

int16_t i16GraphMapY(int32_t i32Val, int32_t i32Lo, int32_t i32Hi,
                     int16_t i16Top_px, int16_t i16H_px)
{
    if (i16H_px <= 4) {
        return i16Top_px;
    }
    int64_t i64Den = (int64_t)i32Hi - (int64_t)i32Lo;
    if (i64Den <= 0LL) {
        return (int16_t)(i16Top_px + i16H_px / 2);
    }
    int64_t i64D = (int64_t)i32Val - (int64_t)i32Lo;
    if (i64D < 0LL) i64D = 0LL;
    if (i64D > i64Den) i64D = i64Den;

    // Reduce into 20-bit uint32_t before multiply/divide so Cortex-M4 uses native UDIV (0 B libgcc ldivmod).
    uint64_t u64Den = (uint64_t)i64Den;
    uint64_t u64D   = (uint64_t)i64D;
    while (u64Den > 0x000FFFFFULL) {
        u64Den >>= 1U;
        u64D   >>= 1U;
    }
    uint32_t u32Den   = (uint32_t)u64Den;
    uint32_t u32D     = (uint32_t)u64D;
    uint32_t u32Range = (uint32_t)(i16H_px - 4);
    uint32_t u32Off   = (u32Den > 0U) ? ((u32D * u32Range) / u32Den) : 0U;

    int32_t i32Y = (int32_t)(i16Top_px + i16H_px - 2) - (int32_t)u32Off;
    if (i32Y < (int32_t)(i16Top_px + 1)) i32Y = (int32_t)(i16Top_px + 1);
    if (i32Y > (int32_t)(i16Top_px + i16H_px - 2)) i32Y = (int32_t)(i16Top_px + i16H_px - 2);
    return (int16_t)i32Y;
}

bool bGraphDashVisible(const uint8_t *pu8ColYs, uint8_t u8NumCh, uint8_t u8Ch, int16_t i16X_px)
{
    if (!pu8ColYs || u8Ch >= u8NumCh) {
        return false;
    }
    uint8_t u8YCh = pu8ColYs[u8Ch];
    if (u8YCh == graphYCOL_INVALID) {
        return false;
    }
    uint8_t u8Coinc = 0U;
    uint8_t u8Rank  = 0U;
    for (uint8_t j = 0U; j < u8NumCh; j++) {
        uint8_t u8Yj = pu8ColYs[j];
        if (u8Yj == graphYCOL_INVALID) continue;
        int16_t i16Diff = (int16_t)u8Yj - (int16_t)u8YCh;
        if (i16Diff >= -1 && i16Diff <= 1) {
            if (j < u8Ch) u8Rank++;
            u8Coinc++;
        }
    }
    if (u8Coinc <= 1U) {
        return true;
    }
    uint32_t u32Seg = ((uint32_t)((i16X_px < 0) ? 0 : i16X_px)) >> 2U;
    return ((u32Seg % (uint32_t)u8Coinc) == (uint32_t)u8Rank);
}
