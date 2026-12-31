/*
 * ATORCH T3 Open Firmware — Pure-C99 Operator Popup State Machine (DISPlay:TEXT)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_POPUP_H
#define T3_POPUP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_POPUP_MAX_LINES     4U
#define T3_POPUP_MAX_LINE_LEN  24U
#define T3_POPUP_TEXT_CAP      100U  /* 4 * 24 + 3 '|' + NUL */
#define T3_POPUP_MAX_SEC       600U
#define T3_POPUP_MAX_VIB_MS    500U

/* P2b / P4 advisory popup timing constants (0 B heap, non-interfering with DISPlay:TEXT) */
#define T3_DIAG_ADV_AUTO_MS    3000U  /* 3 s auto-dismiss for SYST:DIAG unlock/lock advisory */
#define T3_HID_ADV_AUTO_MS     5000U  /* P4 D9: 5 s auto-dismiss for USB [HID] advisory */
#define T3_HID_ADV_COOLDOWN_MS 30000U /* P4 D9: 30 s minimum cooldown between [HID] advisories */
#define T3_HID_ADV_BOOT_MS     1500U  /* P4 D9: wait 1.5 s after boot before startup check */
#define T3_HID_ADV_TEXT        "USB HID CONNECTED|SELF-DRAW / GND LOOP|USE ISOLATED SUPPLY|OR RUN CURR ZERO"

/* Static operator popup state (<= 128 B static RAM, 0 B heap). */
typedef struct {
    char     text[T3_POPUP_TEXT_CAP]; /* 100 B: '|' separated lines, printable ASCII */
    uint32_t end_ms;                  /* 4 B: monotonic target ms when countdown hits 0 */
    uint16_t seconds;                 /* 2 B: initial countdown (0..600) */
    uint16_t vib_ms;                  /* 2 B: haptic pulse duration (0..500) */
    uint8_t  active;                  /* 1 B: 1 while popup is shown */
    uint8_t  ack;                     /* 1 B: 1 after operator tap ACK */
    uint8_t  go_fired;                /* 1 B: 1 once GO state reached */
    uint8_t  line_cnt;                /* 1 B: 1..4 */
} t3_popup_state_t;

/* Non-interfering advisory popup state (P2b SYST:DIAG + P4 HID advisory, C2 rules):
 *   - Completely isolated from t3_popup_state_t (never touches DISPlay:TEXT? or ACK).
 *   - Dropped if an operator DISPlay:TEXT popup is currently active.
 *   - Immediately cleared when an operator DISPlay:TEXT popup arrives.
 *   - Single-slot non-stacking (a newer advisory replaces an older advisory cleanly). */
typedef struct {
    char     text[T3_POPUP_TEXT_CAP]; /* 100 B: '|' separated lines, printable ASCII */
    uint32_t end_ms;                  /* 4 B: auto-dismiss deadline */
    uint8_t  active;                  /* 1 B: 1 while advisory is visible */
    uint8_t  line_cnt;                /* 1 B: 1..4 */
    uint8_t  accent;                  /* 1 B: 0 = cyan (info/lock), 1 = amber (diag unlock/warn) */
} t3_adv_state_t;

void t3_popup_init(t3_popup_state_t *st);

/* Validate printable ASCII (0x20..0x7E), <= 4 lines separated by '|', <= 24 chars/line.
 * Returns 0 on valid, -224 on invalid/empty/non-printable, -222 on line count/length overflow. */
int t3_popup_validate(const char *text, uint8_t *out_lines);

/* Activate (or replace) popup and reset ACK to 0.
 * Returns 0 on success, or SCPI error (-224 / -222). */
int t3_popup_show(t3_popup_state_t *st, const char *text,
                  int32_t seconds, int32_t vib_ms, uint32_t now_ms);

/* Advance countdown state machine. Returns 1 on exact transition into GO (and sets
 * *out_go_vib_ms = st->vib_ms), else 0. */
int t3_popup_tick(t3_popup_state_t *st, uint32_t now_ms, uint16_t *out_go_vib_ms);

/* Remaining countdown seconds (0 when inactive or in GO). */
uint16_t t3_popup_rem_s(const t3_popup_state_t *st, uint32_t now_ms);

/* Operator tap: closes active popup and sets ACK=1. Returns 1 if consumed, 0 if inactive. */
int t3_popup_ack(t3_popup_state_t *st);

/* Close popup without setting ACK (reset_ack=1 for *RST, 0 for DISPlay:TEXT:CLEar).
 * Returns 1 if an active popup was closed, 0 otherwise. */
int t3_popup_clear(t3_popup_state_t *st, uint8_t reset_ack);

/* Extract line index (0..line_cnt-1) into out[25]. Returns line length, or 0 if out of range. */
size_t t3_popup_get_line(const t3_popup_state_t *st, uint8_t idx, char *out, size_t cap);

