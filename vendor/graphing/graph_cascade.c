// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
// graph_cascade.c — Layer 1 (G4): zero-heap multi-tier cascading history ring (strict C99, 0 libgcc ldiv)
#include "graph_cascade.h"

#include <limits.h>
#include <string.h>

// ###################################### integer helpers (0 libgcc 64-bit div) ###################

static int32_t i32ClampI16Safe(int32_t v, bool bHasSentinel, int32_t i32Sentinel)
{
    int32_t lo = -32768;
    int32_t hi = 32767;
    if (bHasSentinel) {
        if (i32Sentinel == -32768) lo = -32767;
        else if (i32Sentinel == 32767) hi = 32766;
    }
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t u32ClampU16Safe(int32_t v, bool bHasSentinel, int32_t i32Sentinel)
{
    int32_t lo = 0;
    int32_t hi = 65535;
    if (bHasSentinel) {
        if (i32Sentinel == 0) lo = 1;
        else if (i32Sentinel == 65535) hi = 65534;
    }
    if (v < lo) return (uint32_t)lo;
    if (v > hi) return (uint32_t)hi;
    return (uint32_t)v;
}

static uint8_t u8ClampU8Safe(int32_t v, bool bHasSentinel, int32_t i32Sentinel)
{
    int32_t lo = 0;
    int32_t hi = 255;
    if (bHasSentinel) {
        if (i32Sentinel == 0) lo = 1;
        else if (i32Sentinel == 255) hi = 254;
    }
    if (v < lo) return (uint8_t)lo;
    if (v > hi) return (uint8_t)hi;
    return (uint8_t)v;
}

static int32_t i32DivScaleRound(int32_t v, uint16_t u16Scale)
{
    if (u16Scale <= 1U) return v;
    int32_t d = (int32_t)u16Scale;
    if (v >= 0) {
        int32_t half = d / 2;
        if (v > INT32_MAX - half) return v / d;
        return (v + half) / d;
    } else {
        int32_t half = d / 2;
        if (v < INT32_MIN + half) return v / d;
        return (v - half) / d;
    }
}

static int32_t i32MulScaleSat(int32_t v, uint16_t u16Scale)
{
    if (u16Scale <= 1U) return v;
    int64_t p = (int64_t)v * (int64_t)u16Scale;
    if (p > (int64_t)INT32_MAX) return INT32_MAX;
    if (p < (int64_t)INT32_MIN) return INT32_MIN;
    return (int32_t)p;
}

// Signed 64-bit / uint32_t division using 32-bit UDIV only (0 B __aeabi_ldivmod).
static int32_t i32Div64ByU32(int64_t i64Num, uint32_t u32Den)
{
    if (u32Den == 0U) return 0;
    bool bNeg = (i64Num < 0);
    uint64_t u64A = bNeg ? ((uint64_t)(-(i64Num + 1)) + 1ULL) : (uint64_t)i64Num;
    uint32_t u32Shift = 0U;
    while (u64A > 0x7FFFFFFFULL) {
        u64A >>= 1U;
        u32Shift++;
    }
    uint32_t u32DenScaled = u32Den;
    while (u32DenScaled > 0x7FFFFFFFU) {
        u32DenScaled >>= 1U;
        if (u32Shift > 0U) u32Shift--;
        else u64A >>= 1U;
    }
    if (u32DenScaled == 0U) u32DenScaled = 1U;
    uint32_t u32Q = ((uint32_t)u64A + (u32DenScaled >> 1U)) / u32DenScaled;
    uint64_t u64Res = (uint64_t)u32Q << u32Shift;
    if (u64Res > 0x7FFFFFFFULL) u64Res = 0x7FFFFFFFULL;
    return bNeg ? -(int32_t)u64Res : (int32_t)u64Res;
}

// ###################################### typed cell encode / decode ##############################

uint8_t u8GraphChTypeBytes(graph_ch_type_e eType)
{
    switch (eType) {
    case graphCH_U8:  return 1U;
    case graphCH_I16: return 2U;
    case graphCH_U16: return 2U;
#if GRAPH_CASCADE_CFG_I32
    case graphCH_I32: return 4U;
#endif
    default:          return 2U;
    }
}

static uint8_t u8EnvValsPerCh(graph_env_mode_e eMode)
{
    switch (eMode) {
    case graphENV_MAX_ONLY:  return 1U;
#if GRAPH_CASCADE_CFG_AVG
    case graphENV_MINMAXAVG: return 3U;
    case graphENV_AVG_MAX:   return 2U;
#endif
    case graphENV_MINMAX:
    default:                 return 2U;
    }
}

static void vWriteTyped(uint8_t *pu8Dst, graph_ch_type_e eType, int32_t i32Val,
                        bool bHasSentinel, int32_t i32Sentinel, bool bWriteSentinel)
{
    switch (eType) {
    case graphCH_U8: {
        uint8_t v = bWriteSentinel ? (uint8_t)i32Sentinel : u8ClampU8Safe(i32Val, bHasSentinel, i32Sentinel);
        pu8Dst[0] = v;
        break;
    }
    case graphCH_I16: {
        int16_t v = bWriteSentinel ? (int16_t)i32Sentinel : (int16_t)i32ClampI16Safe(i32Val, bHasSentinel, i32Sentinel);
        memcpy(pu8Dst, &v, sizeof(v));
        break;
    }
    case graphCH_U16: {
        uint16_t v = bWriteSentinel ? (uint16_t)i32Sentinel : (uint16_t)u32ClampU16Safe(i32Val, bHasSentinel, i32Sentinel);
        memcpy(pu8Dst, &v, sizeof(v));
        break;
    }
#if GRAPH_CASCADE_CFG_I32
    case graphCH_I32: {
        int32_t v = bWriteSentinel ? i32Sentinel : i32Val;
        memcpy(pu8Dst, &v, sizeof(v));
        break;
    }
#endif
    default:
        break;
    }
}

static int32_t i32ReadTyped(const uint8_t *pu8Src, graph_ch_type_e eType)
{
    switch (eType) {
    case graphCH_U8:
        return (int32_t)pu8Src[0];
    case graphCH_I16: {
        int16_t v = 0;
        memcpy(&v, pu8Src, sizeof(v));
        return (int32_t)v;
    }
    case graphCH_U16: {
        uint16_t v = 0;
        memcpy(&v, pu8Src, sizeof(v));
        return (int32_t)v;
    }
#if GRAPH_CASCADE_CFG_I32
    case graphCH_I32: {
        int32_t v = 0;
        memcpy(&v, pu8Src, sizeof(v));
        return v;
    }
#endif
    default:
        return 0;
    }
}

static uint16_t u16PackCell16(const graph_ch_desc_t *psD, int32_t i32NativeVal)
{
    int32_t s = i32DivScaleRound(i32NativeVal, psD->u16EnvScale);
    switch (psD->eEnvType) {
    case graphCH_U8:  return (uint16_t)u8ClampU8Safe(s, false, 0);
    case graphCH_I16: return (uint16_t)(int16_t)i32ClampI16Safe(s, false, 0);
    case graphCH_U16:
    default:          return (uint16_t)u32ClampU16Safe(s, false, 0);
    }
}

static int32_t i32UnpackCell16(const graph_ch_desc_t *psD, uint16_t u16Cell)
{
    int32_t raw = 0;
    switch (psD->eEnvType) {
    case graphCH_U8:  raw = (int32_t)(u16Cell & 0xFFU); break;
    case graphCH_I16: raw = (int32_t)(int16_t)u16Cell;  break;
    case graphCH_U16:
    default:          raw = (int32_t)u16Cell;           break;
    }
    return i32MulScaleSat(raw, psD->u16EnvScale);
}

uint8_t u8GraphCascadeT1Stride(const graph_cascade_cfg_t *psCfg)
{
    if (!psCfg) return 0U;
    uint8_t u8Raw = psCfg->u8RawCh;
    if (u8Raw > graphCASCADE_MAX_CH) u8Raw = graphCASCADE_MAX_CH;
    uint8_t u8Sum = 0U;
    for (uint8_t c = 0U; c < u8Raw; c++) {
        u8Sum = (uint8_t)(u8Sum + u8GraphChTypeBytes(psCfg->asCh[c].eT1Type));
    }
    return u8Sum;
}

uint8_t u8GraphCascadeTierStride(const graph_cascade_cfg_t *psCfg, graph_env_mode_e eMode)
{
    if (!psCfg) return 0U;
    uint8_t u8Tot = (uint8_t)(psCfg->u8RawCh + psCfg->u8DerCh);
    if (u8Tot > graphCASCADE_MAX_CH) u8Tot = graphCASCADE_MAX_CH;
    uint8_t u8M = u8EnvValsPerCh(eMode);
    uint8_t u8Sum = 0U;
    for (uint8_t c = 0U; c < u8Tot; c++) {
        u8Sum = (uint8_t)(u8Sum + (uint8_t)(u8GraphChTypeBytes(psCfg->asCh[c].eEnvType) * u8M));
    }
    return u8Sum;
}

// ###################################### accumulator & tier commit ###############################

static void vResetTierAcc(graph_tier_state_t *psT)
{
    psT->u16AccCount    = 0U;
    psT->u8AccValidMask = 0U;
    for (uint8_t c = 0U; c < graphCASCADE_MAX_CH; c++) {
        psT->ai32AccMin[c] = INT32_MAX;
        psT->ai32AccMax[c] = INT32_MIN;
#if GRAPH_CASCADE_CFG_AVG
        psT->ai64AccSum[c]   = 0;
        psT->au16AccChCnt[c] = 0U;
#endif
    }
}

static void vAccFoldSample(graph_tier_state_t *psT, uint8_t u8TotCh,
                           const int32_t *pi32Min, const int32_t *pi32Max,
                           const int32_t *pi32Avg, uint8_t u8ValidMask)
{
    for (uint8_t c = 0U; c < u8TotCh; c++) {
        if ((u8ValidMask & (uint8_t)(1U << c)) == 0U) continue;
        if ((psT->u8AccValidMask & (uint8_t)(1U << c)) == 0U) {
            psT->ai32AccMin[c] = pi32Min[c];
            psT->ai32AccMax[c] = pi32Max[c];
#if GRAPH_CASCADE_CFG_AVG
            psT->ai64AccSum[c]   = (int64_t)pi32Avg[c];
            psT->au16AccChCnt[c] = 1U;
#else
            (void)pi32Avg;
#endif
            psT->u8AccValidMask |= (uint8_t)(1U << c);
        } else {
            if (pi32Min[c] < psT->ai32AccMin[c]) psT->ai32AccMin[c] = pi32Min[c];
            if (pi32Max[c] > psT->ai32AccMax[c]) psT->ai32AccMax[c] = pi32Max[c];
#if GRAPH_CASCADE_CFG_AVG
            psT->ai64AccSum[c] += (int64_t)pi32Avg[c];
            if (psT->au16AccChCnt[c] < 65535U) psT->au16AccChCnt[c]++;
#endif
        }
    }
    if (psT->u16AccCount < 65535U) psT->u16AccCount++;
}

static void vWriteTierBucket(graph_cascade_t *psC, uint8_t u8TierIdx,
                             const int32_t *pi32Min, const int32_t *pi32Max,
                             const int32_t *pi32Avg, uint8_t u8ValidMask)
{
    const graph_tier_cfg_t *psTC = &psC->sCfg.asTiers[u8TierIdx];
    graph_tier_state_t     *psTS = &psC->asTier[u8TierIdx];
    if (!psTC->pvBuf || psTC->u16Cap == 0U) return;

    uint8_t *pu8Dst = (uint8_t *)psTC->pvBuf + ((size_t)psTS->u16Head * (size_t)psTS->u8BucketStride);
    for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
        const graph_ch_desc_t *psD = &psC->sCfg.asCh[c];
        uint8_t u8Sz = u8GraphChTypeBytes(psD->eEnvType);
        bool bVal = ((u8ValidMask & (uint8_t)(1U << c)) != 0U);
        bool bSent = (!bVal && psD->bHasSentinel);

        int32_t i32SMin = bVal ? i32DivScaleRound(pi32Min[c], psD->u16EnvScale) : 0;
        int32_t i32SMax = bVal ? i32DivScaleRound(pi32Max[c], psD->u16EnvScale) : 0;
#if GRAPH_CASCADE_CFG_AVG
        int32_t i32SAvg = bVal ? i32DivScaleRound(pi32Avg[c], psD->u16EnvScale) : 0;
#else
        (void)pi32Avg;
#endif

        switch (psTC->eMode) {
        case graphENV_MAX_ONLY:
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMax, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            break;
#if GRAPH_CASCADE_CFG_AVG
        case graphENV_MINMAXAVG:
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMin, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMax, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            vWriteTyped(pu8Dst, psD->eEnvType, i32SAvg, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            break;
        case graphENV_AVG_MAX:
            vWriteTyped(pu8Dst, psD->eEnvType, i32SAvg, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMax, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            break;
#endif
        case graphENV_MINMAX:
        default:
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMin, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            vWriteTyped(pu8Dst, psD->eEnvType, i32SMax, psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8Sz;
            break;
        }
    }

    psTS->u16Head++;
    if (psTS->u16Head >= psTC->u16Cap) psTS->u16Head = 0U;
    if (psTS->u16Count < psTC->u16Cap) psTS->u16Count++;
}

static void vReadTierBucket(const graph_cascade_t *psC, uint8_t u8TierIdx, uint16_t u16RingIdx,
                            int32_t *pi32Min, int32_t *pi32Max, int32_t *pi32Avg, uint8_t *pu8ValidMask)
{
    const graph_tier_cfg_t   *psTC = &psC->sCfg.asTiers[u8TierIdx];
    const graph_tier_state_t *psTS = &psC->asTier[u8TierIdx];
    const uint8_t *pu8Src = (const uint8_t *)psTC->pvBuf + ((size_t)u16RingIdx * (size_t)psTS->u8BucketStride);
    uint8_t u8Mask = 0U;

    for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
        const graph_ch_desc_t *psD = &psC->sCfg.asCh[c];
        uint8_t u8Sz = u8GraphChTypeBytes(psD->eEnvType);
        int32_t rMin = 0, rMax = 0, rAvg = 0;

        switch (psTC->eMode) {
        case graphENV_MAX_ONLY:
            rMax = i32ReadTyped(pu8Src, psD->eEnvType);
            rMin = rMax;
            rAvg = rMax;
            pu8Src += u8Sz;
            break;
#if GRAPH_CASCADE_CFG_AVG
        case graphENV_MINMAXAVG:
            rMin = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rMax = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rAvg = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            break;
        case graphENV_AVG_MAX:
            rAvg = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rMax = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rMin = rAvg;
            break;
#endif
        case graphENV_MINMAX:
        default:
            rMin = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rMax = i32ReadTyped(pu8Src, psD->eEnvType); pu8Src += u8Sz;
            rAvg = (int32_t)(((int64_t)rMin + (int64_t)rMax) / 2);
            break;
        }

        if (psD->bHasSentinel && rMin == psD->i32Sentinel) {
            pi32Min[c] = 0;
            pi32Max[c] = 0;
            pi32Avg[c] = 0;
        } else {
            pi32Min[c] = i32MulScaleSat(rMin, psD->u16EnvScale);
            pi32Max[c] = i32MulScaleSat(rMax, psD->u16EnvScale);
            pi32Avg[c] = i32MulScaleSat(rAvg, psD->u16EnvScale);
            u8Mask |= (uint8_t)(1U << c);
        }
    }
    *pu8ValidMask = u8Mask;
}

static void vCascadeCloseTier(graph_cascade_t *psC, uint8_t u8TierIdx)
{
    int32_t ai32Min[graphCASCADE_MAX_CH];
    int32_t ai32Max[graphCASCADE_MAX_CH];
    int32_t ai32Avg[graphCASCADE_MAX_CH];
    graph_tier_state_t *psT = &psC->asTier[u8TierIdx];
    uint8_t u8Mask = psT->u8AccValidMask;

    for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
        if ((u8Mask & (uint8_t)(1U << c)) != 0U) {
            ai32Min[c] = psT->ai32AccMin[c];
            ai32Max[c] = psT->ai32AccMax[c];
#if GRAPH_CASCADE_CFG_AVG
            ai32Avg[c] = (psT->au16AccChCnt[c] > 0U)
                             ? i32Div64ByU32(psT->ai64AccSum[c], (uint32_t)psT->au16AccChCnt[c])
                             : (int32_t)(((int64_t)ai32Min[c] + (int64_t)ai32Max[c]) / 2);
#else
            ai32Avg[c] = (int32_t)(((int64_t)ai32Min[c] + (int64_t)ai32Max[c]) / 2);
#endif
        } else {
            ai32Min[c] = 0;
            ai32Max[c] = 0;
            ai32Avg[c] = 0;
        }
    }

    vWriteTierBucket(psC, u8TierIdx, ai32Min, ai32Max, ai32Avg, u8Mask);
    vResetTierAcc(psT);

    // Cascade into next tier (Bresenham reduces to exact integer ratio when T_{j+1} % T_j == 0)
    uint8_t u8Next = (uint8_t)(u8TierIdx + 1U);
    if (u8Next < psC->sCfg.u8NumTiers) {
        graph_tier_state_t *psNext = &psC->asTier[u8Next];
        uint32_t u32SrcP = psC->sCfg.asTiers[u8TierIdx].u32Period_ms;
        uint32_t u32DstP = psC->sCfg.asTiers[u8Next].u32Period_ms;
        if (u32DstP == 0U) u32DstP = 1U;
        vAccFoldSample(psNext, psC->u8TotalCh, ai32Min, ai32Max, ai32Avg, u8Mask);
        psNext->u32BresAcc += u32SrcP;
        while (psNext->u32BresAcc >= u32DstP) {
            psNext->u32BresAcc -= u32DstP;
            vCascadeCloseTier(psC, u8Next);
            if (psNext->u32BresAcc >= u32DstP) {
                vAccFoldSample(psNext, psC->u8TotalCh, ai32Min, ai32Max, ai32Avg, u8Mask);
            }
        }
    }
}

// ###################################### public lifecycle & push #################################

void vGraphCascadeInit(graph_cascade_t *psC, const graph_cascade_cfg_t *psCfg)
{
    if (!psC || !psCfg) return;
    memset(psC, 0, sizeof(*psC));
    psC->sCfg = *psCfg;

    if (psC->sCfg.u8RawCh == 0U) psC->sCfg.u8RawCh = 1U;
    if (psC->sCfg.u8RawCh > graphCASCADE_MAX_CH) psC->sCfg.u8RawCh = graphCASCADE_MAX_CH;
#if GRAPH_CASCADE_CFG_DERIVED
    if (psC->sCfg.u8DerCh > graphCASCADE_MAX_DER_CH) psC->sCfg.u8DerCh = graphCASCADE_MAX_DER_CH;
    if ((uint8_t)(psC->sCfg.u8RawCh + psC->sCfg.u8DerCh) > graphCASCADE_MAX_CH) {
        psC->sCfg.u8DerCh = (uint8_t)(graphCASCADE_MAX_CH - psC->sCfg.u8RawCh);
    }
#else
    psC->sCfg.u8DerCh = 0U;
#endif
    psC->u8TotalCh = (uint8_t)(psC->sCfg.u8RawCh + psC->sCfg.u8DerCh);

    if (psC->sCfg.u8NumTiers > graphCASCADE_MAX_TIERS) {
        psC->sCfg.u8NumTiers = graphCASCADE_MAX_TIERS;
    }
    if (!psC->sCfg.pvT1Buf) {
        psC->sCfg.u32T1Cap = 0U;
    }
    for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
        if (psC->sCfg.asCh[c].u16EnvScale == 0U) {
            psC->sCfg.asCh[c].u16EnvScale = 1U;
        }
    }

    psC->u8T1Stride      = u8GraphCascadeT1Stride(&psC->sCfg);
    psC->u16ActiveRate_hz = (psC->sCfg.u16ActiveRate_hz == 0U) ? 1U : psC->sCfg.u16ActiveRate_hz;

    for (uint8_t t = 0U; t < psC->sCfg.u8NumTiers; t++) {
        if (psC->sCfg.asTiers[t].u32Period_ms == 0U) psC->sCfg.asTiers[t].u32Period_ms = 1U;
        psC->asTier[t].u8BucketStride = u8GraphCascadeTierStride(&psC->sCfg, psC->sCfg.asTiers[t].eMode);
    }
    vGraphCascadeClear(psC);
}

