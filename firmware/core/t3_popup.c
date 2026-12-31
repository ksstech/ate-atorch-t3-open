/*
 * ATORCH T3 Open Firmware — Pure-C99 Operator Popup State Machine (DISPlay:TEXT)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_popup.h"
#include "t3_dbg.h"

#include <string.h>

/* Runtime serial debug log level (P2b / D10: default 0 = quiet, reset to 0 on *RST). */
volatile uint8_t g_t3_dbg_level = (uint8_t)T3_DBG_OFF;

void t3_popup_init(t3_popup_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
}

int t3_popup_validate(const char *text, uint8_t *out_lines)
{
    if (!text || text[0] == '\0') {
        return -224;
    }
    uint8_t lines = 1U;
    uint8_t col   = 0U;
    for (size_t i = 0; text[i] != '\0'; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20U || c > 0x7EU) {
            return -224;
        }
        if (c == '|') {
            lines++;
            if (lines > T3_POPUP_MAX_LINES) {
                return -222;
            }
            col = 0U;
        } else {
            col++;
            if (col > T3_POPUP_MAX_LINE_LEN) {
                return -222;
            }
        }
    }
    if (out_lines) *out_lines = lines;
    return 0;
}

int t3_popup_show(t3_popup_state_t *st, const char *text,
                  int32_t seconds, int32_t vib_ms, uint32_t now_ms)
{
    if (!st) return -200;
    if (seconds < 0 || seconds > (int32_t)T3_POPUP_MAX_SEC) {
        return -222;
    }
    if (vib_ms < 0 || vib_ms > (int32_t)T3_POPUP_MAX_VIB_MS) {
        return -222;
    }
    uint8_t lines = 0U;
    int vrc = t3_popup_validate(text, &lines);
    if (vrc != 0) {
        return vrc;
    }
    size_t len = strlen(text);
    if (len >= T3_POPUP_TEXT_CAP) {
        return -222;
    }
    memcpy(st->text, text, len + 1U);
    st->seconds  = (uint16_t)seconds;
    st->vib_ms   = (uint16_t)vib_ms;
    st->active   = 1U;
    st->ack      = 0U;
    st->line_cnt = lines;
    if (seconds > 0) {
        st->end_ms   = now_ms + (uint32_t)seconds * 1000U;
        st->go_fired = 0U;
    } else {
        st->end_ms   = now_ms;
        st->go_fired = 1U;
    }
    return 0;
}

int t3_popup_tick(t3_popup_state_t *st, uint32_t now_ms, uint16_t *out_go_vib_ms)
{
    if (out_go_vib_ms) *out_go_vib_ms = 0U;
    if (!st || !st->active || st->go_fired) {
        return 0;
    }
    if ((int32_t)(now_ms - st->end_ms) >= 0) {
        st->go_fired = 1U;
        if (out_go_vib_ms) *out_go_vib_ms = st->vib_ms;
        return 1;
    }
    return 0;
}

uint16_t t3_popup_rem_s(const t3_popup_state_t *st, uint32_t now_ms)
{
    if (!st || !st->active || st->go_fired) {
        return 0U;
    }
    int32_t rem_ms = (int32_t)(st->end_ms - now_ms);
    if (rem_ms <= 0) {
        return 0U;
    }
    uint32_t rem_s = ((uint32_t)rem_ms + 999U) / 1000U;
    if (rem_s > T3_POPUP_MAX_SEC) rem_s = T3_POPUP_MAX_SEC;
    return (uint16_t)rem_s;
}

int t3_popup_ack(t3_popup_state_t *st)
{
    if (!st || !st->active) {
        return 0;
    }
    st->active = 0U;
    st->ack    = 1U;
    return 1;
}

int t3_popup_clear(t3_popup_state_t *st, uint8_t reset_ack)
{
    if (!st) return 0;
    int was = st->active ? 1 : 0;
    st->active   = 0U;
    st->go_fired = 0U;
    if (reset_ack) {
        st->ack = 0U;
    }
    return was;
}

static size_t extract_pipe_line(const char *text, uint8_t line_cnt, uint8_t idx,
                                char *out, size_t cap)
{
    if (!text || !out || cap == 0U || idx >= line_cnt) {
        if (out && cap > 0U) out[0] = '\0';
        return 0U;
    }
    const char *p = text;
    uint8_t cur = 0U;
    while (*p && cur < idx) {
        if (*p == '|') cur++;
        p++;
    }
    size_t n = 0U;
    while (p[n] != '\0' && p[n] != '|' && n + 1U < cap) {
        out[n] = p[n];
        n++;
    }
    out[n] = '\0';
    return n;
}

