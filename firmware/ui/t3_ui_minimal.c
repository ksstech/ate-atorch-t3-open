/*
 * ATORCH T3 Open Firmware — Multilevel Direct ST7789V Instrument UI (Zero LVGL)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Features:
 *   - Top status bar with signed current-flow direction arrow + BLE state
 *   - Hardware ST7789V MADCTL (0x36) screen rotation driven by SC7A20 or SCPI
 *   - Inverse CST816D touch coordinate remapping + 3-zone touch footer + swipe
 *   - Multilevel tile UI: Home (MIN/NOW/MAX), 2x3 MENU -> 2x3 GRAPHS, 2x2 VIB/IMU
 *     (VIB graph, VIB SET, LEVEL 2D, ATTITUDE 3D), MIC, SPECTRUM, BARO, SETTINGS,
 *     on-device CFG pages, ABOUT, DISPlay:TEXT popup, and always-available PAGE_DIAG
 *   - Maximized 240x160 live graphing canvas with grid + colour-coded min/avg/max
 *   - Runtime-unlocked (SYST:DIAG ON) synthetic touch/swipe/key/page queue for
 *     automated microscope-verified UI testing over SCPI
 */
#include "system/includes.h"
#include "ui/lcd/lcd_drive.h"
#include "t3_ui.h"
#include "t3_version.h"
#include "t3_bsp.h"
#include "t3_sampler.h"
#include "t3_time.h"
#include "t3_audio.h"
#include "t3_ble_scpi.h"
#include "t3_gfx_strip.h"
#include "t3_ui_style.h"
#include "t3_font_smooth.h"
#include "t3_popup.h"
#include "t3_help.h"
#include "t3_mem_diag.h"
#include "graph_cascade.h"
#include "graph_view.h"

#include "dbi.h"
extern unsigned long jiffies_msec(void);
extern unsigned long jiffies_usec(void);
extern int jiffies_usec2offset(unsigned long begin, unsigned long end);
extern void t3_app_get_task_rcs(int out4[4]);
extern void udelay(u32 us);

static inline uint32_t ui_elapsed_us(unsigned long t0)
{
    int du = jiffies_usec2offset(t0, jiffies_usec());
    return (du >= 0) ? (uint32_t)du : 0U;
}

static inline uint32_t ui_clamp7(uint32_t v)
{
    return (v > 9999999U) ? 9999999U : v;
}

#define DISP_W  240
#define DISP_H  240
#define STRIP_H 24

static volatile uint8_t s_theme = T3_THEME_DEFAULT;
static volatile uint8_t s_font  = T3_FONT_DEFAULT;

/* Native little-endian RGB565 (verified via Tomlov TM4K on ST7789V), same in every theme */
static inline u16 rgb565_fixed(u8 r, u8 g, u8 b)
{
    return (u16)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
}

/* CLASSIC colour -> colour of the active theme. Call it once per draw, not per pixel. */
static u16 theme_col(u16 c)
{
    return t3_theme_map(s_theme, c);
}

static inline u16 rgb565(u8 r, u8 g, u8 b)
{
    return theme_col(rgb565_fixed(r, g, b));
}

/* Compact 5x7 font for ASCII 0x20..0x5F (uppercase + digits + punctuation) */
static const u8 s_font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
};

/* 4 lowercase unit glyphs ('d','h','m','s') + degree '°' (0xB0) for 5x7 font (25 B flash) */
#define T3_DEG_CH "\xB0"
static const u8 s_font5x7_lc[4][5] = {
    {0x38,0x44,0x44,0x48,0x7F}, /* 'd' */
    {0x7F,0x08,0x04,0x04,0x78}, /* 'h' */
    {0x7C,0x04,0x78,0x04,0x78}, /* 'm' */
    {0x48,0x54,0x54,0x54,0x24}, /* 's' */
};
static const u8 s_font5x7_deg[5] = { 0x02,0x05,0x02,0x00,0x00 }; /* '°' (0xB0) */
static const u8 s_font7x10_deg[10] = { 0x1C,0x22,0x22,0x1C,0x00,0x00,0x00,0x00,0x00,0x00 }; /* '°' (0xB0) */
static const u8 s_font7x10_bar[10] = { 0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00 }; /* '|' (0x7C) */

/* Crisp 7x10 mid-size bitmap font (ASCII 0x20..0x5F, row-major bit6..bit0, 640 B flash).
 * Pitch = 8 px (30 chars/line on 240 px display), used for all normal-page small text. */
static const u8 s_font7x10[64][10] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x08,0x08,0x00}, /* '!' */
    {0x22,0x22,0x22,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x22,0x22,0x7F,0x22,0x22,0x22,0x7F,0x22,0x22,0x00}, /* '#' */
    {0x08,0x3E,0x49,0x48,0x3E,0x09,0x49,0x3E,0x08,0x00}, /* '$' */
    {0x61,0x62,0x04,0x08,0x10,0x20,0x43,0x03,0x00,0x00}, /* '%' */
    {0x1C,0x22,0x22,0x1C,0x25,0x42,0x44,0x4D,0x39,0x00}, /* '&' */
    {0x08,0x08,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* '\'' */
    {0x04,0x08,0x10,0x10,0x10,0x10,0x10,0x08,0x04,0x00}, /* '(' */
    {0x10,0x08,0x04,0x04,0x04,0x04,0x04,0x08,0x10,0x00}, /* ')' */
    {0x00,0x08,0x49,0x3E,0x1C,0x3E,0x49,0x08,0x00,0x00}, /* '*' */
    {0x00,0x00,0x08,0x08,0x3E,0x08,0x08,0x00,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x08,0x10}, /* ',' */
    {0x00,0x00,0x00,0x00,0x3E,0x00,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x00,0x00}, /* '/' */
    {0x3E,0x41,0x43,0x45,0x49,0x51,0x61,0x41,0x3E,0x00}, /* '0' */
    {0x08,0x18,0x28,0x08,0x08,0x08,0x08,0x08,0x3E,0x00}, /* '1' */
    {0x3E,0x41,0x01,0x02,0x1C,0x20,0x40,0x40,0x7F,0x00}, /* '2' */
    {0x3E,0x41,0x01,0x01,0x1E,0x01,0x01,0x41,0x3E,0x00}, /* '3' */
    {0x04,0x0C,0x14,0x24,0x44,0x7F,0x04,0x04,0x04,0x00}, /* '4' */
    {0x7F,0x40,0x40,0x3E,0x01,0x01,0x01,0x41,0x3E,0x00}, /* '5' */
    {0x1E,0x20,0x40,0x5E,0x61,0x41,0x41,0x41,0x3E,0x00}, /* '6' */
    {0x7F,0x01,0x02,0x04,0x08,0x08,0x10,0x10,0x10,0x00}, /* '7' */
    {0x3E,0x41,0x41,0x41,0x3E,0x41,0x41,0x41,0x3E,0x00}, /* '8' */
    {0x3E,0x41,0x41,0x43,0x3D,0x01,0x01,0x02,0x3C,0x00}, /* '9' */
    {0x00,0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00,0x00}, /* ':' */
    {0x00,0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x10,0x00}, /* ';' */
    {0x02,0x04,0x08,0x10,0x20,0x10,0x08,0x04,0x02,0x00}, /* '<' */
    {0x00,0x00,0x00,0x3E,0x00,0x3E,0x00,0x00,0x00,0x00}, /* '=' */
    {0x20,0x10,0x08,0x04,0x02,0x04,0x08,0x10,0x20,0x00}, /* '>' */
    {0x3E,0x41,0x01,0x02,0x0C,0x08,0x08,0x00,0x08,0x00}, /* '?' */
    {0x3E,0x41,0x5D,0x55,0x57,0x50,0x40,0x41,0x3E,0x00}, /* '@' */
    {0x1C,0x22,0x41,0x41,0x7F,0x41,0x41,0x41,0x41,0x00}, /* 'A' */
    {0x7E,0x41,0x41,0x41,0x7E,0x41,0x41,0x41,0x7E,0x00}, /* 'B' */
    {0x3E,0x41,0x40,0x40,0x40,0x40,0x40,0x41,0x3E,0x00}, /* 'C' */
    {0x7C,0x42,0x41,0x41,0x41,0x41,0x41,0x42,0x7C,0x00}, /* 'D' */
    {0x7F,0x40,0x40,0x40,0x7C,0x40,0x40,0x40,0x7F,0x00}, /* 'E' */
    {0x7F,0x40,0x40,0x40,0x7C,0x40,0x40,0x40,0x40,0x00}, /* 'F' */
    {0x3E,0x41,0x40,0x40,0x4F,0x41,0x41,0x43,0x3D,0x00}, /* 'G' */
    {0x41,0x41,0x41,0x41,0x7F,0x41,0x41,0x41,0x41,0x00}, /* 'H' */
    {0x3E,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3E,0x00}, /* 'I' */
    {0x1F,0x02,0x02,0x02,0x02,0x02,0x42,0x42,0x3C,0x00}, /* 'J' */
    {0x41,0x42,0x44,0x48,0x70,0x48,0x44,0x42,0x41,0x00}, /* 'K' */
    {0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x7F,0x00}, /* 'L' */
    {0x41,0x63,0x55,0x49,0x41,0x41,0x41,0x41,0x41,0x00}, /* 'M' */
    {0x41,0x61,0x51,0x49,0x45,0x43,0x41,0x41,0x41,0x00}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x41,0x41,0x41,0x41,0x3E,0x00}, /* 'O' */
    {0x7E,0x41,0x41,0x41,0x7E,0x40,0x40,0x40,0x40,0x00}, /* 'P' */
    {0x3E,0x41,0x41,0x41,0x41,0x41,0x49,0x45,0x3D,0x00}, /* 'Q' */
    {0x7E,0x41,0x41,0x41,0x7E,0x44,0x42,0x41,0x41,0x00}, /* 'R' */
    {0x3E,0x41,0x40,0x40,0x3E,0x01,0x01,0x41,0x3E,0x00}, /* 'S' */
    {0x7F,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00}, /* 'T' */
    {0x41,0x41,0x41,0x41,0x41,0x41,0x41,0x41,0x3E,0x00}, /* 'U' */
    {0x41,0x41,0x41,0x41,0x41,0x41,0x22,0x14,0x08,0x00}, /* 'V' */
    {0x41,0x41,0x41,0x41,0x41,0x49,0x55,0x63,0x41,0x00}, /* 'W' */
    {0x41,0x41,0x22,0x14,0x08,0x14,0x22,0x41,0x41,0x00}, /* 'X' */
    {0x41,0x41,0x22,0x14,0x08,0x08,0x08,0x08,0x08,0x00}, /* 'Y' */
    {0x7F,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x7F,0x00}, /* 'Z' */
    {0x1E,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x1E,0x00}, /* '[' */
    {0x40,0x20,0x10,0x08,0x04,0x02,0x01,0x00,0x00,0x00}, /* '\\' */
    {0x3C,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x3C,0x00}, /* ']' */
    {0x08,0x14,0x22,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7F,0x00}, /* '_' */
};

typedef enum {
    PAGE_HOME = 0,
    PAGE_MENU,
    PAGE_GRAPHS,
    PAGE_VIBMENU,
    PAGE_GRAPH_VI,
    PAGE_GRAPH_VP,
    PAGE_GRAPH_IP,
    PAGE_GRAPH_USB,
    PAGE_GRAPH_RIPP,
    PAGE_GRAPH_VIB,
    PAGE_ATT,
    PAGE_GRAPH_MIC,
    PAGE_SPEC,
    PAGE_CFG_VIB,
    PAGE_CFG_MIC,
    PAGE_CFG_AUD,
    PAGE_CFG_DISP,
    PAGE_BARO,
    PAGE_ABOUT,
    PAGE_HELP,
    PAGE_HELP_TOPIC,
    PAGE_SETTINGS,
    PAGE_DIAG,
    PAGE_COUNT
} ui_page_t;

static const char * const s_page_names[PAGE_COUNT] = {
    "HOME", "MENU", "GRAPHS", "VIBMENU", "GRAPH_VI", "GRAPH_VP", "GRAPH_IP",
    "GRAPH_USB", "GRAPH_RIPP", "GRAPH_VIB", "ATT", "GRAPH_MIC", "SPEC",
    "CFG_VIB", "CFG_MIC", "CFG_AUD", "CFG_DISP", "BARO", "ABOUT", "HELP", "HELP_TOPIC",
    "SETTINGS", "DIAG"
};

static u16 s_strip[DISP_W * STRIP_H] __attribute__((aligned(4)));
static struct lcd_interface *s_lcd = NULL;
static void *s_lcd_cfg = NULL;
static OS_SEM s_lcd_done_sem;
static uint8_t s_lcd_sem_ready = 0U;

extern void lcd_wait_busy(void);
extern void lcd_write_cmd(u32 cmd, u8 *buf, u32 len);

/* Phase 2c: ISR-driven DBI DMA completion wait (replaces lcd_wait_busy's 10 ms os_time_dly loop) */
static int lcd_dma_done_cb(void *priv)
{
    (void)priv;
    os_sem_post(&s_lcd_done_sem);
    return 0;
}

static void lcd_wait_dma_done(void)
{
    if (s_lcd_sem_ready) {
        while (dbi_var.dbi_busy) {
            os_sem_pend(&s_lcd_done_sem, 5);
        }
    } else {
        lcd_wait_busy();
    }
}

/* Phase 2c: Route BR35 DBI clock from fixed 96 MHz PLL tap (src=4, div_odd=/1, div_p2=/2 => 48.0 MHz).
 * The SDK's dbi_clock_init() selects src=1 (/5 => 57.6 MHz at boot), which scales down 12x to 4.8 MHz
 * once clock_manager lowers sys_clk to 24 MHz. Using src=4 keeps LCD SPI constant at 48.0 MHz
 * (20.8 ns cycle vs ST7789V 16 ns write min) without altering the 24 MHz sys clock or any SDK file. */
static void lcd_apply_pll96_48m(void)
{
    volatile u32 *dpi_reg = &JL_VDOCOM->DPI_CON;
    u32 v = (*dpi_reg & ~(u32)0x2FFU) | 0x44U; /* src=4 (PLL_96M), div_odd=0 (/1), div_p2=1 (/2) */
    *dpi_reg = v;
    *dpi_reg = (v | 0x600U);                   /* en(9) | rst(10) */
}

/* UI runtime state */
static volatile ui_page_t s_page       = PAGE_HOME;
static volatile int16_t   s_rot_cfg    = -1;   /* -1=AUTO, 0/90/180/270 */
static volatile uint16_t  s_rot_active = 0;    /* 0/90/180/270 */
static uint8_t            s_flip_180   = 0;    /* 1 for 180/270 deg (in-RAM strip reverse) */
static volatile uint32_t  s_draw_count = 0;
static uint8_t            s_need_full_clear = 1;
static uint8_t            s_need_redraw     = 0;
static t3_ui_cache_t      s_ui_cache;

/* Phase G4 graph time window: 1s, 6s, 12s, 30s (default), 60s, 240s (4m) */
#define T3_TWIN_COUNT 6U
static const uint16_t     s_twin_opts[T3_TWIN_COUNT] = { 1U, 6U, 12U, 30U, 60U, 240U };
static volatile uint8_t   s_twin_idx                 = 3U; /* 30 s default */

/* Zero-copy HOLD & touch cursor state (graph pages VI/VP/IP/USB/VIB/MIC) */
static volatile uint8_t   s_graph_hold           = 0U; /* 1 = frozen cache */
static volatile uint16_t  s_graph_cursor_col     = T3_GRAPH_COLS / 2U;
static volatile uint8_t   s_graph_cache_valid    = 0U;
static volatile uint8_t   s_graph_hold_reset_req = 0U;

/* Working scratch buffers (owned exclusively by t3_ui task; page-local & mutually exclusive):
 *   - graph:  history graph pages (VI/VP/IP/USB/VIB/MIC), zero-copy HOLD column cache
 *   - ripple: PAGE_GRAPH_RIPP only, populated freshly each render
 *   - spec:   PAGE_SPEC only, explicitly zeroed on every entry in set_page(PAGE_SPEC)
 *   - help:   PAGE_HELP_TOPIC only (3,748 B — sets union size; graph fits inside with 0 B extra) */
#define SPEC_WF_ROWS 45U
#define SPEC_WF_BINS T3_FFT_BINS_DISPLAY /* 64 */
typedef union {
    struct {
        graph_val_cache_t cache;
        uint16_t          vmin[3U * T3_GRAPH_COLS]; /* 1,440 B */
        uint16_t          vmax[3U * T3_GRAPH_COLS]; /* 1,440 B */
        uint8_t           valid[T3_GRAPH_COLS];     /*   240 B */
    } graph;
    uint16_t           ripple[256];
    struct {
        uint8_t         wf_ring[SPEC_WF_ROWS][SPEC_WF_BINS]; /* 2,880 B */
        uint8_t         peak[SPEC_WF_BINS];                  /*    64 B */
        t3_fft_result_t fft;                                 /*    80 B */
    } spec;
    struct {
        char    lines[T3_HELP_MAX_LINES][T3_HELP_LINE_STRIDE]; /* 3,648 B */
        uint8_t style[T3_HELP_MAX_LINES];                      /*    96 B */
        uint8_t line_count;                                    /*     1 B */
    } help;
} t3_ui_scratch_t;

_Static_assert(sizeof(((t3_ui_scratch_t *)0)->graph) <= sizeof(((t3_ui_scratch_t *)0)->help),
               "graph cache must fit inside s_ui_scratch.help");

static uint8_t s_help_topic_idx = 0U;
static uint8_t s_help_scroll    = 0U;

static t3_ui_scratch_t s_ui_scratch;
#define s_ui_graph  (s_ui_scratch.graph)
#define s_ui_ripple (s_ui_scratch.ripple)
#define s_wf_ring   (s_ui_scratch.spec.wf_ring)
#define s_spec_peak (s_ui_scratch.spec.peak)
#define s_spec_fft  (s_ui_scratch.spec.fft)

static uint8_t         s_wf_head          = 0U;
static uint32_t        s_spec_last_seq    = 0U;
static volatile uint8_t s_spec_mode       = 0U; /* 0 = Split+Waterfall, 1 = Full-Height */
static volatile uint8_t s_home_layout     = T3_HOME_DEFAULT; /* t3_home_layout_t */
static volatile uint8_t s_units           = T3_UNITS_DEFAULT; /* V / A / W letters on HOME */
static volatile uint32_t s_spec_frame_cnt = 0U;

/* v0.5 P2/P3 Local-only volatile REC ARM state (C1, P2-01; spinlock-protected so
 * btstack disconnect callback, *RST, tap, and lazy 30-min expiry log once & never race). */
static t3_rec_arm_t s_rec_arm;
static uint8_t      s_ota_armed = 0U;
static uint32_t     s_ota_arm_ms = 0U;
static spinlock_t   s_arm_lock;
#define T3_OTA_ARM_MS 300000U
static uint8_t      s_prev_ble_con = 0U;

/* 32-entry perceptual thermal colour palette in flash (0 B RAM) */
static const u16 s_thermal32[32] = {
    0x0001, 0x0004, 0x0008, 0x000D, 0x0013, 0x0019, 0x009D, 0x019F,
    0x02BF, 0x03DF, 0x04FF, 0x061F, 0x071E, 0x0778, 0x07B0, 0x17C8,
    0x3FC2, 0x6FC0, 0x9FC0, 0xCFC0, 0xFFA0, 0xFE80, 0xFD40, 0xFBE0,
    0xFA60, 0xF8E0, 0xF800, 0xF904, 0xFA8A, 0xFC71, 0xFE79, 0xFFFF,
};

static inline uint8_t thermal_idx(uint8_t val_0_100)
{
    if (val_0_100 >= 100U) return 31U;
    return (uint8_t)(((uint32_t)val_0_100 * 31U) / 100U);
}

static inline u16 thermal_lut(uint8_t val_0_100)
{
    return s_thermal32[thermal_idx(val_0_100)];
}

/* Touch tracking (CST816D) */
static uint8_t s_tp_down    = 0;
static int16_t s_tp_start_x = 0, s_tp_start_y = 0;
static int16_t s_tp_last_x  = 0, s_tp_last_y  = 0;

/* v0.5.1 PAGE_ATT UI runtime state (20 B static RAM; combined with 36 B s_att = 56 B <= 64 B) */
typedef struct {
    uint32_t tp_down_ms;
    int16_t  prev_pip_x;
    int16_t  prev_pip_y;
    uint16_t locked_rot;
    uint8_t  mode_3d;
    uint8_t  rot_locked;
    uint8_t  reticle_drawn;
    uint8_t  prev_pip_valid;
    uint8_t  prev_badge;
    uint8_t  rd_div;
    uint8_t  tp_long_fired;
    uint8_t  prev_tag_y0;
    uint8_t  prev_tag_y1;
    uint8_t  prev_tag_valid;
} att_ui_state_t;

static att_ui_state_t s_att_ui;

/* v0.5.1 Phase 2d operator popup UI tracking (8 B static RAM) */
static uint32_t s_pop_last_seq   = 0U;
static uint16_t s_pop_last_rem_s = 0xFFFFU;
static uint8_t  s_pop_was_active = 0U;
static uint32_t s_adv_last_seq   = 0U;
static uint8_t  s_adv_was_active = 0U;

/* Local "ZERO CURRENT?" confirmation (UI task only) */
static t3_zdlg_t s_zdlg;
static uint8_t   s_zdlg_was_active = 0U;
static uint8_t   s_tp_in_zdlg      = 0U; /* current touch began while the dialog was open */
static uint8_t   s_tp_zero_hold    = 0U; /* current touch started a hold on the ZERO button */
static uint16_t  s_zdlg_fill       = 0U; /* progress on screen, px */

/* Gated DIAGS synthetic event queue */
typedef enum {
    DIAG_EV_NONE = 0,
    DIAG_EV_TAP,
    DIAG_EV_SWIPE,
    DIAG_EV_KEY,
    DIAG_EV_PAGE
} diag_ev_type_t;

typedef struct {
    diag_ev_type_t type;
    int16_t x1, y1, x2, y2;
    uint8_t key_mask;
    ui_page_t page;
    unsigned long enq_us;
} diag_ev_t;

#define DIAG_Q_CAP 8
static OS_MUTEX  s_diag_mutex;
static diag_ev_t s_diag_q[DIAG_Q_CAP];
static uint8_t   s_diag_head = 0, s_diag_tail = 0;

/* C-P2-2 / v0.5.3 P1.6: wrap-safe frame render & touch-to-redraw min/last/max telemetry */
static volatile uint32_t      s_frame_last_us   = 0U;
static volatile uint32_t      s_frame_min_us    = 0xFFFFFFFFU;
static volatile uint32_t      s_frame_max_us    = 0U;
static volatile unsigned long s_tap_enq_us      = 0UL;
static volatile uint8_t       s_tap_pending     = 0U;
static volatile uint32_t      s_tap_lat_last_us = 0U;
static volatile uint32_t      s_tap_lat_min_us  = 0xFFFFFFFFU;
static volatile uint32_t      s_tap_lat_max_us  = 0U;
static volatile uint32_t s_lcd_clk_reapply = 0U; /* G1: count of DPI_CON self-heal re-applies */
static volatile uint32_t s_tile_fb_us      = 0U; /* Phase 2f: last single-tile inverted redraw us */
static volatile uint8_t  s_ota_committing_ui = 0U;
static volatile uint8_t  s_ota_painted_ack   = 0U;
static uint8_t           s_ota_painted_once  = 0U;
static volatile uint8_t  s_lcd_probe_req     = 0U;
static volatile uint8_t  s_lcd_probe_done  = 0U;
static char              s_lcd_probe_buf[160];

static int diag_push(const diag_ev_t *ev)
{
    int rc = -1;
    os_mutex_pend(&s_diag_mutex, 0);
    uint8_t next = (uint8_t)((s_diag_head + 1U) % DIAG_Q_CAP);
    if (next != s_diag_tail) {
        s_diag_q[s_diag_head] = *ev;
        s_diag_head = next;
        rc = 0;
    }
    os_mutex_post(&s_diag_mutex);
    return rc;
}

static int diag_pop(diag_ev_t *out)
{
    int got = 0;
    os_mutex_pend(&s_diag_mutex, 0);
    if (s_diag_tail != s_diag_head) {
        *out = s_diag_q[s_diag_tail];
        s_diag_tail = (uint8_t)((s_diag_tail + 1U) % DIAG_Q_CAP);
        got = 1;
    }
    os_mutex_post(&s_diag_mutex);
    return got;
}

/* --- Low-level strip drawing primitives --- */

static void strip_clear(u16 bg, int h)
{
    if (h > STRIP_H) h = STRIP_H;
    int n = DISP_W * h;
    for (int i = 0; i < n; i++) {
        s_strip[i] = bg;
    }
}

static inline void strip_px(int x, int y, int h, u16 c)
{
    if (x >= 0 && x < DISP_W && y >= 0 && y < h) {
        s_strip[y * DISP_W + x] = c;
    }
}

static void strip_fill_rect_w(int x, int y, int w, int rh, int strip_w, int strip_h, u16 c)
{
    for (int dy = 0; dy < rh; dy++) {
        int py = y + dy;
        if (py < 0 || py >= strip_h) continue;
        int x0 = (x < 0) ? 0 : x;
        int x1 = x + w;
        if (x1 > strip_w) x1 = strip_w;
        u16 *dst = &s_strip[py * strip_w];
        for (int px = x0; px < x1; px++) {
            dst[px] = c;
        }
    }
}

static void strip_fill_rect(int x, int y, int w, int rh, int strip_h, u16 c)
{
    strip_fill_rect_w(x, y, w, rh, DISP_W, strip_h, c);
}

static void strip_draw_str_w_xy(int x, int y, int strip_w, int strip_h,
                                const char *s, u16 fg, int sx, int sy)
{
    int smooth = (s_font == T3_FONT_SMOOTH) ? t3_smooth_for_scale(sx, sy) : -1;
    while (*s && x < strip_w) {
        unsigned char uc = (unsigned char)*s++;
        const u8 *glyph;
        if (smooth >= 0) {
            const t3_glyph_t *g = t3_smooth_glyph(smooth, uc);
            if (!g && uc >= 'a' && uc <= 'z') g = t3_smooth_glyph(smooth, (uint8_t)(uc - 32U));
            if (g) {
                t3_smooth_draw(s_strip, strip_w, strip_h, x, y, g, fg);
                x += 6 * sx;
                continue;
            }
        }
        if (uc == 0xB0U)     glyph = s_font5x7_deg;
        else if (uc == 'd')  glyph = s_font5x7_lc[0];
        else if (uc == 'h')  glyph = s_font5x7_lc[1];
        else if (uc == 'm')  glyph = s_font5x7_lc[2];
        else if (uc == 's')  glyph = s_font5x7_lc[3];
        else {
            if (uc >= 'a' && uc <= 'z') uc = (unsigned char)(uc - 32U);
            if (uc < 0x20U || uc > 0x5FU) uc = ' ';
            glyph = s_font5x7[(int)uc - 0x20];
        }
        for (int col = 0; col < 5; col++) {
            u8 bits = glyph[col];
            for (int row = 0; row < 7; row++) {
                if (bits & (1U << row)) {
                    for (int dy = 0; dy < sy; dy++) {
                        int py = y + row * sy + dy;
                        if (py < 0 || py >= strip_h) continue;
                        u16 *dst = &s_strip[py * strip_w];
                        for (int dx = 0; dx < sx; dx++) {
                            int px = x + col * sx + dx;
                            if (px >= 0 && px < strip_w) {
                                dst[px] = fg;
                            }
                        }
                    }
                }
            }
        }
        x += 6 * sx;
    }
}

static void strip_draw_str_xy(int x, int y, int strip_h, const char *s, u16 fg, int sx, int sy)
{
    strip_draw_str_w_xy(x, y, DISP_W, strip_h, s, fg, sx, sy);
}

static void strip_draw_str_w(int x, int y, int strip_w, int strip_h, const char *s, u16 fg, int scale)
{
    strip_draw_str_w_xy(x, y, strip_w, strip_h, s, fg, scale, scale);
}

static void strip_draw_str(int x, int y, int strip_h, const char *s, u16 fg, int scale)
{
    strip_draw_str_xy(x, y, strip_h, s, fg, scale, scale);
}

/* Draw crisp 7x10 mid-size font (8 px pitch, 30 chars/line) */
static void strip_draw_str_med_w(int x, int y, int strip_w, int strip_h, const char *s, u16 fg)
{
    while (*s && x < strip_w) {
        unsigned char uc = (unsigned char)*s++;
        const u8 *glyph;
        if (s_font == T3_FONT_SMOOTH) {
            unsigned char sc = (uc >= 'a' && uc <= 'z') ? (unsigned char)(uc - 32U) : uc;
            const t3_glyph_t *g = t3_smooth_glyph(T3_SMOOTH_MED, sc);
            if (g) {
                t3_smooth_draw(s_strip, strip_w, strip_h, x, y, g, fg);
                x += 8;
                continue;
            }
        }
        if (uc == 0xB0U) {
            glyph = s_font7x10_deg;
        } else if (uc == '|') {
            glyph = s_font7x10_bar;
        } else {
            if (uc >= 'a' && uc <= 'z') uc = (unsigned char)(uc - 32U);
            if (uc < 0x20U || uc > 0x5FU) uc = ' ';
            glyph = s_font7x10[(int)uc - 0x20];
        }
        for (int row = 0; row < 10; row++) {
            int py = y + row;
            if (py < 0 || py >= strip_h) continue;
            u8 bits = glyph[row];
            if (!bits) continue;
            u16 *dst = &s_strip[py * strip_w];
            for (int col = 0; col < 7; col++) {
                if (bits & (1U << (6 - col))) {
                    int px = x + col;
                    if (px >= 0 && px < strip_w) {
                        dst[px] = fg;
                    }
                }
            }
        }
        x += 8;
    }
}

static void strip_draw_str_med(int x, int y, int strip_h, const char *s, u16 fg)
{
    strip_draw_str_med_w(x, y, DISP_W, strip_h, s, fg);
}

static void flush_rect_packed(int x, int y, int w, int h)
{
    if (!s_lcd || w <= 0 || h <= 0 || x < 0 || y < 0 || x >= DISP_W || y >= DISP_H) return;
    if (x + w > DISP_W) w = DISP_W - x;
    if (y + h > DISP_H) h = DISP_H - y;
    int dst_x = x, dst_y = y;
    if (s_flip_180) {
        int n = w * h;
        for (int i = 0, j = n - 1; i < j; i++, j--) {
            u16 tmp = s_strip[i];
            s_strip[i] = s_strip[j];
            s_strip[j] = tmp;
        }
        dst_x = DISP_W - x - w;
        dst_y = DISP_H - y - h;
    }
    /* G1: self-heal DBI clock if SDK ever re-runs dbi_clock_init() back to src=1 */
    if ((JL_VDOCOM->DPI_CON & 0x2FFU) != 0x244U) {
        lcd_apply_pll96_48m();
        /* F3: invalidate static-page cache & schedule full redraw so any garbled
         * pixels written before clock self-heal are repainted cleanly. */
        t3_ui_cache_invalidate(&s_ui_cache);
        s_need_redraw = 1;
        s_lcd_clk_reapply++;
    }
    s_lcd->set_draw_area((u16)dst_x, (u16)(dst_x + w - 1), (u16)dst_y, (u16)(dst_y + h - 1));
    if (s_lcd_sem_ready) {
        os_sem_set(&s_lcd_done_sem, 0);
    }
    s_lcd->draw((u8 *)s_strip, dst_x, dst_x + w - 1, dst_y, dst_y + h - 1);
    lcd_wait_dma_done();
}

static void flush_strip(int y, int h)
{
    if (h > STRIP_H) h = STRIP_H;
    flush_rect_packed(0, y, DISP_W, h);
}

/* --- Hardware ST7789V MADCTL (0x36) + 180-deg strip-flip rotation --- */

