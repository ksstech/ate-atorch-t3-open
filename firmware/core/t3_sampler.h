/*
 * ATORCH T3 Open Firmware — 100 Hz (10 ms) Dedicated Sensor Sampler
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_SAMPLER_H
#define T3_SAMPLER_H

#include "t3_meas.h"
#include "t3_evlog.h"
#include "t3_vib.h"
#include "t3_mic.h"
#include "graph_cascade.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize sampler state, load OEM calibration, and start "t3_sampler" RTOS task.
 * Returns 0 on success.
 */
int t3_sampler_start(void);

/* Thread-safe copy of the latest measurement snapshot. */
int t3_sampler_get_snapshot(t3_meas_snapshot_t *out);

/* Lock-paired read-only view of the live snapshot (0 B stack / 0 B copy).
 * Caller MUST hold only for brief non-blocking CPU work (never across LCD,
 * I2C, or BLE I/O) and MUST pair with t3_sampler_snap_release(). */
const t3_meas_snapshot_t *t3_sampler_snap_acquire(void);
void t3_sampler_snap_release(void);

/* Narrow mutex-protected snapshot field views (avoids 184 B stack copies). */
uint16_t t3_sampler_get_avg_count(void);
void t3_sampler_get_ui_diag(uint32_t *out_ts_ms, uint16_t *out_max_loop_ms);
uint8_t t3_sampler_is_time_synced(void);

/* Phase G4: Multi-tier cascading history (500 Hz 10 s Raw T1 + 30/60/240 s cascade, N=240).
 * T3_PWR_T1_SPAN_S is tunable (10 s = 20,000 B default; >= 8 KiB OTA-commit RAM0 floor). */
#define T3_GRAPH_COLS     240U
#ifndef T3_PWR_T1_SPAN_S
#define T3_PWR_T1_SPAN_S  10U
#endif
#define T3_PWR_T1_CAP     (500U * T3_PWR_T1_SPAN_S)

typedef enum {
    T3_GRAPH_GRP_PWR = 0, /* ch0=V (mV), ch1=I (mA), ch2=derived P (mW, 10 mW env scale) */
    T3_GRAPH_GRP_USB = 1, /* ch0=D+ (mV), ch1=D- (mV), ch2=Temp (0.1 C, -32768 sentinel) */
    T3_GRAPH_GRP_VIB = 2, /* ch0=RMS (mg), ch1=Peak (mg), 100 Hz pure envelope */
    T3_GRAPH_GRP_MIC = 3  /* ch0=dBrel (0..105), 20 Hz Raw T1 + 60/240 s envelope */
} t3_graph_grp_t;

/* Populate caller-owned N=240 value column cache under short s_graph_mutex (zero-copy HOLD safe). */
void t3_sampler_query_graph(t3_graph_grp_t grp, uint32_t win_ms,
                            const uint8_t *ch_list, uint8_t num_ch,
                            graph_val_cache_t *cache);

/* Thread-safe copy of the latest 256-sample ripple waveform (mV). */
int t3_sampler_get_ripple_wave(uint16_t out256[256], uint32_t *vpp_uv, uint32_t *freq_hz);

/* Return the t3_meas_ops_t vtable wired to this sampler (for t3_scpi_global_init). */
const t3_meas_ops_t *t3_sampler_get_meas_ops(void);

/* Control actions (also callable from UI / buttons). */
void t3_sampler_reset_accumulators(void);
void t3_sampler_zero_current(void);
uint8_t t3_sampler_get_curr_reverse(void);  /* effective direction, 1 = negated */
uint8_t t3_sampler_get_curr_rev_mode(void); /* T3_I_REV_* */
uint8_t t3_sampler_get_board(void);         /* T3_BOARD_* */
void t3_sampler_cycle_curr_reverse_local(void); /* AUTO -> ON -> OFF and persist (SETTINGS card) */
void t3_sampler_zero_altitude(void);
int  t3_sampler_set_avg_count(uint16_t avg_count, uint8_t src);
int  t3_sampler_set_rotation(int16_t deg);
void t3_sampler_trigger_ripple(void);
void t3_sampler_reset_defaults(void);

/* P6 unified sensor config write/read API (shared by SCPI src=0 and UI src=1;
 * every accepted write logs a SYS CFG_* audit event with v2=src). */
#define T3_CFG_SRC_SCPI     0U
#define T3_CFG_SRC_UI       1U
#define T3_CFG_SRC_LATE_BIT 0x80U /* ORed into audit v2 when an op finishes after caller timeout */

