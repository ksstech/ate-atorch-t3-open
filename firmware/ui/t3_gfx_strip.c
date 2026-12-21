/*
 * ATORCH T3 Open Firmware — Pure-C99 Strip-Clipped Vector Rasterizers
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_gfx_strip.h"

static inline void strip_px_clip(t3_strip_t *st, int x, int y, uint16_t col)
{
    int ly = y - (int)st->sy;
    if (x >= 0 && x < (int)st->w && ly >= 0 && ly < (int)st->sh) {
        st->buf[ly * (int)st->w + x] = col;
    }
}

static void strip_hline_clip(t3_strip_t *st, int x0, int x1, int y, uint16_t col)
{
    int ly = y - (int)st->sy;
    if (ly < 0 || ly >= (int)st->sh) {
        return;
    }
    if (x0 > x1) {
        int tmp = x0;
        x0 = x1;
        x1 = tmp;
    }
    if (x1 < 0 || x0 >= (int)st->w) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 >= (int)st->w) {
        x1 = (int)st->w - 1;
    }
    uint16_t *p = &st->buf[ly * (int)st->w + x0];
    for (int n = x1 - x0 + 1; n > 0; n--) {
        *p++ = col;
    }
}

void t3_strip_circle(t3_strip_t *st, int cx, int cy, int r,
                     uint16_t col, uint8_t dashed, uint8_t filled)
{
    if (!st || !st->buf || st->w <= 0 || st->sh <= 0 || r < 0) {
        return;
    }
    if (cy + r < (int)st->sy || cy - r >= (int)st->sy + (int)st->sh) {
        return;
    }
    if (r == 0) {
        strip_px_clip(st, cx, cy, col);
        return;
    }

    int x = r;
    int y = 0;
    int d = 1 - r;
    uint32_t step = 0U;

    while (x >= y) {
        if (filled) {
            strip_hline_clip(st, cx - x, cx + x, cy + y, col);
            if (y != 0) {
                strip_hline_clip(st, cx - x, cx + x, cy - y, col);
            }
            if (x != y) {
                strip_hline_clip(st, cx - y, cx + y, cy + x, col);
                strip_hline_clip(st, cx - y, cx + y, cy - x, col);
            }
        } else if (!dashed || (((step >> 2) & 1U) == 0U)) {
            strip_px_clip(st, cx + x, cy + y, col);
            strip_px_clip(st, cx - x, cy + y, col);
            strip_px_clip(st, cx + x, cy - y, col);
            strip_px_clip(st, cx - x, cy - y, col);
            strip_px_clip(st, cx + y, cy + x, col);
            strip_px_clip(st, cx - y, cy + x, col);
            strip_px_clip(st, cx + y, cy - x, col);
            strip_px_clip(st, cx - y, cy - x, col);
        }
        y++;
        if (d < 0) {
            d += 2 * y + 1;
        } else {
            x--;
            d += 2 * (y - x) + 1;
        }
        step++;
    }
}

void t3_strip_line(t3_strip_t *st, int x0, int y0, int x1, int y1,
                   uint16_t col, uint8_t dashed)
{
    if (!st || !st->buf || st->w <= 0 || st->sh <= 0) {
        return;
    }
    int ymin = (y0 < y1) ? y0 : y1;
    int ymax = (y0 > y1) ? y0 : y1;
    if (ymax < (int)st->sy || ymin >= (int)st->sy + (int)st->sh) {
        return;
    }
    if (!dashed && y0 == y1) {
        strip_hline_clip(st, x0, x1, y0, col);
        return;
    }

    int dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy_step = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    uint32_t step = 0U;

    for (;;) {
        if (!dashed || ((step & 7U) < 4U)) {
            strip_px_clip(st, x0, y0, col);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy_step;
        }
        step++;
    }
}

void t3_strip_poly_fill(t3_strip_t *st, const int16_t *vx, const int16_t *vy,
                        int n, uint16_t col)
{
    if (!st || !st->buf || !vx || !vy || st->w <= 0 || st->sh <= 0) {
        return;
    }
    if (n < 3 || n > T3_GFX_POLY_MAX_VERTS) {
        return;
    }

    int ymin = (int)vy[0];
    int ymax = (int)vy[0];
    for (int i = 1; i < n; i++) {
        int y = (int)vy[i];
        if (y < ymin) ymin = y;
        if (y > ymax) ymax = y;
    }

    int y_start = (ymin > (int)st->sy) ? ymin : (int)st->sy;
    int y_end   = (ymax < (int)st->sy + (int)st->sh - 1) ? ymax : ((int)st->sy + (int)st->sh - 1);
    if (y_start > y_end) {
        return;
    }

    int xs[T3_GFX_POLY_MAX_VERTS];
    for (int y = y_start; y <= y_end; y++) {
        int nx = 0;
        for (int i = 0; i < n; i++) {
            int j = (i + 1 == n) ? 0 : (i + 1);
            int ax = (int)vx[i];
            int ay = (int)vy[i];
            int bx = (int)vx[j];
            int by = (int)vy[j];
            if (ay == by) {
                continue;
            }
            if (ay > by) {
                int tx = ax; ax = bx; bx = tx;
                int ty = ay; ay = by; by = ty;
            }
            if (y >= ay && y < by) {
                int32_t num = (int32_t)(y - ay) * (int32_t)(bx - ax);
                int32_t den = (int32_t)(by - ay);
                int32_t n2  = num * 2 + den;
                int32_t d2  = den * 2;
                int32_t q   = (n2 >= 0) ? (n2 / d2) : ((n2 - d2 + 1) / d2);
                xs[nx++] = ax + (int)q;
            }
        }
        /* Insertion sort intersections ascending */
        for (int i = 1; i < nx; i++) {
            int key = xs[i];
            int k = i - 1;
            while (k >= 0 && xs[k] > key) {
                xs[k + 1] = xs[k];
                k--;
            }
            xs[k + 1] = key;
        }
        for (int k = 0; k + 1 < nx; k += 2) {
            strip_hline_clip(st, xs[k], xs[k + 1], y, col);
        }
    }
}