void vGraphCascadeClear(graph_cascade_t *psC)
{
    if (!psC) return;
    psC->u32T1Head      = 0U;
    psC->u32T1Count     = 0U;
    psC->u32TotalPushes = 0U;
    for (uint8_t t = 0U; t < psC->sCfg.u8NumTiers; t++) {
        psC->asTier[t].u16Head    = 0U;
        psC->asTier[t].u16Count   = 0U;
        psC->asTier[t].u32BresAcc = 0U;
        vResetTierAcc(&psC->asTier[t]);
    }
}

void vGraphCascadeSetRate(graph_cascade_t *psC, uint16_t u16Rate_hz)
{
    if (!psC || u16Rate_hz == 0U) return;
    if (psC->u16ActiveRate_hz == u16Rate_hz) return;
    psC->u16ActiveRate_hz = u16Rate_hz;
    // Reset partial open Tier-0 accumulator cleanly without wiping completed history
    if (psC->sCfg.u8NumTiers > 0U) {
        psC->asTier[0].u32BresAcc = 0U;
        vResetTierAcc(&psC->asTier[0]);
    }
}

static void vEvalDerived(const graph_cascade_t *psC, int32_t *pi32Vals, uint8_t *pu8ValidMask)
{
#if GRAPH_CASCADE_CFG_DERIVED
    uint8_t u8RawMask = *pu8ValidMask;
    for (uint8_t d = 0U; d < psC->sCfg.u8DerCh; d++) {
        uint8_t u8Ch = (uint8_t)(psC->sCfg.u8RawCh + d);
        graph_derive_fn pf = psC->sCfg.apfDerive[d];
        if (!pf) {
            pi32Vals[u8Ch] = 0;
            continue;
        }
        bool bValid = false;
        int32_t v = pf(pi32Vals, u8RawMask, &bValid, psC->sCfg.apvDeriveCtx[d]);
        pi32Vals[u8Ch] = v;
        if (bValid) *pu8ValidMask |= (uint8_t)(1U << u8Ch);
    }
#else
    (void)psC;
    (void)pi32Vals;
    (void)pu8ValidMask;
#endif
}

