/*
 * ATORCH T3 Open Firmware — Isolated UI Interface (F1 minimal / future LVGL)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_UI_H
#define T3_UI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize UI mutexes/state before tasks start (safe to call before t3_ble_scpi_start). */
void t3_ui_init(void);

/* Start the UI RTOS task ("t3_ui") with SDK LCD config pointer. */
int t3_ui_start(void *lcd_cfg);

/* Rotation control: deg = -1 (AUTO via SC7A20) or fixed 0, 90, 180, 270. */
int t3_ui_set_rotation(int16_t deg);
int t3_ui_get_rotation(int16_t *cfg_deg, uint16_t *active_deg);

/* Selectable HOME layout (D14): 1 = HERO (default), 0 = MINMAX (preserved across *RST). */
int t3_ui_set_home_layout(uint8_t layout, uint8_t src);
int t3_ui_get_home_layout(uint8_t *out_layout);

/* Local-only volatile REC ARM state (C1, P2-01: armed only via on-device CFG_AUD tap;
 * disarmed immediately on BLE disconnect callback, *RST, or 30-minute timeout,
 * logging REC_ARM / REC_DISARM with v2 = t3_rec_arm_reason_t). */
uint8_t t3_ui_is_rec_armed(uint32_t *rem_sec);
void    t3_ui_disarm_rec_reason(uint8_t reason);

/* v0.6.0 Phase 5: Local volatile OTA ARM state (5 min timeout, cleared on BLE disc / *RST / ABORt) */
uint8_t t3_ui_is_ota_armed(uint32_t *rem_sec);
void    t3_ui_disarm_ota(void);
void    t3_ui_show_ota_committing(void);
void    t3_ui_hide_ota_committing(void);

/* Diagnostic hooks (read-only queries always available; injection/bench behind SYST:DIAG ON). */
int t3_ui_diag_tap(int16_t x, int16_t y);
int t3_ui_diag_swipe(int16_t x1, int16_t y1, int16_t x2, int16_t y2);
int t3_ui_diag_key(uint8_t key_mask); /* 1=L, 2=R, 3=LR */
int t3_ui_diag_set_page(const char *page_name);
int t3_ui_diag_get_state(char *buf, size_t cap);
int t3_ui_diag_lcd_info(char *buf, size_t cap);  /* pure read-only, zero LCD draw */
int t3_ui_diag_lcd_probe(char *buf, size_t cap); /* locked 5-strip LCD timing bench */
void t3_ui_reset_timing_stats(void);
void t3_ui_reset_graph_hold(void);
uint32_t t3_ui_static_ram_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_UI_H */