static void apply_lcd_rotation(uint16_t deg)
{
    /* Reuse the two verified zero-offset hardware modes:
     *   0   -> MADCTL 0x00, flip=0
     *   90  -> MADCTL 0x60, flip=0
     *   180 -> MADCTL 0x00, flip=1
     *   270 -> MADCTL 0x60, flip=1
     */
    u8 madctl = 0x00;
    switch (deg) {
    case 90:  madctl = 0x60; s_flip_180 = 0; break;
    case 180: madctl = 0x00; s_flip_180 = 1; break;
    case 270: madctl = 0x60; s_flip_180 = 1; break;
    default:  deg = 0; madctl = 0x00; s_flip_180 = 0; break;
    }
    lcd_wait_dma_done();
    lcd_write_cmd(0x36, &madctl, 1);
    s_rot_active = deg;
    s_need_full_clear = 1;
    t3_ui_cache_invalidate(&s_ui_cache);
}

static void map_touch_xy(int16_t rx, int16_t ry, uint16_t rot, int16_t *lx, int16_t *ly)
{
    switch (rot) {
    case 90:
        *lx = ry;
        *ly = (int16_t)(239 - rx);
        break;
    case 180:
        *lx = (int16_t)(239 - rx);
        *ly = (int16_t)(239 - ry);
        break;
    case 270:
        *lx = (int16_t)(239 - ry);
        *ly = rx;
        break;
    default:
        *lx = rx;
        *ly = ry;
        break;
    }
}

/* --- Top status bar with 4-way orientation-aware current arrow (y = 0..21) --- */

static void draw_current_arrow_4way(int cx, int cy, int strip_h, int dir_deg, u16 col)
{
    /* dir_deg: -1 = idle, 0 = UP, 90 = RIGHT, 180 = DOWN, 270 = LEFT */
    if (dir_deg < 0) {
        if (s_rot_active == 90 || s_rot_active == 270) {
            strip_fill_rect(cx - 8, cy - 1, 17, 2, strip_h, col);
        } else {
            strip_fill_rect(cx - 1, cy - 6, 2, 13, strip_h, col);
        }
        return;
    }
    switch (dir_deg) {
    case 0: /* UP */
        strip_fill_rect(cx - 1, cy - 2, 3, 9, strip_h, col);
        for (int i = 0; i < 6; i++) {
            strip_fill_rect(cx - i, cy - 7 + i, i * 2 + 1, 1, strip_h, col);
        }
        break;
    case 180: /* DOWN */
        strip_fill_rect(cx - 1, cy - 7, 3, 9, strip_h, col);
        for (int i = 0; i < 6; i++) {
            strip_fill_rect(cx - i, cy + 7 - i, i * 2 + 1, 1, strip_h, col);
        }
        break;
    case 90: /* RIGHT */
        strip_fill_rect(cx - 8, cy - 1, 11, 3, strip_h, col);
        for (int i = 0; i < 6; i++) {
            int half = 5 - i;
            strip_fill_rect(cx + 3 + i, cy - half, 1, half * 2 + 1, strip_h, col);
        }
        break;
    case 270: /* LEFT */
        strip_fill_rect(cx - 3, cy - 1, 11, 3, strip_h, col);
        for (int i = 0; i < 6; i++) {
            int half = i;
            strip_fill_rect(cx - 9 + i, cy - half, 1, half * 2 + 1, strip_h, col);
        }
        break;
    default:
        break;
    }
}

static void draw_top_bar_col(const char *title, const char *badge,
                             u16 badge_fg, u16 badge_bg,
                             const t3_meas_snapshot_t *snap,
                             const t3_ble_link_info_t *ble)
{
    const int H = 22;
    u16 bg = rgb565(12, 24, 42);
    strip_clear(bg, H);

    /* Left: page title (+ optional compact badge) */
    strip_draw_str(6, 4, H, title, rgb565(225, 238, 255), 2);
    if (badge && badge[0]) {
        int bw = (int)strlen(badge) * 8 + 6;
        strip_fill_rect(46, 3, bw, 15, H, badge_bg);
        strip_draw_str_med(49, 6, H, badge, badge_fg);
    }

    /* Center: physical USB-C port-to-port current direction arrow (aligned to DEADband).
     * Sign convention: Bottom (female, IN) -> Top (male, OUT) = +A (UP in 0 deg).
     * Rotates CCW with CW screen rotation so arrow always points along physical flow.
     */
    int8_t fwd = 0;
    int dir_deg = t3_meas_curr_arrow_deg((snap->ina_valid && snap->i_dir != T3_I_DIR_PENDING) ? 1U : 0U, snap->ibus_ua, s_rot_active, &fwd);
    u16 arr_col = (fwd > 0) ? rgb565(56, 240, 120) /* bright green forward */
                : ((fwd < 0) ? rgb565(255, 180, 40) /* amber reverse */
                             : rgb565(90, 108, 128));
    draw_current_arrow_4way(118, 10, H, dir_deg, arr_col);

    /* P4 / D12: compact filled red lock dot (r=4 px, 1 px dark border) at (135, 10)
     * when local touch lockout is active (5 px clear of arrow, 8 px clear of DG pill). */
    if (t3_sampler_get_lock_mask() != T3_LOCK_NONE) {
        static const int8_t outer_dx[11] = { 2, 3, 4, 4, 5, 5, 5, 4, 4, 3, 2 };
        static const int8_t inner_dx[9]  = { 2, 3, 3, 4, 4, 4, 3, 3, 2 };
        u16 ring_col = rgb565(90, 0, 0);
        u16 dot_col  = rgb565(255, 0, 0); /* 0xF800 bright red */
        for (int dy = -5; dy <= 5; dy++) {
            int dx = outer_dx[dy + 5];
            strip_fill_rect(135 - dx, 10 + dy, dx * 2 + 1, 1, H, ring_col);
        }
        for (int dy = -4; dy <= 4; dy++) {
            int dx = inner_dx[dy + 4];
            strip_fill_rect(135 - dx, 10 + dy, dx * 2 + 1, 1, H, dot_col);
        }
    }

    /* P2b / D10: compact amber DG pill when disruptive diagnostics are unlocked */
    if (t3_sampler_diag_is_unlocked()) {
        strip_fill_rect(148, 3, 24, 15, H, rgb565(255, 190, 48));
        strip_draw_str_med(152, 6, H, "DG", rgb565(12, 18, 28));
    }

    /* Right: bright red REC badge while audio capture active (C1), else BLE state */
    if (t3_audio_cap_get_state() != (uint8_t)T3_AUD_STATE_IDLE) {
        strip_fill_rect(192, 3, 42, 15, H, rgb565_fixed(200, 20, 20));
        strip_draw_str_med(201, 6, H, "REC", rgb565_fixed(255, 255, 255));
    } else {
        const char *btxt = ble->connected ? (ble->notify_en ? "BLE:RDY" : "BLE:CON") : "BLE:ADV";
        u16 bcol = ble->connected
            ? (ble->notify_en ? rgb565(56, 240, 120) : rgb565(46, 232, 255))
            : rgb565(140, 175, 210);
        strip_draw_str_med(178, 6, H, btxt, bcol);
    }

    /* Bottom divider line */
    strip_fill_rect(0, H - 1, DISP_W, 1, H, rgb565(36, 56, 82));
    flush_strip(0, H);
}

static void draw_top_bar_ext(const char *title, const char *badge,
                             const t3_meas_snapshot_t *snap,
                             const t3_ble_link_info_t *ble)
{
    draw_top_bar_col(title, badge, rgb565(120, 225, 255), rgb565(28, 48, 76), snap, ble);
}

static void draw_top_bar(const char *title, const t3_meas_snapshot_t *snap,
                         const t3_ble_link_info_t *ble)
{
    draw_top_bar_ext(title, NULL, snap, ble);
}

/* Lossless top-bar telemetry signature: captures rotation, current direction arrow,
 * audio REC badge, BLE link/notify status, and time_synced state. */
static uint32_t ui_top_sig(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    uint32_t dir = 0U;
    if (snap->ina_valid && snap->i_dir != T3_I_DIR_PENDING) {
        if (snap->ibus_ua > 0)       dir = 1U;
        else if (snap->ibus_ua < 0)  dir = 2U;
    }
    uint32_t ble_st = ble->connected ? (ble->notify_en ? 2U : 1U) : 0U;
    uint32_t rec    = (t3_audio_cap_get_state() != (uint8_t)T3_AUD_STATE_IDLE) ? 1U : 0U;
    uint32_t tsyn   = t3_sampler_is_time_synced() ? 1U : 0U;
    uint32_t diag_u = t3_sampler_diag_is_unlocked() ? 1U : 0U;
    uint32_t locked = (t3_sampler_get_lock_mask() != T3_LOCK_NONE) ? 1U : 0U;
    return ((uint32_t)(s_rot_active & 0x1FFU)) |
           (dir << 9) | (ble_st << 11) | (rec << 13) | (tsyn << 14) |
           (diag_u << 15) | (locked << 16);
}

/* --- Footer 3-zone touch bar (y = 218..239, 22 px) --- */

static void draw_footer(const char *l, const char *m, const char *r)
{
    const int H = 22;
    u16 bg  = rgb565(18, 28, 44);
    u16 div = rgb565(48, 70, 98);
    u16 fg  = rgb565(210, 226, 244);

    strip_clear(bg, H);
    strip_fill_rect(0, 0, DISP_W, 1, H, div);
    strip_fill_rect(80, 1, 1, H - 1, H, div);
    strip_fill_rect(160, 1, 1, H - 1, H, div);

    strip_draw_str_med((80 - (int)strlen(l) * 8) / 2, 6, H, l, fg);
    strip_draw_str_med(80 + (80 - (int)strlen(m) * 8) / 2, 6, H, m, fg);
    strip_draw_str_med(160 + (80 - (int)strlen(r) * 8) / 2, 6, H, r, fg);
    flush_strip(218, H);
}

/* --- Page: HOME (Live Meter — selectable HERO 4x4 6-char, MINMAX 2x3 5-char & BIG layouts) --- */

static const char *const s_home_units[3] = { "V", "A", "W" };

/* Layout 2 (BIG): only V / I / P, 3 x 63 px cards (V:24..86, I:89..151, P:154..216).
 * 6-char values, 5x8 plus a 4x4 unit letter on the same baseline, or 6x8 without units. */
static void draw_home_big(const t3_meas_snapshot_t *snap, const u16 col[3])
{
    const u16 bg_main = rgb565(0, 0, 0);
    const u16 bg_card = rgb565(10, 18, 30);
    const uint8_t units = s_units;
    const int sx = units ? 5 : 6;
    const int x  = units ? 18 : 15;
    char val[3][7];
    t3_fmt_val6((int64_t)snap->vbus_uv, val[0], sizeof(val[0]));
    t3_fmt_val6((int64_t)snap->ibus_ua, val[1], sizeof(val[1]));
    t3_fmt_val6(snap->power_uw,         val[2], sizeof(val[2]));

    for (int sy = 22; sy < 218; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= 218) ? STRIP_H : (218 - sy);
        strip_clear(bg_main, sh);
        for (int r = 0; r < 3; r++) {
            int cy = 24 + r * 65;
            int y0 = (cy > sy) ? cy : sy;
            int y1 = (cy + 63 < sy + sh) ? (cy + 63) : (sy + sh);
            if (y0 >= y1) continue;
            strip_fill_rect(0, y0 - sy, DISP_W, y1 - y0, sh, bg_card);
            strip_draw_str_xy(x, cy + 4 - sy, sh, val[r], col[r], sx, 8);
            if (units) strip_draw_str_xy(202, cy + 32 - sy, sh, s_home_units[r], col[r], 4, 4);
        }
        flush_strip(sy, sh);
    }
}

static __attribute__((noinline)) void render_home(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int full_chrome)
{
    t3_stack_mark_sp(T3_TASK_UI);
    u16 bg_main = rgb565(0, 0, 0);
    u16 bg_card = rgb565(10, 18, 30);

    draw_top_bar("T3", snap, ble);

    /* Session MIN / NOW / MAX values (falls back to NOW before first sample after reset) */
    int32_t vmin_uv = 0, vmax_uv = 0, imin_ua = 0, imax_ua = 0;
    int64_t pmin_uw = 0, pmax_uw = 0;
    t3_meas_minmax_display(snap, &vmin_uv, &vmax_uv, &imin_ua, &imax_ua, &pmin_uw, &pmax_uw);

    const u16 col_now[3] = {
        rgb565(255, 190, 48),  /* V amber */
        rgb565(46, 232, 255),  /* I cyan */
        rgb565(56, 240, 120),  /* P green */
    };
    const u16 col_dim[3] = {
        rgb565(0xA0, 0x7A, 0x26), /* V dimmed ~60% */
        rgb565(0x1F, 0x8F, 0xA0), /* I dimmed ~60% */
        rgb565(0x2A, 0x91, 0x50), /* P dimmed ~60% */
    };

    const uint8_t layout = s_home_layout;
    const uint8_t units  = s_units;
    if (layout == T3_HOME_BIG) {
        draw_home_big(snap, col_now);
        if (full_chrome) draw_footer("MENU", "GRAPH", "ZERO");
        return;
    }

    int lh = 24, ly_txt = 5, y_ah = 122, y_tm = 150, y_bt = 178;

    if (layout == T3_HOME_HERO) {
        /* Layout 1 (HERO): 3 x 36 px cards (V:24..59, I:63..98, P:102..137),
         * 4x4 6-char NOW on left (x=6..145) + optional 2x2 unit letter (x=147..156) + 2x2 stacked MAX/MIN on right (x=164..233) */
        char mn6[3][7], nw6[3][7], mx6[3][7];
        t3_fmt_val6((int64_t)vmin_uv,        mn6[0], sizeof(mn6[0]));
        t3_fmt_val6((int64_t)snap->vbus_uv,  nw6[0], sizeof(nw6[0]));
        t3_fmt_val6((int64_t)vmax_uv,        mx6[0], sizeof(mx6[0]));
        t3_fmt_val6((int64_t)imin_ua,        mn6[1], sizeof(mn6[1]));
        t3_fmt_val6((int64_t)snap->ibus_ua,  nw6[1], sizeof(nw6[1]));
        t3_fmt_val6((int64_t)imax_ua,        mx6[1], sizeof(mx6[1]));
        t3_fmt_val6(pmin_uw,                 mn6[2], sizeof(mn6[2]));
        t3_fmt_val6(snap->power_uw,          nw6[2], sizeof(nw6[2]));
        t3_fmt_val6(pmax_uw,                 mx6[2], sizeof(mx6[2]));

        static const uint8_t hero_cy[3] = { 24, 63, 102 };
        const int now_x = units ? 4 : 6, mm_x = units ? 166 : 164; /* make room for the letter */
        for (int sy = 22; sy < 138; sy += STRIP_H) {
            int sh = (sy + STRIP_H <= 138) ? STRIP_H : (138 - sy);
            strip_clear(bg_main, sh);
            for (int r = 0; r < 3; r++) {
                int cy = (int)hero_cy[r];
                int y0 = (cy > sy) ? cy : sy;
                int y1 = (cy + 36 < sy + sh) ? (cy + 36) : (sy + sh);
                if (y0 >= y1) continue;
                strip_fill_rect(0, y0 - sy, DISP_W, y1 - y0, sh, bg_card);
                strip_draw_str_xy(now_x, cy + 4 - sy, sh, nw6[r], col_now[r], 4, 4);
                if (units) strip_draw_str_xy(147, cy + 18 - sy, sh, s_home_units[r], col_now[r], 2, 2);
                strip_draw_str_xy(mm_x, cy + 2  - sy, sh, mx6[r], col_dim[r], 2, 2);
                strip_draw_str_xy(mm_x, cy + 20 - sy, sh, mn6[r], col_dim[r], 2, 2);
            }
            flush_strip(sy, sh);
        }
        lh = 22; ly_txt = 4; y_ah = 142; y_tm = 167; y_bt = 192;
    } else {
        /* Layout 0 (MINMAX): 3 x 28 px cards (V:24..51, I:56..83, P:88..115) across y=22..117 */
        char mn_s[3][6], nw_s[3][6], mx_s[3][6];
        t3_fmt_val5((int64_t)vmin_uv,        mn_s[0], sizeof(mn_s[0]));
        t3_fmt_val5((int64_t)snap->vbus_uv,  nw_s[0], sizeof(nw_s[0]));
        t3_fmt_val5((int64_t)vmax_uv,        mx_s[0], sizeof(mx_s[0]));
        t3_fmt_val5((int64_t)imin_ua,        mn_s[1], sizeof(mn_s[1]));
        t3_fmt_val5((int64_t)snap->ibus_ua,  nw_s[1], sizeof(nw_s[1]));
        t3_fmt_val5((int64_t)imax_ua,        mx_s[1], sizeof(mx_s[1]));
        t3_fmt_val5(pmin_uw,                 mn_s[2], sizeof(mn_s[2]));
        t3_fmt_val5(snap->power_uw,          nw_s[2], sizeof(nw_s[2]));
        t3_fmt_val5(pmax_uw,                 mx_s[2], sizeof(mx_s[2]));

        static const uint8_t card_y[3] = { 24, 56, 88 };
        const int dx = units ? 0 : 6; /* keep the columns centred without the unit letters */
        for (int sy = 22; sy < 118; sy += STRIP_H) {
            int sh = STRIP_H;
            strip_clear(bg_main, sh);
            for (int r = 0; r < 3; r++) {
                int cy = (int)card_y[r];
                int y0 = (cy > sy) ? cy : sy;
                int y1 = (cy + 28 < sy + sh) ? (cy + 28) : (sy + sh);
                if (y0 >= y1) continue;
                strip_fill_rect(0, y0 - sy, DISP_W, y1 - y0, sh, bg_card);
                int gy = cy + 3 - sy;
                strip_draw_str_xy(13 + dx,  gy, sh, mn_s[r],   col_dim[r], 2, 3);
                strip_draw_str_xy(85 + dx,  gy, sh, nw_s[r],   col_now[r], 2, 3);
                strip_draw_str_xy(157 + dx, gy, sh, mx_s[r],   col_dim[r], 2, 3);
                if (units) strip_draw_str_xy(217, gy, sh, s_home_units[r], col_now[r], 2, 3);
            }
            flush_strip(sy, sh);
        }
    }

    /* Ah (left x=6) and Wh (right to x=234), scale 2 */
    {
        char ah[12], wh[12];
        t3_fmt_ah(snap->charge_uas, ah, sizeof(ah));
        t3_fmt_wh(snap->energy_uws, wh, sizeof(wh));
        int wh_x = 234 - (int)strlen(wh) * 12;
        if (wh_x < 108) wh_x = 108;
        strip_clear(bg_card, lh);
        strip_draw_str(6, ly_txt, lh, ah, rgb565(224, 232, 240), 2);
        strip_draw_str(wh_x, ly_txt, lh, wh, rgb565(224, 232, 240), 2);
        flush_strip(y_ah, lh);
    }

    /* Session time "HhMMmSS" (left x=6) + Pressure (right to x=234, uppercase HPA), scale 2 */
    {
        char tbuf[16], bbuf[10];
        t3_fmt_home_time_baro(snap->session_time_ms, snap->baro_valid, snap->pressure_pa,
                              tbuf, sizeof(tbuf), bbuf, sizeof(bbuf));
        int bx = 234 - (int)strlen(bbuf) * 12;
        strip_clear(bg_card, lh);
        strip_draw_str(6, ly_txt, lh, tbuf, rgb565(224, 232, 240), 2);
        strip_draw_str(bx, ly_txt, lh, bbuf, rgb565(180, 210, 235), 2);
        flush_strip(y_tm, lh);
    }

    /* Bottom row: "D+2.38 D-2.35 27.4C" ("--C" on NTC fault), scale 2, 19 chars */
    {
        char line[24];
        t3_fmt_home_bottom(snap->dp_uv, snap->dm_uv, snap->temp_valid, snap->temp_deci_c,
                           line, sizeof(line));
        strip_clear(bg_card, lh);
        strip_draw_str(6, ly_txt, lh, line, rgb565(180, 198, 220), 2);
        flush_strip(y_bt, lh);
    }

    if (full_chrome) {
        draw_footer("MENU", "GRAPH", "ZERO");
    }
}

/* --- Maximized 240x160 Cascade Envelope Graph Renderer (N=240, 0 B ycol stack) --- */

static inline int is_graph_hist_page(ui_page_t p)
{
    return (p == PAGE_GRAPH_VI || p == PAGE_GRAPH_VP || p == PAGE_GRAPH_IP ||
            p == PAGE_GRAPH_USB || p == PAGE_GRAPH_VIB || p == PAGE_GRAPH_MIC) ? 1 : 0;
}

static void fmt_twin_short(uint16_t win_s, char *buf, size_t cap)
{
    if (win_s == 240U) snprintf(buf, cap, "4M");
    else               snprintf(buf, cap, "%uS", (unsigned)win_s);
}

static void fmt_cursor_age(uint32_t age_ms, char *buf, size_t cap)
{
    if (age_ms == 0U) {
        snprintf(buf, cap, "NOW");
    } else if (age_ms < 1000U) {
        snprintf(buf, cap, "-%luMS", (unsigned long)age_ms);
    } else if (age_ms < 60000U) {
        uint32_t d10 = (age_ms + 50U) / 100U;
        snprintf(buf, cap, "-%lu.%luS", (unsigned long)(d10 / 10U), (unsigned long)(d10 % 10U));
    } else {
        uint32_t s = (age_ms + 500U) / 1000U;
        snprintf(buf, cap, "-%luM%02luS", (unsigned long)(s / 60U), (unsigned long)(s % 60U));
    }
}

static uint32_t graph_cursor_age_ms(const graph_val_cache_t *cache, uint16_t cx)
{
    if (!cache || cache->u16Cols < 2U) return 0U;
    if (cx >= cache->u16Cols) cx = (uint16_t)(cache->u16Cols - 1U);
    uint32_t from_right = (uint32_t)((cache->u16Cols - 1U) - cx);
    return (from_right * cache->u32Win_ms) / (uint32_t)(cache->u16Cols - 1U);
}

static void graph_cache_prepare_and_query(t3_graph_grp_t grp, uint32_t win_ms,
                                          const uint8_t *ch_list, uint8_t num_ch)
{
    graph_val_cache_t *c = &s_ui_graph.cache;
    if (s_graph_hold && s_graph_cache_valid) {
        c->u8Held       = 1U;
        c->u16CursorCol = (s_graph_cursor_col < T3_GRAPH_COLS) ? s_graph_cursor_col : (T3_GRAPH_COLS - 1U);
        return;
    }
    c->u16Cols      = T3_GRAPH_COLS;
    c->u8Held       = 0U;
    c->u16CursorCol = s_graph_cursor_col;
    c->pu16Min      = s_ui_graph.vmin;
    c->pu16Max      = s_ui_graph.vmax;
    c->pu8ValidMask = s_ui_graph.valid;
    t3_sampler_query_graph(grp, win_ms, ch_list, num_ch, c);
    s_graph_cache_valid = 1U;
    if (s_graph_hold) {
        vGraphValCacheSetHold(c, true);
    }
}

typedef struct {
    uint8_t slot;
    int32_t lo;
    int32_t hi;
    u16     color;
} cascade_trace_t;

typedef struct {
    const char *left_hi;
    const char *left_lo;
    u16         left_col;
    const char *right_hi;
    const char *right_lo;
    u16         right_col;
} graph_axes_t;

static void draw_pill_in_strip(int x, int gy, int sy, int sh, const char *txt, u16 fg)
{
    if (!txt || !txt[0]) return;
    int py = gy - sy;
    if (py + 12 <= 0 || py >= sh) return;
    int w = (int)strlen(txt) * 8 + 4;
    strip_fill_rect(x, py, w, 12, sh, rgb565(8, 14, 24));
    strip_draw_str_med(x + 2, py + 1, sh, txt, fg);
}

typedef struct {
    int32_t val;
    int32_t lo;
    int32_t hi;
    u16     color;
} graph_hline_t;

/* Precomputed fixed-point Y-mapper (0 divisions, 0 64-bit ops inside 7-strip loop). */
typedef struct {
    int32_t  lo;
    uint32_t den;
    uint32_t mul_q16;
    uint8_t  rshift;
} fast_ymap_t;

static void fast_ymap_init(fast_ymap_t *m, int32_t lo, int32_t hi, int plot_h)
{
    m->lo = lo;
    int64_t den64 = (int64_t)hi - (int64_t)lo;
    if (den64 <= 0LL) {
        m->den     = 0U;
        m->mul_q16 = 0U;
        m->rshift  = 0U;
        return;
    }
    uint8_t sh = 0U;
    uint64_t d = (uint64_t)den64;
    while (d > 0x0000FFFFULL) {
        d >>= 1U;
        sh++;
    }
    m->den     = (uint32_t)d;
    m->rshift  = sh;
    uint32_t range = (plot_h > 4) ? (uint32_t)(plot_h - 4) : 1U;
    m->mul_q16 = (m->den > 0U) ? ((range << 16U) / m->den) : 0U;
}

static inline int fast_ymap_eval(const fast_ymap_t *m, int32_t val, int plot_top, int plot_h)
{
    if (m->den == 0U) return plot_top + plot_h / 2;
    if (val <= m->lo) return plot_top + plot_h - 2;
    uint32_t d = ((uint32_t)val - (uint32_t)m->lo) >> m->rshift;
    if (d >= m->den) return plot_top + 1;
    uint32_t off = (d * m->mul_q16) >> 16U;
    int y = (plot_top + plot_h - 2) - (int)off;
    if (y < plot_top + 1)          y = plot_top + 1;
    if (y > plot_top + plot_h - 2) y = plot_top + plot_h - 2;
    return y;
}

/* Full-width N=240 envelope renderer with 0 B per-column stack arrays & 0 inner divisions. */
static __attribute__((noinline)) void draw_graph_cascade_ex(
    const graph_val_cache_t *cache,
    const cascade_trace_t *traces, int n_traces,
    const graph_axes_t *axes,
    const graph_hline_t *hlines, int n_hlines,
    uint16_t win_s, int cursor_col)
{
    t3_stack_mark_sp(T3_TASK_UI);
    const int PLOT_TOP = 22;
    const int PLOT_H   = 160;
    const int PLOT_BOT = PLOT_TOP + PLOT_H - 1;
    const u16 BG       = rgb565(4, 8, 14);
    const u16 GRID     = rgb565(22, 34, 50);
    const u16 BORDER   = rgb565(46, 68, 96);
    const u16 CUR_COL  = rgb565(255, 220, 120);
    const u16 DOT_WHT  = rgb565(255, 255, 255);

    /* Round grid divisions: 4 divs (60 px) for 1s/240s; 6 divs (40 px) for 6/12/30/60s */
    const int grid_dx = (win_s == 1U || win_s == 240U) ? 60 : 40;

    int hl_y[4];
    int nhl = (n_hlines > 4) ? 4 : n_hlines;
    for (int hi = 0; hi < nhl; hi++) {
        hl_y[hi] = (int)i16GraphMapY(hlines[hi].val, hlines[hi].lo, hlines[hi].hi,
                                     (int16_t)PLOT_TOP, (int16_t)PLOT_H);
    }

    int ntr = (n_traces > 3) ? 3 : n_traces;
    fast_ymap_t ymap[3];
    for (int ti = 0; ti < ntr; ti++) {
        fast_ymap_init(&ymap[ti], traces[ti].lo, traces[ti].hi, PLOT_H);
    }

    /* Hoist column [y0..y1] precompute ONCE out of the 7-strip loop (1,440 B stack; UI stays >30% free). */
    uint8_t y0_col[3][DISP_W];
    uint8_t y1_col[3][DISP_W];
    memset(y0_col, graphYCOL_INVALID, sizeof(y0_col));
    if (cache) {
        for (int ti = 0; ti < ntr; ti++) {
            const cascade_trace_t *tr = &traces[ti];
            const fast_ymap_t     *ym = &ymap[ti];
            uint8_t *p0 = y0_col[ti];
            uint8_t *p1 = y1_col[ti];
            int prev_valid = 0;
            int prev_y0 = 0, prev_y1 = 0;
            for (int x = 0; x < DISP_W; x++) {
                int32_t mn = 0, mx = 0;
                if (!bGraphValCacheGetCol(cache, (uint16_t)x, tr->slot, &mn, &mx)) {
                    prev_valid = 0;
                    continue;
                }
                int orig_y0 = fast_ymap_eval(ym, mx, PLOT_TOP, PLOT_H);
                int orig_y1 = (mn == mx) ? orig_y0 : fast_ymap_eval(ym, mn, PLOT_TOP, PLOT_H);
                if (orig_y0 > orig_y1) {
                    int tmp = orig_y0; orig_y0 = orig_y1; orig_y1 = tmp;
                }
                int y0 = orig_y0;
                int y1 = orig_y1;
                if (prev_valid) {
                    if (prev_y1 < y0) y0 = prev_y1;
                    if (prev_y0 > y1) y1 = prev_y0;
                }
                prev_y0    = orig_y0;
                prev_y1    = orig_y1;
                prev_valid = 1;
                p0[x] = (uint8_t)y0;
                p1[x] = (uint8_t)y1;
            }
        }
    }

    int cur_y[3] = { -1, -1, -1 };
    if (cursor_col >= 0 && cursor_col < DISP_W && cache) {
        for (int ti = 0; ti < ntr; ti++) {
            if (y0_col[ti][cursor_col] != graphYCOL_INVALID) {
                cur_y[ti] = ((int)y0_col[ti][cursor_col] + (int)y1_col[ti][cursor_col]) / 2;
            }
        }
    }

    for (int sy = PLOT_TOP; sy < PLOT_TOP + PLOT_H; sy += STRIP_H) {
        int sh = STRIP_H;
        if (sy + sh > PLOT_TOP + PLOT_H) sh = (PLOT_TOP + PLOT_H) - sy;
        strip_clear(BG, sh);

        /* Top/bottom border + dotted round-division oscilloscope grid */
        for (int ly = 0; ly < sh; ly++) {
            int gy = sy + ly;
            if (gy == PLOT_TOP || gy == PLOT_BOT) {
                for (int x = 0; x < DISP_W; x++) strip_px(x, ly, sh, BORDER);
                continue;
            }
            int rel_y = gy - PLOT_TOP;
            if (rel_y == 40 || rel_y == 80 || rel_y == 120) {
                for (int x = 0; x < DISP_W; x += 4) {
                    strip_px(x, ly, sh, GRID);
                }
            }
            if ((rel_y & 3) == 0) {
                for (int x = grid_dx; x < DISP_W; x += grid_dx) {
                    strip_px(x, ly, sh, GRID);
                }
            }
        }

        /* Optional dashed horizontal threshold lines */
        for (int hi = 0; hi < nhl; hi++) {
            int hy = hl_y[hi];
            if (hy >= sy && hy < sy + sh) {
                int ly = hy - sy;
                for (int x = 0; x < DISP_W; x++) {
                    if ((x & 7) < 5) {
                        strip_px(x, ly, sh, hlines[hi].color);
                    }
                }
            }
        }

        /* HOLD vertical cursor guide line behind traces */
        if (cursor_col >= 0 && cursor_col < DISP_W) {
            for (int ly = 0; ly < sh; ly++) {
                int gy = sy + ly;
                if (gy > PLOT_TOP && gy < PLOT_BOT && ((gy & 3) < 2)) {
                    strip_px(cursor_col, ly, sh, CUR_COL);
                }
            }
        }

        /* Plot each trace from precomputed y0_col/y1_col (0 divisions, 0 cross-TU calls) */
        if (cache) {
            for (int ti = 0; ti < ntr; ti++) {
                const uint8_t *p0 = y0_col[ti];
                const uint8_t *p1 = y1_col[ti];
                u16 col = traces[ti].color;
                for (int x = 0; x < DISP_W; x++) {
                    uint8_t r0 = p0[x];
                    if (r0 == graphYCOL_INVALID) continue;
                    int y0 = (int)r0;
                    int y1 = (int)p1[x];
                    int flat = (y0 == y1) ? 1 : 0;
                    if (flat && y1 + 1 < PLOT_BOT) y1++;
                    if (y1 < sy || y0 >= sy + sh) continue;

                    if (ntr >= 2 && flat) {
                        uint8_t col_ys[3] = {
                            y0_col[0][x],
                            (ntr > 1) ? y0_col[1][x] : graphYCOL_INVALID,
                            (ntr > 2) ? y0_col[2][x] : graphYCOL_INVALID,
                        };
                        if (!bGraphDashVisible(col_ys, (uint8_t)ntr, (uint8_t)ti, (int16_t)x)) {
                            continue;
                        }
                    }

                    int c0 = (y0 < sy) ? sy : y0;
                    int c1 = (y1 >= sy + sh) ? (sy + sh - 1) : y1;
                    for (int py = c0; py <= c1; py++) {
                        strip_px(x, py - sy, sh, col);
                    }
                }
            }
        }

        /* HOLD 3x3 cursor intersection markers */
        if (cursor_col >= 0 && cursor_col < DISP_W) {
            for (int ti = 0; ti < ntr; ti++) {
                int cy = cur_y[ti];
                if (cy < 0) continue;
                for (int dy = -2; dy <= 2; dy++) {
                    int py = cy + dy;
                    if (py < sy || py >= sy + sh || py <= PLOT_TOP || py >= PLOT_BOT) continue;
                    for (int dx = -2; dx <= 2; dx++) {
                        int px = cursor_col + dx;
                        if (px < 0 || px >= DISP_W) continue;
                        u16 mc = (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) ? DOT_WHT : traces[ti].color;
                        strip_px(px, py - sy, sh, mc);
                    }
                }
            }
        }

        /* Embedded colour-coded Left / Right Y-axis range pills */
        if (axes) {
            if (axes->left_hi) {
                draw_pill_in_strip(2, PLOT_TOP + 2, sy, sh, axes->left_hi, axes->left_col);
            }
            if (axes->left_lo) {
                draw_pill_in_strip(2, PLOT_BOT - 13, sy, sh, axes->left_lo, axes->left_col);
            }
            if (axes->right_hi) {
                int w = (int)strlen(axes->right_hi) * 8 + 4;
                draw_pill_in_strip(DISP_W - 2 - w, PLOT_TOP + 2, sy, sh, axes->right_hi, axes->right_col);
            }
            if (axes->right_lo) {
                int w = (int)strlen(axes->right_lo) * 8 + 4;
                draw_pill_in_strip(DISP_W - 2 - w, PLOT_BOT - 13, sy, sh, axes->right_lo, axes->right_col);
            }
        }

        flush_strip(sy, sh);
    }
}