int  t3_sampler_vib_set_state(uint8_t enable, uint8_t src);
int  t3_sampler_vib_set_range(int32_t range_g, uint8_t src);
int  t3_sampler_vib_set_threshold(int32_t thresh_mg, uint8_t src);
void t3_sampler_vib_get_info(t3_vib_state_t *out, uint64_t *out_uptime_ms);

int  t3_sampler_mic_set_state(uint8_t enable, uint8_t src);
int  t3_sampler_mic_set_gain(int32_t gain, uint8_t src);
int  t3_sampler_mic_set_srate(int32_t srate, uint8_t src);
int  t3_sampler_mic_set_dcc(int32_t dcc, uint8_t src);
int  t3_sampler_mic_set_fft_size(int32_t fft_size, uint8_t src);
int  t3_sampler_mic_set_fft_window(uint8_t win, uint8_t src);
int  t3_sampler_mic_set_low(int32_t low_dbrel, uint8_t src);
int  t3_sampler_mic_set_high(int32_t high_dbrel, uint8_t src);
int  t3_sampler_mic_set_hyst(int32_t hyst_dbrel, uint8_t src);
int  t3_sampler_mic_set_dwell(int32_t dwell_ms, uint8_t src);
void t3_sampler_mic_get_info(t3_mic_state_t *out);
/* N6: serialize capture start against sensor config writers (lock order: s_cfg_mutex -> s_cap_mutex). */
void t3_sampler_cfg_lock(void);
void t3_sampler_cfg_unlock(void);

/* v0.5.1 attitude engine API (25 Hz while PAGE_ATT visible, 5 Hz otherwise) */
void t3_sampler_att_set_view(uint8_t active, uint16_t rot_deg);
int  t3_sampler_att_get(t3_att_state_t *out);
int  t3_sampler_att_zero(void);
void t3_sampler_att_zero_clear(void);

/* v0.5.1 Phase 2d operator popup API (DISPlay:TEXT, <= 128 B static RAM, 0 B heap) */
int  t3_sampler_popup_show(const char *text, int32_t seconds, int32_t vib_ms);
int  t3_sampler_popup_get_status(uint8_t *active, uint16_t *rem_s, uint8_t *ack);
int  t3_sampler_popup_get_ui(t3_popup_state_t *out, uint32_t *out_seq, uint16_t *out_rem_s,
                             uint16_t *out_pending_vib_ms);
int  t3_sampler_popup_ack(void);
void t3_sampler_popup_clear(uint8_t reset_ack);

/* P2b / D10 runtime diagnostics unlock & C2-isolated advisory popup API */
uint8_t t3_sampler_diag_is_unlocked(void);
int  t3_sampler_adv_show(const char *text, uint32_t dur_ms, uint8_t accent);
int  t3_sampler_adv_get_ui(t3_adv_state_t *out, uint32_t *out_seq);
int  t3_sampler_adv_dismiss(void);

/* P4 / D12 top-bar red dot & local touch/button lockout API */
uint8_t t3_sampler_get_lock_mask(void);
int     t3_sampler_set_remote_lock(uint8_t locked, uint8_t src);
void    t3_sampler_on_ble_disconnect(void);
void    t3_sampler_lock_on_blocked_input(void);
int     t3_sampler_lock_on_hold_3s(void);

/* P3 thread-safe event log producers (spinlock-protected; never called from ISR)
 * and single-consumer helpers for t3_ble_scpi ("t3_scpi" task). */
void t3_sampler_log_event(uint8_t sev, uint8_t src, const char *tag, int32_t v1, int32_t v2);
int  t3_sampler_evlog_peek(t3_evlog_entry_t *out, t3_evlog_peek_tok_t *tok);
void t3_sampler_evlog_consume(const t3_evlog_peek_tok_t *tok, uint8_t delivered);

/* v0.6.0 Phase 3: LittleFS boot mount & Priority-4 background flush pump (t3_scpi task) */
void t3_sampler_fs_boot_init(void);
/* A saved display setting changed: write it from the flush task once the user stops switching. */
void t3_sampler_ui_cfg_changed(void);
void t3_sampler_fs_flush_tick(uint32_t now_ms);

/* v0.6.0 Phase 6: BLE central peer-MAC allowlist hooks */
int     t3_sampler_ble_acl_on_connect(uint8_t addr_type, const uint8_t peer_le6[6]);
void    t3_sampler_ble_acl_on_disconnect(void);
uint8_t t3_sampler_ble_acl_is_enabled(void);
void    t3_sampler_ble_acl_clear_local(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_SAMPLER_H */