size_t t3_popup_get_line(const t3_popup_state_t *st, uint8_t idx, char *out, size_t cap)
{
    if (!st) {
        if (out && cap > 0U) out[0] = '\0';
        return 0U;
    }
    return extract_pipe_line(st->text, st->line_cnt, idx, out, cap);
}

void t3_adv_init(t3_adv_state_t *adv)
{
    if (!adv) return;
    memset(adv, 0, sizeof(*adv));
}

int t3_adv_show(t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                const char *text, uint32_t dur_ms, uint8_t accent, uint32_t now_ms)
{
    if (!adv) return -200;
    if (op_pop && op_pop->active) {
        return 1; /* C2: never pre-empt an active operator DISPlay:TEXT popup */
    }
    uint8_t lines = 0U;
    int vrc = t3_popup_validate(text, &lines);
    if (vrc != 0) {
        return vrc;
    }
    size_t len = strlen(text);
    if (len >= T3_POPUP_TEXT_CAP) {
        return -222;
    }
    memcpy(adv->text, text, len + 1U);
    adv->end_ms   = now_ms + (dur_ms ? dur_ms : T3_DIAG_ADV_AUTO_MS);
    adv->active   = 1U;
    adv->line_cnt = lines;
    adv->accent   = accent ? 1U : 0U;
    return 0;
}

int t3_adv_tick(t3_adv_state_t *adv, uint32_t now_ms)
{
    if (!adv || !adv->active) return 0;
    if ((int32_t)(now_ms - adv->end_ms) >= 0) {
        adv->active = 0U;
        return 1;
    }
    return 0;
}

int t3_adv_dismiss(t3_adv_state_t *adv)
{
    if (!adv || !adv->active) return 0;
    adv->active = 0U;
    return 1;
}

void t3_adv_clear(t3_adv_state_t *adv)
{
    if (!adv) return;
    adv->active = 0U;
}

size_t t3_adv_get_line(const t3_adv_state_t *adv, uint8_t idx, char *out, size_t cap)
{
    if (!adv) {
        if (out && cap > 0U) out[0] = '\0';
        return 0U;
    }
    return extract_pipe_line(adv->text, adv->line_cnt, idx, out, cap);
}

void t3_hid_adv_init(t3_hid_adv_t *h, uint32_t init_ms)
{
    if (!h) return;
    memset(h, 0, sizeof(*h));
    h->init_ms = init_ms;
}

int t3_hid_adv_step(t3_hid_adv_t *h, t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                    uint8_t attached, uint32_t now_ms, uint8_t *out_is_live)
{
    if (out_is_live) *out_is_live = 0U;
    if (!h || !adv) return 0;

    uint8_t att = attached ? 1U : 0U;
    if (!h->boot_checked) {
        if ((uint32_t)(now_ms - h->init_ms) < T3_HID_ADV_BOOT_MS) {
            return 0;
        }
        h->boot_checked  = 1U;
        h->prev_attached = att;
        if (!att) {
            return 0;
        }
        if (t3_adv_show(adv, op_pop, T3_HID_ADV_TEXT, T3_HID_ADV_AUTO_MS, 1U, now_ms) == 0) {
            h->last_adv_ms = now_ms;
            h->has_shown   = 1U;
            if (out_is_live) *out_is_live = 0U;
            return 1;
        }
        return 0;
    }

    uint8_t rising = (!h->prev_attached && att) ? 1U : 0U;
    h->prev_attached = att;
    if (!rising) {
        return 0;
    }
    if (h->has_shown && (uint32_t)(now_ms - h->last_adv_ms) < T3_HID_ADV_COOLDOWN_MS) {
        return 0;
    }
    if (t3_adv_show(adv, op_pop, T3_HID_ADV_TEXT, T3_HID_ADV_AUTO_MS, 1U, now_ms) == 0) {
        h->last_adv_ms = now_ms;
        h->has_shown   = 1U;
        if (out_is_live) *out_is_live = 1U;
        return 1;
    }
    return 0;
}