/* Lightweight single-trace ripple canvas (0 B ycol stack). */
static __attribute__((noinline)) void draw_ripple_canvas(
    const uint16_t *wave, uint16_t count, int32_t lo, int32_t hi,
    u16 color, const graph_axes_t *axes)
{
    t3_stack_mark_sp(T3_TASK_UI);
    const int PLOT_TOP = 22;
    const int PLOT_H   = 160;
    const int PLOT_BOT = PLOT_TOP + PLOT_H - 1;
    const u16 BG       = rgb565(4, 8, 14);
    const u16 GRID     = rgb565(22, 34, 50);
    const u16 BORDER   = rgb565(46, 68, 96);

    for (int sy = PLOT_TOP; sy < PLOT_TOP + PLOT_H; sy += STRIP_H) {
        int sh = STRIP_H;
        if (sy + sh > PLOT_TOP + PLOT_H) sh = (PLOT_TOP + PLOT_H) - sy;
        strip_clear(BG, sh);

        for (int ly = 0; ly < sh; ly++) {
            int gy = sy + ly;
            if (gy == PLOT_TOP || gy == PLOT_BOT) {
                for (int x = 0; x < DISP_W; x++) strip_px(x, ly, sh, BORDER);
                continue;
            }
            int rel_y = gy - PLOT_TOP;
            if (rel_y == 40 || rel_y == 80 || rel_y == 120) {
                for (int x = 0; x < DISP_W; x += 4) strip_px(x, ly, sh, GRID);
            }
            if ((rel_y & 3) == 0) {
                for (int x = 40; x < DISP_W; x += 40) strip_px(x, ly, sh, GRID);
            }
        }

        if (wave && count >= 2U) {
            int prev_y = -1;
            for (int x = 0; x < DISP_W; x++) {
                uint16_t idx = (uint16_t)(((uint32_t)x * (uint32_t)(count - 1U)) / (uint32_t)(DISP_W - 1));
                int y = (int)i16GraphMapY((int32_t)wave[idx], lo, hi,
                                          (int16_t)PLOT_TOP, (int16_t)PLOT_H);
                int y0 = (prev_y < 0) ? y : ((prev_y < y) ? prev_y : y);
                int y1 = (prev_y < 0) ? y : ((prev_y > y) ? prev_y : y);
                prev_y = y;
                if (y1 == y0 && y1 + 1 < PLOT_BOT) y1++;
                if (y1 < sy || y0 >= sy + sh) continue;
                int c0 = (y0 < sy) ? sy : y0;
                int c1 = (y1 >= sy + sh) ? (sy + sh - 1) : y1;
                for (int py = c0; py <= c1; py++) {
                    strip_px(x, py - sy, sh, color);
                }
            }
        }

        if (axes) {
            if (axes->left_hi) draw_pill_in_strip(2, PLOT_TOP + 2, sy, sh, axes->left_hi, axes->left_col);
            if (axes->left_lo) draw_pill_in_strip(2, PLOT_BOT - 13, sy, sh, axes->left_lo, axes->left_col);
        }

        flush_strip(sy, sh);
    }
}

static inline void fmt_milli2(char *dst, size_t cap, int32_t m) { t3_fmt_milli2(dst, cap, m); }
static inline void fmt_deci1(char *dst, size_t cap, int32_t d)  { t3_fmt_deci1(dst, cap, d); }

/* 36 px (2 x 18 px) centered statistics panel with widened 22 px Left '<' and Right '>' buttons.
 * In LIVE mode: '<'/'>' step time window, center tap enters HOLD.
 * In HOLD mode: amber '<'/'>' step cursor +/-4 cols, center tap resumes LIVE. */
static void draw_stat_twin_strip(int y, int h, int is_top_row, const char *txt, u16 fg,
                                 int has_swatch, u16 swatch_col)
{
    uint8_t held = s_graph_hold ? 1U : 0U;
    u16 bg_stat = held ? rgb565(22, 18, 10) : rgb565(10, 16, 26);
    u16 bg_btn  = held ? rgb565(36, 28, 12) : rgb565(18, 30, 48);
    u16 div_col = held ? rgb565(120, 90, 28) : rgb565(42, 64, 92);
    u16 chev_c  = held ? rgb565(255, 190, 48) : rgb565(160, 215, 255);

    strip_clear(bg_stat, h);
    strip_fill_rect(0, 0, 22, h, h, bg_btn);
    strip_fill_rect(22, 0, 1, h, h, div_col);
    strip_fill_rect(217, 0, 1, h, h, div_col);
    strip_fill_rect(218, 0, 22, h, h, bg_btn);
    if (is_top_row) {
        strip_draw_str(6, 11, h, "<", chev_c, 2);
        strip_draw_str(224, 11, h, ">", chev_c, 2);
    } else {
        strip_draw_str(6, -7, h, "<", chev_c, 2);
        strip_draw_str(224, -7, h, ">", chev_c, 2);
    }

    int extra = has_swatch ? 5 : 0;
    int total_w = extra + (int)strlen(txt) * 8;
    int x0 = 23 + (194 - total_w) / 2;
    if (x0 < 24) x0 = 24;
    if (has_swatch) {
        strip_fill_rect(x0, (h - 9) / 2, 3, 9, h, swatch_col);
        x0 += 5;
    }
    strip_draw_str_med(x0, (h - 10) / 2, h, txt, fg);
    flush_strip(y, h);
}

static void draw_stat_row2(int y, int h, int is_top_row, const char *lbl, u16 col,
                           const char *cur, const char *mn, const char *av, const char *mx)
{
    char line[40];
    snprintf(line, sizeof(line), "%s:%s %s/%s/%s", lbl, cur, mn, av, mx);
    draw_stat_twin_strip(y, h, is_top_row, line, col, 1, col);
}

static void draw_graph_top_bar(const char *title, const char *live_badge,
                               uint16_t win_s, const t3_meas_snapshot_t *snap,
                               const t3_ble_link_info_t *ble)
{
    if (s_graph_hold) {
        char wbuf[8], hbadge[10];
        fmt_twin_short(win_s, wbuf, sizeof(wbuf));
        snprintf(hbadge, sizeof(hbadge), "H:%s", wbuf);
        draw_top_bar_col(title, hbadge, rgb565(12, 18, 28), rgb565(255, 190, 48), snap, ble);
    } else {
        draw_top_bar_ext(title, live_badge, snap, ble);
    }
}

/* Shared 2-trace Power Graph renderer: mode 0=V+I, 1=V+P, 2=I+P */
static __attribute__((noinline)) void render_graph_pair(
    int mode, const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    uint16_t win_s = s_twin_opts[s_twin_idx % T3_TWIN_COUNT];
    uint8_t ch_list[2];
    if (mode == 0)      { ch_list[0] = 0U; ch_list[1] = 1U; }
    else if (mode == 1) { ch_list[0] = 0U; ch_list[1] = 2U; }
    else                { ch_list[0] = 1U; ch_list[1] = 2U; }

    graph_cache_prepare_and_query(T3_GRAPH_GRP_PWR, (uint32_t)win_s * 1000U, ch_list, 2U);
    const graph_val_cache_t *c = &s_ui_graph.cache;
    uint16_t eff_win_s = (c->u32Win_ms >= 1000U) ? (uint16_t)(c->u32Win_ms / 1000U) : win_s;

    u16 c_v = rgb565(255, 190, 48);  /* Amber */
    u16 c_i = rgb565(46, 232, 255);  /* Cyan */
    u16 c_p = rgb565(56, 240, 120);  /* Emerald */

    const char *title = (mode == 0) ? "V+I" : ((mode == 1) ? "V+P" : "I+P");
    char badge[8];
    fmt_twin_short(eff_win_s, badge, sizeof(badge));
    draw_graph_top_bar(title, badge, eff_win_s, snap, ble);

    int32_t cur1, cur2;
    u16 col1, col2;
    const char *lbl1, *lbl2, *u1, *u2;
    if (mode == 0) {
        cur1 = snap->vbus_uv / 1000; col1 = c_v; lbl1 = "V"; u1 = "V";
        cur2 = snap->ibus_ua / 1000; col2 = c_i; lbl2 = "I"; u2 = "A";
    } else if (mode == 1) {
        cur1 = snap->vbus_uv / 1000; col1 = c_v; lbl1 = "V"; u1 = "V";
        cur2 = (int32_t)(snap->power_uw / 1000LL); col2 = c_p; lbl2 = "P"; u2 = "W";
    } else {
        cur1 = snap->ibus_ua / 1000; col1 = c_i; lbl1 = "I"; u1 = "A";
        cur2 = (int32_t)(snap->power_uw / 1000LL); col2 = c_p; lbl2 = "P"; u2 = "W";
    }

    int32_t lo1 = 0, hi1 = 100, lo2 = 0, hi2 = 100;
    if (c->u8WinValidMask & 0x01U) {
        vGraphComputeRange(graphSCALE_PAD_AUTO, c->ai32WinMin[0], c->ai32WinMax[0], 10, &lo1, &hi1);
    }
    if (c->u8WinValidMask & 0x02U) {
        vGraphComputeRange(graphSCALE_PAD_AUTO, c->ai32WinMin[1], c->ai32WinMax[1], 10, &lo2, &hi2);
    }

    char cur[10], mn[10], av[10], mx[10];
    char lhi[12], llo[12], rhi[12], rlo[12];
    fmt_milli2(mx, sizeof(mx), (c->u8WinValidMask & 0x01U) ? c->ai32WinMax[0] : 0);
    snprintf(lhi, sizeof(lhi), "%s%s", mx, u1);
    fmt_milli2(mn, sizeof(mn), (c->u8WinValidMask & 0x01U) ? c->ai32WinMin[0] : 0);
    snprintf(llo, sizeof(llo), "%s%s", mn, u1);
    fmt_milli2(mx, sizeof(mx), (c->u8WinValidMask & 0x02U) ? c->ai32WinMax[1] : 0);
    snprintf(rhi, sizeof(rhi), "%s%s", mx, u2);
    fmt_milli2(mn, sizeof(mn), (c->u8WinValidMask & 0x02U) ? c->ai32WinMin[1] : 0);
    snprintf(rlo, sizeof(rlo), "%s%s", mn, u2);

    cascade_trace_t tr[2] = {
        { 0U, lo1, hi1, col1 },
        { 1U, lo2, hi2, col2 },
    };
    graph_axes_t axes = { lhi, llo, col1, rhi, rlo, col2 };
    int cur_col = s_graph_hold ? (int)c->u16CursorCol : -1;
    draw_graph_cascade_ex(c, tr, 2, &axes, NULL, 0, eff_win_s, cur_col);

    if (s_graph_hold) {
        char age_s[12], line[36];
        fmt_cursor_age(graph_cursor_age_ms(c, c->u16CursorCol), age_s, sizeof(age_s));
        int32_t cmin = 0, cmax = 0;
        if (bGraphValCacheGetCol(c, c->u16CursorCol, 0U, &cmin, &cmax)) {
            fmt_milli2(mn, sizeof(mn), cmin);
            fmt_milli2(mx, sizeof(mx), cmax);
            if (cmin == cmax) snprintf(line, sizeof(line), "%s:%s%s %s", lbl1, mn, u1, age_s);
            else              snprintf(line, sizeof(line), "%s:%s..%s %s", lbl1, mn, mx, age_s);
        } else {
            snprintf(line, sizeof(line), "%s:-- %s", lbl1, age_s);
        }
        draw_stat_twin_strip(182, 18, 1, line, col1, 1, col1);

        if (bGraphValCacheGetCol(c, c->u16CursorCol, 1U, &cmin, &cmax)) {
            fmt_milli2(mn, sizeof(mn), cmin);
            fmt_milli2(mx, sizeof(mx), cmax);
            if (cmin == cmax) snprintf(line, sizeof(line), "%s:%s%s TAP:LIVE", lbl2, mn, u2);
            else              snprintf(line, sizeof(line), "%s:%s..%s%s", lbl2, mn, mx, u2);
        } else {
            snprintf(line, sizeof(line), "%s:-- TAP:LIVE", lbl2);
        }
        draw_stat_twin_strip(200, 18, 0, line, col2, 1, col2);
    } else {
        fmt_milli2(cur, sizeof(cur), cur1);
        fmt_milli2(mn,  sizeof(mn),  (c->u8WinValidMask & 0x01U) ? c->ai32WinMin[0] : 0);
        fmt_milli2(av,  sizeof(av),  (c->u8WinValidMask & 0x01U) ? c->ai32WinAvg[0] : 0);
        fmt_milli2(mx,  sizeof(mx),  (c->u8WinValidMask & 0x01U) ? c->ai32WinMax[0] : 0);
        draw_stat_row2(182, 18, 1, lbl1, col1, cur, mn, av, mx);

        fmt_milli2(cur, sizeof(cur), cur2);
        fmt_milli2(mn,  sizeof(mn),  (c->u8WinValidMask & 0x02U) ? c->ai32WinMin[1] : 0);
        fmt_milli2(av,  sizeof(av),  (c->u8WinValidMask & 0x02U) ? c->ai32WinAvg[1] : 0);
        fmt_milli2(mx,  sizeof(mx),  (c->u8WinValidMask & 0x02U) ? c->ai32WinMax[1] : 0);
        draw_stat_row2(200, 18, 0, lbl2, col2, cur, mn, av, mx);
    }

    draw_footer("MENU", "PREV", "NEXT");
}

/* --- Page: GRAPH_USB (D+ / D- shared Left V axis + NTC Right C axis) --- */

static __attribute__((noinline)) void render_graph_usb(
    const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    uint16_t win_s = s_twin_opts[s_twin_idx % T3_TWIN_COUNT];
    static const uint8_t ch_list[3] = { 0U, 1U, 2U };
    graph_cache_prepare_and_query(T3_GRAPH_GRP_USB, (uint32_t)win_s * 1000U, ch_list, 3U);
    const graph_val_cache_t *c = &s_ui_graph.cache;
    uint16_t eff_win_s = (c->u32Win_ms >= 1000U) ? (uint16_t)(c->u32Win_ms / 1000U) : win_s;

    char badge[8];
    fmt_twin_short(eff_win_s, badge, sizeof(badge));
    draw_graph_top_bar("USB", badge, eff_win_s, snap, ble);

    u16 c_dp = rgb565(255, 224, 64);  /* Yellow */
    u16 c_dm = rgb565(255, 96, 230);  /* Magenta */
    u16 c_tp = rgb565(255, 128, 56);  /* Coral */

    int dp_ok = (c->u8WinValidMask & 0x01U) ? 1 : 0;
    int dm_ok = (c->u8WinValidMask & 0x02U) ? 1 : 0;
    int tp_ok = (c->u8WinValidMask & 0x04U) ? 1 : 0;

    int32_t d_min = 0, d_max = 0;
    if (dp_ok && dm_ok) {
        d_min = (c->ai32WinMin[0] < c->ai32WinMin[1]) ? c->ai32WinMin[0] : c->ai32WinMin[1];
        d_max = (c->ai32WinMax[0] > c->ai32WinMax[1]) ? c->ai32WinMax[0] : c->ai32WinMax[1];
    } else if (dp_ok) {
        d_min = c->ai32WinMin[0]; d_max = c->ai32WinMax[0];
    } else if (dm_ok) {
        d_min = c->ai32WinMin[1]; d_max = c->ai32WinMax[1];
    }
    int32_t d_lo = 0, d_hi = 100, t_lo = 0, t_hi = 100;
    vGraphComputeRange(graphSCALE_PAD_AUTO, d_min, d_max, 10, &d_lo, &d_hi);
    if (tp_ok) {
        vGraphComputeRange(graphSCALE_PAD_AUTO, c->ai32WinMin[2], c->ai32WinMax[2], 10, &t_lo, &t_hi);
    }

    char lhi[12], llo[12], rhi[12], rlo[12], tmp[10];
    fmt_milli2(tmp, sizeof(tmp), d_max); snprintf(lhi, sizeof(lhi), "%sV", tmp);
    fmt_milli2(tmp, sizeof(tmp), d_min); snprintf(llo, sizeof(llo), "%sV", tmp);
    if (tp_ok) {
        fmt_deci1(tmp, sizeof(tmp), c->ai32WinMax[2]); snprintf(rhi, sizeof(rhi), "%sC", tmp);
        fmt_deci1(tmp, sizeof(tmp), c->ai32WinMin[2]); snprintf(rlo, sizeof(rlo), "%sC", tmp);
    } else {
        snprintf(rhi, sizeof(rhi), "--C");
        snprintf(rlo, sizeof(rlo), "--C");
    }

    cascade_trace_t tr[3] = {
        { 0U, d_lo, d_hi, c_dp },
        { 1U, d_lo, d_hi, c_dm },
        { 2U, t_lo, t_hi, c_tp },
    };
    graph_axes_t axes = { lhi, llo, c_dp, rhi, rlo, c_tp };
    int cur_col = s_graph_hold ? (int)c->u16CursorCol : -1;
    draw_graph_cascade_ex(c, tr, tp_ok ? 3 : 2, &axes, NULL, 0, eff_win_s, cur_col);

    char cur[10], mn[10], av[10], mx[10], line[40];
    if (s_graph_hold) {
        char age_s[12];
        fmt_cursor_age(graph_cursor_age_ms(c, c->u16CursorCol), age_s, sizeof(age_s));
        int32_t dp0 = 0, dp1 = 0, dm0 = 0, dm1 = 0, t0 = 0, t1 = 0;
        if (bGraphValCacheGetCol(c, c->u16CursorCol, 0U, &dp0, &dp1)) {
            fmt_milli2(cur, sizeof(cur), (dp0 + dp1) / 2);
        } else {
            snprintf(cur, sizeof(cur), "--");
        }
        if (bGraphValCacheGetCol(c, c->u16CursorCol, 1U, &dm0, &dm1)) {
            fmt_milli2(mn, sizeof(mn), (dm0 + dm1) / 2);
        } else {
            snprintf(mn, sizeof(mn), "--");
        }
        snprintf(line, sizeof(line), "+:%s -:%s %s", cur, mn, age_s);
        draw_stat_twin_strip(182, 18, 1, line, c_dp, 0, 0);

        if (bGraphValCacheGetCol(c, c->u16CursorCol, 2U, &t0, &t1)) {
            fmt_deci1(av, sizeof(av), (t0 + t1) / 2);
            snprintf(line, sizeof(line), "C:%sC TAP:LIVE", av);
        } else {
            snprintf(line, sizeof(line), "C:-- TAP:LIVE");
        }
        draw_stat_twin_strip(200, 18, 0, line, c_tp, 1, c_tp);
    } else {
        fmt_milli2(cur, sizeof(cur), snap->dp_uv / 1000);
        fmt_milli2(mn,  sizeof(mn),  snap->dm_uv / 1000);
        fmt_milli2(av,  sizeof(av),  d_min);
        fmt_milli2(mx,  sizeof(mx),  d_max);
        snprintf(line, sizeof(line), "+:%s -:%s %s/%s", cur, mn, av, mx);
        draw_stat_twin_strip(182, 18, 1, line, c_dp, 0, 0);

        if (snap->temp_valid) fmt_deci1(cur, sizeof(cur), snap->temp_deci_c);
        else                  snprintf(cur, sizeof(cur), "--");
        if (tp_ok) {
            fmt_deci1(mn, sizeof(mn), c->ai32WinMin[2]);
            fmt_deci1(av, sizeof(av), c->ai32WinAvg[2]);
            fmt_deci1(mx, sizeof(mx), c->ai32WinMax[2]);
        } else {
            snprintf(mn, sizeof(mn), "--");
            snprintf(av, sizeof(av), "--");
            snprintf(mx, sizeof(mx), "--");
        }
        draw_stat_row2(200, 18, 0, "C", c_tp, cur, mn, av, mx);
    }

    draw_footer("MENU", "PREV", "NEXT");
}

/* --- Page: GRAPH_RIPP (256-pt Ripple Scope) --- */

static __attribute__((noinline)) void render_graph_ripp(
    const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    t3_sampler_trigger_ripple();
    uint32_t vpp_uv = 0, freq_hz = 0;
    int ok = (t3_sampler_get_ripple_wave(s_ui_ripple, &vpp_uv, &freq_hz) == 0);

    draw_top_bar("RIPP", snap, ble);

    u16 c_r = rgb565(64, 255, 144);
    int32_t rmin = 0, rmax = 0, ravg = 0;
    if (ok) {
        rmin = rmax = (int32_t)s_ui_ripple[0];
        int64_t sum = 0;
        for (int i = 0; i < 256; i++) {
            int32_t v = (int32_t)s_ui_ripple[i];
            if (v < rmin) rmin = v;
            if (v > rmax) rmax = v;
            sum += v;
        }
        ravg = (int32_t)(sum / 256LL);
    }
    int32_t lo = 0, hi = 10;
    vGraphComputeRange(graphSCALE_PAD_AUTO, rmin, rmax, 4, &lo, &hi);

    char lhi[12], llo[12];
    snprintf(lhi, sizeof(lhi), "%ldmV", (long)rmax);
    snprintf(llo, sizeof(llo), "%ldmV", (long)rmin);

    graph_axes_t axes = { lhi, llo, c_r, NULL, NULL, 0 };
    draw_ripple_canvas(s_ui_ripple, ok ? 256U : 0U, lo, hi, c_r, &axes);

    char line[44];
    strip_clear(rgb565(10, 16, 26), 18);
    snprintf(line, sizeof(line), "VPP:%lumV  F:%luHz",
             (unsigned long)(vpp_uv / 1000U), (unsigned long)freq_hz);
    int rx0 = (DISP_W - (int)strlen(line) * 8) / 2;
    if (rx0 < 4) rx0 = 4;
    strip_draw_str_med(rx0, 4, 18, line, c_r);
    flush_strip(182, 18);

    strip_clear(rgb565(10, 16, 26), 18);
    snprintf(line, sizeof(line), "MIN:%ld AVG:%ld MAX:%ldmV",
             (long)rmin, (long)ravg, (long)rmax);
    rx0 = (DISP_W - (int)strlen(line) * 8) / 2;
    if (rx0 < 4) rx0 = 4;
    strip_draw_str_med(rx0, 4, 18, line, rgb565(190, 215, 235));
    flush_strip(200, 18);

    draw_footer("MENU", "PREV", "NEXT");
}

/* --- Page: GRAPH_VIB (400 Hz SC7A20 RMS & Peak + Threshold Line) --- */

static __attribute__((noinline)) void render_graph_vib(
    const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    uint16_t win_s = s_twin_opts[s_twin_idx % T3_TWIN_COUNT];
    t3_vib_state_t vib;
    t3_sampler_vib_get_info(&vib, NULL);
    static const uint8_t ch_list[2] = { 0U, 1U }; /* 0=RMS, 1=Peak */
    graph_cache_prepare_and_query(T3_GRAPH_GRP_VIB, (uint32_t)win_s * 1000U, ch_list, 2U);
    const graph_val_cache_t *c = &s_ui_graph.cache;
    uint16_t eff_win_s = (c->u32Win_ms >= 1000U) ? (uint16_t)(c->u32Win_ms / 1000U) : win_s;

    uint8_t rg = vib.range_g ? vib.range_g : 2U;
    char wbuf[8], badge[10];
    fmt_twin_short(eff_win_s, wbuf, sizeof(wbuf));
    snprintf(badge, sizeof(badge), "%uG%s", (unsigned)rg, wbuf);
    draw_graph_top_bar("VIB", badge, eff_win_s, snap, ble);

    /* Y-axis scales with active range_g, zoomed cleanly to >= 2*THR and >= max_peak */
    int32_t fs_mg = (int32_t)rg * 1000;
    int32_t y_hi  = (int32_t)vib.threshold_mg * 2;
    if ((c->u8WinValidMask & 0x02U) && (c->ai32WinMax[1] + 20 > y_hi)) {
        y_hi = c->ai32WinMax[1] + 20;
    }
    if (y_hi < 100) y_hi = 100;
    if (y_hi > fs_mg) y_hi = fs_mg;

    u16 c_rms = rgb565(255, 190, 48);  /* Amber */
    u16 c_pk  = rgb565(46, 232, 255);  /* Cyan */
    u16 c_thr = rgb565(255, 72, 72);   /* Red threshold line */

    char lhi[12], llo[12], rhi[12], rlo[12];
    snprintf(lhi, sizeof(lhi), "%ldMG", (long)y_hi);
    snprintf(llo, sizeof(llo), "0MG");
    snprintf(rhi, sizeof(rhi), "+/-%uG", (unsigned)rg);
    snprintf(rlo, sizeof(rlo), ">%uMG", (unsigned)vib.threshold_mg);

    cascade_trace_t tr[2] = {
        { 1U, 0, y_hi, c_pk  }, /* Peak drawn behind RMS */
        { 0U, 0, y_hi, c_rms },
    };
    graph_axes_t axes = { lhi, llo, c_rms, rhi, rlo, c_thr };
    graph_hline_t hl[1] = {
        { (int32_t)vib.threshold_mg, 0, y_hi, c_thr },
    };
    int cur_col = s_graph_hold ? (int)c->u16CursorCol : -1;
    draw_graph_cascade_ex(c, tr, 2, &axes, hl, 1, eff_win_s, cur_col);

    char line[44];
    if (s_graph_hold) {
        char age_s[12];
        fmt_cursor_age(graph_cursor_age_ms(c, c->u16CursorCol), age_s, sizeof(age_s));
        int32_t r0 = 0, r1 = 0, p0 = 0, p1 = 0;
        int rok = bGraphValCacheGetCol(c, c->u16CursorCol, 0U, &r0, &r1) ? 1 : 0;
        int pok = bGraphValCacheGetCol(c, c->u16CursorCol, 1U, &p0, &p1) ? 1 : 0;
        if (rok && pok) {
            snprintf(line, sizeof(line), "R:%ld P:%ld %s", (long)r1, (long)p1, age_s);
        } else {
            snprintf(line, sizeof(line), "VIB:-- %s", age_s);
        }
        draw_stat_twin_strip(182, 18, 1, line, c_rms, 0, 0);
        snprintf(line, sizeof(line), "THR:>%uMG TAP:LIVE", (unsigned)vib.threshold_mg);
        draw_stat_twin_strip(200, 18, 0, line, c_pk, 0, 0);
    } else if (!vib.enabled) {
        draw_stat_twin_strip(182, 18, 1, "VIB OFF - TAP CFG", rgb565(180, 195, 215), 0, 0);
        snprintf(line, sizeof(line), "SCALE:+/-%uG THR:>%uMG", (unsigned)rg, (unsigned)vib.threshold_mg);
        draw_stat_twin_strip(200, 18, 0, line, c_rms, 0, 0);
    } else {
        snprintf(line, sizeof(line), "RMS:%u PK:%u %s",
                 (unsigned)vib.last_rms_mg, (unsigned)vib.last_peak_mg,
                 vib.active ? "ALERT!" : "IDLE");
        draw_stat_twin_strip(182, 18, 1, line, vib.active ? c_thr : c_rms, 0, 0);
        snprintf(line, sizeof(line), "SCALE:+/-%uG THR:>%uMG",
                 (unsigned)rg, (unsigned)vib.threshold_mg);
        draw_stat_twin_strip(200, 18, 0, line, c_pk, 0, 0);
    }

    draw_footer("MENU", "CFG", "NEXT");
}

/* --- Page: ATT (v0.5.1 2D Spirit-Level & 3D Wireframe Attitude) --- */

static void fmt_att_deg(int16_t d10, uint8_t valid, uint8_t signed_val, char *out, size_t cap)
{
    if (!valid || d10 == T3_ATT_ROLL_MASKED) {
        snprintf(out, cap, "--.-" T3_DEG_CH);
        return;
    }
    int32_t v = (int32_t)d10;
    char sgn = (v < 0) ? '-' : '+';
    if (v < 0) v = -v;
    if (v >= 1000) {
        /* >= 100 deg: drop tenths so 2x right-column text stays <= 5 chars (60 px) */
        int32_t deg = (v + 5) / 10;
        if (signed_val) snprintf(out, cap, "%c%03d" T3_DEG_CH, sgn, (int)deg);
        else            snprintf(out, cap, " %03d" T3_DEG_CH, (int)deg);
    } else {
        if (signed_val) snprintf(out, cap, "%c%02d.%d" T3_DEG_CH, sgn, (int)(v / 10), (int)(v % 10));
        else            snprintf(out, cap, " %02d.%d" T3_DEG_CH, (int)(v / 10), (int)(v % 10));
    }
}

static void draw_corners_in_strip(t3_strip_t *st, int x0, int y0, int x1, int y1, u16 col)
{
    const int xs[2] = { x0, x1 };
    const int ys[2] = { y0, y1 };
    for (int j = 0; j < 2; j++) {
        int dy = j ? -8 : 8;
        for (int i = 0; i < 2; i++) {
            int dx = i ? -8 : 8;
            t3_strip_line(st, xs[i], ys[j], xs[i] + dx, ys[j], col, 0);
            t3_strip_line(st, xs[i], ys[j], xs[i], ys[j] + dy, col, 0);
        }
    }
}

static void fmt_signed_mg(char axis, int16_t v, char *out, size_t cap)
{
    int32_t a = (int32_t)v;
    char sgn = (a < 0) ? '-' : '+';
    if (a < 0) a = -a;
    if (a > 9999) a = 9999;
    snprintf(out, cap, "%c%c%04d", axis, sgn, (int)a);
}

static uint8_t att_badge_info(const t3_att_state_t *att, uint8_t mode_3d,
                              const char **txt, u16 *fg, u16 *bg)
{
    if (!(att->flags & T3_ATT_F_VALID)) {
        *txt = "NO IMU"; *fg = rgb565_fixed(255, 255, 255); *bg = rgb565_fixed(175, 28, 28); return 0U;
    }
    if (att->flags & T3_ATT_F_MOTION) {
        *txt = "MOTION"; *fg = rgb565(255, 195, 48); *bg = rgb565(74, 46, 8);   return 1U;
    }
    if (att->flags & T3_ATT_F_TARE_ACTIVE) {
        *txt = "REL";    *fg = rgb565(46, 232, 255); *bg = rgb565(20, 52, 76);  return 2U;
    }
    if (mode_3d) {
        *txt = "3D";     *fg = rgb565(46, 232, 255); *bg = rgb565(24, 46, 74);  return 3U;
    }
    if (att->flags & T3_ATT_F_LEVEL) {
        *txt = "LEVEL";  *fg = rgb565(56, 240, 120); *bg = rgb565(14, 58, 30);  return 4U;
    }
    *txt = "LVL";        *fg = rgb565(120, 225, 255); *bg = rgb565(28, 48, 76); return 5U;
}

