/*
 * ATORCH T3 Open Firmware — UI colour themes, font, HOME layout and units choice (pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pages keep drawing with the CLASSIC colours; t3_theme_map() turns each of them into the
 * matching colour of the active theme when the page asks for it.
 */
#ifndef T3_UI_STYLE_H
#define T3_UI_STYLE_H

#include <stddef.h>
#include <stdint.h>

#include "t3_fs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    T3_THEME_CLASSIC = 0, /* original navy colours, unchanged */
    T3_THEME_DARK,        /* neutral greys on black */
    T3_THEME_LIGHT,       /* dark text on white */
    T3_THEME_AMBER,       /* warm amber display */
    T3_THEME_GREEN,       /* green phosphor display */
    T3_THEME_VIOLET,      /* violet and pastel */
    T3_THEME_COUNT
} t3_theme_t;

typedef enum {
    T3_FONT_PIXEL = 0,
    T3_FONT_SMOOTH = 1
} t3_font_t;

typedef enum {
    T3_HOME_MINMAX = 0,
    T3_HOME_HERO,
    T3_HOME_BIG,          /* only V, A and W, as large as they fit */
    T3_HOME_COUNT
} t3_home_layout_t;

#define T3_HOME_DEFAULT  T3_HOME_HERO
#define T3_UNITS_DEFAULT 1U /* V / A / W letters on HOME */
#define T3_THEME_DEFAULT T3_THEME_CLASSIC
#define T3_FONT_DEFAULT  T3_FONT_PIXEL

const char *t3_theme_name(uint8_t theme);

/* Name (any case) or index as text -> theme. Returns 0, or -1 if unknown. */
int t3_theme_parse(const char *s, uint8_t *out_theme);

/* Colour of `theme` that stands for the CLASSIC colour c (RGB565). */
uint16_t t3_theme_map(uint8_t theme, uint16_t c);

/* --- Saved choice: /cfg/ui.bin, 8 bytes, CRC-8 --- */

#define T3_UI_CFG_PATH      "/cfg/ui.bin"
#define T3_UI_CFG_REC_BYTES 8U

typedef struct {
    uint8_t theme; /* t3_theme_t */
    uint8_t font;  /* t3_font_t */
    uint8_t home;  /* t3_home_layout_t */
    uint8_t units; /* 0 or 1 */
} t3_ui_cfg_t;

void t3_ui_cfg_encode(const t3_ui_cfg_t *cfg, uint8_t out[T3_UI_CFG_REC_BYTES]);
/* Returns 0 and sets *cfg, or -1 for a damaged or unknown record. */
int  t3_ui_cfg_decode(const uint8_t rec[T3_UI_CFG_REC_BYTES], t3_ui_cfg_t *cfg);

/* File access. The caller holds the file system lock. Return 0 on success, < 0 otherwise. */
int  t3_ui_cfg_save(t3_fs_engine_t *fs, const t3_ui_cfg_t *cfg);
int  t3_ui_cfg_load(t3_fs_engine_t *fs, t3_ui_cfg_t *cfg);

/* --- When to save: 1 s after the last change; a failed save is retried after 5 s, 30 s, 2 min and
 * 10 min, then given up until the next change. --- */

#define T3_UI_SAVE_DELAY_MS 1000U
#define T3_UI_SAVE_TRIES    5U /* first try and four retries */

typedef struct {
    volatile uint8_t changed; /* set by any task; everything else belongs to the saving task */
    uint8_t  pending;
    uint8_t  fails;           /* failed tries since the last change */
    uint32_t from_ms;         /* the wait runs from here */
    uint32_t wait_ms;
} t3_ui_save_t;

/* Report a change, after storing the new value. */
void t3_ui_save_changed(t3_ui_save_t *s);
/* Returns 1 when it is time to save. Read the values after this call, then call t3_ui_save_done():
 * a change made in between is picked up by the next call and saved again. */
int  t3_ui_save_due(t3_ui_save_t *s, uint32_t now_ms);
/* Report the result. Returns 1 if a failure should be logged: the first one and the last one. */
int  t3_ui_save_done(t3_ui_save_t *s, int ok, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* T3_UI_STYLE_H */