/* --- Advisory popup API (C2-isolated from DISPlay:TEXT / ACK) --- */
void   t3_adv_init(t3_adv_state_t *adv);
/* Show advisory if op_pop is not active (replaces any prior advisory without stacking).
 * Returns 0 if shown, 1 if dropped because op_pop is active, or negative SCPI error. */
int    t3_adv_show(t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                   const char *text, uint32_t dur_ms, uint8_t accent, uint32_t now_ms);
/* Expire advisory after end_ms. Returns 1 if expired on this tick, else 0. */
int    t3_adv_tick(t3_adv_state_t *adv, uint32_t now_ms);
/* Dismiss advisory on tap/swipe without touching op_pop->ack. Returns 1 if consumed. */
int    t3_adv_dismiss(t3_adv_state_t *adv);
/* Clear advisory immediately (e.g. when DISPlay:TEXT arrives or on *RST). */
void   t3_adv_clear(t3_adv_state_t *adv);
size_t t3_adv_get_line(const t3_adv_state_t *adv, uint8_t idx, char *out, size_t cap);

/* --- P4 D9: USB [HID] boot + live-attach advisory edge/cooldown tracker (12 B, 0 B heap) --- */
typedef struct {
    uint32_t init_ms;
    uint32_t last_adv_ms;
    uint8_t  boot_checked;
    uint8_t  prev_attached;
    uint8_t  has_shown;
} t3_hid_adv_t;

void t3_hid_adv_init(t3_hid_adv_t *h, uint32_t init_ms);
/* Evaluate one 10 Hz poll of usb_otg_online(0) == SLAVE_MODE.
 * Returns 1 if T3_HID_ADV_TEXT was shown into *adv (*out_is_live: 0=boot, 1=live attach),
 * else 0 (still waiting for boot delay, detached, in 30 s cooldown, or dropped by active op_pop). */
int  t3_hid_adv_step(t3_hid_adv_t *h, t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                     uint8_t attached, uint32_t now_ms, uint8_t *out_is_live);

/* --- P4 D12: Top-bar red padlock & local touch/button lockout (pure C99, 0 B heap) --- */
#define T3_LOCK_NONE             0U
#define T3_LOCK_REMOTE           (1U << 0)
#define T3_LOCK_I2C_STRESS       (1U << 1)
#define T3_LOCK_AUD_CAP          (1U << 2)
#define T3_LOCK_AUD_BENCH        (1U << 3)
#define T3_LOCK_LOCAL            (1U << 4) /* screen lock set on the meter; not part of t3_lock_eval() */

/* REM_LOCK audit event v2 source codes */
#define T3_LOCK_SRC_SCPI         0U
#define T3_LOCK_SRC_RST          1U
#define T3_LOCK_SRC_LOCAL_3S     2U
#define T3_LOCK_SRC_BLE_DISC     3U
#define T3_LOCK_SRC_KEY          4U /* left button held (screen lock only) */

#define T3_LOCK_KEY_HOLD_MS      2000U /* left key alone: sets or clears T3_LOCK_LOCAL */
#define T3_LOCK_HOLD_MS          3000U /* >= 3.0 s continuous screen touch hold emergency unlock */
#define T3_LOCK_ADV_AUTO_MS      2000U /* 2 s blocked-tap / unlock advisory */
#define T3_LOCK_ADV_COOLDOWN_MS  5000U /* <= 1 blocked-tap advisory per 5 s */
#define T3_LOCK_ADV_TEXT_REMOTE  "TOUCH LOCKED BY REMOTE|HOLD 3S TO UNLOCK"
#define T3_LOCK_ADV_TEXT_BUSY    "BUSY: REMOTE OP ACTIVE"
#define T3_LOCK_ADV_TEXT_BUSY_3S "BUSY: REMOTE OP ACTIVE|STOP VIA SCPI OR *RST"
#define T3_LOCK_ADV_TEXT_CLEARED "REMOTE LOCK CLEARED"
#define T3_LOCK_ADV_TEXT_LOCAL   "SCREEN LOCKED|HOLD PAGE KEY 2S|TO UNLOCK"

typedef struct {
    uint32_t last_blocked_adv_ms;
    uint8_t  has_blocked_adv;
} t3_lock_ui_t;

/* Compute active 4-bit lockout reason mask from explicit remote lock + automatic busy ops. */
uint8_t t3_lock_eval(uint8_t remote_locked, uint8_t i2c_stress_active,
                     uint8_t aud_cap_active, uint8_t aud_bench_active);
/* Format reason mask as "NONE" or comma-separated "REMOTE,I2C_STRESS,AUD_CAP,AUD_BENCH,LOCAL". */
int     t3_lock_format_reason(uint8_t mask, char *buf, size_t cap);
void    t3_lock_ui_init(t3_lock_ui_t *lu);
/* Rate-limited (<= 1 per 5 s) C2-isolated advisory when local tap/swipe/key is blocked by a
 * remote or busy lock. The screen lock shows none: the UI blinks its padlock.
 * Returns 1 if advisory was shown into *adv, else 0. */