void vGraphCascadePush(graph_cascade_t *psC, const int32_t *pi32RawSample)
{
    if (!psC || !pi32RawSample) return;

    int32_t ai32Vals[graphCASCADE_MAX_CH];
    uint8_t u8Mask = 0U;

    for (uint8_t c = 0U; c < psC->sCfg.u8RawCh; c++) {
        const graph_ch_desc_t *psD = &psC->sCfg.asCh[c];
        int32_t v = pi32RawSample[c];
        if (psD->bHasSentinel && v == psD->i32Sentinel) {
            ai32Vals[c] = psD->i32Sentinel;
        } else {
            ai32Vals[c] = v;
            u8Mask |= (uint8_t)(1U << c);
        }
    }

    // 1. Write Raw Tier 1 (if enabled)
    if (psC->sCfg.u32T1Cap > 0U && psC->sCfg.pvT1Buf != NULL) {
        uint8_t *pu8Dst = (uint8_t *)psC->sCfg.pvT1Buf + ((size_t)psC->u32T1Head * (size_t)psC->u8T1Stride);
        for (uint8_t c = 0U; c < psC->sCfg.u8RawCh; c++) {
            const graph_ch_desc_t *psD = &psC->sCfg.asCh[c];
            bool bSent = ((u8Mask & (uint8_t)(1U << c)) == 0U);
            vWriteTyped(pu8Dst, psD->eT1Type, ai32Vals[c], psD->bHasSentinel, psD->i32Sentinel, bSent);
            pu8Dst += u8GraphChTypeBytes(psD->eT1Type);
        }
        psC->u32T1Head++;
        if (psC->u32T1Head >= psC->sCfg.u32T1Cap) psC->u32T1Head = 0U;
        if (psC->u32T1Count < psC->sCfg.u32T1Cap) psC->u32T1Count++;
    }
    psC->u32TotalPushes++;

    // 2. Feed envelope cascade (Tier 0 via Bresenham fractional accumulator)
    if (psC->sCfg.u8NumTiers > 0U) {
        vEvalDerived(psC, ai32Vals, &u8Mask);
        graph_tier_state_t *psT0 = &psC->asTier[0];
        uint32_t u32Thresh = (uint32_t)psC->u16ActiveRate_hz * psC->sCfg.asTiers[0].u32Period_ms;
        if (u32Thresh == 0U) u32Thresh = 1000U;

        vAccFoldSample(psT0, psC->u8TotalCh, ai32Vals, ai32Vals, ai32Vals, u8Mask);
        psT0->u32BresAcc += 1000U;
        while (psT0->u32BresAcc >= u32Thresh) {
            psT0->u32BresAcc -= u32Thresh;
            vCascadeCloseTier(psC, 0U);
            if (psT0->u32BresAcc >= u32Thresh) {
                vAccFoldSample(psT0, psC->u8TotalCh, ai32Vals, ai32Vals, ai32Vals, u8Mask);
            }
        }
    }
}

