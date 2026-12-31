/*
 * ATORCH T3 Open Firmware — draw the real UI pages on a PC
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Runs ui_task() from firmware/ui/t3_ui_minimal.c with sample readings and a fake LCD.
 *   ui_render OUT_DIR   writes OUT_DIR/<theme>_<font>_<page>.ppm for every combination
 */
#define T3_UI_STRICT_GLYPHS 1
#include <math.h>
#include <setjmp.h>
#include <stdlib.h>
#include "../../firmware/ui/t3_ui_minimal.c"

static u16     s_fb[DISP_W * DISP_H];
static int     s_ax, s_ay, s_aw;
static jmp_buf s_stop;
static int     s_ticks;
static uint32_t s_now_ms = 120000U, s_tick_ms; /* the clock stands still unless s_tick_ms is set */
static u32     s_keys;
static int     s_zeroed;
static uint8_t s_red_badges;
static const char *s_popup_text, *s_adv_text;

struct ui_stub_dbi    dbi_var;
struct ui_stub_vdocom ui_stub_vdocom;

static void fake_area(u16 x0, u16 x1, u16 y0, u16 y1)
{
    (void)y1;
    s_ax = x0; s_ay = y0; s_aw = x1 - x0 + 1;
}
static void fake_draw(u8 *buf, u16 x0, u16 x1, u16 y0, u16 y1)
{
    const u16 *p = (const u16 *)(void *)buf;
    (void)x0; (void)x1;
    for (int y = y0; y <= y1; y++) {
        memcpy(&s_fb[y * DISP_W + s_ax], p, (size_t)s_aw * 2U);
        p += s_aw;
    }
}
static struct lcd_interface s_fake_lcd = { NULL, fake_area, fake_draw };
struct lcd_interface *lcd_get_hdl(void) { return &s_fake_lcd; }
void lcd_wait_busy(void) {}
void lcd_write_cmd(u32 cmd, u8 *buf, u32 len) { (void)cmd; (void)buf; (void)len; }
void os_time_dly(int ticks) { (void)ticks; s_now_ms += s_tick_ms; if (--s_ticks <= 0) longjmp(s_stop, 1); }
void udelay(u32 us) { (void)us; }
unsigned long jiffies_msec(void) { return s_now_ms; }
unsigned long jiffies_usec(void) { return s_now_ms * 1000UL; }
int  jiffies_usec2offset(unsigned long a, unsigned long b) { return (int)(b - a); }
void t3_app_get_task_rcs(int out4[4]) { memset(out4, 0, 4U * sizeof(int)); }

static int s_extreme; /* widest readings: 1 = most negative, 2 = most positive */
static uint8_t s_baro_ok = 1U;
static uint8_t s_mic_en  = 1U;
static uint16_t s_popup_rem = 42U;

static void sample_snapshot(t3_meas_snapshot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->vbus_uv = 20123400; s->ibus_ua = -1234500; s->power_uw = 24842337;
    s->vbus_min_uv = 4987000; s->vbus_max_uv = 20310000;
    s->ibus_min_ua = -3021000; s->ibus_smax_ua = 12000; s->ibus_max_ua = 3021000;
    s->power_min_uw = 0; s->power_max_uw = 60789000;
    s->charge_uas = 5432100000ULL; s->energy_uws = 98765400000ULL;
    s->session_time_ms = 7384000U; s->active_time_ms = 7000000U; s->timestamp_ms = 7390000U;
    s->dp_uv = 2380000; s->dm_uv = 2350000;
    s->pressure_pa = 101325U; s->sea_level_pa = 101725U; s->altitude_dm = 334;
    s->ripple_vpp_uv = 48000U; s->ripple_freq_hz = 1200U;
    s->heap_total_b = 200000U; s->heap_free_b = 90000U; s->heap_min_free_sampled = 80000U;
    s->ina_avg_count = 4U; s->temp_deci_c = 274; s->baro_temp_cc = 2912;
    s->accel_z = 1000; s->seq = 73900U; s->max_loop_ms = 9U;
    s->ina_valid = s->temp_valid = s->ripple_valid = 1U;
    s->baro_valid = s_baro_ok;
    s->accel_valid = s->minmax_valid = 1U;
    if (s_extreme) {
        int32_t sg = (s_extreme == 1) ? -1 : 1;
        s->vbus_uv = 85312600; s->ibus_ua = sg * 54680000; s->power_uw = (int64_t)sg * 4664892968LL;
        s->vbus_min_uv = -85312600; s->vbus_max_uv = 85312600;
        s->ibus_min_ua = -54680000; s->ibus_smax_ua = 54680000; s->ibus_max_ua = 54680000;
        s->power_min_uw = -4664892968LL; s->power_max_uw = 4664892968LL;
    }
}
int t3_sampler_get_snapshot(t3_meas_snapshot_t *out) { sample_snapshot(out); return 0; }
int t3_ble_scpi_get_link_info(t3_ble_link_info_t *o) { o->connected = 1U; o->mtu = 247U; o->notify_en = 1U; return 0; }
uint32_t t3_ble_scpi_get_rx_bytes(void) { return 1234U; }
uint32_t t3_ble_scpi_get_tx_bytes(void) { return 56789U; }

