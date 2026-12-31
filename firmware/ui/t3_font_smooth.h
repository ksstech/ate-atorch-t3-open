/*
 * ATORCH T3 Open Firmware — smooth (anti-aliased) UI font
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Glyphs fit the character cells of the 5x7 (scaled) and 7x10 pixel fonts.
 */
#ifndef T3_FONT_SMOOTH_H
#define T3_FONT_SMOOTH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pixel-font scale (sx x sy) each size replaces; MED replaces the 7x10 font. */
typedef enum {
    T3_SMOOTH_1X1 = 0,
    T3_SMOOTH_MED,
    T3_SMOOTH_2X2,
    T3_SMOOTH_2X3,
    T3_SMOOTH_3X3,
    T3_SMOOTH_4X4,
    T3_SMOOTH_5X8, /* HOME BIG with units: digits and signs only */
    T3_SMOOTH_6X8, /* HOME BIG without units: digits and signs only */
    T3_SMOOTH_COUNT
} t3_smooth_id_t;

typedef struct {
    uint16_t off;  /* first coverage byte */
    uint8_t  ch;
    int8_t   x, y; /* offset of the bitmap from the cell's top left corner */
    uint8_t  w, h; /* 0 = blank glyph */
} t3_glyph_t;

typedef struct {
    const t3_glyph_t *glyphs; /* ascending by ch */
    uint8_t           count;
    uint8_t           pitch;
} t3_smooth_font_t;

extern const t3_smooth_font_t t3_smooth_fonts[T3_SMOOTH_COUNT];

const uint8_t *t3_smooth_cov(const t3_glyph_t *g);

/* Size replacing the 5x7 font at scale sx x sy, or -1. */
int t3_smooth_for_scale(int sx, int sy);

/* Glyph for ch, or NULL if this size does not have it. */
const t3_glyph_t *t3_smooth_glyph(int id, uint8_t ch);

/* Blend one nibble-RLE coverage buffer in colour fg over buf (strip_w x strip_h, RGB565), clipped. */
void t3_smooth_draw_rle(uint16_t *buf, int strip_w, int strip_h,
                        int gx, int gy, const uint8_t *rle, int w, int h, uint16_t fg);

/* Blend one glyph in colour fg over buf (strip_w x strip_h, RGB565), clipped. x, y = cell corner. */
void t3_smooth_draw(uint16_t *buf, int strip_w, int strip_h, int x, int y,
                    const t3_glyph_t *g, uint16_t fg);

#ifdef __cplusplus
}
#endif

#endif /* T3_FONT_SMOOTH_H */