int t3_menu_hit_2x3(int x, int y)
{
    if (x < 0 || x >= 240 || y < 22 || y >= 214) {
        return -1;
    }
    int col = (x < 120) ? 0 : 1;
    int row = (y < 88) ? 0 : ((y < 152) ? 1 : 2);
    return row * 2 + col;
}

int t3_menu_hit_2x2(int x, int y)
{
    if (x < 0 || x >= 240 || y < 22 || y >= 214) {
        return -1;
    }
    int col = (x < 120) ? 0 : 1;
    int row = (y < 119) ? 0 : 1;
    return row * 2 + col;
}

t3_ui_dirty_t t3_ui_cache_eval(
    t3_ui_cache_t *c, uint8_t page,
    uint32_t top_sig, uint64_t body_sig, uint64_t dyn_sig,
    int force_full)
{
    t3_ui_dirty_t d = { 1U, 1U, 1U };
    if (!c) return d;
    if (!c->valid || force_full || c->page != page) {
        c->valid    = 1U;
        c->page     = page;
        c->top_sig  = top_sig;
        c->body_sig = body_sig;
        c->dyn_sig  = dyn_sig;
        return d;
    }
    d.draw_top  = (c->top_sig  != top_sig)  ? 1U : 0U;
    d.draw_body = (c->body_sig != body_sig) ? 1U : 0U;
    d.draw_dyn  = (c->dyn_sig  != dyn_sig)  ? 1U : 0U;
    c->top_sig  = top_sig;
    c->body_sig = body_sig;
    c->dyn_sig  = dyn_sig;
    return d;
}

int t3_graph_map_val_to_y(int32_t val, int32_t mn, int32_t mx, int plot_top, int plot_h)
{
    int64_t span = (int64_t)mx - (int64_t)mn;
    if (span < 4LL) {
        return plot_top + plot_h / 2;
    }
    /* 12% vertical headroom top & bottom so traces clear corner Y-axis pills */
    int64_t pad = span / 8LL;
    if (pad < 1LL) pad = 1LL;
    int64_t lo  = (int64_t)mn - pad;
    int64_t hi  = (int64_t)mx + pad;
    int64_t den = hi - lo;
    int64_t d   = (int64_t)val - lo;
    if (d < 0LL) d = 0LL;
    if (d > den) d = den;
    int y = (plot_top + plot_h - 2) - (int)((d * (int64_t)(plot_h - 4)) / den);
    if (y < plot_top + 1) y = plot_top + 1;
    if (y > plot_top + plot_h - 2) y = plot_top + plot_h - 2;
    return y;
}

int t3_graph_dash_visible(const uint8_t *col_ys, int n_traces, int ti, int x)
{
    if (!col_ys || ti < 0 || ti >= n_traces) return 0;
    uint8_t y_ti = col_ys[ti];
    if (y_ti == T3_GRAPH_YCOL_INVALID) return 0;
    int coinc = 0;
    int rank  = 0;
    for (int j = 0; j < n_traces; j++) {
        uint8_t y_j = col_ys[j];
        if (y_j == T3_GRAPH_YCOL_INVALID) continue;
        int diff = (int)y_j - (int)y_ti;
        if (diff >= -1 && diff <= 1) {
            if (j < ti) rank++;
            coinc++;
        }
    }
    if (coinc <= 1) return 1;
    return (((x >> 2) % coinc) == rank) ? 1 : 0;
}