void t3_sampler_query_graph(t3_graph_grp_t grp, uint32_t win_ms,
                            const uint8_t *ch_list, uint8_t num_ch,
                            graph_val_cache_t *c)
{
    if (!c || !c->pu16Min || !c->pu16Max || !c->pu8ValidMask) return;
    if (c->u8Held) return;
    uint16_t cols = c->u16Cols;
    if (num_ch > graphCASCADE_MAX_CH) num_ch = graphCASCADE_MAX_CH;
    c->u8NumCh        = num_ch;
    c->u32Win_ms      = win_ms;
    c->u8WinValidMask = 0U;
    memset(c->pu8ValidMask, 0, cols);
    for (uint8_t s = 0U; s < num_ch; s++) {
        uint8_t ch = ch_list ? ch_list[s] : s;
        c->au8ChMap[s] = ch;
        memset(&c->asChDesc[s], 0, sizeof(c->asChDesc[s]));
        c->asChDesc[s].eT1Type     = graphCH_I16;
        c->asChDesc[s].eEnvType    = graphCH_I16;
        c->asChDesc[s].u16EnvScale = 1U;
        if (grp == T3_GRAPH_GRP_PWR) {
            if (ch == 0U)      { c->asChDesc[s].eEnvType = graphCH_U16; }
            else if (ch == 1U) { c->asChDesc[s].eEnvType = graphCH_I16; }
            else               { c->asChDesc[s].eEnvType = graphCH_U16; c->asChDesc[s].u16EnvScale = 10U; }
        } else if (grp == T3_GRAPH_GRP_VIB) {
            c->asChDesc[s].eEnvType = graphCH_U16;
        } else if (grp == T3_GRAPH_GRP_MIC) {
            c->asChDesc[s].eEnvType = graphCH_U8;
        }
        int32_t wmin = 0, wmax = 0;
        int64_t wsum = 0;
        uint16_t scale = (c->asChDesc[s].u16EnvScale > 1U) ? c->asChDesc[s].u16EnvScale : 1U;
        for (uint16_t i = 0U; i < cols; i++) {
            double a = (double)i * 0.05;
            int32_t val = 0, spread = 0;
            if (grp == T3_GRAPH_GRP_PWR) {
                int32_t v = 20000 + (int32_t)(300.0 * sin(a));
                int32_t cur = 1500 + (int32_t)(900.0 * sin(a * 1.7));
                if (ch == 0U)      { val = v; spread = 25; }
                else if (ch == 1U) { val = cur; spread = 45; }
                else               { val = (int32_t)((int64_t)v * (int64_t)cur / 1000); spread = 600; }
            } else if (grp == T3_GRAPH_GRP_USB) {
                if (ch == 0U)      { val = 2380 + (int32_t)(40.0 * sin(a)); spread = 5; }
                else if (ch == 1U) { val = 2100 + (int32_t)(40.0 * cos(a)); spread = 5; }
                else               { val = 270 + (int32_t)(i / 20U); spread = 0; }
            } else if (grp == T3_GRAPH_GRP_VIB) {
                val = (ch == 0U) ? (20 + (int32_t)(10.0 * (1.0 + sin(a * 3.0))))
                                 : (60 + (int32_t)(40.0 * (1.0 + sin(a * 2.0))));
            } else {
                val = 40 + (int32_t)(25.0 * (1.0 + sin(a)));
                spread = 3;
            }
            int32_t mn = val - spread;
            int32_t mx = val + spread;
            if (c->asChDesc[s].eEnvType != graphCH_I16 && mn < 0) mn = 0;
            if (c->asChDesc[s].eEnvType != graphCH_I16 && mx < 0) mx = 0;
            size_t idx = (size_t)s * (size_t)cols + (size_t)i;
            if (c->asChDesc[s].eEnvType == graphCH_I16) {
                c->pu16Min[idx] = (uint16_t)(int16_t)(mn / (int32_t)scale);
                c->pu16Max[idx] = (uint16_t)(int16_t)(mx / (int32_t)scale);
            } else {
                c->pu16Min[idx] = (uint16_t)(mn / (int32_t)scale);
                c->pu16Max[idx] = (uint16_t)(mx / (int32_t)scale);
            }
            c->pu8ValidMask[i] |= (uint8_t)(1U << s);
            if (i == 0U || mn < wmin) wmin = mn;
            if (i == 0U || mx > wmax) wmax = mx;
            wsum += val;
        }
        c->ai32WinMin[s] = wmin;
        c->ai32WinAvg[s] = (int32_t)(wsum / (int64_t)cols);
        c->ai32WinMax[s] = wmax;
        c->u8WinValidMask |= (uint8_t)(1U << s);
    }
}
int t3_sampler_get_ripple_wave(uint16_t out[256], uint32_t *vpp, uint32_t *hz)
{
    for (int i = 0; i < 256; i++) out[i] = (uint16_t)(1650 + 24 * sin(i * 0.15));
    if (vpp) *vpp = 48000U;
    if (hz)  *hz = 1200U;
    return 0;
}