// ###################################### in-place channel negation ###############################

#if GRAPH_CASCADE_CFG_NEGATE
static int32_t i32NegateSat(int32_t v, graph_ch_type_e eType)
{
    if (eType == graphCH_I16) {
        if (v <= -32768) return 32767;
        return -v;
    }
    if (v == INT32_MIN) return INT32_MAX;
    return -v;
}

void vGraphCascadeNegateCh(graph_cascade_t *psC, uint8_t u8Ch)
{
    if (!psC || u8Ch >= psC->sCfg.u8RawCh) return;
    const graph_ch_desc_t *psD = &psC->sCfg.asCh[u8Ch];
    if (psD->eT1Type != graphCH_I16 && psD->eT1Type != graphCH_I32 &&
        psD->eEnvType != graphCH_I16 && psD->eEnvType != graphCH_I32) {
        return;
    }

    // 1. Negate Raw Tier 1 entries
    if (psC->sCfg.u32T1Cap > 0U && psC->sCfg.pvT1Buf != NULL &&
        (psD->eT1Type == graphCH_I16 || psD->eT1Type == graphCH_I32)) {
        size_t uOff = 0U;
        for (uint8_t c = 0U; c < u8Ch; c++) {
            uOff += u8GraphChTypeBytes(psC->sCfg.asCh[c].eT1Type);
        }
        for (uint32_t i = 0U; i < psC->u32T1Count; i++) {
            uint32_t uIdx = (psC->u32T1Count < psC->sCfg.u32T1Cap)
                                ? i
                                : ((psC->u32T1Head + i) % psC->sCfg.u32T1Cap);
            uint8_t *p = (uint8_t *)psC->sCfg.pvT1Buf + ((size_t)uIdx * (size_t)psC->u8T1Stride) + uOff;
            int32_t v = i32ReadTyped(p, psD->eT1Type);
            if (psD->bHasSentinel && v == psD->i32Sentinel) continue;
            vWriteTyped(p, psD->eT1Type, i32NegateSat(v, psD->eT1Type),
                        psD->bHasSentinel, psD->i32Sentinel, false);
        }
    }

    // 2. Negate open accumulators and completed buckets across all tiers
    for (uint8_t t = 0U; t < psC->sCfg.u8NumTiers; t++) {
        graph_tier_state_t     *psTS = &psC->asTier[t];
        const graph_tier_cfg_t *psTC = &psC->sCfg.asTiers[t];

        if ((psTS->u8AccValidMask & (uint8_t)(1U << u8Ch)) != 0U) {
            int32_t oldMin = psTS->ai32AccMin[u8Ch];
            int32_t oldMax = psTS->ai32AccMax[u8Ch];
            psTS->ai32AccMin[u8Ch] = i32NegateSat(oldMax, graphCH_I32);
            psTS->ai32AccMax[u8Ch] = i32NegateSat(oldMin, graphCH_I32);
#if GRAPH_CASCADE_CFG_AVG
            psTS->ai64AccSum[u8Ch] = -psTS->ai64AccSum[u8Ch];
#endif
        }

        if (!psTC->pvBuf || psTS->u16Count == 0U) continue;
        if (psD->eEnvType != graphCH_I16 && psD->eEnvType != graphCH_I32) continue;

        uint8_t u8M = u8EnvValsPerCh(psTC->eMode);
        uint8_t u8Sz = u8GraphChTypeBytes(psD->eEnvType);
        size_t uOff = 0U;
        for (uint8_t c = 0U; c < u8Ch; c++) {
            uOff += (size_t)u8GraphChTypeBytes(psC->sCfg.asCh[c].eEnvType) * (size_t)u8M;
        }
        for (uint16_t i = 0U; i < psTS->u16Count; i++) {
            uint16_t uIdx = (psTS->u16Count < psTC->u16Cap)
                                ? i
                                : (uint16_t)(((uint32_t)psTS->u16Head + (uint32_t)i) % (uint32_t)psTC->u16Cap);
            uint8_t *p = (uint8_t *)psTC->pvBuf + ((size_t)uIdx * (size_t)psTS->u8BucketStride) + uOff;
            if (psTC->eMode == graphENV_MINMAX) {
                int32_t mn = i32ReadTyped(p, psD->eEnvType);
                int32_t mx = i32ReadTyped(p + u8Sz, psD->eEnvType);
                if (psD->bHasSentinel && mn == psD->i32Sentinel) continue;
                vWriteTyped(p, psD->eEnvType, i32NegateSat(mx, psD->eEnvType),
                            psD->bHasSentinel, psD->i32Sentinel, false);
                vWriteTyped(p + u8Sz, psD->eEnvType, i32NegateSat(mn, psD->eEnvType),
                            psD->bHasSentinel, psD->i32Sentinel, false);
            }
#if GRAPH_CASCADE_CFG_AVG
            else if (psTC->eMode == graphENV_MINMAXAVG) {
                int32_t mn = i32ReadTyped(p, psD->eEnvType);
                int32_t mx = i32ReadTyped(p + u8Sz, psD->eEnvType);
                int32_t av = i32ReadTyped(p + (size_t)(2U * u8Sz), psD->eEnvType);
                if (psD->bHasSentinel && mn == psD->i32Sentinel) continue;
                vWriteTyped(p, psD->eEnvType, i32NegateSat(mx, psD->eEnvType),
                            psD->bHasSentinel, psD->i32Sentinel, false);
                vWriteTyped(p + u8Sz, psD->eEnvType, i32NegateSat(mn, psD->eEnvType),
                            psD->bHasSentinel, psD->i32Sentinel, false);
                vWriteTyped(p + (size_t)(2U * u8Sz), psD->eEnvType, i32NegateSat(av, psD->eEnvType),
                            psD->bHasSentinel, psD->i32Sentinel, false);
            }
#endif
        }
    }
}
#endif // GRAPH_CASCADE_CFG_NEGATE