static void render_att_2d_reticle_strip(int sy, int sh, const t3_att_state_t *att,
                                        int16_t pip_x, int16_t pip_y,
                                        const t3_att_tag_box_t *tag)
{
    const int W = 160, CX = 82, CY = 118, R = 66;
    const u16 BG    = rgb565(4, 8, 16);
    const u16 DIM   = rgb565(34, 58, 84);
    const u16 MID   = rgb565(72, 126, 164);
    const u16 CYAN  = rgb565(46, 232, 255);
    const u16 CHDIM = rgb565(26, 46, 68);
    const u16 LBL   = rgb565(105, 148, 185);
    const u16 GRN   = rgb565(56, 240, 120);
    const u16 AMB   = rgb565(255, 190, 48);
    const u16 MKDIM = rgb565(74, 126, 148);
    const u16 MK45  = rgb565(126, 198, 224);

    for (int i = 0; i < W * sh; i++) s_strip[i] = BG;
    t3_strip_t st = { s_strip, (int16_t)W, (int16_t)sy, (int16_t)sh };

    draw_corners_in_strip(&st, 6, 30, 154, 206, rgb565(52, 86, 120));

    /* Full-length dim crosshair + perpendicular ring ticks + 4 dashed rings + solid 75° ring */
    t3_strip_line(&st, CX - R, CY, CX + R, CY, CHDIM, 0);
    t3_strip_line(&st, CX, CY - R, CX, CY + R, CHDIM, 0);
    static const uint8_t ring_r[5] = { 13U, 26U, 40U, 53U, 66U };
    for (int i = 0; i < 4; i++) {
        int rr = (int)ring_r[i];
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            t3_strip_line(&st, CX + sgn * rr, CY - 2, CX + sgn * rr, CY + 2, MID, 0);
            t3_strip_line(&st, CX - 2, CY + sgn * rr, CX + 2, CY + sgn * rr, MID, 0);
        }
        t3_strip_circle(&st, CX, CY, rr, (i == 2) ? MID : DIM, 1, 0);
    }
    t3_strip_circle(&st, CX, CY, R, CYAN, 0, 0);

    /* Azimuth ticks every 15 deg (1-quadrant Q7 cos table, 4-quadrant mirror) */
    static const int8_t q7_c[7] = { 127, 123, 110, 90, 64, 33, 0 };
    for (int k = 0; k < 7; k++) {
        int c = (int)q7_c[k], s = (int)q7_c[6 - k];
        int r1 = (k == 0 || k == 6) ? (R + 6) : (R + 3);
        int x0 = (R * c + 64) >> 7, y0 = (R * s + 64) >> 7;
        int x1 = (r1 * c + 64) >> 7, y1 = (r1 * s + 64) >> 7;
        u16 tc = (k == 0 || k == 6) ? CYAN : MID;
        for (int qx = -1; qx <= 1; qx += 2) {
            for (int qy = -1; qy <= 1; qy += 2) {
                t3_strip_line(&st, CX + qx * x0, CY + qy * y0, CX + qx * x1, CY + qy * y1, tc, 0);
            }
        }
    }

    /* Phase 2e: '+' ring markers on upper-right 45-deg diagonal + right-aligned numbers (no °) */
    static const char * const rnum[5] = { "15", "30", "45", "60", "75" };
    for (int i = 0; i < 5; i++) {
        int16_t mx = 0, my = 0;
        t3_att_ring_marker_xy(CX, CY, (int)ring_r[i], &mx, &my);
        u16 mcol = (i == 2) ? MK45 : MKDIM;
        t3_strip_line(&st, mx - 2, my, mx + 2, my, mcol, 0);
        t3_strip_line(&st, mx, my - 2, mx, my + 2, mcol, 0);
        int ty = (int)my - 3;
        if (ty + 7 > sy && ty < sy + sh) {
            /* 2 chars * 6 - 1 = 11 px wide -> ends 3 px left of cross centre (1 px clear of arm) */
            strip_draw_str_w((int)mx - 14, ty - sy, W, sh, rnum[i], mcol, 1);
        }
    }

    /* Physical USB-IN (green, bottom/female) and USB-OUT (dim cyan, top/male) labels
     * (rot 0: OUT top / IN bot; rot 90 CW: OUT left / IN right; rot 180: IN top; rot 270: IN left) */
    if (s_att_ui.locked_rot == 90U || s_att_ui.locked_rot == 270U) {
        if (103 + 7 > sy && 103 < sy + sh) {
            int in_l = (s_att_ui.locked_rot == 270U) ? 1 : 0;
            strip_draw_str_w(in_l ? 3 : 145, 103 - sy, W, sh, "IN",  GRN, 1);
            strip_draw_str_w(in_l ? 140 : 2, 103 - sy, W, sh, "OUT", LBL, 1);
        }
    } else {
        int in_top = (s_att_ui.locked_rot == 180U) ? 1 : 0;
        if (32 + 10 > sy && 32 < sy + sh) {
            strip_draw_str_med_w(in_top ? 74 : 70, 32 - sy, W, sh, in_top ? "IN" : "OUT", in_top ? GRN : LBL);
        }
        if (194 + 10 > sy && 194 < sy + sh) {
            strip_draw_str_med_w(in_top ? 70 : 74, 194 - sy, W, sh, in_top ? "OUT" : "IN", in_top ? LBL : GRN);
        }
    }

    /* Pip (low side) + vector line from centre */
    uint8_t is_level  = (att->flags & T3_ATT_F_LEVEL) ? 1U : 0U;
    uint8_t is_motion = (att->flags & T3_ATT_F_MOTION) ? 1U : 0U;
    u16 pcol = is_level ? GRN : AMB;
    if (att->flags & T3_ATT_F_VALID) {
        u16 vcol = is_level ? rgb565(30, 140, 72) : rgb565(160, 112, 24);
        t3_strip_line(&st, CX, CY, pip_x, pip_y, vcol, 0);
        t3_strip_circle(&st, pip_x, pip_y, 7, pcol, 0, 0);
        t3_strip_circle(&st, pip_x, pip_y, 4, pcol, 0, is_motion ? 0U : 1U);
    }

    /* Bright centre crosshair drawn ABOVE pip (+/-11 px, 2.5 px gap, end serifs, centre dot) */
    u16 ccol = is_level ? GRN : rgb565(225, 245, 255);
    for (int sgn = -1; sgn <= 1; sgn += 2) {
        t3_strip_line(&st, CX + sgn * 3, CY, CX + sgn * 11, CY, ccol, 0);
        t3_strip_line(&st, CX, CY + sgn * 3, CX, CY + sgn * 11, ccol, 0);
        t3_strip_line(&st, CX + sgn * 11, CY - 1, CX + sgn * 11, CY + 1, ccol, 0);
        t3_strip_line(&st, CX - 1, CY + sgn * 11, CX + 1, CY + sgn * 11, ccol, 0);
    }
    t3_strip_circle(&st, CX, CY, 0, ccol, 0, 0);

    /* Phase 2e: framed tilt tag next to pip (hidden when LEVEL or NO IMU; amber in MOTION) */
    if (tag && tag->visible && tag->y0 + tag->h > sy && tag->y0 < sy + sh) {
        int ly = (int)tag->y0 - sy;
        strip_fill_rect_w(tag->x0, ly, tag->w, tag->h, W, sh, rgb565(6, 12, 22));
        strip_fill_rect_w(tag->x0, ly, tag->w, 1, W, sh, pcol);
        strip_fill_rect_w(tag->x0, ly + tag->h - 1, tag->w, 1, W, sh, pcol);
        strip_fill_rect_w(tag->x0, ly, 1, tag->h, W, sh, pcol);
        strip_fill_rect_w(tag->x0 + tag->w - 1, ly, 1, tag->h, W, sh, pcol);
        strip_draw_str_w(tag->x0 + 2, ly + 2, W, sh, tag->text,
                         is_motion ? AMB : rgb565(236, 244, 255), 1);
    }

    flush_rect_packed(0, sy, W, sh);
}

static void draw_accel_bar_w(int y_global, int sy, int sh, int w, int16_t mg, u16 bar_col)
{
    int ly = y_global - sy;
    if (ly + 5 <= 0 || ly >= sh) return;
    strip_fill_rect_w(6, ly, 64, 5, w, sh, rgb565(18, 30, 48));
    int32_t v = (int32_t)mg;
    if (v > 1000) v = 1000;
    if (v < -1000) v = -1000;
    int px = (int)((v * 31) / 1000);
    if (px > 0)      strip_fill_rect_w(38, ly + 1, px, 3, w, sh, bar_col);
    else if (px < 0) strip_fill_rect_w(38 + px, ly + 1, -px, 3, w, sh, bar_col);
    strip_fill_rect_w(38, ly, 1, 5, w, sh, rgb565(130, 155, 185));
}

static void render_att_2d_right_col(const t3_att_state_t *att)
{
    const int W = 80;
    const u16 BG  = rgb565(8, 14, 24);
    const u16 DIV = rgb565(36, 56, 82);
    const u16 LBL = rgb565(140, 172, 204);
    const u16 AMB = rgb565(255, 190, 48);
    const u16 GRN = rgb565(56, 240, 120);
    const u16 WHT = rgb565(236, 244, 255);

    uint8_t valid  = (att->flags & T3_ATT_F_VALID) ? 1U : 0U;
    uint8_t motion = (att->flags & T3_ATT_F_MOTION) ? 1U : 0U;
    uint8_t level  = (att->flags & T3_ATT_F_LEVEL) ? 1U : 0U;
    u16 vcol = motion ? AMB : (level ? GRN : WHT);

    char ang_s[3][10], acc_s[3][10], sg[12];
    fmt_att_deg(att->pitch_d10, valid, 1U, ang_s[0], sizeof(ang_s[0]));
    fmt_att_deg(att->roll_d10,  valid, 1U, ang_s[1], sizeof(ang_s[1]));
    fmt_att_deg(att->tilt_d10,  valid, 0U, ang_s[2], sizeof(ang_s[2]));

    int16_t av[3] = {
        (int16_t)(att->fx + ((att->fx >= 0.0f) ? 0.5f : -0.5f)),
        (int16_t)(att->fy + ((att->fy >= 0.0f) ? 0.5f : -0.5f)),
        (int16_t)(att->fz + ((att->fz >= 0.0f) ? 0.5f : -0.5f)),
    };
    static const char * const ang_lbl[3] = { "PITCH", "ROLL", "TILT" };
    static const char acc_ch[3] = { 'X', 'Y', 'Z' };
    const u16 acc_col[3] = { rgb565(46, 232, 255), AMB, GRN };

    for (int i = 0; i < 3; i++) {
        if (valid) fmt_signed_mg(acc_ch[i], av[i], acc_s[i], sizeof(acc_s[i]));
        else       snprintf(acc_s[i], sizeof(acc_s[i]), "%c ----", acc_ch[i]);
    }
    if (valid) {
        snprintf(sg, sizeof(sg), "|G|%u.%03u",
                 (unsigned)(att->g_mag_mg / 1000U), (unsigned)(att->g_mag_mg % 1000U));
    } else {
        snprintf(sg, sizeof(sg), "|G|-.---");
    }

    for (int sy = 22; sy < 214; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= 214) ? STRIP_H : (214 - sy);
        for (int i = 0; i < W * sh; i++) s_strip[i] = BG;
        strip_fill_rect_w(0, 0, 1, sh, W, sh, DIV);

        for (int i = 0; i < 3; i++) {
            int yl = 24 + i * 29;
            int yv = 35 + i * 29;
            if (yl + 10 > sy && yl < sy + sh) strip_draw_str_med_w(4, yl - sy, W, sh, ang_lbl[i], LBL);
            if (yv + 14 > sy && yv < sy + sh) strip_draw_str_w(2,     yv - sy, W, sh, ang_s[i], vcol, 2);
        }
        if (112 >= sy && 112 < sy + sh)     strip_fill_rect_w(2, 112 - sy, W - 4, 1, W, sh, DIV);
        if (116 + 10 > sy && 116 < sy + sh) strip_draw_str_med_w(4, 116 - sy, W, sh, "ACCEL MG", LBL);

        for (int i = 0; i < 3; i++) {
            int yt = 128 + i * 21;
            if (yt + 10 > sy && yt < sy + sh) strip_draw_str_med_w(4, yt - sy, W, sh, acc_s[i], acc_col[i]);
            draw_accel_bar_w(yt + 12, sy, sh, W, valid ? av[i] : 0, acc_col[i]);
        }
        if (198 + 10 > sy && 198 < sy + sh) {
            strip_draw_str_med_w(4, 198 - sy, W, sh, sg, motion ? AMB : WHT);
        }
        flush_rect_packed(160, sy, W, sh);
    }
}

static void render_att_3d_viewport(const t3_att_state_t *att)
{
    const u16 BG    = rgb565(4, 8, 16);
    const u16 CYAN  = rgb565(46, 232, 255);
    const u16 FAR_C = rgb565(16, 81, 89);   /* 35% intensity cyan */
    const u16 SCR_C = rgb565(6, 28, 31);    /* 12% cyan screen fill */
    const u16 AMB   = rgb565(255, 190, 48);
    const u16 GRN   = rgb565(56, 240, 120);
    const u16 HZN   = rgb565(24, 92, 62);

    t3_att_box3d_t box;
    t3_att_project_box3d(att, 120, 90, &box);

    static const uint8_t edges[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4}, {0,4},{1,5},{2,6},{3,7},
    };
    /* 16-pt horizon ellipse (rx=44, ry=16) centred at (120, 141) -> bottom 157 (clears y=162 label) */
    static const int8_t hx16[16] = { 44, 41, 31, 17, 0, -17, -31, -41, -44, -41, -31, -17, 0, 17, 31, 41 };
    static const int8_t hy16[16] = {  0,  6, 11, 15, 16, 15, 11,  6,  0,  -6, -11, -15, -16, -15, -11, -6 };
    static const struct { int8_t dx, dy; uint8_t lx, ly; char ch[2]; } triad[3] = {
        { 14,  4, 44, 154, "X" }, {  9, -8, 39, 141, "Y" }, {  0, -16, 25, 130, "Z" },
    };
    const u16 tcol[3] = { CYAN, AMB, GRN };

    /* 7 exact 21 px strips covering viewport y = 25..171 */
    for (int sy = 25; sy < 172; sy += 21) {
        const int sh = 21;
        strip_clear(BG, sh);
        t3_strip_t st = { s_strip, DISP_W, (int16_t)sy, (int16_t)sh };

        draw_corners_in_strip(&st, 4, 26, 235, 170, rgb565(52, 86, 120));

        /* Horizon ring + 8 radial ticks */
        for (int i = 0; i < 16; i++) {
            int j = (i + 1) & 15;
            t3_strip_line(&st, 120 + hx16[i], 141 + hy16[i], 120 + hx16[j], 141 + hy16[j], HZN, 0);
            if ((i & 1) == 0) {
                t3_strip_line(&st, 120 + (hx16[i] * 7) / 8, 141 + (hy16[i] * 7) / 8,
                              120 + (hx16[i] * 9) / 8, 141 + (hy16[i] * 9) / 8, GRN, 0);
            }
        }

        /* Gravity arrow G (dashed green) down to horizon ring */
        t3_strip_line(&st, 120, 90, 120, 141, GRN, 1);
        t3_strip_line(&st, 120, 141, 116, 135, GRN, 0);
        t3_strip_line(&st, 120, 141, 124, 135, GRN, 0);
        if (126 + 7 > sy && 126 < sy + sh) strip_draw_str(125, 126 - sy, sh, "G", GRN, 1);

        /* Box wireframe: pass 0 = far edges (35%), screen fill (12%), pass 1 = near + amber top */
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 1 && box.top_visible) {
                t3_strip_poly_fill(&st, box.scr_x, box.scr_y, 4, SCR_C);
            }
            for (int e = 0; e < 12; e++) {
                uint8_t a = edges[e][0], b = edges[e][1];
                int is_far = (a == box.far_vtx || b == box.far_vtx) ? 1 : 0;
                if (pass == 0 && is_far) {
                    t3_strip_line(&st, box.vx[a], box.vy[a], box.vx[b], box.vy[b], FAR_C, 0);
                } else if (pass == 1 && (!is_far || e < 4)) {
                    t3_strip_line(&st, box.vx[a], box.vy[a], box.vx[b], box.vy[b], (e < 4) ? AMB : CYAN, 0);
                }
            }
        }
        /* USB-IN edge (green) + IN label */
        t3_strip_line(&st, box.vx[box.in_edge_a], box.vy[box.in_edge_a],
                      box.vx[box.in_edge_b], box.vy[box.in_edge_b], GRN, 0);
        int ly = (int)box.in_lbl_y - 3;
        if (ly + 7 > sy && ly < sy + sh) strip_draw_str((int)box.in_lbl_x - 6, ly - sy, sh, "IN", GRN, 1);

        /* Bottom-left axis triad (X cyan, Y amber, Z green) & disclaimer */
        for (int i = 0; i < 3; i++) {
            t3_strip_line(&st, 28, 154, 28 + triad[i].dx, 154 + triad[i].dy, tcol[i], 0);
            if (triad[i].ly + 7 > sy && triad[i].ly < sy + sh) {
                strip_draw_str(triad[i].lx, triad[i].ly - sy, sh, triad[i].ch, tcol[i], 1);
            }
        }
        if (162 + 7 > sy && 162 < sy + sh) {
            strip_draw_str(118, 162 - sy, sh, "ACCEL ONLY . NO YAW", rgb565(96, 124, 152), 1);
        }
        flush_strip(sy, sh);
    }
}

static void render_att_3d_readouts(const t3_att_state_t *att)
{
    const u16 AMB = rgb565(255, 190, 48);
    const u16 WHT = rgb565(236, 244, 255);
    uint8_t valid  = (att->flags & T3_ATT_F_VALID) ? 1U : 0U;
    uint8_t motion = (att->flags & T3_ATT_F_MOTION) ? 1U : 0U;
    char sp[10], sr[10], st_s[10], r1[34], r2[34];
    fmt_att_deg(att->pitch_d10, valid, 1U, sp, sizeof(sp));
    fmt_att_deg(att->roll_d10,  valid, 1U, sr, sizeof(sr));
    fmt_att_deg(att->tilt_d10,  valid, 0U, st_s, sizeof(st_s));
    snprintf(r1, sizeof(r1), "P %s R %s T%s", sp, sr, st_s);
    if (valid) {
        char sx[10], sy_s[10], sz[10];
        fmt_signed_mg('X', (int16_t)(att->fx + ((att->fx >= 0.0f) ? 0.5f : -0.5f)), sx, sizeof(sx));
        fmt_signed_mg('Y', (int16_t)(att->fy + ((att->fy >= 0.0f) ? 0.5f : -0.5f)), sy_s, sizeof(sy_s));
        fmt_signed_mg('Z', (int16_t)(att->fz + ((att->fz >= 0.0f) ? 0.5f : -0.5f)), sz, sizeof(sz));
        snprintf(r2, sizeof(r2), "%s %s %s MG", sx, sy_s, sz);
    } else {
        snprintf(r2, sizeof(r2), "X ---- Y ---- Z ---- MG");
    }

    const char *rows[2] = { r1, r2 };
    const u16 rcols[2]  = { motion ? AMB : WHT, rgb565(165, 195, 224) };
    for (int r = 0; r < 2; r++) {
        strip_clear(rgb565(8, 14, 24), 23);
        if (r == 0) strip_fill_rect(0, 0, DISP_W, 1, 23, rgb565(36, 56, 82));
        int x0 = (DISP_W - (int)strlen(rows[r]) * 8) / 2;
        if (x0 < 2) x0 = 2;
        strip_draw_str_med(x0, 7 - r, 23, rows[r], rcols[r]);
        flush_strip(172 + r * 23, 23);
    }
}

static __attribute__((noinline)) void render_att(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble,
                       int full_chrome, int do_readouts)
{
    t3_att_state_t att;
    t3_sampler_att_get(&att);

    const char *btxt = "LVL";
    u16 bfg = 0, bbg = 0;
    uint8_t bcode = att_badge_info(&att, s_att_ui.mode_3d, &btxt, &bfg, &bbg);
    int first = (!s_att_ui.reticle_drawn) ? 1 : 0;

    if (full_chrome || first || bcode != s_att_ui.prev_badge) {
        s_att_ui.prev_badge = bcode;
        draw_top_bar_col("ATT", btxt, bfg, bbg, snap, ble);
    }

    if (s_att_ui.mode_3d) {
        if (first) {
            strip_clear(rgb565(4, 8, 16), 3);
            flush_strip(22, 3);
            render_att_3d_viewport(&att);
            render_att_3d_readouts(&att);
            s_att_ui.reticle_drawn = 1U;
        } else if (do_readouts) {
            render_att_3d_readouts(&att);
        } else {
            render_att_3d_viewport(&att);
        }
    } else {
        int16_t px = 82, py = 118;
        t3_att_pip_xy(&att, 82, 118, 66, &px, &py);
        t3_att_tag_box_t tag;
        t3_att_tilt_tag_box(&att, 82, 118, px, py, &tag);

        if (first) {
            for (int sy = 22; sy < 214; sy += STRIP_H) {
                int sh = (sy + STRIP_H <= 214) ? STRIP_H : (214 - sy);
                render_att_2d_reticle_strip(sy, sh, &att, px, py, &tag);
            }
            strip_clear(rgb565(4, 8, 16), 4);
            flush_strip(214, 4);
            render_att_2d_right_col(&att);
            s_att_ui.reticle_drawn  = 1U;
            s_att_ui.prev_pip_x     = px;
            s_att_ui.prev_pip_y     = py;
            s_att_ui.prev_pip_valid = 1U;
            s_att_ui.prev_tag_valid = tag.visible;
            if (tag.visible) {
                s_att_ui.prev_tag_y0 = (uint8_t)tag.y0;
                s_att_ui.prev_tag_y1 = (uint8_t)(tag.y0 + tag.h - 1);
            }
        } else if (do_readouts) {
            render_att_2d_right_col(&att);
        } else {
            /* Dirty-strip union: old/new pip + vector span to centre + old/new tilt tag */
            int y_lo = (py - 8 < 106) ? (py - 8) : 106;
            int y_hi = (py + 8 > 130) ? (py + 8) : 130;
            if (s_att_ui.prev_pip_valid) {
                if (s_att_ui.prev_pip_y - 8 < y_lo) y_lo = s_att_ui.prev_pip_y - 8;
                if (s_att_ui.prev_pip_y + 8 > y_hi) y_hi = s_att_ui.prev_pip_y + 8;
            }
            int tag_cur_y0 = tag.visible ? (int)tag.y0 : 999;
            int tag_cur_y1 = tag.visible ? (int)(tag.y0 + tag.h - 1) : -1;
            int tag_old_y0 = s_att_ui.prev_tag_valid ? (int)s_att_ui.prev_tag_y0 : 999;
            int tag_old_y1 = s_att_ui.prev_tag_valid ? (int)s_att_ui.prev_tag_y1 : -1;

            for (int sy = 22; sy < 214; sy += STRIP_H) {
                int sh = (sy + STRIP_H <= 214) ? STRIP_H : (214 - sy);
                int s1 = sy + sh - 1;
                int hit_pip = !(s1 < y_lo || sy > y_hi);
                int hit_tc  = tag.visible && !(s1 < tag_cur_y0 || sy > tag_cur_y1);
                int hit_to  = s_att_ui.prev_tag_valid && !(s1 < tag_old_y0 || sy > tag_old_y1);
                if (!hit_pip && !hit_tc && !hit_to) continue;
                render_att_2d_reticle_strip(sy, sh, &att, px, py, &tag);
            }
            s_att_ui.prev_pip_x     = px;
            s_att_ui.prev_pip_y     = py;
            s_att_ui.prev_pip_valid = 1U;
            s_att_ui.prev_tag_valid = tag.visible;
            if (tag.visible) {
                s_att_ui.prev_tag_y0 = (uint8_t)tag.y0;
                s_att_ui.prev_tag_y1 = (uint8_t)(tag.y0 + tag.h - 1);
            }
        }
    }

    if (full_chrome || first) {
        draw_footer("MENU", "ZERO", s_att_ui.mode_3d ? "2D" : "3D");
    }
}

/* --- Phase 2d: Operator Popup Overlay (DISPlay:TEXT) --- */

static __attribute__((noinline)) void render_popup_overlay(const t3_popup_state_t *pop, uint16_t rem_s)
{
    if (!pop || !pop->active) return;
    const int PX = 12, PY = 28, PW = 216, PH = 184;
    const u16 BG   = rgb565(8, 16, 28);
    const u16 FRM  = rgb565(46, 232, 255);
    const u16 DIV  = rgb565(28, 68, 96);
    const u16 TXT  = rgb565(235, 244, 255);
    const u16 AMB  = rgb565(255, 190, 48);
    const u16 GRN  = rgb565(56, 240, 120);
    const u16 DIM  = rgb565(130, 155, 180);

    char lines[T3_POPUP_MAX_LINES][T3_POPUP_MAX_LINE_LEN + 1U];
    uint8_t nlines = pop->line_cnt;
    if (nlines > T3_POPUP_MAX_LINES) nlines = T3_POPUP_MAX_LINES;
    for (uint8_t i = 0U; i < nlines; i++) {
        t3_popup_get_line(pop, i, lines[i], sizeof(lines[i]));
    }
    char big[8];
    u16 big_col;
    if (rem_s > 0U) {
        snprintf(big, sizeof(big), "%u", (unsigned)rem_s);
        big_col = AMB;
    } else {
        snprintf(big, sizeof(big), "GO");
        big_col = GRN;
    }
    int big_w = (int)strlen(big) * 24 - 4;
    int big_x = (PW - big_w) / 2;
    int y_text0 = PY + 14 + (int)(4U - nlines) * 6;

    for (int sy = PY; sy < PY + PH; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= PY + PH) ? STRIP_H : (PY + PH - sy);
        for (int i = 0; i < PW * sh; i++) s_strip[i] = BG;

        /* 2 px cyan frame */
        if (PY + 2 > sy && PY < sy + sh) {
            strip_fill_rect_w(0, PY - sy, PW, 2, PW, sh, FRM);
        }
        if (PY + PH > sy && PY + PH - 2 < sy + sh) {
            strip_fill_rect_w(0, PY + PH - 2 - sy, PW, 2, PW, sh, FRM);
        }
        strip_fill_rect_w(0, 0, 2, sh, PW, sh, FRM);
        strip_fill_rect_w(PW - 2, 0, 2, sh, PW, sh, FRM);

        /* Up to 4 centered 7x10 lines */
        for (uint8_t i = 0U; i < nlines; i++) {
            int yl = y_text0 + (int)i * 15;
            if (yl + 10 > sy && yl < sy + sh) {
                int lw = (int)strlen(lines[i]) * 8;
                int lx = (PW - lw) / 2;
                if (lx < 6) lx = 6;
                strip_draw_str_med_w(lx, yl - sy, PW, sh, lines[i], TXT);
            }
        }

        /* Divider */
        if (112 >= sy && 112 < sy + sh) {
            strip_fill_rect_w(12, 112 - sy, PW - 24, 1, PW, sh, DIV);
        }

        /* Large countdown (amber) / GO (green) at scale 4 (20x28 px) */
        if (128 + 28 > sy && 128 < sy + sh) {
            strip_draw_str_w(big_x, 128 - sy, PW, sh, big, big_col, 4);
        }

        /* Dim footer "TAP TO ACK" */
        if (188 + 10 > sy && 188 < sy + sh) {
            strip_draw_str_med_w((PW - 80) / 2, 188 - sy, PW, sh, "TAP TO ACK", DIM);
        }

        flush_rect_packed(PX, sy, PW, sh);
    }
}

/* --- P2b / P4: Non-Interfering Advisory Popup Overlay (C2-isolated from DISPlay:TEXT) --- */

static __attribute__((noinline)) void render_adv_overlay(const t3_adv_state_t *adv)
{
    if (!adv || !adv->active) return;
    const int PX = 12, PY = 52, PW = 216, PH = 136;
    const u16 BG  = rgb565(8, 16, 28);
    const u16 FRM = adv->accent ? rgb565(255, 190, 48) : rgb565(46, 232, 255);
    const u16 DIV = rgb565(28, 68, 96);
    const u16 TXT = rgb565(235, 244, 255);
    const u16 DIM = rgb565(130, 155, 180);

    char lines[T3_POPUP_MAX_LINES][T3_POPUP_MAX_LINE_LEN + 1U];
    uint8_t nlines = adv->line_cnt;
    if (nlines > T3_POPUP_MAX_LINES) nlines = T3_POPUP_MAX_LINES;
    for (uint8_t i = 0U; i < nlines; i++) {
        t3_adv_get_line(adv, i, lines[i], sizeof(lines[i]));
    }
    int y_text0 = PY + 18 + (int)(4U - nlines) * 7;

    for (int sy = PY; sy < PY + PH; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= PY + PH) ? STRIP_H : (PY + PH - sy);
        for (int i = 0; i < PW * sh; i++) s_strip[i] = BG;

        if (PY + 2 > sy && PY < sy + sh) {
            strip_fill_rect_w(0, PY - sy, PW, 2, PW, sh, FRM);
        }
        if (PY + PH > sy && PY + PH - 2 < sy + sh) {
            strip_fill_rect_w(0, PY + PH - 2 - sy, PW, 2, PW, sh, FRM);
        }
        strip_fill_rect_w(0, 0, 2, sh, PW, sh, FRM);
        strip_fill_rect_w(PW - 2, 0, 2, sh, PW, sh, FRM);

        for (uint8_t i = 0U; i < nlines; i++) {
            int yl = y_text0 + (int)i * 17;
            if (yl + 10 > sy && yl < sy + sh) {
                int lw = (int)strlen(lines[i]) * 8;
                int lx = (PW - lw) / 2;
                if (lx < 6) lx = 6;
                u16 lc = (i == 0U) ? FRM : TXT;
                strip_draw_str_med_w(lx, yl - sy, PW, sh, lines[i], lc);
            }
        }
        if (PY + PH - 34 >= sy && PY + PH - 34 < sy + sh) {
            strip_fill_rect_w(12, PY + PH - 34 - sy, PW - 24, 1, PW, sh, DIV);
        }
        if (PY + PH - 22 + 10 > sy && PY + PH - 22 < sy + sh) {
            strip_draw_str_med_w((PW - 96) / 2, PY + PH - 22 - sy, PW, sh, "TAP TO CLOSE", DIM);
        }
        flush_rect_packed(PX, sy, PW, sh);
    }
}

/* --- Local ZERO CURRENT confirmation overlay --- */

/* One dialog button into a strip of strip_w x sh whose top left corner is (ox, sy) on screen.
 * fill = width of the progress bar behind the text. */
static void draw_zero_button(int x, int ox, int sy, int strip_w, int sh,
                             const char *label, const char *hint, u16 col, int fill)
{
    const int bx = x - ox, BY = T3_ZDLG_BTN_Y - sy;
    const int BW = T3_ZDLG_BTN_W, BH = T3_ZDLG_BTN_H;
    const u16 TXT = rgb565(235, 244, 255);
    if (BY >= sh || BY + BH <= 0) return;
    strip_fill_rect_w(bx, BY, BW, BH, strip_w, sh, col);
    strip_fill_rect_w(bx + 2, BY + 2, BW - 4, BH - 4, strip_w, sh, rgb565(18, 28, 44));
    strip_fill_rect_w(bx + 2, BY + 2, fill, BH - 4, strip_w, sh, rgb565(28, 68, 96));
    strip_draw_str_w(bx + (BW - (int)strlen(label) * 12 + 2) / 2, BY + 8, strip_w, sh, label,
                     fill ? TXT : col, 2);
    strip_draw_str_med_w(bx + (BW - (int)strlen(hint) * 8) / 2, BY + 28, strip_w, sh, hint,
                         fill ? TXT : rgb565(130, 155, 180));
}