void t3_sampler_vib_get_info(t3_vib_state_t *o, uint64_t *up)
{
    memset(o, 0, sizeof(*o));
    o->enabled = 1U; o->active = s_red_badges; o->range_g = 4U; o->threshold_mg = 120U;
    o->last_rms_mg = 24U; o->last_peak_mg = 88U;
    if (up) *up = 0U;
}
void t3_sampler_mic_get_info(t3_mic_state_t *o)
{
    memset(o, 0, sizeof(*o));
    o->enabled = s_mic_en; o->seeded = s_mic_en; o->zone = 1U; o->last_dbrel = 62U; o->gain = 3U; o->dcc = 8U;
    o->fft_window = 1U; o->sample_rate = 48000U; o->fft_size = 512U;
    o->low_dbrel = 45; o->high_dbrel = 80; o->hyst_dbrel = 2; o->dwell_ms = 300U; o->transitions = 7U;
}
uint32_t t3_audio_peek_fft_seq(void) { return (uint32_t)(1000 - s_ticks); }
int t3_audio_peek_fft(t3_fft_result_t *o)
{
    memset(o, 0, sizeof(*o));
    o->seq = t3_audio_peek_fft_seq(); o->peak_hz_deci = 44000U; o->fft_size = 512U;
    o->sample_rate = 48000U; o->window = 1U; o->valid = 1U;
    for (int b = 0; b < (int)T3_FFT_BINS_DISPLAY; b++) {
        o->bins64[b] = (uint8_t)(20 + 60 * exp(-(b - 12) * (b - 12) / 30.0) + 8 * sin(b + o->seq * 0.5) + 8);
    }
    return 0;
}
void    t3_audio_set_spec_active(uint8_t a) { (void)a; }
uint8_t t3_audio_cap_get_state(void) { return s_red_badges ? (uint8_t)T3_AUD_STATE_REC : (uint8_t)T3_AUD_STATE_IDLE; }
void    t3_audio_diag_get_ring_stats(uint32_t *h, uint32_t *o) { *h = 3U; *o = 0U; }

int t3_sampler_att_get(t3_att_state_t *o)
{
    memset(o, 0, sizeof(*o));
    o->fx = 120.0f; o->fy = -200.0f; o->fz = 970.0f;
    o->pitch_d10 = -114; o->roll_d10 = 70; o->tilt_d10 = 134; o->g_mag_mg = 998U;
    o->flags = s_red_badges ? 0U : T3_ATT_F_VALID;
    return 0;
}
void t3_sampler_att_set_view(uint8_t a, uint16_t r) { (void)a; (void)r; }
int  t3_sampler_att_zero(void) { return 0; }
void t3_sampler_att_zero_clear(void) {}