// ###################################### Raw Tier-1 export #######################################

static void vReadRawAtRingIdx(const graph_cascade_t *psC, uint32_t u32RingIdx,
                              uint8_t u8ReqMask, int32_t *pi32Out, uint8_t *pu8ValidMask)
{
    const uint8_t *pu8Src = (const uint8_t *)psC->sCfg.pvT1Buf + ((size_t)u32RingIdx * (size_t)psC->u8T1Stride);
    uint8_t u8Mask = 0U;

    for (uint8_t c = 0U; c < psC->sCfg.u8RawCh; c++) {
        const graph_ch_desc_t *psD = &psC->sCfg.asCh[c];
        int32_t v = i32ReadTyped(pu8Src, psD->eT1Type);
        pu8Src += u8GraphChTypeBytes(psD->eT1Type);
        pi32Out[c] = v;
        if (!(psD->bHasSentinel && v == psD->i32Sentinel)) {
            u8Mask |= (uint8_t)(1U << c);
        }
    }
#if GRAPH_CASCADE_CFG_DERIVED
    if (psC->sCfg.u8DerCh > 0U && (u8ReqMask >= (uint8_t)(1U << psC->sCfg.u8RawCh))) {
        vEvalDerived(psC, pi32Out, &u8Mask);
    }
#else
    (void)u8ReqMask;
#endif
    *pu8ValidMask = u8Mask;
}