int     t3_lock_ui_on_blocked(t3_lock_ui_t *lu, uint8_t lock_mask,
                              t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                              uint32_t now_ms);
/* Handle >= 3.0 s continuous touch hold while locked & no DISPlay:TEXT popup active.
 * Returns 2 if T3_LOCK_REMOTE was cleared (*io_remote_locked = 0) and confirmation shown,
 * 1 if another lock is active and its notice was shown, or 0 if ignored. T3_LOCK_LOCAL is
 * never cleared by touch. */
int     t3_lock_ui_on_hold_3s(uint8_t lock_mask, uint8_t *io_remote_locked,
                              t3_adv_state_t *adv, const t3_popup_state_t *op_pop,
                              uint32_t now_ms);

/* --- Local "ZERO CURRENT?" confirmation (pure C99, owned by the UI task, 0 B heap) ---
 * Isolated from DISPlay:TEXT and the advisory: it never touches their state or ACK.
 * Coordinates are 240x240 logical screen pixels. The buttons stay clear of the HOME footer
 * (y >= 214) and the SETTINGS ZERO I card (x < 120, y 86..117), so a double tap on either
 * one can never land on a dialog button. */
#define T3_ZDLG_X            12
#define T3_ZDLG_Y            52
#define T3_ZDLG_W            216
#define T3_ZDLG_H            136
#define T3_ZDLG_BTN_Y        134
#define T3_ZDLG_BTN_H        46
#define T3_ZDLG_BTN_W        98
#define T3_ZDLG_CANCEL_X     20
#define T3_ZDLG_CONFIRM_X    122
#define T3_ZDLG_GUARD_MS     400U   /* ignore taps elsewhere this long (second half of a double tap) */
#define T3_ZDLG_HOLD_MS      1000U  /* hold ZERO or the right key this long to confirm */
#define T3_ZDLG_KEYUP_MS     100U   /* the key must have been up this long to count as pressed anew */
#define T3_ZDLG_TIMEOUT_MS   10000U /* auto-cancel after the last interaction */

typedef enum {
    T3_ZDLG_IN_OTHER = 0, /* tap outside both buttons, or a swipe */
    T3_ZDLG_IN_CANCEL,
    T3_ZDLG_IN_CONFIRM
} t3_zdlg_in_t;

typedef enum {
    T3_ZDLG_HOLD_NONE = 0,
    T3_ZDLG_HOLD_TOUCH,
    T3_ZDLG_HOLD_KEY
} t3_zdlg_hold_t;

typedef struct {
    uint32_t last_ms;  /* timeout reference: opening or last interaction */
    uint32_t shown_ms; /* first time the dialog was completely drawn */
    uint32_t key_ms;   /* last time the right key was seen held down */
    uint32_t hold_ms;  /* start of the running hold */
    uint8_t  active;
    uint8_t  shown;
    uint8_t  hold;     /* t3_zdlg_hold_t */
} t3_zdlg_t;

/* Open the dialog, unless blocked (operator popup, lockout, OTA commit). Returns 1 if opened. */
int t3_zdlg_open(t3_zdlg_t *d, uint8_t blocked, uint32_t now_ms);
/* Close without zeroing. Returns 1 if it was open. */
int t3_zdlg_cancel(t3_zdlg_t *d);
/* Report that the dialog is on screen. Input is ignored until then. */
void t3_zdlg_shown(t3_zdlg_t *d, uint32_t now_ms);
/* Report that the right key is still down from an earlier poll, so that contact bounce in the
 * press that opened the dialog is not taken as a new press. */
void t3_zdlg_key_down(t3_zdlg_t *d, uint32_t now_ms);
/* Cancel when blocked, or on timeout unless a hold is running. Returns 1 if closed by this call. */
int t3_zdlg_tick(t3_zdlg_t *d, uint8_t blocked, uint32_t now_ms);
/* Map a tap to a dialog input. */
t3_zdlg_in_t t3_zdlg_hit(int16_t x, int16_t y);
/* Handle a finished tap, swipe or key press that began at press_ms. It can cancel but never
 * confirm. Presses that began before the dialog was visible are ignored. */
void t3_zdlg_input(t3_zdlg_t *d, t3_zdlg_in_t in, uint8_t blocked, uint32_t press_ms, uint32_t now_ms);
/* A new press on ZERO (touch) or of the right key starts a hold. Returns 1 if it started. */
int t3_zdlg_hold_start(t3_zdlg_t *d, t3_zdlg_hold_t src, uint8_t blocked, uint32_t now_ms);
/* Advance a running hold; call on every input poll. held = 0 (released or moved off) resets it
 * and keeps the dialog open. Returns 1 exactly once, when current must be zeroed now; the
 * dialog is then closed. */
int t3_zdlg_hold_step(t3_zdlg_t *d, uint8_t held, uint8_t blocked, uint32_t now_ms);
/* Progress of the running hold, 0..full. */
uint16_t t3_zdlg_progress(const t3_zdlg_t *d, uint16_t full, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* T3_POPUP_H */