int t3_sampler_popup_get_ui(t3_popup_state_t *o, uint32_t *seq, uint16_t *rem, uint16_t *vib)
{
    t3_popup_init(o);
    if (s_popup_text) (void)t3_popup_show(o, s_popup_text, (int32_t)s_popup_rem, 0, 0U);
    *seq = 1U; *rem = s_popup_rem; *vib = 0U;
    return 0;
}
int t3_sampler_adv_get_ui(t3_adv_state_t *o, uint32_t *seq)
{
    memset(o, 0, sizeof(*o));
    if (s_adv_text) (void)t3_adv_show(o, NULL, s_adv_text, 5000U, 1U, 0U);
    *seq = 1U;
    return 0;
}
int  t3_sampler_popup_ack(void) { return 0; }
int  t3_sampler_adv_dismiss(void) { return 0; }
int  t3_sampler_adv_show(const char *t, uint32_t d, uint8_t a) { (void)t; (void)d; (void)a; return 0; }

uint8_t t3_sampler_get_lock_mask(void) { return s_red_badges ? T3_LOCK_REMOTE : T3_LOCK_NONE; }
uint8_t t3_sampler_diag_is_unlocked(void) { return s_red_badges; }
uint8_t t3_sampler_is_time_synced(void) { return 1U; }
void    t3_sampler_get_ui_diag(uint32_t *a, uint16_t *b) { *a = 0U; *b = 0U; }
uint8_t t3_sampler_ble_acl_is_enabled(void) { return 0U; }
void    t3_sampler_ble_acl_clear_local(void) {}
uint8_t t3_sampler_get_curr_reverse(void) { return 1U; }
uint8_t t3_sampler_get_curr_rev_mode(void) { return T3_I_REV_AUTO; }
uint8_t t3_sampler_get_board(void) { return T3_BOARD_UNKNOWN + 1U; }
void    t3_sampler_cycle_curr_reverse_local(void) {}
uint16_t t3_sampler_get_avg_count(void) { return 4U; }
int  t3_sampler_set_avg_count(uint16_t a, uint8_t s) { (void)a; (void)s; return 0; }
int  t3_sampler_set_rotation(int16_t d) { return t3_ui_set_rotation(d); }
int  t3_sampler_popup_get_status(uint8_t *active, uint16_t *rem, uint8_t *ack)
{
    if (active) *active = s_popup_text ? 1U : 0U;
    if (ack) *ack = 0U;
    if (rem) *rem = 0U;
    return 0;
}
void t3_sampler_zero_current(void) { s_zeroed++; }
void t3_sampler_zero_altitude(void) {}
void t3_sampler_reset_accumulators(void) {}
void t3_sampler_trigger_ripple(void) {}
int  t3_sampler_lock_on_hold_3s(void) { return 0; }
void t3_sampler_lock_on_blocked_input(void) {}
void t3_sampler_ui_cfg_changed(void) {}
void t3_sampler_log_event(uint8_t s, uint8_t r, const char *t, int32_t a, int32_t b) { (void)s; (void)r; (void)t; (void)a; (void)b; }
#define NOP_SET(name) int name(int32_t v, uint8_t s) { (void)v; (void)s; return 0; }
NOP_SET(t3_sampler_vib_set_range)
NOP_SET(t3_sampler_vib_set_threshold)
NOP_SET(t3_sampler_mic_set_gain)
NOP_SET(t3_sampler_mic_set_srate)
NOP_SET(t3_sampler_mic_set_dcc)
NOP_SET(t3_sampler_mic_set_fft_size)
NOP_SET(t3_sampler_mic_set_low)
NOP_SET(t3_sampler_mic_set_high)
NOP_SET(t3_sampler_mic_set_hyst)
NOP_SET(t3_sampler_mic_set_dwell)
int t3_sampler_vib_set_state(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }
int t3_sampler_mic_set_state(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }
int t3_sampler_mic_set_fft_window(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }

static const t3_sensor_inventory_t s_inv = { 1U, 0x2260U, 1U, 1U, 0U };
const t3_sensor_inventory_t *t3_bsp_get_inventory(void) { return &s_inv; }
void t3_bsp_backlight_set(u8 p) { (void)p; }
void t3_bsp_enter_uboot(void) {}
void t3_bsp_motor_buzz_ex(u16 ms, u8 d, u8 f) { (void)ms; (void)d; (void)f; }
void t3_bsp_get_touch(s16 *x, s16 *y, u8 *p) { *x = 0; *y = 0; *p = 0U; }
u32  t3_bsp_scan_keys(void) { return s_keys; }

static uint8_t help_diag(void *c) { (void)c; return 1U; }

static void run_ui(int ticks)
{
    s_ticks = ticks;
    if (setjmp(s_stop) == 0) ui_task(NULL);
}

static void shot(const char *dir, uint8_t theme, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s_%s.ppm", dir, t3_theme_name(theme), name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int i = 0; i < DISP_W * DISP_H; i++) {
        u16 c = s_fb[i];
        fputc(((c >> 11) & 31) * 255 / 31, f);
        fputc(((c >> 5) & 63) * 255 / 63, f);
        fputc((c & 31) * 255 / 31, f);
    }
    fclose(f);
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "[ui_render] %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* Every HOME layout with and without unit letters: the outer 3 pixel columns of the V / A / W cards
 * stay empty and, on BIG and HERO, so does the gap beside the letter. */
static void check_home(const char *dir, uint8_t theme)
{
    static const char *const name[T3_HOME_COUNT] = { "HOME_MINMAX", "HOME_HERO", "HOME_BIG" };
    static const char *const kind[3] = { "", "_NEG", "_POS" };
    set_page(PAGE_HOME);
    for (uint8_t l = 0U; l < T3_HOME_COUNT; l++) {
        for (uint8_t u = 0U; u < 2U; u++) {
            (void)t3_ui_set_home_layout(l, 1U);
            (void)t3_ui_set_units(u, 1U);
            for (s_extreme = 0; s_extreme < 3; s_extreme++) {
                char nm[40];
                memset(s_fb, 0xA5, sizeof(s_fb));
                s_need_full_clear = 1;
                run_ui(20);
                snprintf(nm, sizeof(nm), "%s%s%s", name[l], u ? "" : "_NOUNITS", kind[s_extreme]);
                shot(dir, theme, nm);
                int gap = !u ? -1 : (l == T3_HOME_BIG) ? 199 : (l == T3_HOME_HERO) ? 161 : -1;
                int y1  = (l == T3_HOME_BIG) ? 217 : (l == T3_HOME_HERO) ? 138 : 116;
                for (int y = 24; y < y1; y++) {
                    const u16 *row = &s_fb[y * DISP_W];
                    for (int x = 1; x < 3; x++) CHECK(row[x] == row[0] && row[DISP_W - 1 - x] == row[0]);
                    CHECK(row[DISP_W - 1] == row[0] && (gap < 0 || row[gap] == row[0]));
                }
            }
            s_extreme = 0;
        }
    }
    /* Tapping HOME steps through all three */
    static const uint8_t order[4] = { T3_HOME_HERO, T3_HOME_MINMAX, T3_HOME_BIG, T3_HOME_HERO };
    (void)t3_ui_set_home_layout(T3_HOME_HERO, 1U);
    for (int i = 1; i < 4; i++) {
        handle_tap(120, 100);
        CHECK(s_home_layout == order[i] && s_page == PAGE_HOME);
    }
    /* CFG_DISP 3-card layout: theme (26..73), home layout (78..125), units (130..177) */
    set_page(PAGE_CFG_DISP);
    handle_tap(120, 102);
    CHECK(s_home_layout == T3_HOME_MINMAX);
    handle_tap(120, 102);
    CHECK(s_home_layout == T3_HOME_BIG);
    handle_tap(120, 102);
    CHECK(s_home_layout == T3_HOME_HERO);
    handle_tap(120, 154);
    CHECK(s_units == 0U);
    handle_tap(120, 154);
    CHECK(s_units == 1U && s_home_layout == T3_HOME_HERO);
    set_page(PAGE_HOME);
}