uint8_t t3_lock_eval(uint8_t remote_locked, uint8_t i2c_stress_active,
                     uint8_t aud_cap_active, uint8_t aud_bench_active)
{
    uint8_t mask = T3_LOCK_NONE;
    if (remote_locked)     mask |= T3_LOCK_REMOTE;
    if (i2c_stress_active) mask |= T3_LOCK_I2C_STRESS;
    if (aud_cap_active)    mask |= T3_LOCK_AUD_CAP;
    if (aud_bench_active)  mask |= T3_LOCK_AUD_BENCH;
    return mask;
}

static int lock_append_tok(char *buf, size_t cap, size_t *pos, const char *tok)
{
    size_t tlen = strlen(tok);
    size_t need = tlen + ((*pos > 0U) ? 1U : 0U);
    if (*pos + need + 1U > cap) {
        return -1;
    }
    if (*pos > 0U) {
        buf[(*pos)++] = ',';
    }
    memcpy(buf + *pos, tok, tlen);
    *pos += tlen;
    buf[*pos] = '\0';
    return 0;
}

int t3_lock_format_reason(uint8_t mask, char *buf, size_t cap)
{
    if (!buf || cap == 0U) return -200;
    size_t pos = 0U;
    buf[0] = '\0';
    if (mask == T3_LOCK_NONE) {
        return (lock_append_tok(buf, cap, &pos, "NONE") == 0) ? 0 : -200;
    }
    if ((mask & T3_LOCK_REMOTE) && lock_append_tok(buf, cap, &pos, "REMOTE") != 0) return -200;
    if ((mask & T3_LOCK_I2C_STRESS) && lock_append_tok(buf, cap, &pos, "I2C_STRESS") != 0) return -200;
    if ((mask & T3_LOCK_AUD_CAP) && lock_append_tok(buf, cap, &pos, "AUD_CAP") != 0) return -200;
    if ((mask & T3_LOCK_AUD_BENCH) && lock_append_tok(buf, cap, &pos, "AUD_BENCH") != 0) return -200;
    if ((mask & T3_LOCK_LOCAL) && lock_append_tok(buf, cap, &pos, "LOCAL") != 0) return -200;
    if (pos == 0U) {
        return (lock_append_tok(buf, cap, &pos, "NONE") == 0) ? 0 : -200;
    }
    return 0;
}

void t3_lock_ui_init(t3_lock_ui_t *lu)
{
    if (!lu) return;
    memset(lu, 0, sizeof(*lu));
}

int t3_lock_ui_on_blocked(t3_lock_ui_t *lu, uint8_t lock_mask,
                          t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                          uint32_t now_ms)
{
    if (!lu || !adv || lock_mask == T3_LOCK_NONE) return 0;
    if ((lock_mask & T3_LOCK_LOCAL) && !(lock_mask & T3_LOCK_REMOTE)) return 0;
    if (op_pop && op_pop->active) return 0;
    if (lu->has_blocked_adv &&
        (uint32_t)(now_ms - lu->last_blocked_adv_ms) < T3_LOCK_ADV_COOLDOWN_MS) {
        return 0;
    }
    const char *txt = (lock_mask & T3_LOCK_REMOTE)
                          ? T3_LOCK_ADV_TEXT_REMOTE
                          : T3_LOCK_ADV_TEXT_BUSY;
    if (t3_adv_show(adv, op_pop, txt, T3_LOCK_ADV_AUTO_MS, 1U, now_ms) == 0) {
        lu->last_blocked_adv_ms = now_ms;
        lu->has_blocked_adv     = 1U;
        return 1;
    }
    return 0;
}

int t3_lock_ui_on_hold_3s(uint8_t lock_mask, uint8_t *io_remote_locked,
                          t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                          uint32_t now_ms)
{
    if (!adv || lock_mask == T3_LOCK_NONE) return 0;
    if (op_pop && op_pop->active) return 0;
    if (lock_mask & T3_LOCK_REMOTE) {
        if (io_remote_locked) *io_remote_locked = 0U;
        (void)t3_adv_show(adv, op_pop, T3_LOCK_ADV_TEXT_CLEARED, T3_LOCK_ADV_AUTO_MS, 0U, now_ms);
        return 2;
    }
    (void)t3_adv_show(adv, op_pop,
                      (lock_mask & T3_LOCK_LOCAL) ? T3_LOCK_ADV_TEXT_LOCAL : T3_LOCK_ADV_TEXT_BUSY_3S,
                      T3_LOCK_ADV_AUTO_MS, 1U, now_ms);
    return 1;
}