static void draw_zero_confirm(int ox, int sy, int strip_w, int sh)
{
    draw_zero_button(T3_ZDLG_CONFIRM_X, ox, sy, strip_w, sh, "ZERO", "HOLD 1S",
                     rgb565(56, 240, 120), s_zdlg_fill);
}

/* Progress update: repaints only the ZERO button */
static void render_zero_confirm(void)
{
    for (int dy = 0; dy < T3_ZDLG_BTN_H; dy += STRIP_H) {
        int sh = (dy + STRIP_H <= T3_ZDLG_BTN_H) ? STRIP_H : (T3_ZDLG_BTN_H - dy);
        draw_zero_confirm(T3_ZDLG_CONFIRM_X, T3_ZDLG_BTN_Y + dy, T3_ZDLG_BTN_W, sh);
        flush_rect_packed(T3_ZDLG_CONFIRM_X, T3_ZDLG_BTN_Y + dy, T3_ZDLG_BTN_W, sh);
    }
}

static __attribute__((noinline)) void render_zero_overlay(void)
{
    static const char TITLE[] = "ZERO CURRENT?";
    static const char LOAD[]  = "REMOVE THE LOAD FIRST";
    static const char HOW[]   = "HOLD ZERO OR RIGHT KEY";
    const int PX = T3_ZDLG_X, PY = T3_ZDLG_Y, PW = T3_ZDLG_W, PH = T3_ZDLG_H;
    const u16 BG  = rgb565(8, 16, 28);
    const u16 AMB = rgb565(255, 190, 48);

    for (int sy = PY; sy < PY + PH; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= PY + PH) ? STRIP_H : (PY + PH - sy);
        for (int i = 0; i < PW * sh; i++) s_strip[i] = BG;

        strip_fill_rect_w(0, PY - sy, PW, 2, PW, sh, AMB);
        strip_fill_rect_w(0, PY + PH - 2 - sy, PW, 2, PW, sh, AMB);
        strip_fill_rect_w(0, 0, 2, sh, PW, sh, AMB);
        strip_fill_rect_w(PW - 2, 0, 2, sh, PW, sh, AMB);

        strip_draw_str_w((PW - (int)(sizeof(TITLE) - 1U) * 12 + 2) / 2, PY + 12 - sy, PW, sh, TITLE, AMB, 2);
        strip_draw_str_med_w((PW - (int)(sizeof(LOAD) - 1U) * 8) / 2, PY + 38 - sy, PW, sh, LOAD,
                             rgb565(235, 244, 255));
        strip_draw_str_med_w((PW - (int)(sizeof(HOW) - 1U) * 8) / 2, PY + 58 - sy, PW, sh, HOW,
                             rgb565(130, 155, 180));

        draw_zero_button(T3_ZDLG_CANCEL_X, PX, sy, PW, sh, "CANCEL", "LEFT KEY", rgb565(210, 226, 244), 0);
        draw_zero_confirm(PX, sy, PW, sh);
        flush_rect_packed(PX, sy, PW, sh);
    }
}

/* --- Page: GRAPH_MIC (3-Zone Acoustic Sentinel dBrel + LOW/HIGH Lines) --- */

static void fmt_mic_gain_short(uint8_t gain, char *out, size_t cap)
{
    snprintf(out, cap, "G%u", (unsigned)gain);
}

static void fmt_mic_gain_label(uint8_t gain, char *out, size_t cap)
{
    snprintf(out, cap, "PGA %u/5", (unsigned)gain);
}

static __attribute__((noinline)) void render_graph_mic(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    uint16_t win_s = s_twin_opts[s_twin_idx % T3_TWIN_COUNT];
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);
    static const uint8_t ch_list[1] = { 0U };
    graph_cache_prepare_and_query(T3_GRAPH_GRP_MIC, (uint32_t)win_s * 1000U, ch_list, 1U);
    const graph_val_cache_t *c = &s_ui_graph.cache;
    uint16_t eff_win_s = (c->u32Win_ms >= 1000U) ? (uint16_t)(c->u32Win_ms / 1000U) : win_s;

    char gshort[8], wbuf[8], badge[12];
    fmt_mic_gain_short(mic.gain, gshort, sizeof(gshort));
    fmt_twin_short(eff_win_s, wbuf, sizeof(wbuf));
    snprintf(badge, sizeof(badge), "%s/%s", gshort, wbuf);
    draw_graph_top_bar("MIC", badge, eff_win_s, snap, ble);

    u16 c_low  = rgb565(46, 232, 255);  /* Cyan LOW bound */
    u16 c_mid  = rgb565(56, 240, 120);  /* Green MID */
    u16 c_high = rgb565(255, 72, 72);   /* Red HIGH bound */
    u16 c_tr   = c_mid;
    if (mic.zone == (uint8_t)T3_MIC_ZONE_LOW)  c_tr = c_low;
    if (mic.zone == (uint8_t)T3_MIC_ZONE_HIGH) c_tr = c_high;

    char rhi[12], rlo[12];
    snprintf(rhi, sizeof(rhi), "HI>%d", (int)mic.high_dbrel);
    snprintf(rlo, sizeof(rlo), "LO<%d", (int)mic.low_dbrel);

    cascade_trace_t tr[1] = {
        { 0U, 0, 105, c_tr },
    };
    graph_axes_t axes = { "105DB", "0DB", c_tr, rhi, rlo, c_high };
    graph_hline_t hl[2] = {
        { (int32_t)mic.low_dbrel,  0, 105, c_low },
        { (int32_t)mic.high_dbrel, 0, 105, c_high },
    };
    int cur_col = s_graph_hold ? (int)c->u16CursorCol : -1;
    draw_graph_cascade_ex(c, tr, 1, &axes, hl, 2, eff_win_s, cur_col);

    char line[44];
    if (s_graph_hold) {
        char age_s[12];
        fmt_cursor_age(graph_cursor_age_ms(c, c->u16CursorCol), age_s, sizeof(age_s));
        int32_t m0 = 0, m1 = 0;
        if (bGraphValCacheGetCol(c, c->u16CursorCol, 0U, &m0, &m1)) {
            if (m0 == m1) snprintf(line, sizeof(line), "LEV:%ldDB %s", (long)m0, age_s);
            else          snprintf(line, sizeof(line), "LEV:%ld..%ldDB %s", (long)m0, (long)m1, age_s);
        } else {
            snprintf(line, sizeof(line), "LEV:-- %s", age_s);
        }
        draw_stat_twin_strip(182, 18, 1, line, c_tr, 0, 0);
        snprintf(line, sizeof(line), "LO<%d HI>%d TAP:LIVE", (int)mic.low_dbrel, (int)mic.high_dbrel);
        draw_stat_twin_strip(200, 18, 0, line, rgb565(190, 215, 235), 0, 0);
    } else if (!mic.enabled) {
        draw_stat_twin_strip(182, 18, 1, "MIC OFF - TAP CFG", rgb565(180, 195, 215), 0, 0);
        snprintf(line, sizeof(line), "LO<%d HI>%d GAIN:%s",
                 (int)mic.low_dbrel, (int)mic.high_dbrel, gshort);
        draw_stat_twin_strip(200, 18, 0, line, c_mid, 0, 0);
    } else {
        snprintf(line, sizeof(line), "LEV:%uDB  ZONE:%s",
                 (unsigned)mic.last_dbrel, t3_mic_zone_name(mic.zone));
        draw_stat_twin_strip(182, 18, 1, line, c_tr, 0, 0);
        snprintf(line, sizeof(line), "LO<%d HI>%d H:%d D:%uMS",
                 (int)mic.low_dbrel, (int)mic.high_dbrel,
                 (int)mic.hyst_dbrel, (unsigned)mic.dwell_ms);
        draw_stat_twin_strip(200, 18, 0, line, rgb565(190, 215, 235), 0, 0);
    }

    draw_footer("MENU", "SPEC", "CFG");
}

/* --- Page: SPEC (Maximal-Spec 64-Band FFT Spectrum + 64x45 Thermal Waterfall) --- */

static void fmt_freq_khz(char *out, size_t cap, uint32_t hz)
{
    if (hz >= 1000U) {
        uint32_t khz_d = (hz + 50U) / 100U;
        if ((khz_d % 10U) == 0U) {
            snprintf(out, cap, "%luK", (unsigned long)(khz_d / 10U));
        } else {
            snprintf(out, cap, "%lu.%luK", (unsigned long)(khz_d / 10U), (unsigned long)(khz_d % 10U));
        }
    } else {
        snprintf(out, cap, "%lu", (unsigned long)hz);
    }
}

static __attribute__((noinline)) void draw_spec_bars(int plot_top, int plot_bot, const uint8_t bins64[64], int show_labels)
{
    t3_stack_mark_sp(T3_TASK_UI);
    const int plot_h = plot_bot - plot_top;
    const u16 bg = rgb565(4, 8, 16);
    const u16 grid = rgb565(24, 38, 56);
    const u16 lbl_c = rgb565(96, 128, 160);
    const u16 cap_c = rgb565(255, 255, 255);

    int g25 = plot_bot - (plot_h * 25) / 100;
    int g50 = plot_bot - (plot_h * 50) / 100;
    int g75 = plot_bot - (plot_h * 75) / 100;

    /* Precompute bar top and peak-cap y ONCE per frame (int16_t saves 256 B stack) */
    int16_t bar_top_arr[SPEC_WF_BINS];
    int16_t pky_arr[SPEC_WF_BINS];
    for (int b = 0; b < (int)SPEC_WF_BINS; b++) {
        int bh = ((int)bins64[b] * plot_h) / 100;
        bar_top_arr[b] = (int16_t)((bh > 0) ? (plot_bot - bh) : (plot_bot + 1));
        if (s_spec_peak[b] > 0U) {
            int pky = plot_bot - ((int)s_spec_peak[b] * plot_h) / 100;
            if (pky < plot_top) pky = plot_top;
            if (pky > plot_bot - 2) pky = plot_bot - 2;
            pky_arr[b] = (int16_t)pky;
        } else {
            pky_arr[b] = -1;
        }
    }

    for (int sy = plot_top; sy < plot_bot; sy += STRIP_H) {
        int sh = plot_bot - sy;
        if (sh > STRIP_H) sh = STRIP_H;
        strip_clear(bg, sh);

        /* Subtle dashed horizontal dB gridlines at 25 / 50 / 75% */
        int gy_list[3] = { g25, g50, g75 };
        for (int gi = 0; gi < 3; gi++) {
            int ly = gy_list[gi] - sy;
            if (ly >= 0 && ly < sh) {
                for (int x = 8; x < 232; x += 4) {
                    s_strip[ly * DISP_W + x]     = grid;
                    s_strip[ly * DISP_W + x + 1] = grid;
                }
            }
        }

        /* Fill rows top-down: one thermal_lut() lookup per row instead of 64x */
        for (int dy = 0; dy < sh; dy++) {
            int py = sy + dy;
            uint8_t lvl = (uint8_t)(((plot_bot - py) * 100) / plot_h);
            u16 col = thermal_lut(lvl);
            u16 *row = &s_strip[dy * DISP_W];
            for (int b = 0; b < (int)SPEC_WF_BINS; b++) {
                if (py >= bar_top_arr[b]) {
                    int x0 = 8 + ((b * 7) >> 1);
                    int x1 = 8 + (((b + 1) * 7) >> 1) - 1;
                    for (int x = x0; x < x1; x++) {
                        row[x] = col;
                    }
                }
            }
        }

        /* Overlay bright white 2-px peak-hold caps */
        for (int b = 0; b < (int)SPEC_WF_BINS; b++) {
            int pky = pky_arr[b];
            if (pky >= 0) {
                int x0 = 8 + ((b * 7) >> 1);
                int x1 = 8 + (((b + 1) * 7) >> 1) - 1;
                for (int pd = 0; pd < 2; pd++) {
                    int ly = (pky + pd) - sy;
                    if (ly >= 0 && ly < sh) {
                        u16 *row = &s_strip[ly * DISP_W];
                        for (int x = x0; x < x1; x++) {
                            row[x] = cap_c;
                        }
                    }
                }
            }
        }

        if (show_labels) {
            if (g75 >= sy && g75 + 10 < sy + sh) strip_draw_str_med(10, g75 - sy + 1, sh, "75", lbl_c);
            if (g50 >= sy && g50 + 10 < sy + sh) strip_draw_str_med(10, g50 - sy + 1, sh, "50", lbl_c);
            if (g25 >= sy && g25 + 10 < sy + sh) strip_draw_str_med(10, g25 - sy + 1, sh, "25", lbl_c);
        }

        flush_strip(sy, sh);
    }
}

static void draw_spec_axis(int y, int h, uint16_t srate)
{
    char mid[10], hi[10];
    fmt_freq_khz(mid, sizeof(mid), (uint32_t)srate / 4U);
    fmt_freq_khz(hi,  sizeof(hi),  (uint32_t)srate / 2U);

    strip_clear(rgb565(8, 14, 24), h);
    strip_fill_rect(0, 0, DISP_W, 1, h, rgb565(36, 56, 82));
    strip_draw_str_med(8, 2, h, "0HZ", rgb565(140, 175, 210));
    int mw = (int)strlen(mid) * 8;
    strip_draw_str_med(120 - mw / 2, 2, h, mid, rgb565(140, 175, 210));
    int hw = (int)strlen(hi) * 8;
    strip_draw_str_med(232 - hw, 2, h, hi, rgb565(140, 175, 210));
    flush_strip(y, h);
}

static __attribute__((noinline)) void render_spec(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int full_chrome)
{
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);

    if (full_chrome) {
        draw_top_bar_ext("SPC", s_spec_mode ? "FULL" : "SPLT", snap, ble);
    }

    if (!mic.enabled) {
        strip_clear(rgb565(10, 16, 26), 14);
        strip_draw_str_med(8, 2, 14, "SPECTROGRAM  MIC:OFF", rgb565(180, 195, 215));
        flush_strip(22, 14);

        for (int sy = 36; sy < 218; sy += STRIP_H) {
            int sh = 218 - sy;
            if (sh > STRIP_H) sh = STRIP_H;
            strip_clear(rgb565(4, 8, 16), sh);
            if (sy < 96 + 14 && sy + sh > 96) {
                strip_draw_str(48, 96 - sy, sh, "MIC IS OFF", rgb565(255, 190, 48), 2);
            }
            if (sy < 122 + 10 && sy + sh > 122) {
                strip_draw_str_med(20, 122 - sy, sh, "ENABLE IN CFG_MIC OR SCPI", rgb565(150, 180, 210));
            }
            if (sy < 142 + 10 && sy + sh > 142) {
                char cfg[40];
                snprintf(cfg, sizeof(cfg), "%uHZ N:%u %s DCC:%u",
                         (unsigned)mic.sample_rate, (unsigned)mic.fft_size,
                         t3_fft_window_name(mic.fft_window), (unsigned)mic.dcc);
                int x0 = (DISP_W - (int)strlen(cfg) * 8) / 2;
                if (x0 < 4) x0 = 4;
                strip_draw_str_med(x0, 142 - sy, sh, cfg, rgb565(46, 232, 255));
            }
            flush_strip(sy, sh);
        }
        if (full_chrome) {
            draw_footer("MENU", "CFG", "NEXT");
        }
        return;
    }

    int has_fft = (t3_audio_peek_fft(&s_spec_fft) == 0);
    if (has_fft) {
        if (s_spec_fft.seq != s_spec_last_seq) {
            s_spec_last_seq = s_spec_fft.seq;
            s_wf_head = (uint8_t)((s_wf_head + 1U) % SPEC_WF_ROWS);
            for (uint32_t b = 0U; b < SPEC_WF_BINS; b++) {
                uint8_t v = s_spec_fft.bins64[b];
                s_wf_ring[s_wf_head][b] = thermal_idx(v);
                if (v >= s_spec_peak[b]) {
                    s_spec_peak[b] = v;
                } else if (s_spec_peak[b] > 2U) {
                    s_spec_peak[b] = (uint8_t)(s_spec_peak[b] - 2U);
                } else {
                    s_spec_peak[b] = 0U;
                }
            }
            s_spec_frame_cnt++;
        }
    }

    /* Info / Peak frequency strip (y = 22..35, 14 px) */
    {
        char hdr[42];
        uint32_t pk = s_spec_fft.valid ? s_spec_fft.peak_hz_deci : 0U;
        uint32_t sr_k = (uint32_t)mic.sample_rate / 1000U;
        char wch = (mic.fft_window == (uint8_t)T3_FFT_WIN_HANN) ? 'H' : 'R';
        snprintf(hdr, sizeof(hdr), "PK:%lu.%luHZ %luK N%u %c",
                 (unsigned long)(pk / 10U), (unsigned long)(pk % 10U),
                 (unsigned long)sr_k, (unsigned)mic.fft_size, wch);
        strip_clear(rgb565(10, 18, 30), 14);
        strip_draw_str_med(4, 2, 14, hdr, rgb565(46, 232, 255));
        strip_draw_str_med(212, 2, 14, s_spec_mode ? "FUL" : "SPL", rgb565(255, 190, 48));
        flush_strip(22, 14);
    }

    if (s_spec_mode == 0U) {
        /* Mode 0: Split 64-bar spectrum (y=36..112) + axis (113..125) + 64x45 waterfall (126..215) */
        draw_spec_bars(36, 113, s_spec_fft.bins64, 0);
        draw_spec_axis(113, 13, mic.sample_rate);

        /* 64 x 45 scrolling thermal waterfall (2 px/row, newest at top; 2nd line memcpy) */
        for (int sy = 126; sy < 216; sy += STRIP_H) {
            int sh = 216 - sy;
            if (sh > STRIP_H) sh = STRIP_H;
            strip_clear(rgb565_fixed(0, 0, 8), sh); /* thermal palette: same in every theme */
            int prev_wf = -1;
            for (int dy = 0; dy < sh; dy++) {
                int wf_row = (sy + dy - 126) >> 1;
                if (wf_row >= (int)SPEC_WF_ROWS) wf_row = (int)SPEC_WF_ROWS - 1;
                u16 *dst = &s_strip[dy * DISP_W];
                if (wf_row == prev_wf && dy > 0) {
                    memcpy(dst + 8, &s_strip[(dy - 1) * DISP_W + 8], 224U * sizeof(u16));
                    continue;
                }
                prev_wf = wf_row;
                uint32_t ridx = ((uint32_t)s_wf_head + SPEC_WF_ROWS - (uint32_t)wf_row) % SPEC_WF_ROWS;
                const uint8_t *rb = s_wf_ring[ridx];
                for (int b = 0; b < (int)SPEC_WF_BINS; b++) {
                    int x0 = 8 + ((b * 7) >> 1);
                    int x1 = 8 + (((b + 1) * 7) >> 1);
                    u16 col = s_thermal32[rb[b] & 31U];
                    for (int x = x0; x < x1; x++) {
                        dst[x] = col;
                    }
                }
            }
            flush_strip(sy, sh);
        }
        /* Clean 2 px border above footer */
        strip_clear(rgb565(0, 0, 0), 2);
        flush_strip(216, 2);
    } else {
        /* Mode 1: Full-Height 64-Band Spectrum Analyzer (y=36..203) + axis (204..217) */
        draw_spec_bars(36, 204, s_spec_fft.bins64, 1);
        draw_spec_axis(204, 14, mic.sample_rate);
    }

    if (full_chrome) {
        draw_footer("MENU", "CFG", "NEXT");
    }
}

/* --- Reusable On-Device Config Stepper Row ([-]  TITLE / VALUE  [+]) --- */

static void draw_cfg_row(int y, int h, const char *lbl, const char *val,
                         u16 accent, int has_pm)
{
    u16 bg_row = rgb565(14, 24, 40);
    u16 bg_btn = rgb565(26, 44, 70);
    u16 sep    = rgb565(38, 58, 86);
    u16 fg_w   = rgb565(240, 246, 255);
    u16 fg_s   = rgb565(150, 180, 210);

    int h1 = h / 2;
    int h2 = h - h1;

    strip_clear(bg_row, h1);
    strip_fill_rect(0, 0, 4, h1, h1, accent);
    if (has_pm) {
        strip_fill_rect(6, 2, 46, h1 - 2, h1, bg_btn);
        strip_fill_rect(188, 2, 46, h1 - 2, h1, bg_btn);
        strip_draw_str(24, (h1 > 14) ? 6 : 2, h1, "-", fg_w, 2);
        strip_draw_str(206, (h1 > 14) ? 6 : 2, h1, "+", fg_w, 2);
        int x0 = 54 + (132 - (int)strlen(lbl) * 8) / 2;
        if (x0 < 54) x0 = 54;
        strip_draw_str_med(x0, (h1 - 10) / 2, h1, lbl, fg_s);
    } else {
        int x0 = (DISP_W - (int)strlen(lbl) * 8) / 2;
        if (x0 < 6) x0 = 6;
        strip_draw_str_med(x0, (h1 - 10) / 2, h1, lbl, fg_s);
    }
    flush_strip(y, h1);

    strip_clear(bg_row, h2);
    strip_fill_rect(0, 0, 4, h2, h2, accent);
    if (has_pm) {
        strip_fill_rect(6, 0, 46, h2 - 3, h2, bg_btn);
        strip_fill_rect(188, 0, 46, h2 - 3, h2, bg_btn);
        int vlen = (int)strlen(val);
        if (vlen <= 10) {
            int x0 = 54 + (132 - vlen * 12) / 2;
            if (x0 < 54) x0 = 54;
            strip_draw_str(x0, 1, h2, val, accent, 2);
        } else {
            int x0 = 54 + (132 - vlen * 8) / 2;
            if (x0 < 54) x0 = 54;
            strip_draw_str_med(x0, (h2 - 10) / 2, h2, val, accent);
        }
    } else {
        int vlen = (int)strlen(val);
        if (vlen <= 18) {
            int x0 = (DISP_W - vlen * 12) / 2;
            if (x0 < 6) x0 = 6;
            strip_draw_str(x0, 1, h2, val, accent, 2);
        } else {
            int x0 = (DISP_W - vlen * 8) / 2;
            if (x0 < 6) x0 = 6;
            strip_draw_str_med(x0, (h2 - 10) / 2, h2, val, accent);
        }
    }
    strip_fill_rect(0, h2 - 1, DISP_W, 1, h2, sep);
    flush_strip(y + h1, h2);
}

/* --- Page: CFG_VIB (On-Device IMU Range + Alert Threshold Config) --- */

static __attribute__((noinline)) void render_cfg_vib(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    t3_vib_state_t vib;
    t3_sampler_vib_get_info(&vib, NULL);
    uint8_t rg = vib.range_g ? vib.range_g : 2U;

    uint64_t bsig = ((uint64_t)(s_rot_active & 0x1FFU)) |
                    ((uint64_t)(vib.enabled ? 1U : 0U) << 9) |
                    ((uint64_t)(rg & 0x1FU) << 10) |
                    ((uint64_t)vib.threshold_mg << 16);
    uint64_t dsig = ((uint64_t)vib.last_rms_mg) |
                    ((uint64_t)vib.last_peak_mg << 16) |
                    ((uint64_t)(vib.active ? 1U : 0U) << 32);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_CFG_VIB,
                                       ui_top_sig(snap, ble), bsig, dsig, force_full);

    if (d.draw_top) {
        draw_top_bar_ext("VIB", "CFG", snap, ble);
    }

    char val[32];
    if (d.draw_body) {
        draw_cfg_row(26, 44, "VIBRATION MONITOR (TAP)",
                     vib.enabled ? "ENABLED" : "DISABLED",
                     vib.enabled ? rgb565(56, 240, 120) : rgb565(180, 195, 215), 0);

        snprintf(val, sizeof(val), "+/-%uG", (unsigned)rg);
        draw_cfg_row(72, 44, "IMU FULL SCALE", val, rgb565(46, 232, 255), 1);

        snprintf(val, sizeof(val), ">%uMG", (unsigned)vib.threshold_mg);
        draw_cfg_row(118, 44, "ALERT TRIG (X>Y)", val, rgb565(255, 190, 48), 1);
    }

    if (d.draw_body || d.draw_dyn) {
        snprintf(val, sizeof(val), "RMS:%u PK:%u %s",
                 (unsigned)vib.last_rms_mg, (unsigned)vib.last_peak_mg,
                 vib.active ? "ALERT" : "OK");
        draw_cfg_row(164, 46, "LIVE STATUS (VOLATILE)", val,
                     vib.active ? rgb565(255, 72, 72) : rgb565(160, 210, 240), 0);
    }

    if (d.draw_body) {
        draw_footer("GRAPH", "MENU", "MIC");
    }
}

/* --- Page: CFG_MIC (On-Device Mic Gain + 3-Zone X<Y / Y..Z / X>Z Config) --- */