/* ZERO CURRENT? dialog, worked with the right key: open, hold, let go early, hold to the end */
static void check_zero_dialog(const char *dir, uint8_t theme)
{
    static u16 home[DISP_W * DISP_H];
    set_page(PAGE_HOME);
    (void)t3_ui_set_home_layout(T3_HOME_HERO, 1U);
    s_need_full_clear = 1;
    run_ui(20);
    memcpy(home, s_fb, sizeof(home));
    s_zeroed  = 0;
    s_tick_ms = 10U;
    s_keys = 1U; run_ui(3);
    s_keys = 0U; run_ui(20);
    CHECK(s_zdlg.active && s_zdlg.shown && s_zdlg_fill == 0U);
    shot(dir, theme, "ZERO_IDLE");
    s_keys = 1U; run_ui(61);
    CHECK(s_zdlg.active && s_zdlg_fill > 45U && s_zdlg_fill < 70U && s_zeroed == 0);
    shot(dir, theme, "ZERO_HOLD");
    s_keys = 0U; run_ui(20);
    CHECK(s_zdlg.active && s_zdlg_fill == 0U && s_zeroed == 0);
    s_keys = 1U; run_ui(120);
    CHECK(!s_zdlg.active && s_zeroed == 1);
    s_keys = 0U; run_ui(20);
    s_tick_ms = 0U;
    s_need_full_clear = 1;
    run_ui(20);
    CHECK(s_zeroed == 1 && memcmp(home, s_fb, sizeof(home)) == 0);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s OUT_DIR\n", argv[0]);
        return 2;
    }
    const char *dir = argv[1];
    (void)t3_help_init(help_diag, NULL, NULL, NULL);
    t3_ui_init();
    s_lcd_cfg = &s_fake_lcd;
    s_ui_missing_glyphs = 0U;
    for (uint8_t theme = 0U; theme < T3_THEME_COUNT; theme++) {
        (void)t3_ui_set_theme(theme, 1U);
        for (int p = 0; p < PAGE_COUNT; p++) {
            memset(s_fb, 0xA5, sizeof(s_fb));
            set_page((p == 0) ? PAGE_MENU : PAGE_HOME);
            set_page((ui_page_t)p);
            run_ui(60);
            shot(dir, theme, s_page_names[p]);
        }
        set_page(PAGE_GRAPH_VI);
        run_ui(20);
        handle_tap(120, 200); /* enter HOLD */
        CHECK(s_graph_hold == 1U);
        handle_tap(80, 100);  /* place cursor */
        CHECK(s_graph_cursor_col == 80U);
        run_ui(20);
        shot(dir, theme, "GRAPH_VI_HOLD");
        handle_tap(120, 200); /* resume LIVE */
        CHECK(s_graph_hold == 0U);
        /* Fault / disabled states: NO BARO, MIC IS OFF, NO IMU, ATT 3D */
        s_baro_ok = 0U;
        set_page(PAGE_BARO);
        run_ui(20);
        shot(dir, theme, "BARO_NOBARO");
        s_baro_ok = 1U;
        s_mic_en = 0U;
        set_page(PAGE_SPEC);
        run_ui(20);
        shot(dir, theme, "SPEC_MICOFF");
        set_page(PAGE_GRAPH_MIC);
        run_ui(20);
        shot(dir, theme, "MIC_OFF");
        s_mic_en = 1U;
        set_page(PAGE_ATT);
        s_att_ui.mode_3d = 1U;
        s_att_ui.reticle_drawn = 0U;
        s_need_full_clear = 1;
        run_ui(20);
        shot(dir, theme, "ATT_3D");
        s_att_ui.mode_3d = 0U;
        s_red_badges = 1U;
        s_att_ui.reticle_drawn = 0U;
        s_need_full_clear = 1;
        run_ui(20);
        shot(dir, theme, "ATT_NOIMU");
        set_page(PAGE_HOME);
        s_red_badges = 0U;
        check_home(dir, theme);
        check_zero_dialog(dir, theme);
        s_popup_rem = 42U;
        s_popup_text = "CONNECT LOAD|THEN TAP";
        run_ui(20);
        shot(dir, theme, "POPUP");
        s_popup_rem = 0U;
        run_ui(20);
        shot(dir, theme, "POPUP_GO");
        s_popup_text = NULL;
        s_adv_text = "AVG LOCKED BY RATE|LOWER RATE TO <=100HZ|OR SEND *RST";
        run_ui(20);
        shot(dir, theme, "ADVISORY");
        s_adv_text = NULL;
        run_ui(20);
        CHECK(s_ui_missing_glyphs == 0U);
    }
    return 0;
}
