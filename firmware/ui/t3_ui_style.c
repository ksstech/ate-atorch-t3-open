/*
 * ATORCH T3 Open Firmware — UI colour themes, smooth text and their saved choice (pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "t3_ui_style.h"
#include "t3_font_smooth.h"

#include <string.h>

typedef struct { uint8_t r, g, b; } rgb_t;

/* Hue families of the CLASSIC accent colours */
enum { FAM_RED = 0, FAM_CORAL, FAM_AMBER, FAM_YELLOW, FAM_GREEN, FAM_CYAN, FAM_MAGENTA, FAM_COUNT };

/* Backgrounds, lines and text are placed on one ramp by the brightness they have in CLASSIC. */
#define RAMP_N 7
static const uint8_t s_ramp_at[RAMP_N] = { 0, 18, 28, 60, 125, 180, 255 };

typedef struct {
    const char *name;
    uint8_t     light;
    rgb_t       ramp[RAMP_N];     /* page, card, button, line, dim text, text, bright text */
    rgb_t       accent[FAM_COUNT];
} theme_def_t;

static const theme_def_t s_themes[T3_THEME_COUNT] = {
    { "CLASSIC", 0U, { { 0U, 0U, 0U } }, { { 0U, 0U, 0U } } }, /* not mapped */
    { "BLACK", 0U,
      { { 0, 0, 0 }, { 0, 0, 0 }, { 14, 18, 24 }, { 56, 68, 84 }, { 148, 162, 180 }, { 206, 218, 230 }, { 255, 255, 255 } },
      { { 255, 72, 72 }, { 255, 128, 64 }, { 255, 190, 48 }, { 255, 228, 72 }, { 56, 240, 120 }, { 46, 232, 255 }, { 255, 96, 230 } } },
    { "DARK", 0U,
      { { 0, 0, 0 }, { 16, 16, 16 }, { 32, 32, 32 }, { 64, 64, 64 }, { 140, 140, 140 }, { 188, 188, 188 }, { 255, 255, 255 } },
      { { 255, 72, 72 }, { 255, 128, 80 }, { 255, 184, 40 }, { 255, 228, 90 }, { 72, 224, 120 }, { 72, 196, 255 }, { 240, 120, 230 } } },
    { "LIGHT", 1U,
      { { 220, 226, 234 }, { 255, 255, 255 }, { 226, 232, 240 }, { 176, 188, 202 }, { 88, 100, 116 }, { 56, 66, 80 }, { 12, 18, 28 } },
      { { 200, 24, 24 }, { 200, 72, 24 }, { 168, 88, 0 }, { 128, 100, 0 }, { 0, 124, 56 }, { 0, 104, 176 }, { 168, 32, 148 } } },
    { "AMBER", 0U,
      { { 0, 0, 0 }, { 28, 16, 0 }, { 48, 28, 4 }, { 92, 56, 12 }, { 176, 124, 56 }, { 216, 160, 84 }, { 255, 224, 168 } },
      { { 255, 72, 56 }, { 255, 120, 48 }, { 255, 176, 0 }, { 255, 216, 96 }, { 255, 128, 32 }, { 255, 232, 160 }, { 255, 152, 104 } } },
    { "GREEN", 0U,
      { { 0, 0, 0 }, { 0, 24, 10 }, { 4, 42, 20 }, { 16, 84, 44 }, { 80, 164, 108 }, { 124, 204, 148 }, { 208, 255, 220 } },
      { { 255, 88, 72 }, { 255, 152, 72 }, { 216, 240, 80 }, { 240, 248, 128 }, { 48, 240, 104 }, { 136, 255, 208 }, { 176, 224, 152 } } },
    { "VIOLET", 0U,
      { { 0, 0, 0 }, { 24, 12, 44 }, { 42, 24, 72 }, { 84, 56, 132 }, { 156, 132, 196 }, { 196, 176, 228 }, { 248, 240, 255 } },
      { { 255, 80, 112 }, { 255, 136, 112 }, { 255, 200, 112 }, { 255, 228, 144 }, { 112, 240, 184 }, { 128, 200, 255 }, { 255, 128, 224 } } },
};

