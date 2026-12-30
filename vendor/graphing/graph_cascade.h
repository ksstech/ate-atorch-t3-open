// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
// graph_cascade.h — Layer 1 (G4): zero-heap multi-tier cascading history ring,
// optional compact Raw Tier 1, derived channels, Bresenham decimation & zero-copy HOLD value cache.
#ifndef GRAPH_CASCADE_H
#define GRAPH_CASCADE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Compile-time feature gates (all enabled by default; set to 0 to strip unused paths)
#ifndef GRAPH_CASCADE_CFG_DERIVED
#define GRAPH_CASCADE_CFG_DERIVED 1
#endif
#ifndef GRAPH_CASCADE_CFG_I32
#define GRAPH_CASCADE_CFG_I32 1
#endif
#ifndef GRAPH_CASCADE_CFG_AVG
#define GRAPH_CASCADE_CFG_AVG 1
#endif
#ifndef GRAPH_CASCADE_CFG_NEGATE
#define GRAPH_CASCADE_CFG_NEGATE 1
#endif

#define graphCASCADE_MAX_CH     4U
#define graphCASCADE_MAX_DER_CH 2U
#define graphCASCADE_MAX_TIERS  4U

typedef enum {
    graphCH_U8  = 0, // 1 B unsigned [0 .. 255]
    graphCH_I16 = 1, // 2 B signed   [-32768 .. +32767]
    graphCH_U16 = 2, // 2 B unsigned [0 .. 65535]
    graphCH_I32 = 3  // 4 B signed   [INT32_MIN .. INT32_MAX] (requires GRAPH_CASCADE_CFG_I32)
} graph_ch_type_e;

typedef enum {
    graphENV_MINMAX    = 0, // 2 values/ch: min, max
    graphENV_MINMAXAVG = 1, // 3 values/ch: min, max, avg (requires GRAPH_CASCADE_CFG_AVG)
    graphENV_MAX_ONLY  = 2, // 1 value/ch:  max (min=max on readback)
    graphENV_AVG_MAX   = 3  // 2 values/ch: avg, max (requires GRAPH_CASCADE_CFG_AVG)
} graph_env_mode_e;

typedef struct {
    graph_ch_type_e eT1Type;      // Raw Tier-1 storage type (raw channels only)
    graph_ch_type_e eEnvType;     // Envelope bucket storage type (all channels)
    uint16_t        u16EnvScale;  // Native -> envelope divisor (0 or 1 = unscaled; e.g. 10 = 10 mW/LSB)
    bool            bHasSentinel; // true: raw == i32Sentinel marks sample invalid
    int32_t         i32Sentinel;  // Invalid-sample sentinel value (e.g. -32768 for i16 NTC fault)
} graph_ch_desc_t;

#if GRAPH_CASCADE_CFG_DERIVED
typedef int32_t (*graph_derive_fn)(const int32_t *pi32Raw, uint8_t u8RawValidMask,
                                   bool *pbOutValid, void *pvCtx);
#endif

typedef struct {
    uint32_t         u32Period_ms; // Bucket time span in ms (ascending across tiers)
    uint16_t         u16Cap;       // Caller-allocated bucket capacity (e.g. 120, 240)
    graph_env_mode_e eMode;        // Bucket storage mode
    void            *pvBuf;        // Caller-allocated [u16Cap * tier_bucket_stride]
} graph_tier_cfg_t;

typedef struct {
    uint8_t          u8RawCh;        // 1..graphCASCADE_MAX_CH stored raw channels
    uint8_t          u8DerCh;        // 0..graphCASCADE_MAX_DER_CH derived channels (u8RawCh+u8DerCh <= 4)
    uint16_t         u16ActiveRate_hz; // Initial active push rate in Hz (1..5000)
    uint32_t         u32T1Cap;       // Raw Tier-1 capacity in samples (0 = pure envelope, no T1)
    void            *pvT1Buf;        // Caller-allocated [u32T1Cap * t1_sample_stride] (NULL if u32T1Cap == 0)
    graph_ch_desc_t  asCh[graphCASCADE_MAX_CH];
#if GRAPH_CASCADE_CFG_DERIVED
    graph_derive_fn  apfDerive[graphCASCADE_MAX_DER_CH];
    void            *apvDeriveCtx[graphCASCADE_MAX_DER_CH];
#endif
    uint8_t          u8NumTiers;     // 0..graphCASCADE_MAX_TIERS
    graph_tier_cfg_t asTiers[graphCASCADE_MAX_TIERS];
} graph_cascade_cfg_t;

typedef struct {
    uint16_t u16Head;
    uint16_t u16Count;
    uint32_t u32BresAcc;
    uint16_t u16AccCount;
    uint8_t  u8AccValidMask;
    uint8_t  u8BucketStride;
    int32_t  ai32AccMin[graphCASCADE_MAX_CH];
    int32_t  ai32AccMax[graphCASCADE_MAX_CH];
#if GRAPH_CASCADE_CFG_AVG
    int64_t  ai64AccSum[graphCASCADE_MAX_CH];
    uint16_t au16AccChCnt[graphCASCADE_MAX_CH];
#endif
} graph_tier_state_t;

