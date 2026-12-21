/*
 * ATORCH T3 Open Firmware — Pure-C99 Strip-Clipped Vector Rasterizers
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Zero framebuffer, zero heap, zero SDK dependencies.
 * Every primitive clips strictly to [0, w) x [sy, sy + sh) and produces
 * bit-for-bit identical pixels to a full-frame reference rasterizer across
 * any strip height.
 */
#ifndef T3_GFX_STRIP_H
#define T3_GFX_STRIP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_GFX_POLY_MAX_VERTS 8

typedef struct {
    uint16_t *buf;  /* RGB565 strip buffer (w * sh pixels) */
    int16_t   w;    /* strip width in pixels (e.g. 240) */
    int16_t   sy;   /* global Y coordinate of strip row 0 */
    int16_t   sh;   /* strip height in rows */
} t3_strip_t;

/* Midpoint circle clipped to strip.
 * - filled != 0: filled disc using clipped horizontal row spans.
 * - filled == 0, dashed == 0: solid 1-px circle outline.
 * - filled == 0, dashed != 0: phase-locked dashed circle outline.
 */
void t3_strip_circle(t3_strip_t *st, int cx, int cy, int r,
                     uint16_t col, uint8_t dashed, uint8_t filled);

/* Bresenham line clipped to strip.
 * - dashed == 0: solid 1-px line (fast row-span path for horizontal lines).
 * - dashed != 0: phase-locked 4-on/4-off dashed line.
 */
void t3_strip_line(t3_strip_t *st, int x0, int y0, int x1, int y1,
                   uint16_t col, uint8_t dashed);

/* Scanline polygon fill clipped to strip (3 <= n <= T3_GFX_POLY_MAX_VERTS).
 * Uses half-open top-left edge rule with canonical y0 < y1 intersections.
 */
void t3_strip_poly_fill(t3_strip_t *st, const int16_t *vx, const int16_t *vy,
                        int n, uint16_t col);

/* Phase 2f: Menu tile hit-zone mappers (logical 240x240 px, tile area y=22..213).
 * Returns tile index (0..5 for 2x3 MENU/GRAPHS, 0..3 for 2x2 VIBMENU) or -1 outside tile area. */
int t3_menu_hit_2x3(int x, int y);
int t3_menu_hit_2x2(int x, int y);

/* v0.5.2 P1 Item 5: Pure-C99 deterministic lossless state-signature cache for static
 * and semi-static UI pages. Tracks top bar, static body, and optional single dynamic
 * row separately so unchanged static chrome is skipped on steady-state 5 Hz ticks. */
typedef struct {
    uint64_t body_sig;
    uint64_t dyn_sig;
    uint32_t top_sig;
    uint8_t  page;
    uint8_t  valid;
} t3_ui_cache_t;

typedef struct {
    uint8_t draw_top;
    uint8_t draw_body;
    uint8_t draw_dyn;
} t3_ui_dirty_t;

static inline void t3_ui_cache_invalidate(t3_ui_cache_t *c)
{
    if (c) c->valid = 0U;
}

t3_ui_dirty_t t3_ui_cache_eval(
    t3_ui_cache_t *c, uint8_t page,
    uint32_t top_sig, uint64_t body_sig, uint64_t dyn_sig,
    int force_full);

/* v0.5.3 P1.2 / P1.5: 64-bit overflow-free graph Y mapper & coincident flat-trace dash helper. */
#define T3_GRAPH_YCOL_INVALID 0xFFU
int t3_graph_map_val_to_y(int32_t val, int32_t mn, int32_t mx, int plot_top, int plot_h);
int t3_graph_dash_visible(const uint8_t *col_ys, int n_traces, int ti, int x);

#ifdef __cplusplus
}
#endif

#endif /* T3_GFX_STRIP_H */