const char *t3_theme_name(uint8_t theme)
{
    return s_themes[(theme < T3_THEME_COUNT) ? theme : T3_THEME_DEFAULT].name;
}

int t3_theme_parse(const char *s, uint8_t *out_theme)
{
    if (!s || !out_theme) return -1;
    if (s[0] >= '0' && s[0] < (char)('0' + T3_THEME_COUNT) && s[1] == '\0') {
        *out_theme = (uint8_t)(s[0] - '0');
        return 0;
    }
    for (uint8_t t = 0U; t < T3_THEME_COUNT; t++) {
        const char *a = s, *b = s_themes[t].name;
        while (*a && *b && ((*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a) == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0') {
            *out_theme = t;
            return 0;
        }
    }
    return -1;
}

static inline uint8_t mix8(int a, int b, int num, int den)
{
    return (uint8_t)(a + ((b - a) * num) / den);
}

static rgb_t mix_rgb(rgb_t a, rgb_t b, int num, int den)
{
    rgb_t o = { mix8(a.r, b.r, num, den), mix8(a.g, b.g, num, den), mix8(a.b, b.b, num, den) };
    return o;
}

/* Hue family of an accent colour, or -1 for a background, line or text colour. */
static int hue_family(int r, int g, int b, int mx, int mn)
{
    int ch = mx - mn;
    if (ch <= 36) return -1;
    int hue;
    if (mx == r)      hue = (60 * (g - b)) / ch;
    else if (mx == g) hue = 120 + (60 * (b - r)) / ch;
    else              hue = 240 + (60 * (r - g)) / ch;
    if (hue < 0) hue += 360;
    if (hue >= 194 && hue < 250 && ch <= 104) return -1;
    if (hue < 5 || hue >= 340) return FAM_RED;
    if (hue < 30)  return FAM_CORAL;
    if (hue < 46)  return FAM_AMBER;
    if (hue < 90)  return FAM_YELLOW;
    if (hue < 170) return FAM_GREEN;
    if (hue < 260) return FAM_CYAN;
    return FAM_MAGENTA;
}

uint16_t t3_theme_map(uint8_t theme, uint16_t c)
{
    if (theme == T3_THEME_CLASSIC || theme >= T3_THEME_COUNT) return c;
    const theme_def_t *t = &s_themes[theme];
    int r = ((c >> 11) & 0x1F) * 255 / 31;
    int g = ((c >> 5) & 0x3F) * 255 / 63;
    int b = (c & 0x1F) * 255 / 31;
    int mx = (r > g) ? r : g;
    int mn = (r < g) ? r : g;
    if (b > mx) mx = b;
    if (b < mn) mn = b;

    rgb_t o;
    int fam = hue_family(r, g, b, mx, mn);
    if (fam >= 0) {
        /* Dimmed accents fade into the background; on white, dimmed text needs less fading */
        if (t->light && mx >= 128) mx = (mx + 255) / 2;
        o = mix_rgb(t->light ? t->ramp[1] : t->ramp[0], t->accent[fam], mx, 255);
    } else {
        int y = (r * 77 + g * 150 + b * 29) >> 8;
        int i = 1;
        while (i < RAMP_N - 1 && y > (int)s_ramp_at[i]) i++;
        o = mix_rgb(t->ramp[i - 1], t->ramp[i], y - (int)s_ramp_at[i - 1],
                    (int)s_ramp_at[i] - (int)s_ramp_at[i - 1]);
    }
    return (uint16_t)(((o.r & 0xF8U) << 8) | ((o.g & 0xFCU) << 3) | (o.b >> 3));
}

/* --- Smooth text --- */

int t3_smooth_for_scale(int sx, int sy)
{
    if (sx == 1 && sy == 1) return T3_SMOOTH_1X1;
    if (sx == 2 && sy == 2) return T3_SMOOTH_2X2;
    if (sx == 2 && sy == 3) return T3_SMOOTH_2X3;
    if (sx == 3 && sy == 3) return T3_SMOOTH_3X3;
    if (sx == 4 && sy == 4) return T3_SMOOTH_4X4;
    if (sx == 5 && sy == 8) return T3_SMOOTH_5X8;
    if (sx == 6 && sy == 8) return T3_SMOOTH_6X8;
    return -1;
}

const t3_glyph_t *t3_smooth_glyph(int id, uint8_t ch)
{
    if (id < 0 || id >= T3_SMOOTH_COUNT) return NULL;
    const t3_smooth_font_t *f = &t3_smooth_fonts[id];
    int lo = 0, hi = (int)f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->glyphs[mid].ch == ch) return &f->glyphs[mid];
        if (f->glyphs[mid].ch < ch) lo = mid + 1;
        else                        hi = mid - 1;
    }
    return NULL;
}