static bool bReadRawByAgeIdx(const graph_cascade_t *psC, uint32_t u32AgeIdx,
                             int32_t *pi32Out, uint8_t *pu8ValidMask)
{
    if (!psC || !pi32Out || psC->sCfg.u32T1Cap == 0U || !psC->sCfg.pvT1Buf) return false;
    if (u32AgeIdx >= psC->u32T1Count) return false;

    uint32_t u32RingIdx = (psC->u32T1Head + psC->sCfg.u32T1Cap - 1U - u32AgeIdx) % psC->sCfg.u32T1Cap;
    uint8_t u8Mask = 0U;
    vReadRawAtRingIdx(psC, u32RingIdx, 0xFFU, pi32Out, &u8Mask);
    if (pu8ValidMask) *pu8ValidMask = u8Mask;
    return true;
}

bool bGraphCascadeReadRaw(const graph_cascade_t *psC, uint32_t u32OldestIdx,
                          int32_t *pi32Out, uint8_t *pu8ValidMask)
{
    if (!psC || u32OldestIdx >= psC->u32T1Count) return false;
    uint32_t u32AgeIdx = (psC->u32T1Count - 1U) - u32OldestIdx;
    return bReadRawByAgeIdx(psC, u32AgeIdx, pi32Out, pu8ValidMask);
}

// ###################################### window query & hybrid stitching #########################

static void vFoldOpenAccumulators(const graph_cascade_t *psC, uint8_t u8MaxTier,
                                  int32_t *pi32Min, int32_t *pi32Max, uint8_t *pu8Mask)
{
    for (uint8_t t = 0U; t <= u8MaxTier && t < psC->sCfg.u8NumTiers; t++) {
        const graph_tier_state_t *psTS = &psC->asTier[t];
        if (psTS->u16AccCount == 0U || psTS->u8AccValidMask == 0U) continue;
        for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
            uint8_t bit = (uint8_t)(1U << c);
            if ((psTS->u8AccValidMask & bit) == 0U) continue;
            if ((*pu8Mask & bit) == 0U) {
                pi32Min[c] = psTS->ai32AccMin[c];
                pi32Max[c] = psTS->ai32AccMax[c];
                *pu8Mask |= bit;
            } else {
                if (psTS->ai32AccMin[c] < pi32Min[c]) pi32Min[c] = psTS->ai32AccMin[c];
                if (psTS->ai32AccMax[c] > pi32Max[c]) pi32Max[c] = psTS->ai32AccMax[c];
            }
        }
    }
}

static uint8_t u8SelectTierForWin(const graph_cascade_t *psC, uint32_t u32Win_ms)
{
    if (psC->sCfg.u8NumTiers == 0U) return 0xFFU;
    for (uint8_t t = 0U; t < psC->sCfg.u8NumTiers; t++) {
        uint32_t u32Span = (uint32_t)psC->sCfg.asTiers[t].u16Cap * psC->sCfg.asTiers[t].u32Period_ms;
        if (u32Span >= u32Win_ms) return t;
    }
    return (uint8_t)(psC->sCfg.u8NumTiers - 1U);
}

static uint32_t u32TierOpenAge_ms(const graph_cascade_t *psC, uint8_t u8TierIdx)
{
    uint32_t u32Age = 0U;
    uint32_t u32Rate = (uint32_t)psC->u16ActiveRate_hz;
    if (u32Rate == 0U) u32Rate = 1U;
    if (psC->sCfg.u8NumTiers > 0U) {
        u32Age += psC->asTier[0].u32BresAcc / u32Rate;
    }
    for (uint8_t t = 1U; t <= u8TierIdx && t < psC->sCfg.u8NumTiers; t++) {
        u32Age += psC->asTier[t].u32BresAcc;
    }
    return u32Age;
}

static void vQueryTierAgeRange(const graph_cascade_t *psC, uint8_t u8TierIdx,
                               uint32_t u32AgeNew_ms, uint32_t u32AgeOld_ms, bool bIncludeOpen,
                               int32_t *pi32Min, int32_t *pi32Max, uint8_t *pu8Mask)
{
    if (u8TierIdx >= psC->sCfg.u8NumTiers) return;
    const graph_tier_cfg_t   *psTC = &psC->sCfg.asTiers[u8TierIdx];
    const graph_tier_state_t *psTS = &psC->asTier[u8TierIdx];
    uint32_t u32Per = psTC->u32Period_ms;
    if (u32Per == 0U) u32Per = 1U;
    uint32_t u32Open_ms = u32TierOpenAge_ms(psC, u8TierIdx);

    // Fold live open accumulators whenever the queried range overlaps [0 .. u32Open_ms]
    if (bIncludeOpen || u32AgeNew_ms < u32Open_ms) {
        vFoldOpenAccumulators(psC, u8TierIdx, pi32Min, pi32Max, pu8Mask);
    }
    if (psTS->u16Count == 0U) return;
    if (u32AgeOld_ms <= u32Open_ms && !bIncludeOpen) return;

    uint32_t u32AdjNew = (u32AgeNew_ms > u32Open_ms) ? (u32AgeNew_ms - u32Open_ms) : 0U;
    uint32_t u32AdjOld = (u32AgeOld_ms > u32Open_ms) ? (u32AgeOld_ms - u32Open_ms) : 1U;

    uint32_t u32BNew = u32AdjNew / u32Per;
    uint32_t u32BOldExcl = (u32AdjOld + u32Per - 1U) / u32Per;
    if (u32BOldExcl <= u32BNew) u32BOldExcl = u32BNew + 1U;
    if (u32BNew >= (uint32_t)psTS->u16Count) return;
    if (u32BOldExcl > (uint32_t)psTS->u16Count) u32BOldExcl = (uint32_t)psTS->u16Count;

    int32_t bMin[graphCASCADE_MAX_CH];
    int32_t bMax[graphCASCADE_MAX_CH];
    int32_t bAvg[graphCASCADE_MAX_CH];
    uint8_t bMask = 0U;

    for (uint32_t b = u32BNew; b < u32BOldExcl; b++) {
        uint16_t u16Idx = (uint16_t)(((uint32_t)psTS->u16Head + (uint32_t)psTC->u16Cap - 1U - b) %
                                     (uint32_t)psTC->u16Cap);
        vReadTierBucket(psC, u8TierIdx, u16Idx, bMin, bMax, bAvg, &bMask);
        for (uint8_t c = 0U; c < psC->u8TotalCh; c++) {
            uint8_t bit = (uint8_t)(1U << c);
            if ((bMask & bit) == 0U) continue;
            if ((*pu8Mask & bit) == 0U) {
                pi32Min[c] = bMin[c];
                pi32Max[c] = bMax[c];
                *pu8Mask |= bit;
            } else {
                if (bMin[c] < pi32Min[c]) pi32Min[c] = bMin[c];
                if (bMax[c] > pi32Max[c]) pi32Max[c] = bMax[c];
            }
        }
    }
}