typedef struct {
    graph_cascade_cfg_t sCfg;
    uint8_t             u8TotalCh;
    uint8_t             u8T1Stride;
    uint16_t            u16ActiveRate_hz;
    uint32_t            u32T1Head;
    uint32_t            u32T1Count;
    uint32_t            u32TotalPushes;
    graph_tier_state_t  asTier[graphCASCADE_MAX_TIERS];
} graph_cascade_t;

// Compact caller-owned Value Column Cache: serves both rendering AND zero-copy HOLD/cursor.
// Stores packed 16-bit cells (matching each channel's eEnvType & u16EnvScale) or optional int32_t.
// For 3 channels x 240 cols in 16-bit mode: 240 * 3 * 2 * 2 B = 2,880 B + 240 B valid mask.
typedef struct {
    uint16_t  u16Cols;        // Number of columns (e.g. 160, 240, 280)
    uint8_t   u8NumCh;        // Active channels in cache (1..graphCASCADE_MAX_CH)
    uint8_t   u8Held;         // 1 = frozen (zero-copy HOLD), 0 = live
    uint32_t  u32Win_ms;      // Window span represented by this cache
    uint16_t  u16CursorCol;   // Active cursor column (0..u16Cols-1)
    uint8_t   au8ChMap[graphCASCADE_MAX_CH];    // Cache slot -> cascade channel index
    graph_ch_desc_t asChDesc[graphCASCADE_MAX_CH]; // Descriptor snapshot for decoding cells
    uint16_t *pu16Min;        // [u8NumCh * u16Cols] packed 16-bit cells (u8/i16/u16)
    uint16_t *pu16Max;        // [u8NumCh * u16Cols] packed 16-bit cells (u8/i16/u16)
#if GRAPH_CASCADE_CFG_I32
    int32_t  *pi32Min;        // Optional [u8NumCh * u16Cols] for 32-bit channels (NULL if 16-bit only)
    int32_t  *pi32Max;        // Optional [u8NumCh * u16Cols] for 32-bit channels (NULL if 16-bit only)
#endif
    uint8_t  *pu8ValidMask;   // [u16Cols] bit j = channel j valid at column c
    // Whole-window statistics in native int32_t channel units
    int32_t   ai32WinMin[graphCASCADE_MAX_CH];
    int32_t   ai32WinAvg[graphCASCADE_MAX_CH];
    int32_t   ai32WinMax[graphCASCADE_MAX_CH];
    uint8_t   u8WinValidMask; // bit j = >= 1 valid column for channel j
} graph_val_cache_t;

// Compute exact byte strides for caller static buffer sizing / _Static_assert checks.
uint8_t  u8GraphChTypeBytes(graph_ch_type_e eType);
uint8_t  u8GraphCascadeT1Stride(const graph_cascade_cfg_t *psCfg);
uint8_t  u8GraphCascadeTierStride(const graph_cascade_cfg_t *psCfg, graph_env_mode_e eMode);

// Lifecycle & live streaming
void     vGraphCascadeInit(graph_cascade_t *psC, const graph_cascade_cfg_t *psCfg);
void     vGraphCascadeClear(graph_cascade_t *psC);
void     vGraphCascadeSetRate(graph_cascade_t *psC, uint16_t u16Rate_hz);
void     vGraphCascadePush(graph_cascade_t *psC, const int32_t *pi32RawSample);

#if GRAPH_CASCADE_CFG_NEGATE
// Negate a signed raw channel (i16/i32) in-place across Raw T1, open accumulators, and all tiers.
void     vGraphCascadeNegateCh(graph_cascade_t *psC, uint8_t u8Ch);
#endif

// Raw Tier-1 oldest-first export (u32OldestIdx: 0 = oldest, u32T1Count - 1 = newest).
// Populates pi32Out[0..u8TotalCh-1] (raw + derived) and optional *pu8ValidMask.
bool     bGraphCascadeReadRaw(const graph_cascade_t *psC, uint32_t u32OldestIdx,
                              int32_t *pi32Out, uint8_t *pu8ValidMask);

// Window query into caller-owned Value Column Cache (seamless Raw T1 + envelope tier stitching).
// pu8ChList[0..u8NumCh-1] selects which cascade channel indices to populate (NULL = 0..u8TotalCh-1).
// If psCache->u8Held != 0, returns immediately without overwriting the frozen cache (zero-copy HOLD).
void     vGraphCascadeQueryWindow(const graph_cascade_t *psC, uint32_t u32Win_ms,
                                  const uint8_t *pu8ChList, uint8_t u8NumCh,
                                  graph_val_cache_t *psCache);

// Incremental column-slice query [u16ColStart .. u16ColStart + u16ColCount) for bounded RTOS lock hold.
// Recomputes whole-window statistics when the slice reaches psCache->u16Cols.
void     vGraphCascadeQuerySlice(const graph_cascade_t *psC, uint32_t u32Win_ms,
                                 const uint8_t *pu8ChList, uint8_t u8NumCh,
                                 uint16_t u16ColStart, uint16_t u16ColCount,
                                 graph_val_cache_t *psCache);

// Zero-copy HOLD toggle & value-cache cell decoder (returns native int32_t min/max units).
void     vGraphValCacheSetHold(graph_val_cache_t *psCache, bool bHold);
bool     bGraphValCacheGetCol(const graph_val_cache_t *psCache, uint16_t u16Col, uint8_t u8Slot,
                              int32_t *pi32Min, int32_t *pi32Max);

#ifdef __cplusplus
}
#endif

#endif // GRAPH_CASCADE_H