static inline uint8_t next_nib(const uint8_t **pp, uint8_t *hi)
{
    if (*hi) {
        *hi = 0U;
        return (uint8_t)((**pp) >> 4);
    }
    *hi = 1U;
    return (uint8_t)((*(*pp)++) & 0x0FU);
}

void t3_smooth_draw_rle(uint16_t *buf, int strip_w, int strip_h,
                        int gx, int gy, const uint8_t *rle, int w, int h, uint16_t fg)
{
    if (!buf || !rle || w <= 0 || h <= 0) return;
    if (gy >= strip_h || gy + h <= 0 || gx >= strip_w || gx + w <= 0) return;

    /* 565 spread over 32 bits; precompute the two intermediate 4-level AA weights (11/32, 21/32) */
    uint32_t f   = ((uint32_t)fg | ((uint32_t)fg << 16)) & 0x07E0F81FU;
    uint32_t fw1 = f * 11U;
    uint32_t fw2 = f * 21U;
    int row = 0, col = 0;
    int rem_px = w * h;
    const uint8_t *p = rle;
    uint8_t hi = 1U;

    while (rem_px > 0) {
        uint8_t n0 = next_nib(&p, &hi);
        uint32_t q = (uint32_t)(n0 & 0x03U);
        uint8_t lc = (uint8_t)(n0 >> 2);
        int run = (lc < 3U) ? ((int)lc + 1) : ((int)next_nib(&p, &hi) + 4);
        if (run > rem_px) run = rem_px;
        rem_px -= run;

        if (q == 0U) {
            col += run;
            while (col >= w) {
                col -= w;
                row++;
            }
            if (gy + row >= strip_h) break;
            continue;
        }

        while (run > 0) {
            int seg = w - col;
            if (seg > run) seg = run;
            int py = gy + row;
            if (py >= strip_h) return;
            if (py >= 0) {
                int x0 = gx + col;
                int x1 = x0 + seg;
                if (x0 < 0) x0 = 0;
                if (x1 > strip_w) x1 = strip_w;
                if (x0 < x1) {
                    uint16_t *dst = &buf[py * strip_w];
                    if (q == 3U) {
                        for (int px = x0; px < x1; px++) dst[px] = fg;
                    } else {
                        uint32_t inv = (q == 1U) ? 21U : 11U;
                        uint32_t fw  = (q == 1U) ? fw1 : fw2;
                        for (int px = x0; px < x1; px++) {
                            uint32_t d = ((uint32_t)dst[px] | ((uint32_t)dst[px] << 16)) & 0x07E0F81FU;
                            d = ((d * inv + fw) >> 5) & 0x07E0F81FU;
                            dst[px] = (uint16_t)(d | (d >> 16));
                        }
                    }
                }
            }
            col += seg;
            run -= seg;
            if (col >= w) {
                col = 0;
                row++;
            }
        }
    }
}

void t3_smooth_draw(uint16_t *buf, int strip_w, int strip_h, int x, int y,
                    const t3_glyph_t *g, uint16_t fg)
{
    if (!g || g->w == 0U || g->h == 0U) return;
    t3_smooth_draw_rle(buf, strip_w, strip_h, x + g->x, y + g->y,
                       t3_smooth_cov(g), (int)g->w, (int)g->h, fg);
}

/* --- Saved choice --- */