void vGraphCascadeQuerySlice(const graph_cascade_t *psC, uint32_t u32Win_ms,
                             const uint8_t *pu8ChList, uint8_t u8NumCh,
                             uint16_t u16ColStart, uint16_t u16ColCount,
                             graph_val_cache_t *psCache)
{
    if (!psC || !psCache || psCache->u16Cols == 0U || !psCache->pu8ValidMask) return;
    if (psCache->u8Held != 0U) return; // Zero-copy HOLD: leave frozen column cache intact

    uint16_t u16N = psCache->u16Cols;
    if (u16ColStart >= u16N || u16ColCount == 0U) return;
    uint16_t u16ColEnd = (u16ColCount > (uint16_t)(u16N - u16ColStart))
                             ? u16N
                             : (uint16_t)(u16ColStart + u16ColCount);

    if (u32Win_ms == 0U) u32Win_ms = 1000U;
    uint8_t u8OutCh = (pu8ChList && u8NumCh > 0U) ? u8NumCh : psC->u8TotalCh;
    if (u8OutCh > graphCASCADE_MAX_CH) u8OutCh = graphCASCADE_MAX_CH;

    uint8_t u8ReqMask = 0U;
    if (u16ColStart == 0U) {
        psCache->u8NumCh        = u8OutCh;
        psCache->u32Win_ms      = u32Win_ms;
        psCache->u8WinValidMask = 0U;
        for (uint8_t s = 0U; s < u8OutCh; s++) {
            uint8_t u8SrcCh = pu8ChList ? pu8ChList[s] : s;
            if (u8SrcCh >= psC->u8TotalCh) u8SrcCh = 0U;
            psCache->au8ChMap[s]   = u8SrcCh;
            psCache->asChDesc[s]   = psC->sCfg.asCh[u8SrcCh];
            psCache->ai32WinMin[s] = 0;
            psCache->ai32WinAvg[s] = 0;
            psCache->ai32WinMax[s] = 0;
            u8ReqMask |= (uint8_t)(1U << u8SrcCh);
        }
    } else {
        u8OutCh = psCache->u8NumCh;
        for (uint8_t s = 0U; s < u8OutCh; s++) {
            u8ReqMask |= (uint8_t)(1U << psCache->au8ChMap[s]);
        }
    }

    uint8_t  u8TierIdx = u8SelectTierForWin(psC, u32Win_ms);
    bool     bHasT1 = (psC->sCfg.u32T1Cap > 0U && psC->sCfg.pvT1Buf != NULL && psC->u32T1Count > 0U);
    uint32_t u32Rate = (uint32_t)psC->u16ActiveRate_hz;
    if (u32Rate == 0U) u32Rate = 1U;
    uint32_t u32WinSamples = (u32Win_ms * u32Rate) / 1000U;
    if (u32WinSamples == 0U) u32WinSamples = 1U;

    // Use the envelope tier directly whenever a tier covers the window and its bucket period
    // is <= 1 display column (O(N) with zero resolution/spike loss), or when Raw T1 covers < 50%.
    bool bUseT1 = bHasT1;
    if (bUseT1 && u8TierIdx != 0xFFU && psC->asTier[u8TierIdx].u16Count > 0U) {
        uint32_t u32T1Span_ms = (psC->sCfg.u32T1Cap * 1000U) / u32Rate;
        uint32_t u32Col_ms    = u32Win_ms / (uint32_t)u16N;
        if (psC->sCfg.asTiers[u8TierIdx].u32Period_ms <= u32Col_ms ||
            u32Win_ms > (u32T1Span_ms * 2U)) {
            bUseT1 = false;
        }
    }

    int32_t colMin[graphCASCADE_MAX_CH];
    int32_t colMax[graphCASCADE_MAX_CH];
    int32_t rawVals[graphCASCADE_MAX_CH];
    uint32_t u32Cap = psC->sCfg.u32T1Cap;

    for (uint16_t c = u16ColStart; c < u16ColEnd; c++) {
        uint32_t r = (uint32_t)(u16N - 1U - c);
        uint8_t  u8Mask = 0U;

        if (bUseT1) {
            uint32_t sNew = (r * u32WinSamples) / (uint32_t)u16N;
            uint32_t sOldExcl = ((r + 1U) * u32WinSamples) / (uint32_t)u16N;
            if (sOldExcl <= sNew) sOldExcl = sNew + 1U;

            if (sNew < psC->u32T1Count) {
                uint32_t sLim = (sOldExcl <= psC->u32T1Count) ? sOldExcl : psC->u32T1Count;
                uint32_t u32RingIdx = (psC->u32T1Head + u32Cap - 1U - sNew) % u32Cap;
                for (uint32_t s = sNew; s < sLim; s++) {
                    uint8_t rMask = 0U;
                    vReadRawAtRingIdx(psC, u32RingIdx, u8ReqMask, rawVals, &rMask);
                    rMask &= u8ReqMask;
                    for (uint8_t ch = 0U; ch < psC->u8TotalCh; ch++) {
                        uint8_t bit = (uint8_t)(1U << ch);
                        if ((rMask & bit) == 0U) continue;
                        if ((u8Mask & bit) == 0U) {
                            colMin[ch] = rawVals[ch];
                            colMax[ch] = rawVals[ch];
                            u8Mask |= bit;
                        } else {
                            if (rawVals[ch] < colMin[ch]) colMin[ch] = rawVals[ch];
                            if (rawVals[ch] > colMax[ch]) colMax[ch] = rawVals[ch];
                        }
                    }
                    u32RingIdx = (u32RingIdx == 0U) ? (u32Cap - 1U) : (u32RingIdx - 1U);
                }
                // Boundary column straddling Raw T1 end: merge older envelope part seamlessly
                if (sOldExcl > psC->u32T1Count && u8TierIdx != 0xFFU) {
                    uint32_t ageNew = (psC->u32T1Count * 1000U) / u32Rate;
                    uint32_t ageOld = ((r + 1U) * u32Win_ms) / (uint32_t)u16N;
                    if (ageOld > ageNew) {
                        vQueryTierAgeRange(psC, u8TierIdx, ageNew, ageOld, false, colMin, colMax, &u8Mask);
                    }
                }
            } else if (u8TierIdx != 0xFFU) {
                // Hybrid stitch: older columns beyond Raw T1 span read from tightest envelope tier
                uint32_t ageNew = (r * u32Win_ms) / (uint32_t)u16N;
                uint32_t ageOld = ((r + 1U) * u32Win_ms) / (uint32_t)u16N;
                vQueryTierAgeRange(psC, u8TierIdx, ageNew, ageOld, false, colMin, colMax, &u8Mask);
            }
        } else if (u8TierIdx != 0xFFU) {
            uint32_t ageNew = (r * u32Win_ms) / (uint32_t)u16N;
            uint32_t ageOld = ((r + 1U) * u32Win_ms) / (uint32_t)u16N;
            vQueryTierAgeRange(psC, u8TierIdx, ageNew, ageOld, (r == 0U), colMin, colMax, &u8Mask);
        }

        uint8_t u8OutMask = 0U;
        for (uint8_t s = 0U; s < u8OutCh; s++) {
            uint8_t src = psCache->au8ChMap[s];
            uint8_t srcBit = (uint8_t)(1U << src);
            size_t  idx = ((size_t)s * (size_t)u16N) + (size_t)c;
            if ((u8Mask & srcBit) == 0U) {
                if (psCache->pu16Min) psCache->pu16Min[idx] = 0U;
                if (psCache->pu16Max) psCache->pu16Max[idx] = 0U;
#if GRAPH_CASCADE_CFG_I32
                if (psCache->pi32Min) psCache->pi32Min[idx] = 0;
                if (psCache->pi32Max) psCache->pi32Max[idx] = 0;
#endif
                continue;
            }
            u8OutMask |= (uint8_t)(1U << s);
            int32_t mn = colMin[src];
            int32_t mx = colMax[src];

            if (psCache->pu16Min && psCache->pu16Max) {
                psCache->pu16Min[idx] = u16PackCell16(&psCache->asChDesc[s], mn);
                psCache->pu16Max[idx] = u16PackCell16(&psCache->asChDesc[s], mx);
            }
#if GRAPH_CASCADE_CFG_I32
            if (psCache->pi32Min && psCache->pi32Max) {
                psCache->pi32Min[idx] = mn;
                psCache->pi32Max[idx] = mx;
            }
#endif
        }
        psCache->pu8ValidMask[c] = u8OutMask;
    }

    if (u16ColEnd >= u16N) {
        int64_t  ai64Sum[graphCASCADE_MAX_CH] = { 0, 0, 0, 0 };
        uint16_t au16Cnt[graphCASCADE_MAX_CH] = { 0U, 0U, 0U, 0U };
        psCache->u8WinValidMask = 0U;
        for (uint8_t s = 0U; s < u8OutCh; s++) {
            psCache->ai32WinMin[s] = 0;
            psCache->ai32WinAvg[s] = 0;
            psCache->ai32WinMax[s] = 0;
        }
        for (uint16_t c = 0U; c < u16N; c++) {
            for (uint8_t s = 0U; s < u8OutCh; s++) {
                int32_t mn = 0, mx = 0;
                if (!bGraphValCacheGetCol(psCache, c, s, &mn, &mx)) continue;
                uint8_t outBit = (uint8_t)(1U << s);
                if ((psCache->u8WinValidMask & outBit) == 0U) {
                    psCache->ai32WinMin[s] = mn;
                    psCache->ai32WinMax[s] = mx;
                    psCache->u8WinValidMask |= outBit;
                } else {
                    if (mn < psCache->ai32WinMin[s]) psCache->ai32WinMin[s] = mn;
                    if (mx > psCache->ai32WinMax[s]) psCache->ai32WinMax[s] = mx;
                }
                ai64Sum[s] += ((int64_t)mn + (int64_t)mx) / 2;
                au16Cnt[s]++;
            }
        }
        for (uint8_t s = 0U; s < u8OutCh; s++) {
            if (au16Cnt[s] > 0U) {
                psCache->ai32WinAvg[s] = i32Div64ByU32(ai64Sum[s], (uint32_t)au16Cnt[s]);
            }
        }
    }
}