static __attribute__((noinline)) void render_cfg_mic(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);

    uint64_t bsig = ((uint64_t)(mic.enabled ? 1U : 0U)) |
                    ((uint64_t)(mic.gain & 0x0FU) << 1) |
                    ((uint64_t)(uint8_t)mic.low_dbrel << 5) |
                    ((uint64_t)(uint8_t)mic.high_dbrel << 13) |
                    ((uint64_t)(uint8_t)mic.hyst_dbrel << 21) |
                    ((uint64_t)mic.dwell_ms << 29) |
                    ((uint64_t)(mic.zone & 0x07U) << 45) |
                    ((uint64_t)(s_rot_active & 0x1FFU) << 48);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_CFG_MIC,
                                       ui_top_sig(snap, ble), bsig, 0ULL, force_full);

    if (d.draw_top) {
        draw_top_bar_ext("MIC", "CFG", snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;

    char val[32];
    draw_cfg_row(24, 36, "MIC SENTINEL (OPT-IN)",
                 mic.enabled ? "ON (VOLATILE)" : "OFF (DEFAULT)",
                 mic.enabled ? rgb565(56, 240, 120) : rgb565(180, 195, 215), 0);

    fmt_mic_gain_label(mic.gain, val, sizeof(val));
    draw_cfg_row(61, 36, "MIC GAIN (0..5)", val, rgb565(46, 232, 255), 1);

    snprintf(val, sizeof(val), "<%d DB", (int)mic.low_dbrel);
    draw_cfg_row(98, 36, "LOW TRIG (X<Y)", val, rgb565(56, 240, 120), 1);

    snprintf(val, sizeof(val), ">%d DB", (int)mic.high_dbrel);
    draw_cfg_row(135, 36, "HIGH TRIG (X>Z)", val, rgb565(255, 72, 72), 1);

    snprintf(val, sizeof(val), "H:%d D:%u %s",
             (int)mic.hyst_dbrel, (unsigned)mic.dwell_ms,
             mic.enabled ? t3_mic_zone_name(mic.zone) : "OFF");
    draw_cfg_row(172, 38, "HYST(-) DWELL(+)", val, rgb565(255, 190, 48), 1);

    draw_footer("GRAPH", "AUD", "VIB");
}

/* --- Page: CFG_AUD (On-Device Audio Sample Rate, FFT, DCC, Local REC ARM) --- */

static __attribute__((noinline)) void render_cfg_aud(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    t3_mic_state_t mic;
    t3_sampler_mic_get_info(&mic);

    uint32_t rem_s = 0U;
    uint8_t armed = t3_ui_is_rec_armed(&rem_s);
    uint32_t rem_m = armed ? ((rem_s + 59U) / 60U) : 0U;
    uint8_t cst = t3_audio_cap_get_state();

    uint64_t bsig = ((uint64_t)(armed ? 1U : 0U)) |
                    ((uint64_t)(rem_m & 0xFFU) << 1) |
                    ((uint64_t)mic.sample_rate << 9) |
                    ((uint64_t)(mic.fft_size & 0x3FFU) << 25) |
                    ((uint64_t)(mic.fft_window & 0x03U) << 35) |
                    ((uint64_t)(mic.dcc & 0x0FU) << 37) |
                    ((uint64_t)(cst & 0x07U) << 41) |
                    ((uint64_t)(mic.enabled ? 1U : 0U) << 44) |
                    ((uint64_t)(s_rot_active & 0x1FFU) << 45);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_CFG_AUD,
                                       ui_top_sig(snap, ble), bsig, 0ULL, force_full);

    if (d.draw_top) {
        draw_top_bar_ext("AUD", "CFG", snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;

    char val[32];
    if (armed) {
        snprintf(val, sizeof(val), "ARMED (%luM)", (unsigned long)rem_m);
    } else {
        snprintf(val, sizeof(val), "DISARMED");
    }
    draw_cfg_row(24, 36, "REC ARM (LOCAL TAP)", val,
                 armed ? rgb565(255, 72, 72) : rgb565(180, 195, 215), 0);

    snprintf(val, sizeof(val), "%u HZ", (unsigned)mic.sample_rate);
    draw_cfg_row(61, 36, "SAMPLE RATE", val, rgb565(46, 232, 255), 1);

    snprintf(val, sizeof(val), "%u / %s", (unsigned)mic.fft_size,
             t3_fft_window_name(mic.fft_window));
    draw_cfg_row(98, 36, "FFT N(-) WIN(+)", val, rgb565(56, 240, 120), 1);

    snprintf(val, sizeof(val), "DCC %u/15", (unsigned)mic.dcc);
    draw_cfg_row(135, 36, "DC BLOCKER (DCC)", val, rgb565(255, 190, 48), 1);

    const char *cstr = (cst == (uint8_t)T3_AUD_STATE_REC) ? "REC" :
                       ((cst == (uint8_t)T3_AUD_STATE_SENDING) ? "XFER" : "IDLE");
    snprintf(val, sizeof(val), "%s  MIC:%s", cstr, mic.enabled ? "ON" : "OFF");
    draw_cfg_row(172, 38, "CAPTURE STATUS", val,
                 (cst != (uint8_t)T3_AUD_STATE_IDLE) ? rgb565(255, 72, 72) : rgb565(160, 210, 240), 0);

    draw_footer("SPEC", "MIC", "MENU");
}

/* --- Page: CFG_DISP (Colour Theme, Font, HOME Layout, Units + Colour Sample) --- */

static __attribute__((noinline)) void render_cfg_disp(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    uint64_t bsig = ((uint64_t)(s_rot_active & 0x1FFU)) |
                    ((uint64_t)s_theme << 9) |
                    ((uint64_t)s_font << 17) |
                    ((uint64_t)(s_home_layout & 3U) << 18) |
                    ((uint64_t)(s_units & 1U) << 20);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_CFG_DISP,
                                       ui_top_sig(snap, ble), bsig, 0ULL, force_full);

    if (d.draw_top) {
        draw_top_bar_ext("DSP", "CFG", snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;

    draw_cfg_row(26, 36, "COLOR THEME", t3_theme_name(s_theme), rgb565(46, 232, 255), 1);
    draw_cfg_row(64, 36, "FONT (TAP)", (s_font == T3_FONT_SMOOTH) ? "SMOOTH" : "PIXEL",
                 rgb565(255, 190, 48), 0);
    draw_cfg_row(102, 36, "HOME LAYOUT (TAP)", (s_home_layout == T3_HOME_BIG) ? "BIG" :
                 (s_home_layout == T3_HOME_HERO) ? "HERO" : "MIN / MAX", rgb565(56, 240, 120), 0);
    draw_cfg_row(140, 36, "HOME UNITS (TAP)", s_units ? "ON" : "OFF", rgb565(255, 96, 230), 0);

    /* Sample of the V / A / W colours */
    static const char *const smp[3] = { "5.02V", "1.23A", "6.17W" };
    const u16 col[3] = { rgb565(255, 190, 48), rgb565(46, 232, 255), rgb565(56, 240, 120) };
    for (int sy = 180; sy < 212; sy += STRIP_H) {
        int sh = (sy + STRIP_H <= 212) ? STRIP_H : (212 - sy);
        strip_clear(rgb565(10, 18, 30), sh);
        for (int i = 0; i < 3; i++) {
            strip_draw_str_xy(10 + i * 80, 186 - sy, sh, smp[i], col[i], 2, 3);
        }
        flush_strip(sy, sh);
    }

    draw_footer("SET", "MENU", "HOME");
}

/* --- Page: BARO / ALTIMETER --- */

static __attribute__((noinline)) void render_baro(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    char line[44];
    draw_top_bar("BARO", snap, ble);

    u16 bg_card = rgb565(10, 18, 30);
    u16 bg_main = rgb565(0, 0, 0);

    /* Pressure */
    strip_clear(bg_card, 20);
    strip_draw_str_med(8, 5, 20, "PRESSURE (HPA)", rgb565(130, 165, 200));
    flush_strip(26, 20);

    strip_clear(bg_card, 24);
    if (snap->baro_valid) {
        snprintf(line, sizeof(line), "%4lu.%02lu HPA",
                 (unsigned long)(snap->pressure_pa / 100U),
                 (unsigned long)(snap->pressure_pa % 100U));
    } else {
        snprintf(line, sizeof(line), "NO BARO");
    }
    strip_draw_str(10, 2, 24, line, rgb565(46, 232, 255), 3);
    flush_strip(46, 24);

    strip_clear(bg_main, 8);
    flush_strip(70, 8);

    /* Altitude */
    strip_clear(bg_card, 20);
    strip_draw_str_med(8, 5, 20, "ALTITUDE (M)", rgb565(130, 165, 200));
    flush_strip(78, 20);

    strip_clear(bg_card, 24);
    if (snap->baro_valid) {
        int32_t adm = snap->altitude_dm;
        char sg = (adm < 0) ? '-' : '+';
        int32_t a = (adm < 0) ? -adm : adm;
        snprintf(line, sizeof(line), "%c%4ld.%ld M", sg, (long)(a / 10), (long)(a % 10));
    } else {
        snprintf(line, sizeof(line), "--.- M");
    }
    strip_draw_str(10, 2, 24, line, rgb565(56, 240, 120), 3);
    flush_strip(98, 24);

    strip_clear(bg_main, 10);
    flush_strip(122, 10);

    /* Sensor chip, die temp, QNH */
    strip_clear(bg_card, 22);
    snprintf(line, sizeof(line), "CHIP: %s  QNH: %lu.%02lu",
             snap->baro_valid ? (snap->baro_is_ens220 ? "ENS220" : "BMP280") : "NONE",
             (unsigned long)(snap->sea_level_pa / 100U),
             (unsigned long)(snap->sea_level_pa % 100U));
    strip_draw_str_med(8, 6, 22, line, rgb565(220, 232, 244));
    flush_strip(132, 22);

    strip_clear(bg_card, 22);
    int32_t bt = snap->baro_temp_cc;
    char ntc_str[12];
    if (snap->temp_valid) {
        int32_t ntc_dc = snap->temp_deci_c;
        int32_t ntc_abs = (ntc_dc < 0) ? -ntc_dc : ntc_dc;
        snprintf(ntc_str, sizeof(ntc_str), "%s%d.%dC",
                 (ntc_dc < 0) ? "-" : "", (int)(ntc_abs / 10), (int)(ntc_abs % 10));
    } else {
        snprintf(ntc_str, sizeof(ntc_str), "--");
    }
    if (bt >= -4000 && bt <= 8500) {
        int32_t bta = (bt < 0) ? -bt : bt;
        snprintf(line, sizeof(line), "BARO T:%s%d.%02dC NTC:%s",
                 (bt < 0) ? "-" : "", (int)(bta / 100), (int)(bta % 100), ntc_str);
    } else {
        snprintf(line, sizeof(line), "BARO T:--.-C NTC:%s", ntc_str);
    }
    strip_draw_str_med(8, 6, 22, line, rgb565(255, 190, 48));
    flush_strip(158, 22);

    strip_clear(bg_main, 24);
    strip_draw_str_med(8, 7, 24, "TAP [ZERO] TO SET 0.0M REF", rgb565(120, 145, 170));
    flush_strip(184, 24);

    draw_footer("MENU", "ZERO", "NEXT");
}

/* --- Page: ABOUT (user-facing info only; debug telemetry moved to PAGE_DIAG) --- */

static __attribute__((noinline)) void render_about(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    char line[44];
    const t3_sensor_inventory_t *inv = t3_bsp_get_inventory();
    uint32_t baro_kind = (inv && inv->ens220_ok) ? 2U : ((inv && inv->bmp280_ok) ? 1U : 0U);
    uint32_t up_s = snap->timestamp_ms / 1000U;
    uint64_t bsig = ((uint64_t)(uint16_t)s_rot_cfg) |
                    ((uint64_t)(s_rot_active & 0x1FFU) << 16) |
                    ((uint64_t)baro_kind << 32);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_ABOUT,
                                       ui_top_sig(snap, ble), bsig, (uint64_t)up_s, force_full);

    if (d.draw_top) {
        draw_top_bar("ABOUT", snap, ble);
    }

    u16 bg = rgb565(10, 18, 30);
    if (d.draw_body) {
        u16 c1 = rgb565(46, 232, 255);
        u16 c2 = rgb565(224, 234, 244);
        u16 c3 = rgb565(56, 240, 120);

        snprintf(line, sizeof(line), "FW: %s", T3_FW_VERSION);
        strip_clear(bg, 24);
        strip_draw_str(8, 5, 24, line, c1, 2);
        flush_strip(28, 24);

        strip_clear(bg, 24);
        strip_draw_str_med(8, 7, 24, "ATORCH T3 OPEN FIRMWARE", c2);
        flush_strip(56, 24);

        strip_clear(bg, 24);
        strip_draw_str_med(8, 7, 24, "LICENSE: AGPL-3.0-OR-LATER", c2);
        flush_strip(84, 24);

        strip_clear(bg, 24);
        snprintf(line, sizeof(line), "BAROMETER: %s",
                 (baro_kind == 2U) ? "ENS220" : ((baro_kind == 1U) ? "BMP280" : "NONE"));
        strip_draw_str_med(8, 7, 24, line, c3);
        flush_strip(112, 24);

        strip_clear(bg, 24);
        if (s_rot_cfg < 0) {
            snprintf(line, sizeof(line), "ROTATION: AUTO");
        } else {
            snprintf(line, sizeof(line), "ROTATION: FIXED %u DEG", (unsigned)s_rot_cfg);
        }
        strip_draw_str_med(8, 7, 24, line, c3);
        flush_strip(140, 24);
    }

    if (d.draw_body || d.draw_dyn) {
        uint32_t up_h = up_s / 3600U;
        uint32_t up_m = (up_s % 3600U) / 60U;
        uint32_t up_r = up_s % 60U;
        strip_clear(bg, 24);
        if (up_h > 0U) {
            snprintf(line, sizeof(line), "UPTIME: %luH %02luM %02luS",
                     (unsigned long)up_h, (unsigned long)up_m, (unsigned long)up_r);
        } else {
            snprintf(line, sizeof(line), "UPTIME: %luM %02luS",
                     (unsigned long)up_m, (unsigned long)up_r);
        }
        strip_draw_str_med(8, 7, 24, line, rgb565(175, 195, 215));
        flush_strip(168, 24);
    }

    if (d.draw_body) {
        /* R1: all-uppercase 37x6 = 222 px @ x=9 avoids >240 px clip & lowercase d/h/m/s unit glyphs */
        strip_clear(rgb565(0, 0, 0), 22);
        strip_draw_str(9, 2, 22, T3_SOURCE_UPPER, rgb565(135, 180, 218), 1);
        strip_draw_str_med(24, 11, 22, "OPEN-ATORCH-T3 INSPIRED", rgb565(110, 130, 155));
        flush_strip(192, 22);

        draw_footer("MENU", "HELP", "NEXT");
    }
}

/* --- Page: HELP (3x3 Touch Matrix) & HELP_TOPIC (Scrollable Leaf Viewer) --- */

static const u16 s_help_accents[9] = {
    0x2F5F, 0x3F8F, 0xFDE6,
    0x7E9F, 0xFB6B, 0xFBDA,
    0xFB1C, 0x47F2, 0x2F5F,
};

static void help_tile_rect_3x3(int idx, int *x0, int *y0)
{
    static const int xs[3] = { 4, 82, 160 };
    static const int ys[3] = { 24, 88, 152 };
    *x0 = xs[idx % 3];
    *y0 = ys[(idx / 3) % 3];
}

static int help_hit_3x3(int x, int y)
{
    if (y < 24 || y >= 214) return -1;
    int col = (x < 80) ? 0 : ((x < 158) ? 1 : 2);
    int row = (y < 86) ? 0 : ((y < 150) ? 1 : 2);
    return row * 3 + col;
}

static void draw_help_tile(int idx, int inverted)
{
    char id[16], title[24];
    if (t3_help_topic_info(idx, id, sizeof(id), title, sizeof(title)) != 0) return;
    int x0 = 0, y0 = 0;
    help_tile_rect_3x3(idx, &x0, &y0);
    const int TW = 76, TH = 62; /* 4,712 px <= 5,760 px s_strip: single DMA call */
    u16 acc = theme_col(s_help_accents[idx % 9]);
    u16 fill = inverted ? acc : rgb565(14, 24, 40);
    u16 bdr  = inverted ? acc : rgb565(32, 48, 70);
    u16 tcol = inverted ? rgb565(8, 14, 24) : rgb565(238, 244, 255);
    u16 scol = inverted ? rgb565(16, 28, 44) : rgb565(140, 175, 205);

    for (int i = 0; i < TW * TH; i++) s_strip[i] = fill;
    strip_fill_rect_w(0, 0, TW, 1, TW, TH, bdr);
    strip_fill_rect_w(0, TH - 1, TW, 1, TW, TH, bdr);
    strip_fill_rect_w(0, 0, 1, TH, TW, TH, bdr);
    strip_fill_rect_w(TW - 1, 0, 1, TH, TW, TH, bdr);
    if (!inverted) {
        strip_fill_rect_w(0, 0, TW, 4, TW, TH, acc);
    }

    char up_id[16];
    size_t n = 0U;
    for (; id[n] != '\0' && n < sizeof(up_id) - 1U; n++) {
        char c = id[n];
        up_id[n] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    up_id[n] = '\0';

    int iw = (int)n * 12 - 2;
    int ix = (TW - iw) / 2;
    if (ix < 3) ix = 3;
    strip_draw_str_w(ix, 14, TW, TH, up_id, tcol, 2);

    size_t tl = strlen(title);
    if (tl > 11U) title[11] = '\0';
    int tw = (int)strlen(title) * 6 - 1;
    int tx = (TW - tw) / 2;
    if (tx < 3) tx = 3;
    strip_draw_str_w(tx, 39, TW, TH, title, scol, 1);

    flush_rect_packed(x0, y0, TW, TH);
}

static __attribute__((noinline)) void render_help(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_HELP,
                                       ui_top_sig(snap, ble), (uint64_t)s_rot_active, 0ULL, force_full);
    if (d.draw_top) {
        draw_top_bar("HELP", snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;
    int cnt = t3_help_topic_count();
    if (cnt > 9) cnt = 9;
    for (int i = 0; i < cnt; i++) {
        draw_help_tile(i, 0);
    }
    draw_footer("MENU", "HOME", "ABOUT");
}

static void help_load_active_topic(void)
{
    int n = t3_help_render_topic((int)s_help_topic_idx,
                                 s_ui_scratch.help.lines,
                                 s_ui_scratch.help.style,
                                 T3_HELP_MAX_LINES,
                                 T3_HELP_COLS);
    s_ui_scratch.help.line_count = (n > 0) ? (uint8_t)n : 0U;
    uint8_t max_scr = (s_ui_scratch.help.line_count > 12U)
                          ? (uint8_t)(s_ui_scratch.help.line_count - 12U)
                          : 0U;
    if (s_help_scroll > max_scr) s_help_scroll = max_scr;
}

static void help_scroll_by(int delta)
{
    int tot = (int)s_ui_scratch.help.line_count;
    int cur = (int)s_help_scroll;
    int nxt = cur + delta;
    int max_scr = (tot > 12) ? (tot - 12) : 0;
    if (nxt < 0) nxt = 0;
    if (nxt > max_scr) nxt = max_scr;
    if (nxt != cur) {
        s_help_scroll = (uint8_t)nxt;
        t3_ui_cache_invalidate(&s_ui_cache);
        s_need_redraw = 1;
    }
}

static __attribute__((noinline)) void render_help_topic(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    uint8_t diag_on = t3_sampler_diag_is_unlocked() ? 1U : 0U;
    uint64_t bsig = ((uint64_t)s_help_topic_idx) |
                    ((uint64_t)s_help_scroll << 8) |
                    ((uint64_t)diag_on << 16);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_HELP_TOPIC,
                                       ui_top_sig(snap, ble), bsig, 0ULL, force_full);
    if (!d.draw_top && !d.draw_body) return;

    if (d.draw_body) {
        help_load_active_topic();
    }

    int tot   = (int)s_ui_scratch.help.line_count;
    int pages = (tot + 11) / 12;
    if (pages < 1) pages = 1;
    int cur_p = ((int)s_help_scroll / 12) + 1;
    if (cur_p > pages) cur_p = pages;

    if (d.draw_top) {
        char title[16];
        char rbuf[16];
        if (t3_help_topic_info((int)s_help_topic_idx, NULL, 0U, title, sizeof(title)) != 0) {
            snprintf(title, sizeof(title), "HELP");
        }
        snprintf(rbuf, sizeof(rbuf), "%d/%d", cur_p, pages);
        draw_top_bar_ext(title, rbuf, snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;

    const u16 bg_even = rgb565(6, 12, 22);
    const u16 bg_odd  = rgb565(10, 18, 32);
    const u16 c_head  = rgb565(46, 232, 255);
    const u16 c_code  = rgb565(255, 200, 80);
    const u16 c_bold  = rgb565(245, 250, 255);
    const u16 c_body  = rgb565(188, 204, 222);

    int thumb_y0 = 24, thumb_h = 192;
    if (tot > 12) {
        thumb_h = (192 * 12) / tot;
        if (thumb_h < 14) thumb_h = 14;
        int max_scr = tot - 12;
        thumb_y0 = 24 + ((192 - thumb_h) * (int)s_help_scroll) / max_scr;
    }

    for (int row = 0; row < 12; row++) {
        int y = 24 + row * 16;
        int lidx = (int)s_help_scroll + row;
        u16 bg = (row & 1) ? bg_odd : bg_even;
        strip_clear(bg, 16);
        if (lidx < tot) {
            uint8_t sty = s_ui_scratch.help.style[lidx];
            u16 fg = (sty == T3_HELP_STY_HEAD) ? c_head
                   : ((sty == T3_HELP_STY_CODE) ? c_code
                   : ((sty == T3_HELP_STY_BOLD) ? c_bold : c_body));
            strip_draw_str(6, 4, 16, s_ui_scratch.help.lines[lidx], fg, 1);
        }
        /* Subtle right-edge scroll thumb bar (x = 235..237) */
        if (tot > 12) {
            strip_fill_rect(235, 0, 3, 16, 16, rgb565(24, 38, 56));
            int ov0 = (thumb_y0 > y) ? thumb_y0 : y;
            int ov1 = (thumb_y0 + thumb_h < y + 16) ? (thumb_y0 + thumb_h) : (y + 16);
            if (ov1 > ov0) {
                strip_fill_rect(235, ov0 - y, 3, ov1 - ov0, 16, c_head);
            }
        }
        flush_strip(y, 16);
    }
    draw_footer("TOPICS", "PREV", "NEXT");
}

/* --- Page: DIAG (Lab Diagnostics — DIAGS build only; 5x7 scale-1 text) --- */

static void draw_diag_row(int y, const char *txt, u16 fg, int alt)
{
    u16 bg = alt ? rgb565(12, 20, 34) : rgb565(6, 12, 22);
    strip_clear(bg, 16);
    strip_draw_str(6, 4, 16, txt, fg, 1);
    flush_strip(y, 16);
}

static __attribute__((noinline)) void render_diag(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble)
{
    char line[44];
    const t3_sensor_inventory_t *inv = t3_bsp_get_inventory();
    t3_vib_state_t vib;
    t3_mic_state_t mic;
    t3_sampler_vib_get_info(&vib, NULL);
    t3_sampler_mic_get_info(&mic);

    uint32_t rx_b = t3_ble_scpi_get_rx_bytes();
    uint32_t tx_b = t3_ble_scpi_get_tx_bytes();
    uint32_t cap_hwm = 0U, cap_ovr = 0U;
    t3_audio_diag_get_ring_stats(&cap_hwm, &cap_ovr);
    int trc[4] = { -1, -1, -1, -1 };
    t3_app_get_task_rcs(trc);

    draw_top_bar("DIAG", snap, ble);

    u16 c_cy = rgb565(46, 232, 255);
    u16 c_wh = rgb565(220, 232, 244);
    u16 c_gr = rgb565(56, 240, 120);
    u16 c_am = rgb565(255, 190, 48);

    snprintf(line, sizeof(line), "BLE:T3_MTR MTU:%u NTF:%u R:%u",
             (unsigned)ble->mtu, ble->notify_en ? 1U : 0U, (unsigned)s_rot_active);
    draw_diag_row(24, line, c_cy, 0);

    snprintf(line, sizeof(line), "RX:%lu TX:%lu AVG:%u",
             (unsigned long)rx_b, (unsigned long)tx_b, (unsigned)snap->ina_avg_count);
    draw_diag_row(40, line, c_cy, 1);

    snprintf(line, sizeof(line), "INA:%s(0X%04X) SC7:%s BARO:%s",
             (inv && inv->ina226_ok) ? "OK" : "--",
             inv ? (unsigned)inv->ina226_die_id : 0U,
             (inv && inv->sc7a20_ok) ? "OK" : "--",
             (inv && inv->ens220_ok) ? "ENS" : ((inv && inv->bmp280_ok) ? "BMP" : "--"));
    draw_diag_row(56, line, c_gr, 0);

    snprintf(line, sizeof(line), "ACC X:%d Y:%d Z:%d",
             (int)snap->accel_x, (int)snap->accel_y, (int)snap->accel_z);
    draw_diag_row(72, line, c_wh, 1);

    snprintf(line, sizeof(line), "UP:%luS SEQ:%lu LMAX:%uMS",
             (unsigned long)(snap->timestamp_ms / 1000U), (unsigned long)snap->seq,
             (unsigned)snap->max_loop_ms);
    draw_diag_row(88, line, c_wh, 0);

    snprintf(line, sizeof(line), "HEAP:%lu/%lu MIN:%lu",
             (unsigned long)snap->heap_free_b, (unsigned long)snap->heap_total_b,
             (unsigned long)snap->heap_min_free_sampled);
    draw_diag_row(104, line, c_am, 1);

    snprintf(line, sizeof(line), "VIB OVR:%lu  MIC TR:%lu",
             (unsigned long)vib.ovrn_cnt, (unsigned long)mic.transitions);
    draw_diag_row(120, line, c_wh, 0);

    snprintf(line, sizeof(line), "DRAW:%lu SPEC:%lu",
             (unsigned long)s_draw_count, (unsigned long)s_spec_frame_cnt);
    draw_diag_row(136, line, c_wh, 1);

    snprintf(line, sizeof(line), "FRM:%lu/%luUS",
             (unsigned long)s_frame_last_us, (unsigned long)s_frame_max_us);
    draw_diag_row(152, line, c_gr, 0);

    snprintf(line, sizeof(line), "TAP:%lu/%luUS",
             (unsigned long)s_tap_lat_last_us, (unsigned long)s_tap_lat_max_us);
    draw_diag_row(168, line, c_gr, 1);

    snprintf(line, sizeof(line), "CAP HWM:%lu OVR:%lu CLK_RE:%lu",
             (unsigned long)cap_hwm, (unsigned long)cap_ovr,
             (unsigned long)s_lcd_clk_reapply);
    draw_diag_row(184, line, c_am, 0);

    char load_t[16];
    t3_time_format_dhms((uint64_t)snap->active_time_ms, load_t, sizeof(load_t));
    snprintf(line, sizeof(line), "TRC:%d/%d/%d/%d LOAD:%s",
             trc[0], trc[1], trc[2], trc[3], load_t);
    draw_diag_row(200, line, c_wh, 1);

    draw_footer("MENU", "HOME", "NEXT");
}

/* --- Settings Card Helper --- */

static void draw_compact_card(int y, const char *title, const char *sub, u16 accent)
{
    u16 bg = rgb565(14, 24, 40);
    strip_clear(bg, 18);
    strip_fill_rect(0, 0, 5, 18, 18, accent);
    strip_draw_str(12, 2, 18, title, rgb565(235, 242, 255), 2);
    flush_strip(y, 18);

    strip_clear(bg, 13);
    strip_fill_rect(0, 0, 5, 13, 13, accent);
    strip_draw_str_med(12, 1, 13, sub, rgb565(150, 175, 205));
    strip_fill_rect(0, 12, DISP_W, 1, 13, rgb565(32, 48, 70));
    flush_strip(y + 18, 13);
}

/* Two half-width tap targets sharing one compact-card row (split at x = 120). */
static void draw_compact_card_pair(int y, const char *lt, const char *ls, u16 la,
                                   const char *rt, const char *rs, u16 ra)
{
    const int HX = DISP_W / 2;
    u16 bg = rgb565(14, 24, 40), tc = rgb565(235, 242, 255), sc = rgb565(150, 175, 205);
    strip_clear(bg, 18);
    strip_fill_rect(0, 0, 5, 18, 18, la);
    strip_fill_rect(HX, 0, 5, 18, 18, ra);
    strip_draw_str(12, 2, 18, lt, tc, 2);
    strip_draw_str(HX + 12, 2, 18, rt, tc, 2);
    flush_strip(y, 18);

    strip_clear(bg, 13);
    strip_fill_rect(0, 0, 5, 13, 13, la);
    strip_fill_rect(HX, 0, 5, 13, 13, ra);
    strip_draw_str_med(12, 1, 13, ls, sc);
    strip_draw_str_med(HX + 12, 1, 13, rs, sc);
    strip_fill_rect(0, 12, DISP_W, 1, 13, rgb565(32, 48, 70));
    flush_strip(y + 18, 13);
}

/* --- Phase 2f: Menu & Sub-menu Tile Grid Renderer (MENU 2x3, GRAPHS 2x3, VIBMENU 2x2) --- */

typedef struct {
    const char *title;
    const char *hint;
    u16         accent;
    uint8_t     is_back;
} menu_tile_t;

static void draw_single_tile(int x0, int y0, int th, const menu_tile_t *t,
                             int tall_title, int inverted)
{
    const int TW = 118;
    const u16 accent = theme_col(t->accent);
    u16 fill, bdr, tcol, hcol;
    int has_bar;
    if (inverted) {
        fill    = t->is_back ? rgb565(100, 120, 145) : accent;
        bdr     = fill;
        tcol    = rgb565(8, 14, 24);
        hcol    = rgb565(16, 28, 44);
        has_bar = 0;
    } else {
        fill    = t->is_back ? rgb565(8, 14, 24) : rgb565(14, 24, 40);
        bdr     = rgb565(32, 48, 70);
        tcol    = t->is_back ? rgb565(150, 175, 205) : rgb565(238, 244, 255);
        hcol    = rgb565(150, 175, 205);
        has_bar = t->is_back ? 0 : 1;
    }

    int ty = tall_title ? 23 : 16;
    int t_sy = tall_title ? 3 : 2;
    int t_h = 7 * t_sy;
    int hy = tall_title ? 61 : 41; /* 7x10 glyph bottom = hy+9 -> ~70 (2x2) / ~50 (2x3) */
    int hw = (int)strlen(t->hint) * 8 - 1;
    int hx = (8 + hw <= TW - 3) ? 8 : ((TW - hw) / 2);
    if (hx < 2) hx = 2;

    for (int ly = 0; ly < th; ly += STRIP_H) {
        int sh = (ly + STRIP_H <= th) ? STRIP_H : (th - ly);
        for (int i = 0; i < TW * sh; i++) s_strip[i] = fill;
        /* 1 px outer border */
        if (ly == 0) strip_fill_rect_w(0, 0, TW, 1, TW, sh, bdr);
        if (ly + sh == th) strip_fill_rect_w(0, sh - 1, TW, 1, TW, sh, bdr);
        strip_fill_rect_w(0, 0, 1, sh, TW, sh, bdr);
        strip_fill_rect_w(TW - 1, 0, 1, sh, TW, sh, bdr);
        /* 4 px top accent bar */
        if (has_bar && ly < 4) {
            int bh = (4 - ly < sh) ? (4 - ly) : sh;
            strip_fill_rect_w(0, 0, TW, bh, TW, sh, accent);
        }
        /* Title */
        if (ty + t_h > ly && ty < ly + sh) {
            strip_draw_str_w_xy(8, ty - ly, TW, sh, t->title, tcol, 2, t_sy);
        }
        /* Hint (7x10) */
        if (hy + 10 > ly && hy < ly + sh) {
            strip_draw_str_med_w(hx, hy - ly, TW, sh, t->hint, hcol);
        }
        flush_rect_packed(x0, y0 + ly, TW, sh);
    }
}

static const menu_tile_t s_menu_tiles[6] = {
    { "GRAPHS",   "V I P USB RIPP", 0x3F8F, 0 }, /* rgb(56,240,120) green */
    { "VIB/IMU",  "GRAPH LVL ATT",  0xFDE6, 0 }, /* rgb(255,190,48) amber */
    { "MIC",      "DB GAIN ZONES",  0x2F5F, 0 }, /* rgb(46,232,255) cyan */
    { "SPECTRUM", "FFT WATERFALL",  0xFB6B, 0 }, /* rgb(255,110,90) coral */
    { "BARO",     "HPA ALT QNH",    0x7E9F, 0 }, /* rgb(120,210,255) light blue */
    { "SETTINGS", "THEME ROT AVG",  0xFBDA, 0 }, /* rgb(255,120,210) pink */
};

static const menu_tile_t s_graphs_tiles[6] = {
    { "V + I",    "VOLT + CURRENT", 0xFDE6, 0 }, /* amber */
    { "V + P",    "VOLT + POWER",   0x3F8F, 0 }, /* green */
    { "I + P",    "CURRENT+POWER",  0x2F5F, 0 }, /* cyan */
    { "USB/TEMP", "D+ D- NTC",      0xFB1C, 0 }, /* rgb(255,96,230) magenta */
    { "RIPPLE",   "WAVE + EST HZ",  0x47F2, 0 }, /* rgb(64,255,144) mint green */
    { "BACK",     "TO MENU",        0x0000, 1 }, /* dark back tile, no accent */
};

static const menu_tile_t s_vibmenu_tiles[4] = {
    { "VIB",      "400HZ GRAPH",    0xFDE6, 0 }, /* amber */
    { "VIB SET",  "RANGE, THR",     0xFDE6, 0 }, /* amber */
    { "LEVEL",    "2D, TILT",       0x2F5F, 0 }, /* cyan */
    { "ATTITUDE", "3D VIEW",        0x2F5F, 0 }, /* cyan */
};

static void tile_rect_2x3(int idx, int *x0, int *y0)
{
    static const int ys[3] = { 24, 88, 152 };
    *x0 = (idx & 1) ? 122 : 0;
    *y0 = ys[(idx >> 1) % 3];
}

static void tile_rect_2x2(int idx, int *x0, int *y0)
{
    static const int ys[2] = { 24, 121 };
    *x0 = (idx & 1) ? 122 : 0;
    *y0 = ys[(idx >> 1) & 1];
}

static void flash_tile_feedback(int idx, const menu_tile_t *tbl, int is_2x2)
{
    int x0 = 0, y0 = 0;
    if (is_2x2) tile_rect_2x2(idx, &x0, &y0);
    else        tile_rect_2x3(idx, &x0, &y0);
    t3_ui_cache_invalidate(&s_ui_cache);
    unsigned long tf0 = jiffies_usec();
    draw_single_tile(x0, y0, is_2x2 ? 94 : 62, &tbl[idx], is_2x2, 1);
    s_tile_fb_us = ui_elapsed_us(tf0);
}

static void render_tile_page(ui_page_t page, const char *title,
                             const menu_tile_t *tiles, int count, int is_2x2,
                             const char *fl, const char *fm, const char *fr,
                             const t3_meas_snapshot_t *snap,
                             const t3_ble_link_info_t *ble, int force_full)
{
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)page,
                                       ui_top_sig(snap, ble), (uint64_t)s_rot_active, 0ULL, force_full);
    if (d.draw_top) {
        draw_top_bar(title, snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;
    for (int i = 0; i < count; i++) {
        int x0 = 0, y0 = 0;
        if (is_2x2) tile_rect_2x2(i, &x0, &y0);
        else        tile_rect_2x3(i, &x0, &y0);
        draw_single_tile(x0, y0, is_2x2 ? 94 : 62, &tiles[i], is_2x2, 0);
    }
    draw_footer(fl, fm, fr);
}

static __attribute__((noinline)) void render_menu(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    render_tile_page(PAGE_MENU, "MENU", s_menu_tiles, 6, 0,
                     "HOME", "ABOUT", "NEXT", snap, ble, force_full);
}

static __attribute__((noinline)) void render_graphs_menu(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    render_tile_page(PAGE_GRAPHS, "GRAPHS", s_graphs_tiles, 6, 0,
                     "MENU", "HOME", "NEXT", snap, ble, force_full);
}

static __attribute__((noinline)) void render_vibmenu(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    render_tile_page(PAGE_VIBMENU, "VIB/IMU", s_vibmenu_tiles, 4, 1,
                     "MENU", "HOME", "NEXT", snap, ble, force_full);
}

static __attribute__((noinline)) void render_settings(const t3_meas_snapshot_t *snap, const t3_ble_link_info_t *ble, int force_full)
{
    uint32_t ota_rem = 0U;
    uint8_t ota_armed = t3_ui_is_ota_armed(&ota_rem);
    uint8_t acl_esc = (t3_sampler_ble_acl_is_enabled() && !ble->connected) ? 1U : 0U;
    uint8_t i_rev = t3_sampler_get_curr_reverse();
    uint8_t i_rev_auto = (t3_sampler_get_curr_rev_mode() == T3_I_REV_AUTO) ? 1U : 0U;
    uint8_t i_rev_unk = (i_rev_auto && t3_sampler_get_board() == T3_BOARD_UNKNOWN) ? 1U : 0U;
    uint64_t bsig = ((uint64_t)(uint16_t)s_rot_cfg) |
                    ((uint64_t)(s_rot_active & 0x1FFU) << 16) |
                    ((uint64_t)snap->ina_avg_count << 32) |
                    ((uint64_t)ota_armed << 48) |
                    ((uint64_t)acl_esc << 49) |
                    ((uint64_t)i_rev << 50) |
                    ((uint64_t)i_rev_auto << 51) |
                    ((uint64_t)i_rev_unk << 52);
    t3_ui_dirty_t d = t3_ui_cache_eval(&s_ui_cache, (uint8_t)PAGE_SETTINGS,
                                       ui_top_sig(snap, ble), bsig,
                                       ota_armed ? (uint64_t)ota_rem : 0ULL, force_full);
    if (d.draw_top) {
        draw_top_bar("SET", snap, ble);
    }
    if (!d.draw_body && !d.draw_dyn) return;

    char sub[36];
    if (s_rot_cfg < 0) {
        snprintf(sub, sizeof(sub), "AUTO %u DEG", (unsigned)s_rot_active);
    } else {
        snprintf(sub, sizeof(sub), "FIXED %u DEG", (unsigned)s_rot_cfg);
    }
    draw_compact_card_pair(22, "ROTATION", sub, rgb565(46, 232, 255),
                               "DISPLAY",  "THEME, FONT", rgb565(255, 96, 230));
    snprintf(sub, sizeof(sub), "CURRENT AVG: %u SAMPLES", (unsigned)snap->ina_avg_count);
    draw_compact_card(54,  "INA226 AVG",   sub,                          rgb565(255, 190, 48));
    draw_compact_card_pair(86, "ZERO I",  "SET 0A OFFSET", rgb565(56, 240, 120),
                               "REVERSE", i_rev_unk  ? "AUTO: UNKNOWN" :
                                          i_rev_auto ? (i_rev ? "AUTO: ON" : "AUTO: OFF")
                                                     : (i_rev ? "FIXED: ON" : "FIXED: OFF"),
                               i_rev_unk ? rgb565(255, 190, 48) :
                               i_rev ? rgb565(56, 240, 120) : rgb565(180, 195, 215));
    draw_compact_card(118, "RESET STATS",  "CLEAR AH, WH, TIME, GRAPHS", rgb565(255, 110, 90));
    if (acl_esc) {
        draw_compact_card(150, "OTA ARM", "ACL ON - TAP CLR ACL", rgb565(255, 190, 48));
    } else if (ota_armed) {
        snprintf(sub, sizeof(sub), "ARMED (%uS) - TAP DISARM", (unsigned)ota_rem);
        draw_compact_card(150, "OTA ARM", sub, rgb565(56, 240, 120));
    } else {
        draw_compact_card(150, "OTA ARM", "DISARMED (TAP 5M ARM)", rgb565(180, 195, 215));
    }
    draw_compact_card(182, "DIAGNOSTICS",  "BLE, HEAP, SENSORS, TIMING", rgb565(255, 72, 72));
    draw_footer("MENU", "HOME", "NEXT");
}

/* --- Page navigation & input handling --- */

/* Conditions under which current must not be zeroed from the screen or keys. */
static uint8_t zero_dlg_blocked(void)
{
    uint8_t pop_active = 0U;
    (void)t3_sampler_popup_get_status(&pop_active, NULL, NULL);
    return (pop_active || s_ota_committing_ui || t3_sampler_get_lock_mask() != T3_LOCK_NONE) ? 1U : 0U;
}

static void zero_dlg_open(void)
{
    if (t3_zdlg_open(&s_zdlg, zero_dlg_blocked(), (uint32_t)jiffies_msec())) {
        (void)t3_sampler_adv_dismiss();
        s_need_redraw = 1;
    }
}

/* Taps, swipes and synthetic keys: can cancel, never confirm */
static void zero_dlg_input(t3_zdlg_in_t in, uint32_t press_ms)
{
    t3_zdlg_input(&s_zdlg, in, zero_dlg_blocked(), press_ms, (uint32_t)jiffies_msec());
}

static void zero_dlg_hold_step(uint8_t held)
{
    if (t3_zdlg_hold_step(&s_zdlg, held, zero_dlg_blocked(), (uint32_t)jiffies_msec())) {
        t3_sampler_zero_current();
    }
}

static void zero_dlg_touch(int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint32_t press_ms)
{
    /* A button counts only if the finger went down and up on it; anything else is "elsewhere" */
    t3_zdlg_in_t in = t3_zdlg_hit(x1, y1);
    if (in != t3_zdlg_hit(x2, y2)) in = T3_ZDLG_IN_OTHER;
    zero_dlg_input(in, press_ms);
}

static void graph_clear_hold_local(void)
{
    s_graph_hold_reset_req = 0U;
    s_graph_hold           = 0U;
    s_graph_cache_valid    = 0U;
    s_graph_cursor_col     = T3_GRAPH_COLS / 2U;
    if (is_graph_hist_page(s_page)) {
        vGraphValCacheSetHold(&s_ui_graph.cache, false);
    }
}

static void graph_toggle_hold(void)
{
    if (s_graph_hold) {
        s_graph_hold = 0U;
        if (s_graph_cache_valid) {
            vGraphValCacheSetHold(&s_ui_graph.cache, false);
        }
    } else {
        s_graph_hold       = 1U;
        s_graph_cursor_col = T3_GRAPH_COLS / 2U;
        if (s_graph_cache_valid) {
            vGraphValCacheSetHold(&s_ui_graph.cache, true);
        }
    }
    s_need_redraw = 1;
}

static void set_page(ui_page_t p)
{
    (void)t3_zdlg_cancel(&s_zdlg);
    if (p >= PAGE_COUNT) p = PAGE_HOME;
    if (s_page != p) {
        ui_page_t prev = s_page;
        graph_clear_hold_local();
        s_page = p;
        s_need_full_clear = 1;
        t3_ui_cache_invalidate(&s_ui_cache);
        t3_audio_set_spec_active((p == PAGE_SPEC) ? 1U : 0U);
        if (p == PAGE_ATT) {
            s_att_ui.rot_locked     = 1U;
            s_att_ui.locked_rot     = s_rot_active;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_pip_valid = 0U;
            s_att_ui.prev_badge     = 0xFFU;
            s_att_ui.rd_div         = 0U;
            t3_sampler_att_set_view(1U, s_rot_active);
        } else if (prev == PAGE_ATT) {
            s_att_ui.rot_locked = 0U;
            t3_sampler_att_set_view(0U, s_rot_active);
        }
        if (p == PAGE_SPEC) {
            memset(&s_ui_scratch.spec, 0, sizeof(s_ui_scratch.spec));
            s_wf_head = 0U;
            s_spec_last_seq = 0U;
            s_spec_frame_cnt = 0U;
        }
        if (p == PAGE_HELP_TOPIC) {
            s_help_scroll = 0U;
        }
        t3_ui_reset_timing_stats();
    }
}

void t3_ui_reset_timing_stats(void)
{
    s_frame_last_us   = 0U;
    s_frame_min_us    = 0xFFFFFFFFU;
    s_frame_max_us    = 0U;
    s_tap_lat_last_us = 0U;
    s_tap_lat_min_us  = 0xFFFFFFFFU;
    s_tap_lat_max_us  = 0U;
}

static void cycle_page(int delta)
{
    static const ui_page_t ring[] = {
        PAGE_HOME, PAGE_GRAPH_VI, PAGE_GRAPH_VP, PAGE_GRAPH_IP,
        PAGE_GRAPH_USB, PAGE_GRAPH_RIPP, PAGE_GRAPH_VIB, PAGE_ATT, PAGE_GRAPH_MIC,
        PAGE_SPEC, PAGE_BARO, PAGE_ABOUT, PAGE_HELP
        , PAGE_DIAG
    };
    const int N = (int)(sizeof(ring) / sizeof(ring[0]));
    int idx = 0;
    for (int i = 0; i < N; i++) {
        if (ring[i] == s_page) { idx = i; break; }
    }
    idx = (idx + delta + N) % N;
    set_page(ring[idx]);
}

static void cycle_rotation_setting(void)
{
    int16_t cur = s_rot_cfg;
    int16_t nxt = -1;
    if (cur < 0)        nxt = 0;
    else if (cur == 0)  nxt = 90;
    else if (cur == 90) nxt = 180;
    else if (cur == 180)nxt = 270;
    else                nxt = -1;
    /* P3-M6: route through sampler setter so s_diag_rot_active is cleared cleanly */
    (void)t3_sampler_set_rotation(nxt);
}

static void cycle_avg_setting(void)
{
    uint16_t cur = t3_sampler_get_avg_count();
    uint16_t nxt = 4;
    if (cur == 1)       nxt = 4;
    else if (cur == 4)  nxt = 16;
    else if (cur == 16) nxt = 64;
    else if (cur == 64) nxt = 128;
    else                nxt = 1;
    /* P3-M5: give user C2-safe advisory feedback when active RATE > 100 Hz blocks higher AVG */
    if (t3_sampler_set_avg_count(nxt, T3_CFG_SRC_UI) == -221) {
        (void)t3_sampler_adv_show("AVG LOCKED BY RATE|LOWER RATE TO <=100HZ|OR SEND *RST",
                                  T3_DIAG_ADV_AUTO_MS, 1U);
    }
}

/* Order of a tap on HOME: HERO -> MINMAX -> BIG -> HERO */
static uint8_t next_home_layout(void)
{
    return (s_home_layout == T3_HOME_HERO) ? T3_HOME_MINMAX
         : (s_home_layout == T3_HOME_MINMAX) ? T3_HOME_BIG : T3_HOME_HERO;
}

static void handle_tap(int16_t x, int16_t y)
{
    /* Phase 2d: while operator popup is up, any tap ACKs and closes it without reaching page */
    if (t3_sampler_popup_ack()) {
        s_need_full_clear       = 1;
        s_att_ui.reticle_drawn  = 0U;
        s_att_ui.prev_tag_valid = 0U;
        t3_ui_cache_invalidate(&s_ui_cache);
        return;
    }
    if (s_zdlg.active) {
        zero_dlg_touch(x, y, x, y, (uint32_t)jiffies_msec());
        return;
    }
    /* P2b / C2: dismiss non-interfering advisory without touching operator ACK */
    if (t3_sampler_adv_dismiss()) {
        s_need_full_clear       = 1;
        s_att_ui.reticle_drawn  = 0U;
        s_att_ui.prev_tag_valid = 0U;
        t3_ui_cache_invalidate(&s_ui_cache);
        return;
    }
    /* Footer 3-zone touch bar (y >= 216; visual footer starts at y = 218) */
    if (y >= 216) {
        int zone = (x < 80) ? 0 : ((x < 160) ? 1 : 2);
        if (s_page == PAGE_HOME) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_GRAPH_VI);
            else zero_dlg_open();
        } else if (s_page == PAGE_MENU) {
            if (zone == 0) set_page(PAGE_HOME);
            else if (zone == 1) set_page(PAGE_ABOUT);
            else cycle_page(+1);
        } else if (s_page == PAGE_ABOUT) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_HELP);
            else cycle_page(+1);
        } else if (s_page == PAGE_HELP) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_HOME);
            else set_page(PAGE_ABOUT);
        } else if (s_page == PAGE_HELP_TOPIC) {
            if (zone == 0) set_page(PAGE_HELP);
            else if (zone == 1) help_scroll_by(-12);
            else help_scroll_by(+12);
        } else if (s_page == PAGE_GRAPHS || s_page == PAGE_VIBMENU ||
                   s_page == PAGE_SETTINGS
                   || s_page == PAGE_DIAG
                   ) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_HOME);
            else cycle_page(+1);
        } else if (s_page == PAGE_BARO) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) t3_sampler_zero_altitude();
            else cycle_page(+1);
        } else if (s_page == PAGE_GRAPH_VIB) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_CFG_VIB);
            else cycle_page(+1);
        } else if (s_page == PAGE_ATT) {
            if (zone == 0) {
                set_page(PAGE_MENU);
            } else if (zone == 1) {
                t3_att_state_t att;
                t3_sampler_att_get(&att);
                if (att.flags & T3_ATT_F_TARE_ACTIVE) {
                    t3_sampler_att_zero_clear();
                } else {
                    (void)t3_sampler_att_zero();
                }
                s_need_redraw = 1;
            } else {
                s_att_ui.mode_3d        = s_att_ui.mode_3d ? 0U : 1U;
                s_att_ui.reticle_drawn  = 0U;
                s_att_ui.prev_pip_valid = 0U;
                s_att_ui.prev_tag_valid = 0U;
                s_att_ui.prev_badge     = 0xFFU;
                s_need_redraw = 1;
            }
        } else if (s_page == PAGE_GRAPH_MIC) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_SPEC);
            else set_page(PAGE_CFG_MIC);
        } else if (s_page == PAGE_SPEC) {
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) set_page(PAGE_CFG_AUD);
            else cycle_page(+1);
        } else if (s_page == PAGE_CFG_VIB) {
            if (zone == 0) set_page(PAGE_GRAPH_VIB);
            else if (zone == 1) set_page(PAGE_MENU);
            else set_page(PAGE_CFG_MIC);
        } else if (s_page == PAGE_CFG_MIC) {
            if (zone == 0) set_page(PAGE_GRAPH_MIC);
            else if (zone == 1) set_page(PAGE_CFG_AUD);
            else set_page(PAGE_CFG_VIB);
        } else if (s_page == PAGE_CFG_AUD) {
            if (zone == 0) set_page(PAGE_SPEC);
            else if (zone == 1) set_page(PAGE_CFG_MIC);
            else set_page(PAGE_MENU);
        } else if (s_page == PAGE_CFG_DISP) {
            if (zone == 0) set_page(PAGE_SETTINGS);
            else if (zone == 1) set_page(PAGE_MENU);
            else set_page(PAGE_HOME);
        } else {
            /* Power / USB / Ripple graph pages */
            if (zone == 0) set_page(PAGE_MENU);
            else if (zone == 1) cycle_page(-1);
            else cycle_page(+1);
        }
        return;
    }

    /* Graph top-bar HOLD toggle (badge x=44..109 or right side x>=140, y<22) */
    if (is_graph_hist_page(s_page) && y < 22 && ((x >= 44 && x < 110) || x >= 140)) {
        graph_toggle_hold();
        return;
    }

    /* Graph plot canvas tap (y = 22..181):
     * - In HOLD: place cursor directly at tapped x (0..239)
     * - In LIVE on V+I/V+P/I+P: quick-cycle V+I -> V+P -> I+P */
    if (is_graph_hist_page(s_page) && y >= 22 && y < 182) {
        if (s_graph_hold) {
            int16_t cx = (x < 0) ? 0 : ((x >= DISP_W) ? (DISP_W - 1) : x);
            s_graph_cursor_col = (uint16_t)cx;
            s_need_redraw = 1;
            return;
        }
        if (s_page == PAGE_GRAPH_VI)      { set_page(PAGE_GRAPH_VP); return; }
        if (s_page == PAGE_GRAPH_VP)      { set_page(PAGE_GRAPH_IP); return; }
        if (s_page == PAGE_GRAPH_IP)      { set_page(PAGE_GRAPH_VI); return; }
    }

    /* Graph statistics panel (y = 182..215):
     * - '<' (x < 48) / '>' (x >= 192): step cursor +/-4 in HOLD, else wrap-step window 1..240s
     * - Center (48..191): toggle zero-copy HOLD <-> LIVE */
    if (is_graph_hist_page(s_page) && y >= 182 && y < 216) {
        if (x < 48) {
            if (s_graph_hold) {
                s_graph_cursor_col = (s_graph_cursor_col >= 4U) ? (uint16_t)(s_graph_cursor_col - 4U) : 0U;
            } else {
                s_twin_idx = (uint8_t)((s_twin_idx + T3_TWIN_COUNT - 1U) % T3_TWIN_COUNT);
            }
            s_need_redraw = 1;
            return;
        }
        if (x >= 192) {
            if (s_graph_hold) {
                uint16_t nxt = (uint16_t)(s_graph_cursor_col + 4U);
                s_graph_cursor_col = (nxt < T3_GRAPH_COLS) ? nxt : (T3_GRAPH_COLS - 1U);
            } else {
                s_twin_idx = (uint8_t)((s_twin_idx + 1U) % T3_TWIN_COUNT);
            }
            s_need_redraw = 1;
            return;
        }
        graph_toggle_hold();
        return;
    }

    /* SPEC canvas tap -> toggle Split+Waterfall (0) <-> Full-Height 64-Band (1) */
    if (s_page == PAGE_SPEC && y >= 22 && y < 214) {
        s_spec_mode = s_spec_mode ? 0U : 1U;
        s_need_full_clear = 1;
        return;
    }

    /* D14: HOME body tap (y = 22..213) steps HERO -> MINMAX -> BIG */
    if (s_page == PAGE_HOME && y >= 22 && y < 214) {
        (void)t3_ui_set_home_layout(next_home_layout(), 1U);
        return;
    }

    /* Page-specific content hitboxes */
    if (s_page == PAGE_MENU) {
        int idx = t3_menu_hit_2x3((int)x, (int)y);
        if (idx >= 0 && idx < 6) {
            static const ui_page_t targets[6] = {
                PAGE_GRAPHS, PAGE_VIBMENU, PAGE_GRAPH_MIC,
                PAGE_SPEC,   PAGE_BARO,    PAGE_SETTINGS
            };
            flash_tile_feedback(idx, s_menu_tiles, 0);
            set_page(targets[idx]);
        }
    } else if (s_page == PAGE_GRAPHS) {
        int idx = t3_menu_hit_2x3((int)x, (int)y);
        if (idx >= 0 && idx < 6) {
            static const ui_page_t targets[6] = {
                PAGE_GRAPH_VI,  PAGE_GRAPH_VP,   PAGE_GRAPH_IP,
                PAGE_GRAPH_USB, PAGE_GRAPH_RIPP, PAGE_MENU
            };
            flash_tile_feedback(idx, s_graphs_tiles, 0);
            set_page(targets[idx]);
        }
    } else if (s_page == PAGE_VIBMENU) {
        int idx = t3_menu_hit_2x2((int)x, (int)y);
        if (idx >= 0 && idx < 4) {
            flash_tile_feedback(idx, s_vibmenu_tiles, 1);
            if (idx == 0) {
                set_page(PAGE_GRAPH_VIB);
            } else if (idx == 1) {
                set_page(PAGE_CFG_VIB);
            } else if (idx == 2) {
                s_att_ui.mode_3d = 0U;
                set_page(PAGE_ATT);
            } else {
                s_att_ui.mode_3d = 1U;
                set_page(PAGE_ATT);
            }
        }
    } else if (s_page == PAGE_CFG_VIB) {
        t3_vib_state_t vib;
        t3_sampler_vib_get_info(&vib, NULL);
        if (y >= 26 && y < 70) {
            (void)t3_sampler_vib_set_state(vib.enabled ? 0U : 1U, T3_CFG_SRC_UI);
        } else if (y >= 72 && y < 116) {
            /* P6-05: [-] x<54, [+] x>=186, center is no-op */
            if (x < 54 || x >= 186) {
                static const int32_t ranges[4] = { 2, 4, 8, 16 };
                int idx = 0;
                for (int i = 0; i < 4; i++) {
                    if (ranges[i] == (int32_t)vib.range_g) { idx = i; break; }
                }
                idx = (x < 54) ? ((idx + 3) % 4) : ((idx + 1) % 4);
                if (ranges[idx] != (int32_t)vib.range_g) {
                    (void)t3_sampler_vib_set_range(ranges[idx], T3_CFG_SRC_UI);
                }
            }
        } else if (y >= 118 && y < 162) {
            if (x < 54 || x >= 186) {
                int32_t cur = (int32_t)vib.threshold_mg;
                int32_t step = (cur < 100) ? 10 : ((cur < 500) ? 20 : 100);
                int32_t max_t = (int32_t)(vib.range_g ? vib.range_g : 2U) * 1000;
                int32_t nxt = (x < 54) ? (cur - step) : (cur + step);
                if (nxt < (int32_t)T3_VIB_MIN_THRESH_MG) nxt = (int32_t)T3_VIB_MIN_THRESH_MG;
                if (nxt > max_t) nxt = max_t;
                if (nxt != cur) {
                    (void)t3_sampler_vib_set_threshold(nxt, T3_CFG_SRC_UI);
                }
            }
        }
    } else if (s_page == PAGE_CFG_MIC) {
        t3_mic_state_t mic;
        t3_sampler_mic_get_info(&mic);
        if (y >= 24 && y < 60) {
            (void)t3_sampler_mic_set_state(mic.enabled ? 0U : 1U, T3_CFG_SRC_UI);
        } else if (y >= 61 && y < 97) {
            if (x < 54 || x >= 186) {
                int32_t cur = (int32_t)mic.gain;
                int32_t nxt = cur + ((x < 54) ? -1 : +1);
                if (nxt < T3_MIC_MIN_GAIN) nxt = T3_MIC_MIN_GAIN;
                if (nxt > T3_MIC_MAX_GAIN) nxt = T3_MIC_MAX_GAIN;
                if (nxt != cur) {
                    (void)t3_sampler_mic_set_gain(nxt, T3_CFG_SRC_UI);
                }
            }
        } else if (y >= 98 && y < 134) {
            if (x < 54 || x >= 186) {
                int32_t cur = (int32_t)mic.low_dbrel;
                int32_t nxt = cur + ((x < 54) ? -5 : +5);
                if (nxt < T3_MIC_MIN_LEVEL_DBREL) nxt = T3_MIC_MIN_LEVEL_DBREL;
                if (nxt >= (int32_t)mic.high_dbrel) nxt = (int32_t)mic.high_dbrel - 1;
                if (nxt != cur) {
                    (void)t3_sampler_mic_set_low(nxt, T3_CFG_SRC_UI);
                }
            }
        } else if (y >= 135 && y < 171) {
            if (x < 54 || x >= 186) {
                int32_t cur = (int32_t)mic.high_dbrel;
                int32_t nxt = cur + ((x < 54) ? -5 : +5);
                if (nxt > T3_MIC_MAX_LEVEL_DBREL) nxt = T3_MIC_MAX_LEVEL_DBREL;
                if (nxt <= (int32_t)mic.low_dbrel) nxt = (int32_t)mic.low_dbrel + 1;
                if (nxt != cur) {
                    (void)t3_sampler_mic_set_high(nxt, T3_CFG_SRC_UI);
                }
            }
        } else if (y >= 172 && y < 210) {
            if (x < 54) {
                int32_t nh = (mic.hyst_dbrel < 2) ? 2 : ((mic.hyst_dbrel < 5) ? 5 : 0);
                if (nh != (int32_t)mic.hyst_dbrel) {
                    (void)t3_sampler_mic_set_hyst(nh, T3_CFG_SRC_UI);
                }
            } else if (x >= 186) {
                int32_t nd = (mic.dwell_ms < 100U) ? 100 :
                             ((mic.dwell_ms < 300U) ? 300 :
                             ((mic.dwell_ms < 500U) ? 500 :
                             ((mic.dwell_ms < 1000U) ? 1000 : 100)));
                if (nd != (int32_t)mic.dwell_ms) {
                    (void)t3_sampler_mic_set_dwell(nd, T3_CFG_SRC_UI);
                }
            }
        }
    } else if (s_page == PAGE_CFG_DISP) {
        if (y >= 26 && y < 62) {
            /* [-] x<54, anywhere else = next theme */
            uint8_t t = s_theme;
            t = (x < 54) ? (uint8_t)((t + T3_THEME_COUNT - 1U) % T3_THEME_COUNT)
                         : (uint8_t)((t + 1U) % T3_THEME_COUNT);
            (void)t3_ui_set_theme(t, 1U);
        } else if (y >= 64 && y < 100) {
            (void)t3_ui_set_font((s_font == T3_FONT_SMOOTH) ? T3_FONT_PIXEL : T3_FONT_SMOOTH, 1U);
        } else if (y >= 102 && y < 138) {
            (void)t3_ui_set_home_layout(next_home_layout(), 1U);
        } else if (y >= 140 && y < 176) {
            (void)t3_ui_set_units(s_units ? 0U : 1U, 1U);
        }
    } else if (s_page == PAGE_CFG_AUD) {
        t3_mic_state_t mic;
        t3_sampler_mic_get_info(&mic);
        if (y >= 24 && y < 60) {
            /* Row 0: Local-only volatile REC ARM toggle (C1, P2-01) */
            uint32_t now_ms = (uint32_t)jiffies_msec();
            int did_arm = 0, did_disarm = 0;
            spin_lock(&s_arm_lock);
            uint8_t exp = 0U;
            if (t3_rec_arm_check(&s_rec_arm, now_ms, NULL, &exp)) {
                did_disarm = t3_rec_arm_disarm(&s_rec_arm);
            } else {
                did_arm = t3_rec_arm_set(&s_rec_arm, now_ms);
            }
            spin_unlock(&s_arm_lock);
            if (exp) {
                t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REC_DISARM",
                                           0, (int32_t)T3_REC_ARM_REASON_EXPIRY);
            }
            if (did_arm) {
                t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REC_ARM",
                                           1, (int32_t)T3_REC_ARM_REASON_TAP);
            } else if (did_disarm) {
                t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REC_DISARM",
                                           0, (int32_t)T3_REC_ARM_REASON_TAP);
            }
            s_need_redraw = 1;
        } else if (y >= 61 && y < 97) {
            /* Row 1: SAMPLE RATE stepper (8000..48000 Hz) */
            if (x < 54 || x >= 186) {
                static const int32_t sr_opts[9] = {
                    8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000
                };
                int idx = 3; /* default 16000 */
                for (int i = 0; i < 9; i++) {
                    if (sr_opts[i] == (int32_t)mic.sample_rate) { idx = i; break; }
                }
                if (x < 54) {
                    if (idx > 0) idx--;
                } else {
                    if (idx < 8) idx++;
                }
                if (sr_opts[idx] != (int32_t)mic.sample_rate) {
                    (void)t3_sampler_mic_set_srate(sr_opts[idx], T3_CFG_SRC_UI);
                }
                s_need_redraw = 1;
            }
        } else if (y >= 98 && y < 134) {
            /* Row 2: left < 54 steps FFT SIZE (64/128/256/512); right >= 186 toggles RECT/HANN */
            if (x < 54) {
                static const int32_t sz_opts[4] = { 64, 128, 256, 512 };
                int idx = 2;
                for (int i = 0; i < 4; i++) {
                    if (sz_opts[i] == (int32_t)mic.fft_size) { idx = i; break; }
                }
                idx = (idx + 1) & 3;
                (void)t3_sampler_mic_set_fft_size(sz_opts[idx], T3_CFG_SRC_UI);
                s_need_redraw = 1;
            } else if (x >= 186) {
                uint8_t nwin = (mic.fft_window == (uint8_t)T3_FFT_WIN_HANN)
                                   ? (uint8_t)T3_FFT_WIN_RECT
                                   : (uint8_t)T3_FFT_WIN_HANN;
                (void)t3_sampler_mic_set_fft_window(nwin, T3_CFG_SRC_UI);
                s_need_redraw = 1;
            }
        } else if (y >= 135 && y < 171) {
            /* Row 3: DC BLOCKER (DCC) stepper 0..15 */
            if (x < 54 || x >= 186) {
                int32_t cur = (int32_t)mic.dcc;
                int32_t nxt = cur + ((x < 54) ? -1 : +1);
                if (nxt < T3_MIC_MIN_DCC) nxt = T3_MIC_MIN_DCC;
                if (nxt > T3_MIC_MAX_DCC) nxt = T3_MIC_MAX_DCC;
                if (nxt != cur) {
                    (void)t3_sampler_mic_set_dcc(nxt, T3_CFG_SRC_UI);
                }
                s_need_redraw = 1;
            }
        }
    } else if (s_page == PAGE_HELP) {
        int idx = help_hit_3x3((int)x, (int)y);
        if (idx >= 0 && idx < t3_help_topic_count()) {
            t3_ui_cache_invalidate(&s_ui_cache);
            unsigned long tf0 = jiffies_usec();
            draw_help_tile(idx, 1);
            s_tile_fb_us = ui_elapsed_us(tf0);
            s_help_topic_idx = (uint8_t)idx;
            s_help_scroll    = 0U;
            set_page(PAGE_HELP_TOPIC);
        }
    } else if (s_page == PAGE_SETTINGS) {
        if (y >= 22 && y < 54) {
            if (x < DISP_W / 2) cycle_rotation_setting();
            else                set_page(PAGE_CFG_DISP);
        }
        else if (y >= 54 && y < 86)   cycle_avg_setting();
        else if (y >= 86 && y < 118) {
            if (x < DISP_W / 2) {
                zero_dlg_open();
            } else {
                t3_sampler_cycle_curr_reverse_local();
                t3_ui_cache_invalidate(&s_ui_cache);
                s_need_redraw = 1;
            }
        }
        else if (y >= 118 && y < 150) t3_sampler_reset_accumulators();
        else if (y >= 150 && y < 182) {
            t3_ble_link_info_t ble_now;
            t3_ble_scpi_get_link_info(&ble_now);
            if (t3_sampler_ble_acl_is_enabled() && !ble_now.connected) {
                t3_sampler_ble_acl_clear_local();
            } else {
                uint32_t now = (uint32_t)jiffies_msec();
                spin_lock(&s_arm_lock);
                if (s_ota_armed && (uint32_t)(now - s_ota_arm_ms) < T3_OTA_ARM_MS) {
                    s_ota_armed = 0U;
                } else {
                    s_ota_armed = 1U;
                    s_ota_arm_ms = now;
                }
                spin_unlock(&s_arm_lock);
            }
            t3_ui_cache_invalidate(&s_ui_cache);
            s_need_redraw = 1;
        } else if (y >= 182 && y < 214) set_page(PAGE_DIAG);
    }
}