/* Byte 5 = theme; byte 6: bit 0 = reserved (0 on save, ignored on load), bits 1-2 = HOME layout, bit 3 = units */
void t3_ui_cfg_encode(const t3_ui_cfg_t *cfg, uint8_t out[T3_UI_CFG_REC_BYTES])
{
    out[0] = 'T'; out[1] = '3'; out[2] = 'U'; out[3] = 'I';
    out[4] = 2U; /* record version */
    out[5] = cfg->theme;
    out[6] = (uint8_t)(((cfg->home & 3U) << 1) | (cfg->units ? 8U : 0U));
    out[7] = t3_log_crc8(out, 7U);
}

int t3_ui_cfg_decode(const uint8_t rec[T3_UI_CFG_REC_BYTES], t3_ui_cfg_t *cfg)
{
    if (!rec || !cfg) return -1;
    if (memcmp(rec, "T3UI", 4U) != 0 || rec[4] != 2U || rec[7] != t3_log_crc8(rec, 7U) || rec[6] > 15U) {
        return -1;
    }
    const t3_ui_cfg_t c = { rec[5], (uint8_t)((rec[6] >> 1) & 3U), (uint8_t)(rec[6] >> 3) };
    if (c.theme >= T3_THEME_COUNT || c.home >= T3_HOME_COUNT) return -1;
    *cfg = c;
    return 0;
}

int t3_ui_cfg_save(t3_fs_engine_t *fs, const t3_ui_cfg_t *cfg)
{
    if (!cfg || !fs || !fs->mounted) return -1;
    uint8_t rec[T3_UI_CFG_REC_BYTES];
    t3_ui_cfg_encode(cfg, rec);
    int err = lfs_mkdir(&fs->lfs, "/cfg");
    if (err != 0 && err != LFS_ERR_EXIST) return -1;
    lfs_file_t f;
    if (lfs_file_opencfg(&fs->lfs, &f, T3_UI_CFG_PATH,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fs->fcfg) != 0) {
        return -1;
    }
    lfs_ssize_t wr = lfs_file_write(&fs->lfs, &f, rec, sizeof(rec));
    int cerr = lfs_file_close(&fs->lfs, &f);
    return (wr == (lfs_ssize_t)sizeof(rec) && cerr == 0) ? 0 : -1;
}

int t3_ui_cfg_load(t3_fs_engine_t *fs, t3_ui_cfg_t *cfg)
{
    if (!fs || !fs->mounted) return -1;
    uint8_t rec[T3_UI_CFG_REC_BYTES];
    lfs_file_t f;
    if (lfs_file_opencfg(&fs->lfs, &f, T3_UI_CFG_PATH, LFS_O_RDONLY, &fs->fcfg) != 0) return -1;
    lfs_ssize_t rd = lfs_file_read(&fs->lfs, &f, rec, sizeof(rec));
    (void)lfs_file_close(&fs->lfs, &f);
    if (rd != (lfs_ssize_t)sizeof(rec)) return -1;
    return t3_ui_cfg_decode(rec, cfg);
}

/* --- When to save --- */

void t3_ui_save_changed(t3_ui_save_t *s)
{
    s->changed = 1U;
}

int t3_ui_save_due(t3_ui_save_t *s, uint32_t now_ms)
{
    if (s->changed) {
        s->changed = 0U;
        s->pending = 1U;
        s->fails   = 0U;
        s->from_ms = now_ms;
        s->wait_ms = T3_UI_SAVE_DELAY_MS;
    }
    return (s->pending && (uint32_t)(now_ms - s->from_ms) >= s->wait_ms) ? 1 : 0;
}

int t3_ui_save_done(t3_ui_save_t *s, int ok, uint32_t now_ms)
{
    static const uint32_t retry_ms[T3_UI_SAVE_TRIES - 1U] = { 5000U, 30000U, 120000U, 600000U };
    if (ok) {
        s->pending = 0U;
        return 0;
    }
    if (++s->fails >= T3_UI_SAVE_TRIES) {
        s->pending = 0U;
        return 1;
    }
    s->from_ms = now_ms;
    s->wait_ms = retry_ms[s->fails - 1U];
    return (s->fails == 1U) ? 1 : 0;
}