void vGraphCascadeQueryWindow(const graph_cascade_t *psC, uint32_t u32Win_ms,
                              const uint8_t *pu8ChList, uint8_t u8NumCh,
                              graph_val_cache_t *psCache)
{
    if (!psCache) return;
    vGraphCascadeQuerySlice(psC, u32Win_ms, pu8ChList, u8NumCh, 0U, psCache->u16Cols, psCache);
}

void vGraphValCacheSetHold(graph_val_cache_t *psCache, bool bHold)
{
    if (!psCache) return;
    psCache->u8Held = bHold ? 1U : 0U;
}

bool bGraphValCacheGetCol(const graph_val_cache_t *psCache, uint16_t u16Col, uint8_t u8Slot,
                          int32_t *pi32Min, int32_t *pi32Max)
{
    if (!psCache || u16Col >= psCache->u16Cols || u8Slot >= psCache->u8NumCh || !psCache->pu8ValidMask) {
        return false;
    }
    if ((psCache->pu8ValidMask[u16Col] & (uint8_t)(1U << u8Slot)) == 0U) {
        return false;
    }
    size_t idx = ((size_t)u8Slot * (size_t)psCache->u16Cols) + (size_t)u16Col;
    int32_t mn = 0, mx = 0;
#if GRAPH_CASCADE_CFG_I32
    if (psCache->asChDesc[u8Slot].eEnvType == graphCH_I32 && psCache->pi32Min && psCache->pi32Max) {
        mn = psCache->pi32Min[idx];
        mx = psCache->pi32Max[idx];
    } else
#endif
    if (psCache->pu16Min && psCache->pu16Max) {
        mn = i32UnpackCell16(&psCache->asChDesc[u8Slot], psCache->pu16Min[idx]);
        mx = i32UnpackCell16(&psCache->asChDesc[u8Slot], psCache->pu16Max[idx]);
    } else {
        return false;
    }
    if (pi32Min) *pi32Min = mn;
    if (pi32Max) *pi32Max = mx;
    return true;
}