int t3_zdlg_open(t3_zdlg_t *d, uint8_t blocked, uint32_t now_ms)
{
    if (!d || d->active || blocked) return 0;
    memset(d, 0, sizeof(*d));
    d->last_ms = now_ms;
    d->key_ms  = now_ms;
    d->active  = 1U;
    return 1;
}

int t3_zdlg_cancel(t3_zdlg_t *d)
{
    if (!d || !d->active) return 0;
    d->active = 0U;
    d->hold   = T3_ZDLG_HOLD_NONE;
    return 1;
}

void t3_zdlg_shown(t3_zdlg_t *d, uint32_t now_ms)
{
    if (!d || !d->active || d->shown) return;
    d->shown_ms = now_ms;
    d->shown    = 1U;
}

void t3_zdlg_key_down(t3_zdlg_t *d, uint32_t now_ms)
{
    if (d) d->key_ms = now_ms;
}

int t3_zdlg_tick(t3_zdlg_t *d, uint8_t blocked, uint32_t now_ms)
{
    if (!d || !d->active) return 0;
    if (blocked || (d->hold == T3_ZDLG_HOLD_NONE &&
                    (uint32_t)(now_ms - d->last_ms) >= T3_ZDLG_TIMEOUT_MS)) {
        return t3_zdlg_cancel(d);
    }
    return 0;
}

t3_zdlg_in_t t3_zdlg_hit(int16_t x, int16_t y)
{
    if (y < T3_ZDLG_BTN_Y || y >= T3_ZDLG_BTN_Y + T3_ZDLG_BTN_H) return T3_ZDLG_IN_OTHER;
    if (x >= T3_ZDLG_CANCEL_X && x < T3_ZDLG_CANCEL_X + T3_ZDLG_BTN_W) return T3_ZDLG_IN_CANCEL;
    if (x >= T3_ZDLG_CONFIRM_X && x < T3_ZDLG_CONFIRM_X + T3_ZDLG_BTN_W) return T3_ZDLG_IN_CONFIRM;
    return T3_ZDLG_IN_OTHER;
}

void t3_zdlg_input(t3_zdlg_t *d, t3_zdlg_in_t in, uint8_t blocked, uint32_t press_ms, uint32_t now_ms)
{
    if (!d || !d->active || t3_zdlg_tick(d, blocked, now_ms)) return;
    if (!d->shown || (int32_t)(press_ms - d->shown_ms) < 0) return;
    if (in == T3_ZDLG_IN_CONFIRM) {
        d->last_ms = now_ms;
    } else if (in == T3_ZDLG_IN_CANCEL || (uint32_t)(press_ms - d->shown_ms) >= T3_ZDLG_GUARD_MS) {
        (void)t3_zdlg_cancel(d);
    }
}

int t3_zdlg_hold_start(t3_zdlg_t *d, t3_zdlg_hold_t src, uint8_t blocked, uint32_t now_ms)
{
    if (!d || !d->active || t3_zdlg_tick(d, blocked, now_ms)) return 0;
    if (!d->shown || src == T3_ZDLG_HOLD_NONE || d->hold != T3_ZDLG_HOLD_NONE) return 0;
    if (src == T3_ZDLG_HOLD_KEY && (uint32_t)(now_ms - d->key_ms) < T3_ZDLG_KEYUP_MS) return 0;
    d->hold    = (uint8_t)src;
    d->hold_ms = now_ms;
    d->last_ms = now_ms;
    return 1;
}

int t3_zdlg_hold_step(t3_zdlg_t *d, uint8_t held, uint8_t blocked, uint32_t now_ms)
{
    if (!d || !d->active || d->hold == T3_ZDLG_HOLD_NONE) return 0;
    if (t3_zdlg_tick(d, blocked, now_ms)) return 0;
    if (!held) {
        d->hold    = T3_ZDLG_HOLD_NONE;
        d->last_ms = now_ms;
        return 0;
    }
    if ((uint32_t)(now_ms - d->hold_ms) < T3_ZDLG_HOLD_MS) return 0;
    (void)t3_zdlg_cancel(d);
    return 1;
}

uint16_t t3_zdlg_progress(const t3_zdlg_t *d, uint16_t full, uint32_t now_ms)
{
    if (!d || !d->active || d->hold == T3_ZDLG_HOLD_NONE) return 0U;
    uint32_t el = (uint32_t)(now_ms - d->hold_ms);
    return (el >= T3_ZDLG_HOLD_MS) ? full : (uint16_t)((el * full) / T3_ZDLG_HOLD_MS);
}