static void handle_swipe(int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    if (s_pop_was_active) {
        if (t3_sampler_popup_ack()) {
            s_need_full_clear       = 1;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_tag_valid = 0U;
            t3_ui_cache_invalidate(&s_ui_cache);
        }
        return;
    }
    if (s_zdlg.active) {
        zero_dlg_input(T3_ZDLG_IN_OTHER, (uint32_t)jiffies_msec());
        return;
    }
    if (s_adv_was_active) {
        if (t3_sampler_adv_dismiss()) {
            s_need_full_clear       = 1;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_tag_valid = 0U;
            t3_ui_cache_invalidate(&s_ui_cache);
        }
        return;
    }
    int16_t dx = x2 - x1;
    int16_t dy = y2 - y1;
    int16_t adx = (dx < 0) ? -dx : dx;
    int16_t ady = (dy < 0) ? -dy : dy;
    if (s_page == PAGE_HELP_TOPIC && ady > 30 && ady > adx) {
        help_scroll_by((dy < 0) ? +12 : -12);
        return;
    }
    if (adx > 40 && adx > ady) {
        cycle_page((dx < 0) ? +1 : -1);
    }
}

/* real = 1 for a physical key, which can be held; 0 for a synthetic one */
static void handle_key_event(uint8_t key_mask, uint8_t real)
{
    if (key_mask == 3U) {
        (void)t3_zdlg_cancel(&s_zdlg);
        t3_bsp_enter_uboot();
    } else if (s_zdlg.active && key_mask == 2U && real) {
        (void)t3_zdlg_hold_start(&s_zdlg, T3_ZDLG_HOLD_KEY, zero_dlg_blocked(), (uint32_t)jiffies_msec());
    } else if (s_zdlg.active) {
        /* Dialog owns both keys: left = CANCEL (no page change), right only counts when held */
        zero_dlg_input((key_mask == 2U) ? T3_ZDLG_IN_CONFIRM : T3_ZDLG_IN_CANCEL,
                       (uint32_t)jiffies_msec());
    } else if (key_mask == 1U) {
        /* Left key: scroll up on HELP_TOPIC or cycle pages */
        if (s_page == PAGE_HELP_TOPIC) {
            help_scroll_by(-12);
        } else {
            cycle_page(+1);
        }
    } else if (key_mask == 2U) {
        /* Right key: context action */
        if (s_page == PAGE_HELP_TOPIC) {
            help_scroll_by(+12);
        } else if (s_page == PAGE_BARO) {
            t3_sampler_zero_altitude();
        } else if (s_page == PAGE_ATT) {
            t3_att_state_t att;
            t3_sampler_att_get(&att);
            if (att.flags & T3_ATT_F_TARE_ACTIVE) t3_sampler_att_zero_clear();
            else (void)t3_sampler_att_zero();
            s_need_redraw = 1;
        } else {
            zero_dlg_open();
        }
    }
}

static __attribute__((noinline)) void poll_inputs(void)
{
    /* 1. Hardware CST816D touch (D12 local lockout gated; DISPlay:TEXT ACK, C2 advisory dismiss,
     * and >= 3.0 s continuous screen touch hold emergency unlock always pass through). */
    s16 rx = 0, ry = 0;
    u8 pressed = 0;
    t3_bsp_get_touch(&rx, &ry, &pressed);
    if (pressed) {
        int16_t lx = 0, ly = 0;
        map_touch_xy(rx, ry, s_rot_active, &lx, &ly);
        uint32_t now_ms = (uint32_t)jiffies_msec();
        uint8_t lmask = t3_sampler_get_lock_mask();
        if (!s_tp_down) {
            s_tp_down    = 1;
            s_tp_start_x = lx;
            s_tp_start_y = ly;
            s_tp_in_zdlg = s_zdlg.active;
            s_tp_zero_hold = (s_zdlg.active && t3_zdlg_hit(lx, ly) == T3_ZDLG_IN_CONFIRM &&
                              t3_zdlg_hold_start(&s_zdlg, T3_ZDLG_HOLD_TOUCH, zero_dlg_blocked(), now_ms))
                                 ? 1U : 0U;
            s_att_ui.tp_down_ms    = now_ms;
            s_att_ui.tp_long_fired = 0U;
        } else if (lmask != T3_LOCK_NONE) {
            if (!s_pop_was_active && !s_att_ui.tp_long_fired &&
                (uint32_t)(now_ms - s_att_ui.tp_down_ms) >= T3_LOCK_HOLD_MS) {
                /* D12: >= 3.0 s continuous touch hold anywhere on screen clears REMOTE lock */
                (void)t3_sampler_lock_on_hold_3s();
                s_att_ui.tp_long_fired = 1U;
                s_need_redraw = 1;
            }
        } else if (!s_pop_was_active && s_page == PAGE_ATT && !s_att_ui.tp_long_fired &&
                   ly >= 214 && lx >= 80 && lx < 160 &&
                   (uint32_t)(now_ms - s_att_ui.tp_down_ms) >= 600U) {
            /* Long press on ZERO clears tare immediately and suppresses release tap */
            t3_sampler_att_zero_clear();
            s_att_ui.tp_long_fired = 1U;
            s_need_redraw = 1;
        }
        s_tp_last_x = lx;
        s_tp_last_y = ly;
        if (s_tp_zero_hold && s_zdlg.hold == T3_ZDLG_HOLD_TOUCH) {
            zero_dlg_hold_step((t3_zdlg_hit(lx, ly) == T3_ZDLG_IN_CONFIRM) ? 1U : 0U);
        }
    } else if (s_tp_down) {
        s_tp_down = 0;
        if (s_tp_zero_hold && s_zdlg.hold == T3_ZDLG_HOLD_TOUCH) {
            zero_dlg_hold_step(0U);
        }
        if (s_att_ui.tp_long_fired) {
            s_att_ui.tp_long_fired = 0U;
        } else if (s_tp_zero_hold) {
            /* Nothing more to do: the hold confirmed, or was reset and left the dialog open */
        } else if (s_tp_in_zdlg || (!s_pop_was_active && s_zdlg.active)) {
            /* The dialog consumes every touch that began or ended on it, also one that outlived
             * it (hold, timeout, popup), so nothing leaks to the page or popup underneath. */
            zero_dlg_touch(s_tp_start_x, s_tp_start_y, s_tp_last_x, s_tp_last_y, s_att_ui.tp_down_ms);
        } else if (!s_pop_was_active && !s_adv_was_active &&
                   t3_sampler_get_lock_mask() != T3_LOCK_NONE) {
            /* D12: block page-level tap/swipe while locked and show rate-limited C2 advisory */
            t3_sampler_lock_on_blocked_input();
        } else {
            int16_t dx = s_tp_last_x - s_tp_start_x;
            int16_t dy = s_tp_last_y - s_tp_start_y;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            if (dx > 40 || dy > 40) {
                handle_swipe(s_tp_start_x, s_tp_start_y, s_tp_last_x, s_tp_last_y);
            } else {
                handle_tap(s_tp_last_x, s_tp_last_y);
            }
        }
    }

    /* 2. Physical keys (PB07 right, PA11 left): L+R UBOOT chord is never locked out;
     * single L/R keys are blocked while D12 lockout is active. */
    static u32 s_prev_keys = 0;
    u32 keys = t3_bsp_scan_keys();
    u32 rising = keys & ~s_prev_keys;
    if (keys & s_prev_keys & (1U << 0)) {
        t3_zdlg_key_down(&s_zdlg, (uint32_t)jiffies_msec());
    }
    s_prev_keys = keys;
    if (rising) {
        u8 both = ((keys & (1U << 0)) && (keys & (1U << 1))) ? 1U : 0U;
        if (both) {
            handle_key_event(3U, 1U);
        } else if (t3_sampler_get_lock_mask() != T3_LOCK_NONE) {
            t3_sampler_lock_on_blocked_input();
        } else if (rising & (1U << 1)) {
            handle_key_event(1U, 1U);
        } else if (rising & (1U << 0)) {
            handle_key_event(2U, 1U);
        }
    }
    if (s_zdlg.hold == T3_ZDLG_HOLD_KEY) {
        zero_dlg_hold_step((keys & (1U << 0)) ? 1U : 0U); /* L+R has already closed the dialog */
    }

    /* 3. Gated DIAGS synthetic input queue */
    diag_ev_t ev;
    while (diag_pop(&ev)) {
        switch (ev.type) {
        case DIAG_EV_TAP:
            handle_tap(ev.x1, ev.y1);
            s_tap_enq_us  = ev.enq_us;
            s_tap_pending = 1U;
            s_need_redraw = 1;
            break;
        case DIAG_EV_SWIPE: handle_swipe(ev.x1, ev.y1, ev.x2, ev.y2); break;
        case DIAG_EV_KEY:   handle_key_event(ev.key_mask, 0U); break;
        case DIAG_EV_PAGE:  set_page(ev.page); break;
        default: break;
        }
    }
}

static __attribute__((noinline)) void ui_paint_ota_committing(void)
{
    u16 bg = rgb565_fixed(120, 12, 12);
    for (int y = 0; y < 88; y += 22) {
        strip_clear(bg, 22);
        flush_strip(y, 22);
    }
    strip_clear(bg, 22);
    strip_draw_str(30, 3, 22, "OTA COMMITTING", rgb565_fixed(255, 255, 255), 2);
    flush_strip(88, 22);
    strip_clear(bg, 22);
    strip_draw_str(36, 3, 22, "DO NOT UNPLUG", rgb565_fixed(255, 230, 120), 2);
    flush_strip(110, 22);
    for (int y = 132; y < DISP_H; y += 22) {
        int h = (DISP_H - y < 22) ? (DISP_H - y) : 22;
        strip_clear(bg, h);
        flush_strip(y, h);
    }
}

static __attribute__((noinline)) void ui_run_lcd_probe(void)
{
    unsigned int dpi_con = (unsigned int)JL_VDOCOM->DPI_CON;
    strip_clear(rgb565(0, 0, 0), STRIP_H);
    lcd_wait_dma_done();
    uint32_t dma_s[5], sem_s[5], area_us = 0U, kick_us = 0U;
    /* 1) 5-strip raw hardware DMA time (min / med / max) */
    for (int p = 0; p < 5; p++) {
        unsigned long t0 = jiffies_usec();
        s_lcd->set_draw_area(0, DISP_W - 1, 0, STRIP_H - 1);
        unsigned long t1 = jiffies_usec();
        os_sem_set(&s_lcd_done_sem, 0);
        s_lcd->draw((u8 *)s_strip, 0, DISP_W - 1, 0, STRIP_H - 1);
        unsigned long t2 = jiffies_usec();
        while (dbi_var.dbi_busy) {
            udelay(10);
        }
        if (p == 0) {
            int da = jiffies_usec2offset(t0, t1);
            int dk = jiffies_usec2offset(t1, t2);
            area_us = (da >= 0) ? (uint32_t)da : 0U;
            kick_us = (dk >= 0) ? (uint32_t)dk : 0U;
        }
        dma_s[p] = ui_elapsed_us(t2);
    }
    /* 2) 5-strip ISR-driven semaphore wait (min / med / max) */
    for (int p = 0; p < 5; p++) {
        s_lcd->set_draw_area(0, DISP_W - 1, 0, STRIP_H - 1);
        os_sem_set(&s_lcd_done_sem, 0);
        s_lcd->draw((u8 *)s_strip, 0, DISP_W - 1, 0, STRIP_H - 1);
        unsigned long t4 = jiffies_usec();
        lcd_wait_dma_done();
        sem_s[p] = ui_elapsed_us(t4);
    }
    /* 3) Legacy SDK lcd_wait_busy() for direct A/B comparison */
    s_lcd->set_draw_area(0, DISP_W - 1, 0, STRIP_H - 1);
    s_lcd->draw((u8 *)s_strip, 0, DISP_W - 1, 0, STRIP_H - 1);
    unsigned long t6 = jiffies_usec();
    lcd_wait_busy();
    uint32_t old_us = ui_elapsed_us(t6);
    uint32_t dmin = 0U, dmed = 0U, dmax = 0U, smin = 0U, smed = 0U, smax = 0U;
    t3_stats5_u32(dma_s, &dmin, &dmed, &dmax);
    t3_stats5_u32(sem_s, &smin, &smed, &smax);
    snprintf(s_lcd_probe_buf, sizeof(s_lcd_probe_buf),
             "DPI=0x%08x,AREA=%u,KICK=%u,DMA=%u,SEM=%u,OLD=%u,RE=%u,FB=%u,DMIN=%u,DMAX=%u,SMIN=%u,SMAX=%u",
             dpi_con,
             (unsigned)ui_clamp7(area_us), (unsigned)ui_clamp7(kick_us),
             (unsigned)ui_clamp7(dmed), (unsigned)ui_clamp7(smed), (unsigned)ui_clamp7(old_us),
             (unsigned)ui_clamp7(s_lcd_clk_reapply), (unsigned)ui_clamp7(s_tile_fb_us),
             (unsigned)ui_clamp7(dmin), (unsigned)ui_clamp7(dmax),
             (unsigned)ui_clamp7(smin), (unsigned)ui_clamp7(smax));
    s_lcd_probe_done  = 1U;
    s_need_full_clear = 1;
}

static __attribute__((noinline)) void ui_task(void *priv)
{
    (void)priv;
    s_lcd = lcd_get_hdl();
    if (s_lcd && s_lcd->init && s_lcd_cfg) {
        s_lcd->init(s_lcd_cfg);
    }
    lcd_apply_pll96_48m();
    os_sem_create(&s_lcd_done_sem, 0);
    dbi_var.dbi_callback = lcd_dma_done_cb;
    s_lcd_sem_ready = 1U;
    t3_bsp_backlight_set(100); /* P2-02: 100% DC eliminates 10/20 kHz MCPWM rail coupling into mic ADC */
    apply_lcd_rotation(0);

    uint32_t tick = 0;
    for (;;) {
        if (s_graph_hold_reset_req) {
            graph_clear_hold_local();
        }
        poll_inputs();

        t3_meas_snapshot_t snap;
        t3_ble_link_info_t ble;
        t3_sampler_get_snapshot(&snap);
        t3_ble_scpi_get_link_info(&ble);

        /* Phase 2d: poll operator popup state & dispatch haptic pulse unlocked on UI thread */
        t3_popup_state_t pop;
        uint32_t pop_seq = 0U;
        uint16_t pop_rem_s = 0U, pop_vib_ms = 0U;
        t3_sampler_popup_get_ui(&pop, &pop_seq, &pop_rem_s, &pop_vib_ms);
        if (pop_vib_ms > 0U) {
            t3_bsp_motor_buzz_ex(pop_vib_ms, 80U, 1U);
        }
        if (s_pop_was_active && !pop.active) {
            s_need_full_clear       = 1;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_tag_valid = 0U;
            t3_ui_cache_invalidate(&s_ui_cache);
        }
        int pop_changed = (pop.active && (!s_pop_was_active || pop_seq != s_pop_last_seq ||
                                          pop_rem_s != s_pop_last_rem_s)) ? 1 : 0;
        s_pop_was_active = pop.active;
        s_pop_last_seq   = pop_seq;
        s_pop_last_rem_s = pop_rem_s;

        /* Popup, lockout, OTA commit or timeout closes the zero dialog without zeroing */
        if (s_zdlg.active) {
            (void)t3_zdlg_tick(&s_zdlg, (pop.active || zero_dlg_blocked()) ? 1U : 0U,
                               (uint32_t)jiffies_msec());
        }
        uint8_t zdlg_vis = s_zdlg.active;
        if (s_zdlg_was_active && !zdlg_vis) {
            s_need_full_clear       = 1;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_tag_valid = 0U;
            t3_ui_cache_invalidate(&s_ui_cache);
        }
        s_zdlg_was_active = zdlg_vis;
        uint16_t zdlg_fill = t3_zdlg_progress(&s_zdlg, T3_ZDLG_BTN_W - 4, (uint32_t)jiffies_msec());
        int zdlg_fill_changed = (zdlg_vis && zdlg_fill != s_zdlg_fill) ? 1 : 0;
        s_zdlg_fill = zdlg_fill;

        t3_adv_state_t adv;
        uint32_t adv_seq = 0U;
        t3_sampler_adv_get_ui(&adv, &adv_seq);
        uint8_t adv_vis = (!pop.active && !zdlg_vis && adv.active) ? 1U : 0U;
        if (s_adv_was_active && !adv_vis) {
            s_need_full_clear       = 1;
            s_att_ui.reticle_drawn  = 0U;
            s_att_ui.prev_tag_valid = 0U;
            t3_ui_cache_invalidate(&s_ui_cache);
        }
        int adv_changed = (adv_vis && (!s_adv_was_active || adv_seq != s_adv_last_seq)) ? 1 : 0;
        s_adv_was_active = adv_vis;
        s_adv_last_seq   = adv_seq;

        if (s_ota_committing_ui) {
            if (!s_ota_painted_once) {
                ui_paint_ota_committing();
                s_ota_painted_once = 1U;
                s_ota_painted_ack = 1U;
            }
            os_time_dly(3);
            continue;
        }
        s_ota_painted_once = 0U;

        if (s_lcd_probe_req) {
            s_lcd_probe_req = 0U;
            ui_run_lcd_probe();
        }

        /* Secondary UI guard: btstack disconnect callback already disarms immediately (P2-01) */
        if (s_prev_ble_con && !ble.connected) {
            t3_ui_disarm_rec_reason((uint8_t)T3_REC_ARM_REASON_BLE_DISC);
        }
        s_prev_ble_con = ble.connected ? 1U : 0U;
        if ((tick % 33U) == 0U) {
            (void)t3_ui_is_rec_armed(NULL);
        }

        /* Apply AUTO or fixed rotation (locked while PAGE_ATT is visible) */
        uint16_t want_rot = s_att_ui.rot_locked
            ? s_att_ui.locked_rot
            : ((s_rot_cfg < 0) ? snap.auto_rot_deg : (uint16_t)s_rot_cfg);
        if (want_rot != s_rot_active) {
            apply_lcd_rotation(want_rot);
            s_att_ui.reticle_drawn = 0U;
        }

        /* Redraw cadence:
         * - PAGE_ATT: fast dirty-strip 2D pip (>=10 Hz) / 7-strip 3D (~5.3 Hz), readouts ~5 Hz
         * - PAGE_SPEC: immediate whenever a new FFT frame arrives (~5.6 Hz measured @ 48 kHz/512)
         * - Other pages: ~5 Hz (every 8th tick) or immediately on tap/page/rotation change */
        int do_draw = (s_need_full_clear || s_need_redraw || pop_changed || adv_changed || (tick % 8U) == 0U) ? 1 : 0;
        int full_chrome = do_draw;
        int att_readouts = 0;
        if (pop.active || adv_vis || zdlg_vis) {
            /* Keep background calm and overlay crisp while popup/advisory/zero dialog is displayed */
            do_draw = (s_need_full_clear || s_need_redraw || pop_changed || adv_changed) ? 1 : 0;
            full_chrome = do_draw;
            att_readouts = do_draw;
        } else if (s_page == PAGE_ATT) {
            do_draw = 1;
            s_att_ui.rd_div++;
            if (s_need_full_clear || s_need_redraw || !s_att_ui.reticle_drawn ||
                s_att_ui.rd_div >= (s_att_ui.mode_3d ? 2U : 3U)) {
                att_readouts = 1;
                s_att_ui.rd_div = 0U;
            }
            full_chrome = (s_need_full_clear || s_need_redraw || !s_att_ui.reticle_drawn) ? 1 : 0;
        } else if (s_page == PAGE_SPEC && !do_draw) {
            uint32_t fseq = t3_audio_peek_fft_seq();
            if (fseq != 0U && fseq != s_spec_last_seq) {
                do_draw = 1;
                full_chrome = 0; /* fast canvas-only refresh; top/footer refresh at ~5 Hz */
            }
        }

/* F4: periodic full-chrome safety refresh for cached static/config pages.
 * 160 ticks @ 30 ms = 4.8 s (aligned to 20 x 8-tick 5 Hz draws; ~1.1% avg LCD duty).
 * M-4: triggers full-screen clear on cached static pages so unpainted margins also self-heal. */
#define T3_UI_CACHE_SAFETY_TICKS 160U

        if (do_draw) {
            unsigned long t_frm0 = jiffies_usec();
            int is_cached_pg = (s_page == PAGE_MENU || s_page == PAGE_GRAPHS ||
                                s_page == PAGE_VIBMENU || s_page == PAGE_SETTINGS ||
                                s_page == PAGE_ABOUT || s_page == PAGE_HELP ||
                                s_page == PAGE_HELP_TOPIC || s_page == PAGE_CFG_VIB ||
                                s_page == PAGE_CFG_MIC || s_page == PAGE_CFG_AUD ||
                                s_page == PAGE_CFG_DISP) ? 1 : 0;
            int safety_refresh = (tick != 0U && (tick % T3_UI_CACHE_SAFETY_TICKS) == 0U &&
                                  is_cached_pg && !pop.active && !adv_vis && !zdlg_vis) ? 1 : 0;
            if (safety_refresh) {
                s_need_full_clear = 1;
                t3_ui_cache_invalidate(&s_ui_cache);
            }
            int draw_bg = ((!pop.active && !adv_vis && !zdlg_vis) || s_need_full_clear) ? 1 : 0;
            int home_chrome = (s_need_full_clear || s_need_redraw) ? 1 : 0;
            int static_chrome = (home_chrome || safety_refresh) ? 1 : 0;
            s_need_redraw = 0;
            if (s_need_full_clear) {
                s_need_full_clear = 0;
                full_chrome = 1;
                if (s_page != PAGE_ATT) {
                    strip_clear(rgb565(0, 0, 0), STRIP_H);
                    for (int y = 0; y < DISP_H; y += STRIP_H) {
                        flush_strip(y, STRIP_H);
                    }
                }
            }
            if (draw_bg) {
                switch (s_page) {
                case PAGE_HOME:       render_home(&snap, &ble, home_chrome);          break;
                case PAGE_MENU:       render_menu(&snap, &ble, static_chrome);        break;
                case PAGE_GRAPHS:     render_graphs_menu(&snap, &ble, static_chrome); break;
                case PAGE_VIBMENU:    render_vibmenu(&snap, &ble, static_chrome);     break;
                case PAGE_GRAPH_VI:   render_graph_pair(0, &snap, &ble);              break;
                case PAGE_GRAPH_VP:   render_graph_pair(1, &snap, &ble);              break;
                case PAGE_GRAPH_IP:   render_graph_pair(2, &snap, &ble);              break;
                case PAGE_GRAPH_USB:  render_graph_usb(&snap, &ble);                  break;
                case PAGE_GRAPH_RIPP: render_graph_ripp(&snap, &ble);                 break;
                case PAGE_GRAPH_VIB:  render_graph_vib(&snap, &ble);                  break;
                case PAGE_ATT:        render_att(&snap, &ble, full_chrome, att_readouts); break;
                case PAGE_GRAPH_MIC:  render_graph_mic(&snap, &ble);                  break;
                case PAGE_SPEC:       render_spec(&snap, &ble, full_chrome);          break;
                case PAGE_CFG_VIB:    render_cfg_vib(&snap, &ble, static_chrome);     break;
                case PAGE_CFG_MIC:    render_cfg_mic(&snap, &ble, static_chrome);     break;
                case PAGE_CFG_AUD:    render_cfg_aud(&snap, &ble, static_chrome);     break;
                case PAGE_CFG_DISP:   render_cfg_disp(&snap, &ble, static_chrome);    break;
                case PAGE_BARO:       render_baro(&snap, &ble);                       break;
                case PAGE_ABOUT:      render_about(&snap, &ble, static_chrome);       break;
                case PAGE_HELP:       render_help(&snap, &ble, static_chrome);        break;
                case PAGE_HELP_TOPIC: render_help_topic(&snap, &ble, static_chrome);  break;
                case PAGE_SETTINGS:   render_settings(&snap, &ble, static_chrome);    break;
                case PAGE_DIAG:       render_diag(&snap, &ble);                     break;
                default:              render_home(&snap, &ble, home_chrome);        break;
                }
            }
            if (pop.active) {
                t3_ui_cache_invalidate(&s_ui_cache);
                render_popup_overlay(&pop, pop_rem_s);
            } else if (zdlg_vis) {
                t3_ui_cache_invalidate(&s_ui_cache);
                render_zero_overlay();
                t3_zdlg_shown(&s_zdlg, (uint32_t)jiffies_msec());
            } else if (adv_vis) {
                t3_ui_cache_invalidate(&s_ui_cache);
                render_adv_overlay(&adv);
            }
            s_draw_count++;
            unsigned long now_us = jiffies_usec();
            int df = jiffies_usec2offset(t_frm0, now_us);
            if (df >= 0) {
                uint32_t frm_us = (uint32_t)df;
                s_frame_last_us = frm_us;
                if (frm_us < s_frame_min_us) s_frame_min_us = frm_us;
                if (frm_us > s_frame_max_us) s_frame_max_us = frm_us;
            }
            if (s_tap_pending) {
                int dtap = jiffies_usec2offset(s_tap_enq_us, now_us);
                s_tap_pending = 0U;
                if (dtap >= 0) {
                    uint32_t tlat = (uint32_t)dtap;
                    s_tap_lat_last_us = tlat;
                    if (tlat < s_tap_lat_min_us) s_tap_lat_min_us = tlat;
                    if (tlat > s_tap_lat_max_us) s_tap_lat_max_us = tlat;
                }
            }
        }

        if (zdlg_fill_changed && !do_draw) {
            render_zero_confirm();
        }

        tick++;
        os_time_dly((s_page == PAGE_ATT) ? 1 : ((s_page == PAGE_SPEC) ? 2 : 3)); /* 10 ms ATT, 20 ms SPEC, 30 ms else */
    }
}

/* --- Public API --- */

static uint8_t s_ui_inited = 0;

void t3_ui_init(void)
{
    if (s_ui_inited) return;
    spin_lock_init(&s_arm_lock);
    t3_rec_arm_init(&s_rec_arm);
    os_mutex_create(&s_diag_mutex);
    s_ui_inited = 1;
}

static void ui_task_entry(void *priv)
{
    volatile uint32_t anchor = 0U;
    t3_stack_task_register(T3_TASK_UI, (uintptr_t)&anchor);
    __asm__ volatile("" ::: "memory");
    ui_task(priv);
}

int t3_ui_start(void *lcd_cfg)
{
    t3_ui_init();
    s_lcd_cfg = lcd_cfg;
    return task_create(ui_task_entry, NULL, "t3_ui");
}

int t3_ui_set_rotation(int16_t deg)
{
    if (deg != -1 && deg != 0 && deg != 90 && deg != 180 && deg != 270) {
        return -1;
    }
    s_rot_cfg = deg;
    if (s_att_ui.rot_locked && deg >= 0) {
        s_att_ui.locked_rot    = (uint16_t)deg;
        s_att_ui.reticle_drawn = 0U;
        t3_sampler_att_set_view(1U, (uint16_t)deg);
    }
    return 0;
}

int t3_ui_get_rotation(int16_t *cfg_deg, uint16_t *active_deg)
{
    if (cfg_deg)    *cfg_deg    = s_rot_cfg;
    if (active_deg) *active_deg = s_rot_active;
    return 0;
}

/* Shared by theme, font, HOME layout and units: repaint everything, log, and save unless it came from the saved file. */
static int style_apply(volatile uint8_t *cur, uint8_t want, const char *tag, uint8_t src)
{
    if (*cur == want) return 0;
    *cur = want;
    s_att_ui.reticle_drawn = 0U;
    s_need_full_clear = 1;
    t3_ui_cache_invalidate(&s_ui_cache);
    if (src != T3_UI_SRC_BOOT) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, tag, (int32_t)want, (int32_t)src);
        t3_sampler_ui_cfg_changed();
    }
    return 0;
}

int t3_ui_set_theme(uint8_t theme, uint8_t src)
{
    if (theme >= T3_THEME_COUNT) return -1;
    return style_apply(&s_theme, theme, "CFG_THEME", src);
}

uint8_t t3_ui_get_theme(void)
{
    return s_theme;
}

int t3_ui_set_font(uint8_t font, uint8_t src)
{
    if (font > T3_FONT_SMOOTH) return -1;
    return style_apply(&s_font, font, "CFG_FONT", src);
}

uint8_t t3_ui_get_font(void)
{
    return s_font;
}

int t3_ui_set_home_layout(uint8_t layout, uint8_t src)
{
    if (layout >= T3_HOME_COUNT) return -1;
    return style_apply(&s_home_layout, layout, "CFG_HOME", src);
}

int t3_ui_get_home_layout(uint8_t *out_layout)
{
    if (!out_layout) return -1;
    *out_layout = s_home_layout;
    return 0;
}

int t3_ui_set_units(uint8_t on, uint8_t src)
{
    return style_apply(&s_units, on ? 1U : 0U, "CFG_UNITS", src);
}

uint8_t t3_ui_get_units(void)
{
    return s_units;
}

uint8_t t3_ui_is_rec_armed(uint32_t *rem_sec)
{
    if (!s_ui_inited) {
        if (rem_sec) *rem_sec = 0U;
        return 0U;
    }
    uint8_t expired = 0U;
    spin_lock(&s_arm_lock);
    uint8_t armed = t3_rec_arm_check(&s_rec_arm, (uint32_t)jiffies_msec(), rem_sec, &expired);
    spin_unlock(&s_arm_lock);
    if (expired) {
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REC_DISARM",
                                   0, (int32_t)T3_REC_ARM_REASON_EXPIRY);
    }
    return armed;
}

void t3_ui_disarm_rec_reason(uint8_t reason)
{
    if (!s_ui_inited) return;
    spin_lock(&s_arm_lock);
    int was = t3_rec_arm_disarm(&s_rec_arm);
    spin_unlock(&s_arm_lock);
    if (was) {
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REC_DISARM",
                                   0, (int32_t)reason);
    }
}

uint8_t t3_ui_is_ota_armed(uint32_t *rem_sec)
{
    if (!s_ui_inited) {
        if (rem_sec) *rem_sec = 0U;
        return 0U;
    }
    uint32_t now = (uint32_t)jiffies_msec();
    uint8_t armed = 0U;
    uint32_t rem = 0U;
    spin_lock(&s_arm_lock);
    if (s_ota_armed) {
        uint32_t el = (uint32_t)(now - s_ota_arm_ms);
        if (el < T3_OTA_ARM_MS) {
            armed = 1U;
            rem = (T3_OTA_ARM_MS - el + 999U) / 1000U;
        } else {
            s_ota_armed = 0U;
        }
    }
    spin_unlock(&s_arm_lock);
    if (rem_sec) *rem_sec = rem;
    return armed;
}

void t3_ui_disarm_ota(void)
{
    if (!s_ui_inited) return;
    spin_lock(&s_arm_lock);
    s_ota_armed = 0U;
    spin_unlock(&s_arm_lock);
}

void t3_ui_show_ota_committing(void)
{
    if (!s_ui_inited || !s_lcd) return;
    s_ota_painted_ack = 0U;
    s_ota_committing_ui = 1U;
    for (int i = 0; i < 15 && !s_ota_painted_ack; i++) {
        os_time_dly(1);
    }
}

void t3_ui_hide_ota_committing(void)
{
    s_ota_committing_ui = 0U;
    s_ota_painted_ack = 0U;
    s_need_full_clear = 1;
    t3_ui_cache_invalidate(&s_ui_cache);
}

int t3_ui_diag_tap(int16_t x, int16_t y)
{
    diag_ev_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DIAG_EV_TAP;
    ev.x1 = x;
    ev.y1 = y;
    ev.enq_us = jiffies_usec();
    return diag_push(&ev);
}

int t3_ui_diag_swipe(int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    diag_ev_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DIAG_EV_SWIPE;
    ev.x1 = x1; ev.y1 = y1; ev.x2 = x2; ev.y2 = y2;
    return diag_push(&ev);
}

int t3_ui_diag_key(uint8_t key_mask)
{
    /* R1-20: never permit LR chord (mask 3 -> enter_uboot) via remote BLE DIAG */
    if (key_mask != 1U && key_mask != 2U) {
        return -1;
    }
    diag_ev_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DIAG_EV_KEY;
    ev.key_mask = key_mask;
    return diag_push(&ev);
}

static int str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

int t3_ui_diag_set_page(const char *page_name)
{
    if (!page_name) return -1;
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (str_eq_ci(page_name, s_page_names[i])) {
            diag_ev_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DIAG_EV_PAGE;
            ev.page = (ui_page_t)i;
            return diag_push(&ev);
        }
    }
    return -1;
}

int t3_ui_diag_get_state(char *buf, size_t cap)
{
    if (!buf || cap == 0) return -1;
    uint32_t ts_ms = 0U;
    uint16_t max_loop_ms = 0U;
    t3_sampler_get_ui_diag(&ts_ms, &max_loop_ms);
    ui_page_t p = s_page;
    if (p >= PAGE_COUNT) p = PAGE_HOME;
    uint32_t fmin = (s_frame_min_us == 0xFFFFFFFFU) ? 0U : ui_clamp7(s_frame_min_us);
    uint32_t tmin = (s_tap_lat_min_us == 0xFFFFFFFFU) ? 0U : ui_clamp7(s_tap_lat_min_us);
    snprintf(buf, cap,
             "PAGE=%s,ROT=%u,TWIN=%u,DRAW=%lu,UP=%lu,LMAX=%u,SPEC=%u/%lu,FRM=%lu/%lu,TAP=%lu/%lu,ARM=%u,LOCK=%u,FMIN=%lu,TMIN=%lu,HOME=%u,HOLD=%u,CUR=%u",
             s_page_names[p],
             (unsigned)s_rot_active,
             (unsigned)s_twin_opts[s_twin_idx % T3_TWIN_COUNT],
             (unsigned long)s_draw_count,
             (unsigned long)(ts_ms / 1000U),
             (unsigned)max_loop_ms,
             (unsigned)s_spec_mode,
             (unsigned long)s_spec_frame_cnt,
             (unsigned long)ui_clamp7(s_frame_last_us),
             (unsigned long)ui_clamp7(s_frame_max_us),
             (unsigned long)ui_clamp7(s_tap_lat_last_us),
             (unsigned long)ui_clamp7(s_tap_lat_max_us),
             (unsigned)t3_ui_is_rec_armed(NULL),
             (unsigned)(t3_sampler_get_lock_mask() != T3_LOCK_NONE ? 1U : 0U),
             (unsigned long)fmin,
             (unsigned long)tmin,
             (unsigned)s_home_layout,
             (unsigned)(s_graph_hold ? 1U : 0U),
             (unsigned)s_graph_cursor_col);
    return 0;
}

void t3_ui_reset_graph_hold(void)
{
    s_graph_hold_reset_req = 1U;
    s_graph_hold           = 0U;
    s_graph_cache_valid    = 0U;
    s_need_redraw          = 1;
}

int t3_ui_diag_lcd_info(char *buf, size_t cap)
{
    if (!buf || cap == 0) return -1;
    unsigned int dpi_con = (unsigned int)JL_VDOCOM->DPI_CON;
    uint32_t fmin = (s_frame_min_us == 0xFFFFFFFFU) ? 0U : s_frame_min_us;
    snprintf(buf, cap,
             "DPI=0x%08x,RE=%u,FRM=%lu/%lu,FB=%u,FMIN=%lu",
             dpi_con,
             (unsigned)s_lcd_clk_reapply,
             (unsigned long)s_frame_last_us,
             (unsigned long)s_frame_max_us,
             (unsigned)s_tile_fb_us,
             (unsigned long)fmin);
    return 0;
}

int t3_ui_diag_lcd_probe(char *buf, size_t cap)
{
    if (!buf || cap == 0) return -1;
    s_lcd_probe_done = 0U;
    s_lcd_probe_req  = 1U;
    for (int i = 0; i < 100 && !s_lcd_probe_done; i++) {
        os_time_dly(1);
    }
    if (!s_lcd_probe_done) return -1;
    snprintf(buf, cap, "%s", s_lcd_probe_buf);
    return 0;
}

uint32_t t3_ui_static_ram_bytes(void)
{
    return (uint32_t)(sizeof(s_strip) + sizeof(s_ui_scratch) +
                      sizeof(s_att_ui) + sizeof(s_diag_mutex) + sizeof(s_diag_q));
}
