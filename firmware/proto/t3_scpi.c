/*
 * ATORCH T3 Open Firmware — Native SCPI Engine Implementation (ksstech/scpi)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_scpi.h"
#include "t3_version.h"
#include "t3_time.h"
#include "t3_mic.h"
#include "t3_fft.h"
#include "t3_audio_cap.h"
#include "t3_evlog.h"
#include "t3_mem_diag.h"
#include "t3_fs.h"
#include "t3_ui_style.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NUM_OF(a) (sizeof(a) / sizeof((a)[0]))
#define SCPI_OP(field) ((s_ops) ? (s_ops)->field : NULL)

static const t3_meas_ops_t *s_ops = NULL;
static void                *s_ops_ctx = NULL;
static char                 s_idn_buf[48];

static int scpi_norm_rc(int rc)
{
    if (rc == 0) return 0;
    return (rc < -1) ? rc : -200;
}

static int scpi_hw_rc(scpi_t *x, int rc)
{
    if (rc == -240) {
        vScpiError(x, -240, "Hardware error");
        return 0;
    }
    return scpi_norm_rc(rc);
}

static int scpi_fs_rc(scpi_t *x, int rc)
{
    if (rc == 0) return 0;
    if (rc == -256) {
        x->nReply = 0;
        vScpiError(x, -256, "File name not found");
        return 0;
    }
    return scpi_hw_rc(x, rc);
}

static int scpi_call_void(int (*fn)(void *))
{
    if (!fn) return -200;
    return scpi_norm_rc(fn(s_ops_ctx));
}

/* F5: strict variant mapping ANY non-zero op return strictly to -200. */
static int scpi_call_void_strict(int (*fn)(void *))
{
    if (!fn) return -200;
    return (fn(s_ops_ctx) == 0) ? 0 : -200;
}

static int scpi_call_i32(int (*fn)(void *, int32_t), int32_t val)
{
    if (!fn) return -200;
    return scpi_norm_rc(fn(s_ops_ctx, val));
}

static int scpi_call_i32_hw(scpi_t *x, int (*fn)(void *, int32_t), int32_t val)
{
    if (!fn) return -200;
    return scpi_hw_rc(x, fn(s_ops_ctx, val));
}

static int scpi_call_u8_hw(scpi_t *x, int (*fn)(void *, uint8_t), uint8_t val)
{
    if (!fn) return -200;
    return scpi_hw_rc(x, fn(s_ops_ctx, val));
}

static int scpi_reply_str_op_ex(scpi_t *x, int (*fn)(void *, char *, size_t),
                                size_t cap, int strict)
{
    if (!fn) return -200;
    char buf[224];
    if (cap > sizeof(buf)) cap = sizeof(buf);
    buf[0] = '\0';
    int rc = fn(s_ops_ctx, buf, cap);
    if (rc != 0) return strict ? -200 : scpi_norm_rc(rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

static int scpi_reply_str_op(scpi_t *x, int (*fn)(void *, char *, size_t), size_t cap)
{
    return scpi_reply_str_op_ex(x, fn, cap, 0);
}

static int scpi_reply_str_op_strict(scpi_t *x, int (*fn)(void *, char *, size_t), size_t cap)
{
    return scpi_reply_str_op_ex(x, fn, cap, 1);
}

static int scpi_reply_u8_op(scpi_t *x, int (*fn)(void *, uint8_t *), int as_bool)
{
    if (!fn) return -200;
    uint8_t val = 0U;
    if (fn(s_ops_ctx, &val) != 0) return -200;
    vScpiReply(x, "%u", as_bool ? (val ? 1U : 0U) : (unsigned)val);
    return 0;
}

static int scpi_reply_u16_op(scpi_t *x, int (*fn)(void *, uint16_t *))
{
    if (!fn) return -200;
    uint16_t val = 0U;
    if (fn(s_ops_ctx, &val) != 0) return -200;
    vScpiReply(x, "%u", (unsigned)val);
    return 0;
}

static int scpi_reply_u32_op(scpi_t *x, int (*fn)(void *, uint32_t *))
{
    if (!fn) return -200;
    uint32_t val = 0U;
    if (fn(s_ops_ctx, &val) != 0) return -200;
    vScpiReply(x, "%u", (unsigned)val);
    return 0;
}

static int scpi_reply_i16_op(scpi_t *x, int (*fn)(void *, int16_t *))
{
    if (!fn) return -200;
    int16_t val = 0;
    if (fn(s_ops_ctx, &val) != 0) return -200;
    vScpiReply(x, "%d", (int)val);
    return 0;
}

static int get_snap(t3_meas_snapshot_t *snap)
{
    if (!s_ops || !s_ops->get_snapshot) {
        return -200;
    }
    if (s_ops->get_snapshot(s_ops_ctx, snap) != 0) {
        return -200;
    }
    return 0;
}

static int get_ina_snap(t3_meas_snapshot_t *snap)
{
    if (get_snap(snap) != 0 || !snap->ina_valid) {
        return -200;
    }
    return 0;
}

/* For replies with signed current: also fails while the direction may still flip after boot. */
static int get_ina_signed_snap(t3_meas_snapshot_t *snap)
{
    if (get_ina_snap(snap) != 0 || snap->i_dir == T3_I_DIR_PENDING) {
        return -200;
    }
    return 0;
}

static int scpi_reply_ts_synced(scpi_t *x, uint64_t ts_ms, uint8_t synced)
{
    char tbuf[24];
    if (t3_time_format_u64(ts_ms, tbuf, sizeof(tbuf)) < 0) return -200;
    vScpiReply(x, "%s,%u", tbuf, synced ? 1U : 0U);
    return 0;
}

/* IEEE 488.2 device hooks */
static void hook_rst(void)
{
    if (s_ops && s_ops->reset_defaults) {
        (void)s_ops->reset_defaults(s_ops_ctx);
    }
}

static int hook_tst(void)
{
    if (s_ops && s_ops->self_test) {
        return (s_ops->self_test(s_ops_ctx) == 0) ? 0 : 1;
    }
    return 1;
}

/* SYSTem commands */
static int fn_syst_uptime_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint64_t up_ms = 0ULL;
    if (s_ops && s_ops->time_get_uptime_ms) {
        if (s_ops->time_get_uptime_ms(s_ops_ctx, &up_ms) != 0) return -200;
    } else {
        t3_meas_snapshot_t snap;
        int err = get_snap(&snap);
        if (err != 0) return err;
        up_ms = (uint64_t)snap.timestamp_ms;
    }
    char sbuf[24];
    if (t3_time_format_u64(up_ms / 1000ULL, sbuf, sizeof(sbuf)) < 0) return -200;
    vScpiReply(x, "%s.%03u", sbuf, (unsigned)(up_ms % 1000ULL));
    return 0;
}

static int fn_syst_diag_loop_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%u", (unsigned)snap.max_loop_ms);
    return 0;
}

static int fn_syst_diag_mem_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    char buf[48];
    if (t3_mem_format_release(snap.heap_free_b, snap.heap_min_free_sampled,
                              snap.heap_total_b, buf, sizeof(buf)) < 0) {
        return -200;
    }
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_syst_diag_mem_peak_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_get_mem_peak), 192U);
}

static int fn_syst_diag_stack_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_get_stack), 160U);
}

static int fn_syst_ble_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_ble_link_info_t info;
    memset(&info, 0, sizeof(info));
    if (s_ops && s_ops->get_ble_info) {
        if (s_ops->get_ble_info(s_ops_ctx, &info) != 0) {
            return -200;
        }
    }
    if (!info.connected) {
        vScpiReply(x, "DISCONNECTED");
    } else {
        vScpiReply(x, "CONNECTED,MTU=%u,NOTIFY=%u",
                   (unsigned)info.mtu, info.notify_en ? 1U : 0U);
    }
    return 0;
}

static int fn_syst_date(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!SCPI_OP(time_set_date)) return -200;
    return scpi_norm_rc(s_ops->time_set_date(s_ops_ctx, v[0].i, v[1].i, v[2].i));
}

static int fn_syst_date_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(time_get_date)) return -200;
    int32_t y = 2000, mo = 1, d = 1;
    if (s_ops->time_get_date(s_ops_ctx, &y, &mo, &d) != 0) return -200;
    vScpiReply(x, "%04d,%02d,%02d", (int)y, (int)mo, (int)d);
    return 0;
}

static int fn_syst_time(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!SCPI_OP(time_set_hms)) return -200;
    return scpi_norm_rc(s_ops->time_set_hms(s_ops_ctx, v[0].i, v[1].i, v[2].i));
}

static int fn_syst_time_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(time_get_hms)) return -200;
    int32_t h = 0, mi = 0, s = 0;
    if (s_ops->time_get_hms(s_ops_ctx, &h, &mi, &s) != 0) return -200;
    vScpiReply(x, "%02d,%02d,%02d", (int)h, (int)mi, (int)s);
    return 0;
}

static int fn_syst_time_epoch(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint64_t epoch_ms = 0ULL;
    int err = t3_time_parse_epoch_str(v[0].s, &epoch_ms);
    if (err != 0) return err;
    if (!SCPI_OP(time_set_epoch_ms)) return -200;
    return scpi_norm_rc(s_ops->time_set_epoch_ms(s_ops_ctx, epoch_ms));
}

static int fn_syst_time_epoch_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(time_get_epoch_ms)) return -200;
    uint64_t ts_ms = 0ULL;
    uint8_t synced = 0U;
    if (s_ops->time_get_epoch_ms(s_ops_ctx, &ts_ms, &synced) != 0) return -200;
    if (!synced) {
        vScpiReply(x, "0.000");
    } else {
        char sbuf[24];
        if (t3_time_format_u64(ts_ms / 1000ULL, sbuf, sizeof(sbuf)) < 0) return -200;
        vScpiReply(x, "%s.%03u", sbuf, (unsigned)(ts_ms % 1000ULL));
    }
    return 0;
}

static int fn_syst_time_synced_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(time_get_epoch_ms)) return -200;
    uint64_t ts_ms = 0ULL;
    uint8_t synced = 0U;
    if (s_ops->time_get_epoch_ms(s_ops_ctx, &ts_ms, &synced) != 0) return -200;
    vScpiReply(x, "%u", synced ? 1U : 0U);
    return 0;
}

static int fn_syst_log_count_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(log_stats)) return -200;
    uint32_t q = 0, d = 0;
    if (s_ops->log_stats(s_ops_ctx, &q, &d) != 0) return -200;
    vScpiReply(x, "%u,%u", (unsigned)q, (unsigned)d);
    return 0;
}

static int fn_syst_log_pop_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(log_pop)) return -200;
    char buf[T3_EVLOG_LINE_MAX];
    buf[0] = '\0';
    int rc = s_ops->log_pop(s_ops_ctx, buf, sizeof(buf));
    if (rc < 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%s", (rc == 0) ? "EMPTY" : buf);
    return 0;
}

static int fn_syst_log_clear(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(log_clear));
}

/* MEASure commands */
static int fn_meas_volt_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.vbus_uv / 1e6);
    return 0;
}

static int fn_meas_curr_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_signed_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.ibus_ua / 1e6);
    return 0;
}

static int fn_meas_pow_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.power_uw / 1e6);
    return 0;
}

static int fn_meas_res_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    int64_t abs_i_ua = (snap.ibus_ua >= 0) ? (int64_t)snap.ibus_ua : -(int64_t)snap.ibus_ua;
    if (abs_i_ua < 1000) { /* < 1 mA */
        return -200;
    }
    double r_ohm = fabs((double)snap.vbus_uv) / (double)abs_i_ua;
    vScpiReply(x, "%.4f", r_ohm);
    return 0;
}

static int fn_meas_volt_min_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.vbus_min_uv / 1e6);
    return 0;
}

static int fn_meas_volt_max_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.vbus_max_uv / 1e6);
    return 0;
}

static int fn_meas_curr_max_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.ibus_max_ua / 1e6);
    return 0;
}

static int fn_meas_pow_max_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_snap(&snap) != 0) return -200;
    vScpiReply(x, "%.6f", (double)snap.power_max_uw / 1e6);
    return 0;
}

static int ensure_ripple(t3_meas_snapshot_t *snap)
{
    if (s_ops && s_ops->trigger_ripple) {
        (void)s_ops->trigger_ripple(s_ops_ctx);
    }
    int err = get_snap(snap);
    if (err != 0 || !snap->ripple_valid) {
        return -200;
    }
    return 0;
}

static int fn_meas_volt_ripp_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = ensure_ripple(&snap);
    if (err != 0) return err;
    uint32_t vpp_uv = snap.ripple_vpp_uv;
    if (SCPI_OP(ripp_cal_get)) {
        t3_ripple_cal_t rcal;
        if (s_ops->ripp_cal_get(s_ops_ctx, &rcal) == 0) {
            vpp_uv = t3_ripple_cal_apply_uv(vpp_uv, &rcal);
        }
    }
    vScpiReply(x, "%.6f", (double)vpp_uv / 1e6);
    return 0;
}

static int fn_meas_freq_ripp_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = ensure_ripple(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.1f", (double)snap.ripple_freq_hz);
    return 0;
}

static int fn_meas_volt_dplus_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.4f", (double)snap.dp_uv / 1e6);
    return 0;
}

static int fn_meas_volt_dminus_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.4f", (double)snap.dm_uv / 1e6);
    return 0;
}

static int fn_meas_temp_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    if (!snap.temp_valid) return -241;
    vScpiReply(x, "%.1f", (double)snap.temp_deci_c / 10.0);
    return 0;
}

static int fn_meas_pres_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    if (!snap.baro_valid || snap.pressure_pa == 0U) {
        return -241;
    }
    vScpiReply(x, "%.2f", (double)snap.pressure_pa / 100.0);
    return 0;
}

static int fn_meas_alt_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    if (!snap.baro_valid || snap.pressure_pa == 0U) {
        return -241;
    }
    vScpiReply(x, "%.1f", (double)snap.altitude_dm / 10.0);
    return 0;
}

static int fn_sens_pres_zero(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(zero_altitude));
}

static int str_eq_ci_4(const char *s, const char *ref)
{
    while (*s && *ref) {
        char a = (*s >= 'a' && *s <= 'z') ? (char)(*s - 32) : *s;
        char b = (*ref >= 'a' && *ref <= 'z') ? (char)(*ref - 32) : *ref;
        if (a != b) return 0;
        s++; ref++;
    }
    return (*s == '\0' && *ref == '\0');
}

static int parse_rot_str(const char *s, int16_t *out_deg)
{
    if (!s || !out_deg) return -1;
    if (str_eq_ci_4(s, "AUTO")) { *out_deg = -1;  return 0; }
    if (strcmp(s, "0") == 0)    { *out_deg = 0;   return 0; }
    if (strcmp(s, "90") == 0)   { *out_deg = 90;  return 0; }
    if (strcmp(s, "180") == 0)  { *out_deg = 180; return 0; }
    if (strcmp(s, "270") == 0)  { *out_deg = 270; return 0; }
    return -1;
}

static int fn_disp_rot(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    int16_t deg = 0;
    if (parse_rot_str(v[0].s, &deg) != 0) {
        return -224;
    }
    if (!s_ops || !s_ops->set_rotation ||
        s_ops->set_rotation(s_ops_ctx, deg) != 0) {
        return -200;
    }
    return 0;
}

static int fn_disp_rot_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    int16_t cfg_deg = -1;
    uint16_t active_deg = 0;
    if (!s_ops || !s_ops->get_rotation ||
        s_ops->get_rotation(s_ops_ctx, &cfg_deg, &active_deg) != 0) {
        return -200;
    }
    if (cfg_deg < 0) {
        vScpiReply(x, "AUTO,%u", (unsigned)active_deg);
    } else {
        vScpiReply(x, "%u,%u", (unsigned)cfg_deg, (unsigned)active_deg);
    }
    return 0;
}

static int str_eq_ci_any(const char *a, const char *b);
static int parse_on_off(const char *s, uint8_t *out_en);

static int parse_home_layout(const char *s, uint8_t *out_layout)
{
    if (!s || !out_layout) return -1;
    if (strcmp(s, "1") == 0 || str_eq_ci_any(s, "HERO")) {
        *out_layout = T3_HOME_HERO;
        return 0;
    }
    if (strcmp(s, "0") == 0 || str_eq_ci_any(s, "MINM") || str_eq_ci_any(s, "MINMAX")) {
        *out_layout = T3_HOME_MINMAX;
        return 0;
    }
    if (strcmp(s, "2") == 0 || str_eq_ci_any(s, "BIG")) {
        *out_layout = T3_HOME_BIG;
        return 0;
    }
    return -1;
}

static int fn_disp_home(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t layout = 1U;
    if (parse_home_layout(v[0].s, &layout) != 0) {
        return -224;
    }
    if (!SCPI_OP(set_home_layout) ||
        s_ops->set_home_layout(s_ops_ctx, layout, 0U) != 0) {
        return -200;
    }
    return 0;
}

static int fn_disp_home_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint8_t layout = 1U;
    if (!SCPI_OP(get_home_layout) ||
        s_ops->get_home_layout(s_ops_ctx, &layout) != 0) {
        return -200;
    }
    vScpiReply(x, "%s", (layout == T3_HOME_BIG) ? "BIG" : (layout == T3_HOME_HERO) ? "HERO" : "MINMAX");
    return 0;
}

static int fn_disp_theme(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t theme = 0U;
    if (t3_theme_parse(v[0].s, &theme) != 0) {
        return -224;
    }
    return (SCPI_OP(set_theme) && s_ops->set_theme(s_ops_ctx, theme) == 0) ? 0 : -200;
}

static int fn_disp_theme_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint8_t theme = 0U;
    if (!SCPI_OP(get_theme) || s_ops->get_theme(s_ops_ctx, &theme) != 0) {
        return -200;
    }
    vScpiReply(x, "%s", t3_theme_name(theme));
    return 0;
}

static int fn_disp_theme_cat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    char buf[96];
    size_t len = 0U;
    for (uint8_t t = 0U; t < T3_THEME_COUNT; t++) {
        int w = snprintf(buf + len, sizeof(buf) - len, "%s%s", t ? "," : "", t3_theme_name(t));
        if (w < 0 || (size_t)w >= sizeof(buf) - len) {
            return -200;
        }
        len += (size_t)w;
    }
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_disp_font(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t font;
    if (str_eq_ci_any(v[0].s, "SMO") || str_eq_ci_any(v[0].s, "SMOOTH")) {
        font = T3_FONT_SMOOTH;
    } else if (str_eq_ci_any(v[0].s, "PIX") || str_eq_ci_any(v[0].s, "PIXEL")) {
        font = T3_FONT_PIXEL;
    } else {
        return -224;
    }
    return (SCPI_OP(set_font) && s_ops->set_font(s_ops_ctx, font) == 0) ? 0 : -200;
}

static int fn_disp_font_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint8_t font = 0U;
    if (!SCPI_OP(get_font) || s_ops->get_font(s_ops_ctx, &font) != 0) {
        return -200;
    }
    vScpiReply(x, "%s", (font == T3_FONT_SMOOTH) ? "SMOOTH" : "PIXEL");
    return 0;
}

static int fn_disp_units(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t on = 0U;
    int err = parse_on_off(v[0].s, &on);
    if (err != 0) return err;
    return (SCPI_OP(set_units) && s_ops->set_units(s_ops_ctx, on) == 0) ? 0 : -200;
}

static int fn_disp_units_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint8_t on = 0U;
    if (!SCPI_OP(get_units) || s_ops->get_units(s_ops_ctx, &on) != 0) {
        return -200;
    }
    vScpiReply(x, "%u", (unsigned)on);
    return 0;
}

static int fn_disp_text(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!s_ops || !s_ops->popup_show) {
        return -200;
    }
    int32_t seconds = bScpiGiven(x, 1) ? v[1].i : 0;
    int32_t vib_ms  = bScpiGiven(x, 2) ? v[2].i : 0;
    return s_ops->popup_show(s_ops_ctx, v[0].s, seconds, vib_ms);
}

static int fn_disp_text_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    uint8_t active = 0U, ack = 0U;
    uint16_t rem_s = 0U;
    if (!s_ops || !s_ops->popup_get ||
        s_ops->popup_get(s_ops_ctx, &active, &rem_s, &ack) != 0) {
        return -200;
    }
    vScpiReply(x, "%u,%u,%u", (unsigned)active, (unsigned)rem_s, (unsigned)ack);
    return 0;
}

static int fn_disp_text_clr(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!SCPI_OP(popup_clear)) return -200;
    return s_ops->popup_clear(s_ops_ctx);
}

/* P2b / D10: Runtime diagnostics unlock & serial debug log level */

static int str_eq_ci_any(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static int parse_dbg_level(const char *s, uint8_t *out_lvl)
{
    if (!s || !out_lvl) return -224;
    if (strcmp(s, "0") == 0 || str_eq_ci_any(s, "OFF"))  { *out_lvl = 0U; return 0; }
    if (strcmp(s, "1") == 0 || str_eq_ci_any(s, "ERR") || str_eq_ci_any(s, "ERROR")) {
        *out_lvl = 1U; return 0;
    }
    if (strcmp(s, "2") == 0 || str_eq_ci_any(s, "INFO")) { *out_lvl = 2U; return 0; }
    if (strcmp(s, "3") == 0 || str_eq_ci_any(s, "VERB") || str_eq_ci_any(s, "VERBOSE")) {
        *out_lvl = 3U; return 0;
    }
    /* Numeric string outside 0..3 -> -222 (out of range); non-numeric token -> -224 */
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    if (*p >= '0' && *p <= '9') {
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '\0') return -222;
    }
    return -224;
}

static int fn_syst_diag_state(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t en = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    if (!SCPI_OP(diag_set_unlocked)) return -200;
    return scpi_norm_rc(s_ops->diag_set_unlocked(s_ops_ctx, en, 0U));
}

static int fn_syst_diag_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(diag_get_unlocked), 1);
}

/* P4 / D12: Explicit remote touch lock & effective lockout query */
static int fn_syst_lock_state(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t en = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    if (!SCPI_OP(lock_set_remote)) return -200;
    return scpi_norm_rc(s_ops->lock_set_remote(s_ops_ctx, en, (uint8_t)T3_LOCK_SRC_SCPI));
}

static int fn_syst_lock_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(lock_get_mask)) return -200;
    uint8_t mask = 0U;
    if (s_ops->lock_get_mask(s_ops_ctx, &mask) != 0) return -200;
    vScpiReply(x, "%u", (unsigned)(mask ? 1U : 0U));
    return 0;
}

static int fn_syst_lock_reason_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(lock_get_mask)) return -200;
    uint8_t mask = 0U;
    if (s_ops->lock_get_mask(s_ops_ctx, &mask) != 0) return -200;
    char buf[48];
    if (t3_lock_format_reason(mask, buf, sizeof(buf)) != 0) return -200;
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_syst_dbg_level(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t lvl = 0U;
    int err = parse_dbg_level(v[0].s, &lvl);
    if (err != 0) return err;
    if (!SCPI_OP(dbg_set_level)) return -200;
    return scpi_norm_rc(s_ops->dbg_set_level(s_ops_ctx, lvl, 0U));
}

static int fn_syst_dbg_level_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(dbg_get_level), 0);
}

/* Disruptive DIAG:* command IDs logged as DIAG_LOCKED v1 when rejected with -221 */
enum {
    DIAG_CMD_TAP            = 1,
    DIAG_CMD_SWIPE          = 2,
    DIAG_CMD_KEY            = 3,
    DIAG_CMD_PAGE           = 4,
    DIAG_CMD_ROT_SET        = 5,
    DIAG_CMD_I2C_SCAN       = 6,
    DIAG_CMD_I2C_MODE_SET   = 7,
    DIAG_CMD_I2C_STRESS     = 8,
    DIAG_CMD_I2C_ABORT      = 9,
    DIAG_CMD_I2C_STATS_RST  = 10,
    DIAG_CMD_LOG_BURST      = 11,
    DIAG_CMD_VIB_HOLD       = 12,
    DIAG_CMD_VIB_MOTOR      = 13,
    DIAG_CMD_MIC_PREG       = 14,
    DIAG_CMD_MIC_WAKE       = 15,
    DIAG_CMD_MIC_BENCH      = 16,
    DIAG_CMD_DCACHE_FILL    = 17,
    DIAG_CMD_DCACHE_CHECK   = 18,
    DIAG_CMD_MIC_BL         = 19,
    DIAG_CMD_AUD_BENCH_SET  = 20,
    DIAG_CMD_AUD_DROP       = 21,
    DIAG_CMD_AUD_EXPIRE     = 22,
    DIAG_CMD_LCD_BENCH      = 23,
    DIAG_CMD_MMEM_FORMAT    = 24,
    DIAG_CMD_OTA_BEGIN      = 25,
    DIAG_CMD_OTA_SPIPROBE   = 26,
    DIAG_CMD_BLE_ACL        = 27,
    DIAG_CMD_REBOOT         = 28,
    DIAG_CMD_CRASH_CLEAR    = 29
};

static int scpi_diag_unlocked(int32_t cmd_id)
{
    uint8_t unlocked = 0U;
    if (SCPI_OP(diag_get_unlocked)) {
        (void)s_ops->diag_get_unlocked(s_ops_ctx, &unlocked);
    }
    if (!unlocked) {
        if (SCPI_OP(diag_log_locked)) {
            s_ops->diag_log_locked(s_ops_ctx, cmd_id);
        }
        return 0;
    }
    return 1;
}

static int fn_diag_tap(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_TAP)) return -221;
    if (!SCPI_OP(diag_touch_tap) ||
        s_ops->diag_touch_tap(s_ops_ctx, (int16_t)v[0].i, (int16_t)v[1].i) != 0) {
        return -200;
    }
    return 0;
}

static int fn_diag_swipe(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_SWIPE)) return -221;
    if (!SCPI_OP(diag_touch_swipe) ||
        s_ops->diag_touch_swipe(s_ops_ctx, (int16_t)v[0].i, (int16_t)v[1].i,
                                (int16_t)v[2].i, (int16_t)v[3].i) != 0) {
        return -200;
    }
    return 0;
}

static int fn_diag_key(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_KEY)) return -221;
    uint8_t mask = (uint8_t)(v[0].i + 1); /* 0->L(1), 1->R(2), 2->LR(3) */
    if (!SCPI_OP(diag_key) || s_ops->diag_key(s_ops_ctx, mask) != 0) {
        return -200;
    }
    return 0;
}

static int fn_diag_page(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_PAGE)) return -221;
    if (!SCPI_OP(diag_set_page) ||
        s_ops->diag_set_page(s_ops_ctx, v[0].s) != 0) {
        return -224;
    }
    return 0;
}

static int fn_diag_rot(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_ROT_SET)) return -221;
    int16_t deg = 0;
    if (parse_rot_str(v[0].s, &deg) != 0) {
        return -224;
    }
    int (*rot_fn)(void *, int16_t) = SCPI_OP(diag_set_rotation)
        ? s_ops->diag_set_rotation : SCPI_OP(set_rotation);
    if (!rot_fn || rot_fn(s_ops_ctx, deg) != 0) {
        return -200;
    }
    return 0;
}

static int fn_diag_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_get_ui_state), 224U);
}

static int fn_diag_i2c_scan_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_I2C_SCAN)) return -221;
    uint8_t bus = 0;
    int err = t3_i2c_parse_bus(v[0].s, &bus);
    if (err != 0) return err;
    if (!SCPI_OP(diag_i2c_scan)) return -200;
    char buf[192];
    buf[0] = '\0';
    int rc = s_ops->diag_i2c_scan(s_ops_ctx, bus, buf, sizeof(buf));
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_diag_i2c_mode(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_I2C_MODE_SET)) return -221;
    uint8_t bus = 0, drv = 0;
    int err = t3_i2c_parse_bus(v[0].s, &bus);
    if (err != 0) return err;
    err = t3_i2c_parse_drv(v[1].s, &drv);
    if (err != 0) return err;
    err = t3_i2c_validate_mode(bus, drv, v[2].i);
    if (err != 0) return err;
    if (!SCPI_OP(diag_i2c_set_mode)) return -200;
    return scpi_norm_rc(s_ops->diag_i2c_set_mode(s_ops_ctx, bus, drv, (uint16_t)v[2].i));
}

static int fn_diag_i2c_mode_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t bus = 0, drv = 0;
    uint16_t khz = 0;
    int err = t3_i2c_parse_bus(v[0].s, &bus);
    if (err != 0) return err;
    if (!SCPI_OP(diag_i2c_get_mode) ||
        s_ops->diag_i2c_get_mode(s_ops_ctx, bus, &drv, &khz) != 0) {
        return -200;
    }
    vScpiReply(x, "%s,%u", t3_i2c_drv_name(drv), (unsigned)khz);
    return 0;
}

static int fn_diag_i2c_stress(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_I2C_STRESS)) return -221;
    uint8_t bus = 0;
    int err = t3_i2c_parse_bus(v[0].s, &bus);
    if (err != 0) return err;
    err = t3_i2c_validate_stress_count(v[1].i);
    if (err != 0) return err;
    if (!SCPI_OP(diag_i2c_stress_start)) return -200;
    return scpi_norm_rc(s_ops->diag_i2c_stress_start(s_ops_ctx, bus, (uint32_t)v[1].i));
}

static int fn_diag_i2c_stress_abort(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_I2C_ABORT)) return -221;
    return scpi_call_void(SCPI_OP(diag_i2c_stress_abort));
}

static int fn_diag_i2c_stats_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t bus = 0;
    int err = t3_i2c_parse_bus(v[0].s, &bus);
    if (err != 0) return err;
    if (!SCPI_OP(diag_i2c_get_stats)) return -200;
    t3_i2c_stats_t st;
    memset(&st, 0, sizeof(st));
    int rc = s_ops->diag_i2c_get_stats(s_ops_ctx, bus, &st);
    if (rc != 0) return scpi_norm_rc(rc);
    char buf[220];
    if (t3_i2c_format_stats(&st, buf, sizeof(buf)) < 0) return -200;
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_diag_i2c_stats_reset(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_I2C_STATS_RST)) return -221;
    int8_t bus = -1;
    if (x->Given & 1UL) {
        uint8_t b = 0;
        int err = t3_i2c_parse_bus(v[0].s, &b);
        if (err != 0) return err;
        bus = (int8_t)b;
    }
    if (!SCPI_OP(diag_i2c_reset_stats)) return -200;
    return scpi_norm_rc(s_ops->diag_i2c_reset_stats(s_ops_ctx, bus));
}

static int fn_diag_mem_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op(x, SCPI_OP(diag_get_mem), 224U);
}

static int fn_diag_log_burst(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_LOG_BURST)) return -221;
    if (v[0].i < 1 || v[0].i > 128) return -222;
    if (!SCPI_OP(diag_log_burst)) return -200;
    return scpi_norm_rc(s_ops->diag_log_burst(s_ops_ctx, (uint32_t)v[0].i));
}

static int fn_diag_vib_hold(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_VIB_HOLD)) return -221;
    if (v[0].i < 10 || v[0].i > 500) return -222;
    if (!SCPI_OP(diag_vib_hold)) return -200;
    return scpi_norm_rc(s_ops->diag_vib_hold(s_ops_ctx, (uint16_t)v[0].i));
}

static int fn_diag_vib_motor(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_VIB_MOTOR)) return -221;
    if (v[0].i < 20 || v[0].i > 500) return -222;
    if (v[1].i != 0 && v[1].i != 1) return -222;
    if (!SCPI_OP(diag_vib_motor)) return -200;
    return scpi_norm_rc(s_ops->diag_vib_motor(s_ops_ctx, (uint16_t)v[0].i, (uint8_t)v[1].i));
}

static int fn_diag_mic_regs_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op(x, SCPI_OP(diag_mic_regs), 128U);
}

static int fn_diag_mic_preg(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_MIC_PREG)) return -221;
    if (v[0].i != 0 && v[0].i != 1) return -222;
    if (!SCPI_OP(diag_mic_set_preg)) return -200;
    return scpi_norm_rc(s_ops->diag_mic_set_preg(s_ops_ctx, (uint8_t)v[0].i));
}

static int fn_diag_mic_wake(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_MIC_WAKE)) return -221;
    uint8_t en = 0;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    if (!SCPI_OP(diag_mic_wake_probe)) return -200;
    return scpi_norm_rc(s_ops->diag_mic_wake_probe(s_ops_ctx, en));
}

static int fn_diag_mic_bench_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_MIC_BENCH)) return -221;
    return scpi_reply_str_op(x, SCPI_OP(diag_mic_bench), 224U);
}

static int fn_diag_dcache_fill_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_DCACHE_FILL)) return -221;
    if (!SCPI_OP(diag_dcache_fill)) return -200;
    char buf[96];
    buf[0] = '\0';
    int rc = s_ops->diag_dcache_fill(s_ops_ctx, buf, sizeof(buf));
    if (rc == -221) return -221;
    if (rc != 0) return -200;
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_diag_dcache_check_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_DCACHE_CHECK)) return -221;
    if (!SCPI_OP(diag_dcache_check)) return -200;
    char buf[96];
    buf[0] = '\0';
    int rc = s_ops->diag_dcache_check(s_ops_ctx, buf, sizeof(buf));
    if (rc == -221) return -221;
    if (rc != 0) return -200;
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_diag_mic_bl(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_MIC_BL)) return -221;
    if (!SCPI_OP(diag_mic_set_bl)) return -200;
    if (v[0].i < 0 || v[0].i > 100) return -222;
    return (s_ops->diag_mic_set_bl(s_ops_ctx, (uint8_t)v[0].i) == 0) ? 0 : -200;
}

static int fn_diag_aud_bench(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_AUD_BENCH_SET)) return -221;
    if (!SCPI_OP(diag_aud_bench_start)) return -200;
    if (v[0].i < 20 || v[0].i > 500 || v[1].i < 500 || v[1].i > 30000) return -222;
    return scpi_norm_rc(s_ops->diag_aud_bench_start(s_ops_ctx, (uint16_t)v[0].i, (uint16_t)v[1].i));
}

static int fn_diag_aud_bench_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_aud_bench_status), 128U);
}

static int fn_diag_aud_drop(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_AUD_DROP)) return -221;
    return scpi_call_void_strict(SCPI_OP(diag_aud_force_drop));
}

static int fn_diag_aud_expire(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_AUD_EXPIRE)) return -221;
    return scpi_call_void_strict(SCPI_OP(diag_aud_force_expire));
}

static int fn_diag_lcd_info_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    /* P2b / D10: pure read-only DBI clock & frame stats (no LCD draw, always available) */
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_lcd_info), 192U);
}

static int fn_diag_lcd_bench_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    /* P2b / D10: disruptive 5-strip LCD probe moved behind runtime unlock */
    if (!scpi_diag_unlocked(DIAG_CMD_LCD_BENCH)) return -221;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_lcd_probe), 192U);
}

/* SENSe commands */
static int fn_sens_charge_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.6f", (double)snap.charge_uas / 3.6e9);
    return 0;
}

static int fn_sens_energy_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.6f", (double)snap.energy_uws / 3.6e9);
    return 0;
}

static int fn_sens_time_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%.3f", (double)snap.active_time_ms / 1000.0);
    return 0;
}

static int fn_sens_time_session_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    char sbuf[24];
    if (t3_time_format_u64(snap.session_time_ms / 1000ULL, sbuf, sizeof(sbuf)) < 0) return -200;
    vScpiReply(x, "%s.%03u", sbuf, (unsigned)(snap.session_time_ms % 1000ULL));
    return 0;
}

static int fn_sens_acc_reset(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(reset_accumulators));
}

static int fn_sens_curr_zero(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(zero_current));
}

static int fn_sens_curr_db(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (v[0].d < 0.0 || v[0].d > 10.0) return -222;
    uint32_t ua = (uint32_t)(v[0].d * 1000.0 + 0.5);
    if (ua > T3_CURR_DEADBAND_MAX_UA) ua = T3_CURR_DEADBAND_MAX_UA;
    if (!SCPI_OP(set_curr_deadband)) return -200;
    return scpi_norm_rc(s_ops->set_curr_deadband(s_ops_ctx, (uint16_t)ua));
}

static int fn_sens_curr_db_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(get_curr_deadband)) return -200;
    uint16_t ua = 0U;
    if (s_ops->get_curr_deadband(s_ops_ctx, &ua) != 0) return -200;
    vScpiReply(x, "%.2f", (double)ua / 1000.0);
    return 0;
}

static int fn_sens_peak_volt_time_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_snap(&snap) != 0) return -200;
    return scpi_reply_ts_synced(x, snap.vbus_max_ts_ms, snap.vbus_max_synced);
}

static int fn_sens_peak_curr_time_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_snap(&snap) != 0) return -200;
    return scpi_reply_ts_synced(x, snap.ibus_max_ts_ms, snap.ibus_max_synced);
}

static int fn_sens_curr_zero_time_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_snap(&snap) != 0) return -200;
    return scpi_reply_ts_synced(x, snap.last_zero_ts_ms, snap.last_zero_synced);
}

static int fn_sens_avg_count(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    int32_t avg = v[0].i;
    if (avg < 0 || avg > 65535 || t3_ina_avg_code((uint16_t)avg) < 0) {
        return -222;
    }
    if (!SCPI_OP(set_avg_count)) return -200;
    return scpi_norm_rc(s_ops->set_avg_count(s_ops_ctx, (uint16_t)avg));
}

static int fn_sens_avg_count_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    int err = get_snap(&snap);
    if (err != 0) return err;
    vScpiReply(x, "%u", (unsigned)snap.ina_avg_count);
    return 0;
}

static int fn_sens_avg_ctime(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    int32_t vb = v[0].i;
    int32_t vs = bScpiGiven(x, 1) ? v[1].i : vb;
    if (vb < 0 || vs < 0 || vb > 65535 || vs > 65535 ||
        t3_ina_ct_code((uint16_t)vb) < 0 || t3_ina_ct_code((uint16_t)vs) < 0) {
        return -222;
    }
    if (!SCPI_OP(set_ina_ctime)) return -200;
    return scpi_norm_rc(s_ops->set_ina_ctime(s_ops_ctx, (uint16_t)vb, (uint16_t)vs));
}

static int fn_sens_avg_ctime_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(get_ina_ctime)) return -200;
    uint16_t vb = T3_INA_CT_DEF_US, vs = T3_INA_CT_DEF_US;
    if (s_ops->get_ina_ctime(s_ops_ctx, &vb, &vs) != 0) return -200;
    vScpiReply(x, "%u,%u", (unsigned)vb, (unsigned)vs);
    return 0;
}

static int fn_sens_samp_rate(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    int32_t hz = v[0].i;
    if (hz < 0 || hz > 65535 || t3_ina_rate_period_ms((uint16_t)hz) == 0U) {
        return -222;
    }
    if (!SCPI_OP(set_samp_rate)) return -200;
    return scpi_norm_rc(s_ops->set_samp_rate(s_ops_ctx, (uint16_t)hz));
}

static int fn_sens_samp_rate_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(get_samp_rate)) return -200;
    uint16_t hz = T3_SAMP_RATE_DEF_HZ;
    if (s_ops->get_samp_rate(s_ops_ctx, &hz) != 0) return -200;
    vScpiReply(x, "%u", (unsigned)hz);
    return 0;
}

static int fn_sens_samp_status_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(get_samp_status), 128U);
}

/* P4 400 Hz SC7A20 Vibration / Rattle SCPI commands (V04-14) */
static int parse_on_off(const char *s, uint8_t *out_en)
{
    if (!s || !out_en) return -224;
    if (strcmp(s, "1") == 0 || str_eq_ci_4(s, "ON"))  { *out_en = 1U; return 0; }
    if (strcmp(s, "0") == 0 || str_eq_ci_4(s, "OFF")) { *out_en = 0U; return 0; }
    return -224;
}

static int fn_sens_vib_state(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t en = 0;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    return scpi_call_u8_hw(x, SCPI_OP(vib_set_state), en);
}

static int fn_sens_vib_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(vib_get_state), 1);
}

static int fn_sens_vib_thr(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(vib_set_threshold), v[0].i);
}

static int fn_sens_vib_thr_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u16_op(x, SCPI_OP(vib_get_threshold));
}

static int fn_sens_vib_status_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(vib_get_status), 160U);
}

static int fn_meas_vib_rms_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(vib_get_meas)) return -200;
    uint8_t en = 0; uint16_t rms = 0, peak = 0;
    if (s_ops->vib_get_meas(s_ops_ctx, &en, &rms, &peak) != 0 || !en) return -200;
    vScpiReply(x, "%u", (unsigned)rms);
    return 0;
}

static int fn_sens_vib_range(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    return scpi_call_i32_hw(x, SCPI_OP(vib_set_range), (int32_t)v[0].i);
}

static int fn_sens_vib_range_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(vib_get_range), 0);
}

static uint32_t scpi_isqrt64(uint64_t n)
{
    if (n == 0ULL) return 0U;
    uint64_t r = n;
    uint64_t y = (r + 1ULL) / 2ULL;
    while (y < r) {
        r = y;
        y = (r + n / r) / 2ULL;
    }
    return (uint32_t)r;
}

static int fn_meas_vib_accel_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_snap(&snap) != 0 || !snap.accel_valid) return -241;
    int64_t ax = snap.accel_x;
    int64_t ay = snap.accel_y;
    int64_t az = snap.accel_z;
    uint32_t mag = scpi_isqrt64((uint64_t)(ax * ax + ay * ay + az * az));
    vScpiReply(x, "%d,%d,%d,%u", (int)snap.accel_x, (int)snap.accel_y, (int)snap.accel_z, (unsigned)mag);
    return 0;
}

static int fn_meas_vib_peak_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!s_ops || !s_ops->vib_get_meas) return -200;
    uint8_t en = 0; uint16_t rms = 0, peak = 0;
    if (s_ops->vib_get_meas(s_ops_ctx, &en, &rms, &peak) != 0 || !en) return -200;
    vScpiReply(x, "%u", (unsigned)peak);
    return 0;
}

/* v0.5.1: Accelerometer orientation / attitude (Release, volatile tare) */
static void fmt_deg_d10(int16_t d10, char *buf, size_t cap)
{
    if (d10 == T3_ATT_ROLL_MASKED) {
        snprintf(buf, cap, "9.91E37");
        return;
    }
    int32_t v = (int32_t)d10;
    const char *sgn = (v < 0) ? "-" : "";
    if (v < 0) v = -v;
    snprintf(buf, cap, "%s%d.%d", sgn, (int)(v / 10), (int)(v % 10));
}

static int fn_meas_ori_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!s_ops || !s_ops->att_get) return -200;
    t3_att_state_t att;
    if (s_ops->att_get(s_ops_ctx, &att) != 0 || !(att.flags & T3_ATT_F_VALID)) {
        return -241;
    }
    char sp[12], sr[12], st[12];
    fmt_deg_d10(att.pitch_d10, sp, sizeof(sp));
    fmt_deg_d10(att.roll_d10,  sr, sizeof(sr));
    fmt_deg_d10(att.tilt_d10,  st, sizeof(st));
    vScpiReply(x, "%s,%s,%s", sp, sr, st);
    return 0;
}

static int fn_meas_ori_stat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!s_ops || !s_ops->att_get) return -200;
    t3_att_state_t att;
    if (s_ops->att_get(s_ops_ctx, &att) != 0) return -200;
    uint8_t rel = ((att.flags & T3_ATT_F_VALID) && (att.flags & T3_ATT_F_TARE_ACTIVE)) ? 1U : 0U;
    vScpiReply(x, "%s,REL%u", t3_att_state_str(&att), (unsigned)rel);
    return 0;
}

static int fn_sens_ori_zero(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!s_ops || !s_ops->att_zero) return -200;
    return (s_ops->att_zero(s_ops_ctx) == 0) ? 0 : -241;
}

static int fn_sens_ori_zero_clear(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(att_zero_clear));
}

/* v0.5.2 P4: 6-position SC7A20 accelerometer calibration (RAM-only, preserved across *RST) */
static int fn_sens_acc_cal(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x;
    if (n != 6) return -109;
    if (!SCPI_OP(acc_cal_set)) return -200;
    t3_att_cal_t cal;
    int rc = t3_att_cal_set(&cal,
                            (float)v[0].d, (float)v[1].d, (float)v[2].d,
                            (float)v[3].d, (float)v[4].d, (float)v[5].d);
    if (rc != 0) return rc;
    return scpi_norm_rc(s_ops->acc_cal_set(s_ops_ctx, &cal));
}

static inline double t3_norm_zero_f(double val, double half_lsb)
{
    return (fabs(val) < half_lsb) ? 0.0 : val;
}

static int fn_sens_acc_cal_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(acc_cal_get)) return -200;
    t3_att_cal_t cal;
    int rc = s_ops->acc_cal_get(s_ops_ctx, &cal);
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%.2f,%.2f,%.2f,%.4f,%.4f,%.4f",
               t3_norm_zero_f((double)cal.ox, 0.005),
               t3_norm_zero_f((double)cal.oy, 0.005),
               t3_norm_zero_f((double)cal.oz, 0.005),
               t3_norm_zero_f((double)cal.gx, 0.00005),
               t3_norm_zero_f((double)cal.gy, 0.00005),
               t3_norm_zero_f((double)cal.gz, 0.00005));
    return 0;
}

static int fn_sens_acc_cal_clr(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(acc_cal_clear));
}

/* v0.6.0 Phase 2: ripple scope calibration & on-device T3C1 flash persistence */
static int fn_sens_ripp_cal(scpi_t *x, const scpi_val_t *v, int n)
{
    if (n < 2) return -109;
    if (((x->Given >> 2) & 1U) != ((x->Given >> 3) & 1U)) return -109;
    if (!SCPI_OP(ripp_cal_set)) return -200;
    uint8_t has_bw = (uint8_t)((x->Given >> 2) & 1U);
    t3_ripple_cal_t cal;
    int rc = t3_ripple_cal_set(&cal,
                               (float)v[0].d,
                               (float)v[1].d,
                               has_bw ? (float)v[2].d : 0.0f,
                               has_bw ? (float)v[3].d : 0.0f);
    if (rc != 0) return rc;
    return scpi_norm_rc(s_ops->ripp_cal_set(s_ops_ctx, &cal));
}

static int fn_sens_ripp_cal_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(ripp_cal_get)) return -200;
    t3_ripple_cal_t cal;
    int rc = s_ops->ripp_cal_get(s_ops_ctx, &cal);
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%.4f,%.2f,%.1f,%.1f",
               t3_norm_zero_f((double)cal.vpp_gain, 0.00005),
               t3_norm_zero_f((double)cal.vpp_off_mv, 0.005),
               t3_norm_zero_f((double)cal.f_hp_hz, 0.05),
               t3_norm_zero_f((double)cal.f_lp_hz, 0.05));
    return 0;
}

static int fn_sens_ripp_cal_clr(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(ripp_cal_clear));
}

static int fn_sens_curr_rev(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t en = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    return scpi_call_u8_hw(x, SCPI_OP(curr_rev_set), en ? T3_I_REV_ON : T3_I_REV_OFF);
}

static int fn_sens_curr_rev_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(curr_rev_get), 1);
}

/* AUTO OFF keeps the direction that is in effect now. */
static int fn_sens_curr_rev_auto(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t en = 0U, rev = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    if (en) return scpi_call_u8_hw(x, SCPI_OP(curr_rev_set), T3_I_REV_AUTO);
    int (*get)(void *, uint8_t *) = SCPI_OP(curr_rev_get);
    if (!get || get(s_ops_ctx, &rev) != 0) return -200;
    return scpi_call_u8_hw(x, SCPI_OP(curr_rev_set), rev ? T3_I_REV_ON : T3_I_REV_OFF);
}

static int fn_sens_curr_rev_auto_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(curr_rev_auto_get), 1);
}

static int fn_sens_curr_rev_board_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    static const char *const k_board[] = { "UNKNOWN", "BMP280", "ENS220" };
    static const char *const k_dir[]   = { "OK", "PENDING", "FALLBACK" };
    uint8_t board = 0U, dir = 0U;
    int (*get)(void *, uint8_t *, uint8_t *) = SCPI_OP(curr_rev_board_get);
    if (!get || get(s_ops_ctx, &board, &dir) != 0 || board > 2U || dir > 2U) return -200;
    vScpiReply(x, "%s,%s", k_board[board], k_dir[dir]);
    return 0;
}

static int fn_cal_store(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(cal_store));
}

static int fn_cal_load(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void_strict(SCPI_OP(cal_load));
}

static int fn_cal_status_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(cal_get_status), 128U);
}

static int fn_cal_oem_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(cal_get_oem)) return -200;
    uint8_t valid = 0U;
    t3_oem_cal_t oem;
    if (s_ops->cal_get_oem(s_ops_ctx, &valid, &oem) != 0) return -200;
    vScpiReply(x, "VALID=%u,VGAIN=%.6f,IGAIN=%.6f,VOFF_V=%.6f,IZERO_A=%.6f",
               (unsigned)(valid ? 1U : 0U),
               t3_norm_zero_f((double)oem.v_gain, 0.5e-6),
               t3_norm_zero_f((double)oem.i_gain, 0.5e-6),
               t3_norm_zero_f((double)oem.v_offset_v, 0.5e-6),
               t3_norm_zero_f((double)oem.i_zero_a, 0.5e-6));
    return 0;
}

/* P5: Microphone 3-zone acoustic sentinel (opt-in, default OFF, dBrel) */
static int fn_sens_mic_state(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    uint8_t en = 0;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    return scpi_call_u8_hw(x, SCPI_OP(mic_set_state), en);
}

static int fn_sens_mic_state_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(mic_get_state), 1);
}

static int fn_sens_mic_gain(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    return scpi_call_i32_hw(x, SCPI_OP(mic_set_gain), (int32_t)v[0].i);
}

static int fn_sens_mic_gain_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(mic_get_gain), 0);
}

static int fn_sens_mic_low(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(mic_set_low), (int32_t)v[0].i);
}

static int fn_sens_mic_low_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_i16_op(x, SCPI_OP(mic_get_low));
}

static int fn_sens_mic_high(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(mic_set_high), (int32_t)v[0].i);
}

static int fn_sens_mic_high_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_i16_op(x, SCPI_OP(mic_get_high));
}

static int fn_sens_mic_hyst(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(mic_set_hyst), (int32_t)v[0].i);
}

static int fn_sens_mic_hyst_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_i16_op(x, SCPI_OP(mic_get_hyst));
}

static int fn_sens_mic_dwell(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(mic_set_dwell), (int32_t)v[0].i);
}

static int fn_sens_mic_dwell_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_dwell)) return -200;
    uint32_t dw = 0;
    if (s_ops->mic_get_dwell(s_ops_ctx, &dw) != 0) return -200;
    vScpiReply(x, "%u", (unsigned)dw);
    return 0;
}

static int fn_sens_mic_status_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(mic_get_status), 160U);
}

static int fn_meas_mic_level_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_meas)) return -200;
    uint8_t en = 0, lvl = 0, z = 0;
    if (s_ops->mic_get_meas(s_ops_ctx, &en, &lvl, &z) != 0 || !en) return -200;
    vScpiReply(x, "%u", (unsigned)lvl);
    return 0;
}

static int fn_meas_mic_zone_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_meas)) return -200;
    uint8_t en = 0, lvl = 0, z = 0;
    if (s_ops->mic_get_meas(s_ops_ctx, &en, &lvl, &z) != 0) return -200;
    vScpiReply(x, "%s", en ? t3_mic_zone_name(z) : "OFF");
    return 0;
}

static int fn_sens_mic_srate(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    return scpi_call_i32_hw(x, SCPI_OP(mic_set_srate), (int32_t)v[0].i);
}

static int fn_sens_mic_srate_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u16_op(x, SCPI_OP(mic_get_srate));
}

static int fn_sens_mic_dcc(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    return scpi_call_i32_hw(x, SCPI_OP(mic_set_dcc), (int32_t)v[0].i);
}

static int fn_sens_mic_dcc_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(mic_get_dcc), 0);
}

static int fn_sens_mic_fft_size(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(mic_set_fft_size), (int32_t)v[0].i);
}

static int fn_sens_mic_fft_size_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u16_op(x, SCPI_OP(mic_get_fft_size));
}

static int fn_sens_mic_fft_win(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!v[0].s || !SCPI_OP(mic_set_fft_window)) return -200;
    uint8_t win = 0U;
    if (str_eq_ci_4(v[0].s, "RECT") || str_eq_ci_4(v[0].s, "RECTANGULAR")) {
        win = (uint8_t)T3_FFT_WIN_RECT;
    } else if (str_eq_ci_4(v[0].s, "HANN") || str_eq_ci_4(v[0].s, "HANNING")) {
        win = (uint8_t)T3_FFT_WIN_HANN;
    } else {
        return -224;
    }
    return scpi_norm_rc(s_ops->mic_set_fft_window(s_ops_ctx, win));
}

static int fn_sens_mic_fft_win_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_fft_window)) return -200;
    uint8_t win = T3_MIC_DEFAULT_FFT_WIN;
    if (s_ops->mic_get_fft_window(s_ops_ctx, &win) != 0) return -200;
    vScpiReply(x, "%s", t3_fft_window_name(win));
    return 0;
}

static int fn_meas_mic_freq_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_fft_freq)) return -200;
    uint32_t hz_deci = 0U;
    int rc = s_ops->mic_get_fft_freq(s_ops_ctx, &hz_deci);
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%u.%u", (unsigned)(hz_deci / 10U), (unsigned)(hz_deci % 10U));
    return 0;
}

static int fn_meas_mic_spec_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(mic_get_fft_spec)) return -200;
    uint8_t bins[T3_FFT_BINS_SCPI];
    int rc = s_ops->mic_get_fft_spec(s_ops_ctx, bins);
    if (rc != 0) return scpi_norm_rc(rc);
    char buf[160];
    int off = 0;
    for (uint32_t i = 0U; i < T3_FFT_BINS_SCPI; i++) {
        int w = snprintf(buf + off, sizeof(buf) - (size_t)off, "%s%u",
                         (i == 0U) ? "" : ",", (unsigned)bins[i]);
        if (w <= 0 || (size_t)(off + w) >= sizeof(buf)) return -200;
        off += w;
    }
    vScpiReply(x, "%s", buf);
    return 0;
}

/* --- v0.5 P3 AUDio:CAPture:* handlers --- */
static int fn_aud_cap_mode(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!v[0].s || !SCPI_OP(aud_cap_set_mode)) return -200;
    uint8_t mode = 0U;
    if (str_eq_ci_4(v[0].s, "ONESHOT") || str_eq_ci_4(v[0].s, "ONE")) {
        mode = (uint8_t)T3_AUD_MODE_ONESHOT;
    } else if (str_eq_ci_4(v[0].s, "STREAM") || str_eq_ci_4(v[0].s, "STR")) {
        mode = (uint8_t)T3_AUD_MODE_STREAM;
    } else {
        return -224;
    }
    return scpi_norm_rc(s_ops->aud_cap_set_mode(s_ops_ctx, mode));
}

static int fn_aud_cap_mode_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(aud_cap_get_mode)) return -200;
    uint8_t mode = 0U;
    if (s_ops->aud_cap_get_mode(s_ops_ctx, &mode) != 0) return -200;
    vScpiReply(x, "%s", t3_aud_mode_name(mode));
    return 0;
}

static int fn_aud_cap_form(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!v[0].s || !SCPI_OP(aud_cap_set_codec)) return -200;
    uint8_t codec = 0U;
    if (str_eq_ci_4(v[0].s, "ADPCM")) {
        codec = (uint8_t)T3_AUD_CODEC_ADPCM;
    } else if (str_eq_ci_4(v[0].s, "PCM16") || str_eq_ci_4(v[0].s, "PCM")) {
        codec = (uint8_t)T3_AUD_CODEC_PCM16;
    } else {
        return -224;
    }
    return scpi_norm_rc(s_ops->aud_cap_set_codec(s_ops_ctx, codec));
}

static int fn_aud_cap_form_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(aud_cap_get_codec)) return -200;
    uint8_t codec = 0U;
    if (s_ops->aud_cap_get_codec(s_ops_ctx, &codec) != 0) return -200;
    vScpiReply(x, "%s", t3_aud_codec_name(codec));
    return 0;
}

static int fn_aud_cap_dur(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(aud_cap_set_dur), (int32_t)v[0].i);
}

static int fn_aud_cap_dur_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u16_op(x, SCPI_OP(aud_cap_get_dur));
}

static int fn_aud_cap_start(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void(SCPI_OP(aud_cap_start));
}

static int fn_aud_cap_stop(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void(SCPI_OP(aud_cap_stop));
}

static int fn_aud_cap_stat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(aud_cap_status), 128U);
}

/* --- v0.6.0 Phase 3 MMEMory:* & DATA:LOG:* handlers --- */
static int fn_mmem_stat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(fs_get_status), 128U);
}

static int fn_mmem_cat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!SCPI_OP(fs_catalog)) return -200;
    const char *dir = bScpiGiven(x, 0) ? v[0].s : NULL;
    char buf[256];
    buf[0] = '\0';
    int rc = s_ops->fs_catalog(s_ops_ctx, dir, buf, sizeof(buf));
    if (rc != 0) return scpi_fs_rc(x, rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_mmem_hex_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!SCPI_OP(fs_read_hex)) return -200;
    if (v[1].i < 0 || v[2].i < 1 || v[2].i > (int32_t)T3_FS_HEX_MAX_LEN) {
        return -222;
    }
    char buf[256];
    buf[0] = '\0';
    int rc = s_ops->fs_read_hex(s_ops_ctx, v[0].s, v[1].i, v[2].i, buf, sizeof(buf));
    if (rc != 0) return scpi_fs_rc(x, rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

static int fn_mmem_del(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!SCPI_OP(fs_delete)) return -200;
    int rc = s_ops->fs_delete(s_ops_ctx, v[0].s);
    return scpi_fs_rc(x, rc);
}

static int fn_mmem_form(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_MMEM_FORMAT)) return -221;
    if (!SCPI_OP(fs_format)) return -200;
    return scpi_norm_rc(s_ops->fs_format(s_ops_ctx));
}

static int fn_dlog_int(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(dlog_set_interval), v[0].i);
}

static int fn_dlog_int_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u32_op(x, SCPI_OP(dlog_get_interval));
}

static int fn_dlog_mode(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!v[0].s || !SCPI_OP(dlog_set_mode)) return -200;
    uint8_t mode = 0U;
    if (str_eq_ci_any(v[0].s, "CIRC") || str_eq_ci_any(v[0].s, "CIRCULAR")) {
        mode = (uint8_t)T3_LOG_MODE_CIRC;
    } else if (str_eq_ci_any(v[0].s, "STOP")) {
        mode = (uint8_t)T3_LOG_MODE_STOP;
    } else {
        return -224;
    }
    return scpi_norm_rc(s_ops->dlog_set_mode(s_ops_ctx, mode));
}

static int fn_dlog_mode_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!SCPI_OP(dlog_get_mode)) return -200;
    uint8_t mode = 0U;
    if (s_ops->dlog_get_mode(s_ops_ctx, &mode) != 0) return -200;
    vScpiReply(x, "%s", (mode == (uint8_t)T3_LOG_MODE_STOP) ? "STOP" : "CIRC");
    return 0;
}

static int fn_dlog_maxsize(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    return scpi_call_i32(SCPI_OP(dlog_set_maxsize), v[0].i);
}

static int fn_dlog_maxsize_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u32_op(x, SCPI_OP(dlog_get_maxsize));
}

static int fn_dlog_events(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    uint8_t en = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    if (!SCPI_OP(dlog_set_events)) return -200;
    return scpi_norm_rc(s_ops->dlog_set_events(s_ops_ctx, en));
}

static int fn_dlog_events_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_u8_op(x, SCPI_OP(dlog_get_events), 1);
}

static int fn_dlog_start(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void(SCPI_OP(dlog_start));
}

static int fn_dlog_stop(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void(SCPI_OP(dlog_stop));
}

static int fn_dlog_clear(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    return scpi_call_void(SCPI_OP(dlog_clear));
}

static int fn_dlog_stat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(dlog_get_status), 160U);
}

static int fn_dlog_read_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!SCPI_OP(dlog_read)) return -200;
    if (v[0].i < 0 || v[1].i < 1 || v[1].i > (int32_t)T3_LOG_READ_MAX_CNT) {
        return -222;
    }
    char buf[256];
    buf[0] = '\0';
    int rc = s_ops->dlog_read(s_ops_ctx, v[0].i, v[1].i, buf, sizeof(buf));
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

/* --- v0.6.0 Phase 4 SYSTem:HELP:* handlers --- */
static int fn_syst_help_topics_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(help_topics), 255U);
}

static int fn_syst_help_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!bScpiGiven(x, 0)) {
        return fn_syst_help_topics_q(x, v, 0);
    }
    if (!SCPI_OP(help_query)) return -200;
    int32_t start = bScpiGiven(x, 1) ? v[1].i : 0;
    if (start < 0) return -222;
    char buf[256];
    buf[0] = '\0';
    int rc = s_ops->help_query(s_ops_ctx, v[0].s, start, buf, sizeof(buf));
    if (rc != 0) return scpi_norm_rc(rc);
    vScpiReply(x, "%s", buf);
    return 0;
}

/* --- v0.6.0 Phase 5 SYSTem:OTA:* handlers --- */
static const scpi_par_t pSystOtaBegin[] = {
    { "total_len",  scpiT_INT, scpiPF_MMD,              NULL, 1, 720896, 1, NULL },
    { "file_crc32", scpiT_STR, scpiPF_MMD,              NULL, 0, 0, 0, NULL },
    { "clear_logs", scpiT_INT, scpiPF_OPT | scpiPF_MMD, NULL, 0, 1, 0, NULL },
};

static const scpi_par_t pSystOtaData[] = {
    { "offset", scpiT_INT, scpiPF_MMD, NULL, 0, 720896, 0, NULL },
    { "b64",    scpiT_STR, scpiPF_MMD, NULL, 0, 0, 0, NULL },
};

static int fn_syst_ota_begin(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!SCPI_OP(ota_begin)) return -200;
    if (v[0].i <= 0 || !v[1].s || !v[1].s[0]) return -222;
    char *endp = NULL;
    unsigned long crc = strtoul(v[1].s, &endp, 0);
    if (!endp || *endp != '\0' || crc > 0xFFFFFFFFUL) return -222;
    uint8_t clear_logs = (bScpiGiven(x, 2) && v[2].i) ? 1U : 0U;
    int rc = s_ops->ota_begin(s_ops_ctx, (uint32_t)v[0].i, (uint32_t)crc, clear_logs);
    if (rc == -221) {
        if (SCPI_OP(diag_log_locked)) s_ops->diag_log_locked(s_ops_ctx, DIAG_CMD_OTA_BEGIN);
        return -200;
    }
    return scpi_norm_rc(rc);
}

static int fn_syst_ota_data(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!SCPI_OP(ota_data)) return -200;
    if (v[0].i < 0 || !v[1].s || !v[1].s[0]) return -222;
    int rc = s_ops->ota_data(s_ops_ctx, (uint32_t)v[0].i, v[1].s, strlen(v[1].s));
    return scpi_norm_rc(rc);
}

static int fn_syst_ota_pos_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(ota_pos), 128U);
}

static int fn_syst_ota_verify_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(ota_verify), 160U);
}

static int fn_syst_ota_commit(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!SCPI_OP(ota_commit)) return -200;
    return scpi_norm_rc(s_ops->ota_commit(s_ops_ctx));
}

static int fn_syst_ota_abort(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!SCPI_OP(ota_abort)) return -200;
    return scpi_norm_rc(s_ops->ota_abort(s_ops_ctx));
}

static int fn_syst_ota_status_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(ota_status), 128U);
}

static int fn_diag_ota_spiprobe_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_OTA_SPIPROBE)) return -221;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_ota_spiprobe), 128U);
}

static int fn_syst_reboot(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!SCPI_OP(syst_reboot)) return -200;
    int rc = s_ops->syst_reboot(s_ops_ctx);
    if (rc == -221) {
        if (SCPI_OP(diag_log_locked)) s_ops->diag_log_locked(s_ops_ctx, DIAG_CMD_REBOOT);
        return -200;
    }
    return scpi_norm_rc(rc);
}

static int fn_diag_ota_last_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_ota_last), 128U);
}

static int fn_diag_crash_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(diag_crash_status), 224U);
}

static int fn_diag_crash_clear(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_CRASH_CLEAR)) return -221;
    if (!SCPI_OP(diag_crash_clear)) return -200;
    return scpi_norm_rc(s_ops->diag_crash_clear(s_ops_ctx));
}

/* --- v0.6.0 Phase 6 SYSTem:COMMunicate:BLE:{PEER?,ACL*} handlers --- */
static int fn_syst_ble_peer_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(ble_peer_q), 64U);
}

static int fn_syst_ble_acl_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    return scpi_reply_str_op_strict(x, SCPI_OP(ble_acl_q), 192U);
}

static int fn_syst_ble_acl_add(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_BLE_ACL)) return -221;
    if (!SCPI_OP(ble_acl_add)) return -200;
    if (!v[0].s || !v[0].s[0]) return -224;
    return scpi_norm_rc(s_ops->ble_acl_add(s_ops_ctx, v[0].s));
}

static int fn_syst_ble_acl_state(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_BLE_ACL)) return -221;
    if (!SCPI_OP(ble_acl_set_state)) return -200;
    uint8_t en = 0U;
    int err = parse_on_off(v[0].s, &en);
    if (err != 0) return err;
    return scpi_norm_rc(s_ops->ble_acl_set_state(s_ops_ctx, en));
}

static int fn_syst_ble_acl_clear(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)x; (void)v; (void)n;
    if (!scpi_diag_unlocked(DIAG_CMD_BLE_ACL)) return -221;
    if (!SCPI_OP(ble_acl_clear)) return -200;
    return scpi_norm_rc(s_ops->ble_acl_clear(s_ops_ctx));
}

/* FETCh? -> V,A,W,Ah,Wh,D+,D-,C */
static int fn_fetch_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    t3_meas_snapshot_t snap;
    if (get_ina_signed_snap(&snap) != 0) return -200;
    if (!snap.temp_valid) return -241;
    vScpiReply(
        x,
        "%.6f,%.6f,%.6f,%.6f,%.6f,%.4f,%.4f,%.1f",
        (double)snap.vbus_uv / 1e6,
        (double)snap.ibus_ua / 1e6,
        (double)snap.power_uw / 1e6,
        (double)snap.charge_uas / 3.6e9,
        (double)snap.energy_uws / 3.6e9,
        (double)snap.dp_uv / 1e6,
        (double)snap.dm_uv / 1e6,
        (double)snap.temp_deci_c / 10.0
    );
    return 0;
}

static const scpi_par_t pAvgCount[] = {
    { "count", scpiT_INT, scpiPF_MMD, NULL, 1, 128, 4, NULL }
};

static const scpi_par_t pAvgCtime[] = {
    { "vbus_us",   scpiT_INT, scpiPF_MMD,              NULL, 140, 8244, 1100, NULL },
    { "vshunt_us", scpiT_INT, scpiPF_OPT | scpiPF_MMD, NULL, 140, 8244, 1100, NULL },
};

static const scpi_par_t pSampRate[] = {
    { "hz", scpiT_INT, scpiPF_MMD, NULL, 10, 500, 100, NULL }
};

static const scpi_par_t pCurrDb[] = {
    { "mA", scpiT_REAL, scpiPF_MMD, NULL, 0.0, 10.0, 1.0, NULL }
};

static const scpi_par_t pAccCal[] = {
    { "ox", scpiT_REAL, 0, NULL, -250.0, 250.0, 0.0, NULL },
    { "oy", scpiT_REAL, 0, NULL, -250.0, 250.0, 0.0, NULL },
    { "oz", scpiT_REAL, 0, NULL, -250.0, 250.0, 0.0, NULL },
    { "gx", scpiT_REAL, 0, NULL,  0.850, 1.150, 1.0, NULL },
    { "gy", scpiT_REAL, 0, NULL,  0.850, 1.150, 1.0, NULL },
    { "gz", scpiT_REAL, 0, NULL,  0.850, 1.150, 1.0, NULL },
};

static const scpi_par_t pRippCal[] = {
    { "vpp_gain",   scpiT_REAL, 0,          NULL,    0.10,     10.0, 1.0, NULL },
    { "vpp_off_mv", scpiT_REAL, 0,          NULL,  -100.0,    100.0, 0.0, NULL },
    { "f_hp_hz",    scpiT_REAL, scpiPF_OPT, NULL,     0.0,   5000.0, 0.0, NULL },
    { "f_lp_hz",    scpiT_REAL, scpiPF_OPT, NULL,     0.0, 500000.0, 0.0, NULL },
};

static const scpi_par_t pRotMode[] = {
    { "mode", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pSystDate[] = {
    { "year",  scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "month", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "day",   scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pSystTime[] = {
    { "hour", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "min",  scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "sec",  scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pSystEpoch[] = {
    { "epoch", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pOnOff[] = {
    { "state", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pVibThr[] = {
    { "mg", scpiT_INT, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pMicInt[] = {
    { "val", scpiT_INT, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pMicStr[] = {
    { "mode", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pDispText[] = {
    { "text",    scpiT_STR, 0,          NULL, 0,   0, 0, NULL },
    { "seconds", scpiT_INT, scpiPF_OPT, NULL, 0, 600, 0, NULL },
    { "vib_ms",  scpiT_INT, scpiPF_OPT, NULL, 0, 500, 0, NULL },
};

static const scpi_par_t pDiagTap[] = {
    { "x", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
    { "y", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
};

static const scpi_par_t pDiagAudBench[] = {
    { "pkt_len", scpiT_INT, 0, NULL, 20, 500, 0, NULL },
    { "dur_ms",  scpiT_INT, 0, NULL, 500, 30000, 0, NULL },
};

static const scpi_par_t pDiagSwipe[] = {
    { "x1", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
    { "y1", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
    { "x2", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
    { "y2", scpiT_INT, 0, NULL, 0, 239, 0, NULL },
};

/* R1-20: LR chord deliberately omitted so BLE DIAG cannot trigger UBOOT */
static const char * const kDiagKeys[] = { "L", "R", NULL };
static const scpi_par_t pDiagKey[] = {
    { "key", scpiT_KW, 0, NULL, 0, 0, 0, kDiagKeys }
};

static const scpi_par_t pDiagPage[] = {
    { "page", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pDiagI2cBus[] = {
    { "bus", scpiT_STR, 0, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pDiagI2cBusOpt[] = {
    { "bus", scpiT_STR, scpiPF_OPT, NULL, 0, 0, 0, NULL }
};

static const scpi_par_t pDiagI2cModeSet[] = {
    { "bus", scpiT_STR, 0, NULL, 0, 0, 0, NULL },
    { "drv", scpiT_STR, 0, NULL, 0, 0, 0, NULL },
    { "khz", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pDiagI2cStress[] = {
    { "bus",   scpiT_STR, 0, NULL, 0, 0, 0, NULL },
    { "count", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pDiagLogBurst[] = {
    { "count", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pDiagVibHold[] = {
    { "ms", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pDiagVibMotor[] = {
    { "ms",    scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "blank", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pMmemDirOpt[] = {
    { "dir", scpiT_STR, scpiPF_OPT, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pMmemPath[] = {
    { "path", scpiT_STR, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pMmemHex[] = {
    { "path",   scpiT_STR, 0, NULL, 0, 0, 0, NULL },
    { "offset", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "len",    scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pDlogInt[] = {
    { "ms", scpiT_INT, scpiPF_MMD, NULL, 100, 60000, 1000, NULL },
};

static const scpi_par_t pDlogMaxSize[] = {
    { "bytes", scpiT_INT, scpiPF_MMD, NULL, 16384, 655360, 524288, NULL },
};

static const scpi_par_t pDlogRead[] = {
    { "start_idx", scpiT_INT, 0, NULL, 0, 0, 0, NULL },
    { "count",     scpiT_INT, 0, NULL, 0, 0, 0, NULL },
};

static const scpi_par_t pTraceData[] = {
    { "start", scpiT_INT, scpiPF_OPT, NULL, 0, 0, 0, NULL },
    { "count", scpiT_INT, scpiPF_OPT, NULL, 0, 0, 0, NULL },
};

static int fn_trace_stat_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    if (!s_ops || !s_ops->trace_get_status) return -200;
    uint32_t cnt = 0U, cap = 0U, span_ms = 0U;
    uint16_t rate_hz = 0U;
    int rc = s_ops->trace_get_status(s_ops_ctx, &cnt, &cap, &rate_hz, &span_ms);
    if (rc != 0) return rc;
    vScpiReply(x, "%lu,%lu,%u,%lu",
               (unsigned long)cnt, (unsigned long)cap,
               (unsigned)rate_hz, (unsigned long)span_ms);
    return 0;
}

static int fn_trace_data_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)n;
    if (!s_ops || !s_ops->trace_get_status || !s_ops->trace_read_raw) return -200;
    int32_t start = bScpiGiven(x, 0) ? v[0].i : 0;
    int32_t want  = bScpiGiven(x, 1) ? v[1].i : 12;
    if (start < 0 || want < 1 || want > 12) return -222;

    uint32_t total = 0U, cap = 0U, span_ms = 0U;
    uint16_t rate_hz = 0U;
    int rc = s_ops->trace_get_status(s_ops_ctx, &total, &cap, &rate_hz, &span_ms);
    if (rc != 0) return rc;

    if ((uint32_t)start >= total) {
        vScpiReply(x, "0,%lu", (unsigned long)total);
        return 0;
    }

    char pairs[224];
    size_t pos = 0U;
    pairs[0] = '\0';
    uint32_t ret_n = 0U;
    for (int32_t i = 0; i < want && ((uint32_t)start + (uint32_t)i) < total; i++) {
        int32_t v_mv = 0, i_ma = 0;
        if (s_ops->trace_read_raw(s_ops_ctx, (uint32_t)start + (uint32_t)i, &v_mv, &i_ma) != 0) {
            break;
        }
        char item[32];
        int iw = snprintf(item, sizeof(item), ";%ld,%ld", (long)v_mv, (long)i_ma);
        if (iw <= 0 || pos + (size_t)iw >= 216U) {
            break;
        }
        memcpy(pairs + pos, item, (size_t)iw);
        pos += (size_t)iw;
        pairs[pos] = '\0';
        ret_n++;
    }
    vScpiReply(x, "%lu,%lu%s", (unsigned long)ret_n, (unsigned long)total, pairs);
    return 0;
}

static const scpi_par_t pSystHelp[] = {
    { "topic",      scpiT_STR, scpiPF_OPT, NULL, 0, 0, 0, NULL },
    { "start_line", scpiT_INT, scpiPF_OPT, NULL, 0, 0, 0, NULL },
};

static int fn_syst_info_url_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    vScpiReply(x, "%s", T3_SOURCE_URL);
    return 0;
}

static int fn_syst_info_build_q(scpi_t *x, const scpi_val_t *v, int n)
{
    (void)v; (void)n;
    vScpiReply(x, "%s+%s", T3_FW_VERSION, T3_BUILD_SHA);
    return 0;
}

static const scpi_cmd_t s_t3_cmds[] = {
    { "SYSTem:UPTime",                 0, NULL, 0, NULL,            NULL, 0, fn_syst_uptime_q,     "monotonic uptime in seconds" },
    { "SYSTem:INFo:URL",               0, NULL, 0, NULL,            NULL, 0, fn_syst_info_url_q,   "canonical source repository URL (AGPLv3 s13)" },
    { "SYSTem:INFo:BUILD",             0, NULL, 0, NULL,            NULL, 0, fn_syst_info_build_q, "firmware version+git build identifier" },
    { "SYSTem:REBoot",                 0, NULL, 0, fn_syst_reboot,  NULL, 0, NULL,                 "flush FS/BLE and soft-reset device (DIAG/OTA-armed)" },
    { "SYSTem:HELP:TOPics",            0, NULL, 0, NULL,            NULL, 0, fn_syst_help_topics_q,"list on-device SCPI help topics: count,\"id:title\",..." },
    { "SYSTem:HELP",                   0, NULL, 0, NULL,            pSystHelp, 2, fn_syst_help_q,  "topic index or single-line paged help: id,start,ret,total|..." },
    { "SYSTem:OTA:BEGin",              0, pSystOtaBegin, 3, fn_syst_ota_begin, NULL, 0, NULL,         "begin OTA staging: total_len,file_crc32[,clear_logs]" },
    { "SYSTem:OTA:DATA",               0, pSystOtaData,  2, fn_syst_ota_data,  NULL, 0, NULL,         "stage OTA chunk: offset,\"base64\"" },
    { "SYSTem:OTA:POS",                0, NULL, 0, NULL,            NULL, 0, fn_syst_ota_pos_q,    "OTA staging position: state,written,total,crc32,seq_err" },
    { "SYSTem:OTA:VERify",             0, NULL, 0, NULL,            NULL, 0, fn_syst_ota_verify_q, "verify staged T3O1: ok,app_len,app_crc32,dcrc1,extents,detail" },
    { "SYSTem:OTA:COMMit",             0, NULL, 0, fn_syst_ota_commit, NULL, 0, NULL,               "commit verified OTA image to NOR slot and reboot" },
    { "SYSTem:OTA:ABORt",              0, NULL, 0, fn_syst_ota_abort,  NULL, 0, NULL,               "abort OTA staging and remove /ota/stage.bin" },
    { "SYSTem:OTA:STATus",             0, NULL, 0, NULL,            NULL, 0, fn_syst_ota_status_q, "OTA status: state,armed,written,total,crc32,verified" },
    { "DIAGnostic:OTA:SPIProbe",       0, NULL, 0, NULL,            NULL, 0, fn_diag_ota_spiprobe_q,"read-only AT(.data_code) SPI0 JEDEC/SR1/SR2/SR3/0x005000 match check" },
    { "DIAGnostic:OTA:LAST",           0, NULL, 0, NULL,            NULL, 0, fn_diag_ota_last_q,   "retained RAM0 last OTA commit stage/status" },
    { "DIAGnostic:CRASh",              0, NULL, 0, NULL,            NULL, 0, fn_diag_crash_q,      "retained RAM0 boot/crash summary" },
    { "DIAGnostic:CRASh:CLEar",        0, NULL, 0, fn_diag_crash_clear, NULL, 0, NULL,            "DIAG (unlock): clear retained RAM0 crash/OTA status" },
    { "SYSTem:DATE",                   0, pSystDate,  3, fn_syst_date,       NULL, 0, fn_syst_date_q,       "UTC calendar date yyyy,mm,dd" },
    { "SYSTem:TIME",                   0, pSystTime,  3, fn_syst_time,       NULL, 0, fn_syst_time_q,       "UTC wall-clock time hh,mm,ss" },
    { "SYSTem:TIME:EPOCH",             0, pSystEpoch, 1, fn_syst_time_epoch, NULL, 0, fn_syst_time_epoch_q, "UTC Unix epoch seconds[.mmm]" },
    { "SYSTem:TIME:SYNCed",            0, NULL,       0, NULL,               NULL, 0, fn_syst_time_synced_q,"1 if wall clock is synced, else 0" },
    { "SYSTem:DIAGnostic[:STATe]",     0, pOnOff,     1, fn_syst_diag_state, NULL, 0, fn_syst_diag_state_q, "unlock/lock disruptive DIAG:* commands (ON|OFF|1|0; clears on *RST)" },
    { "SYSTem:DIAGnostic:LOOP",        0, NULL, 0, NULL,            NULL, 0, fn_syst_diag_loop_q,  "worst-case sampler loop duration in ms" },
    { "SYSTem:DIAGnostic:MEMory",      0, NULL, 0, NULL,            NULL, 0, fn_syst_diag_mem_q,   "heap free, 1 Hz min_free_sampled, heap total (bytes)" },
    { "SYSTem:DIAGnostic:MEMory:PEAK", 0, NULL, 0, NULL,            NULL, 0, fn_syst_diag_mem_peak_q, "boot-lifetime peak heap & allocator floor (bytes)" },
    { "SYSTem:DIAGnostic:STACk",       0, NULL, 0, NULL,            NULL, 0, fn_syst_diag_stack_q, "per-task BR35 MMU-safe stack HWM: used/free/size/sat (bytes)" },
    { "SYSTem:DEBug:LEVel",            0, pMicStr,    1, fn_syst_dbg_level,  NULL, 0, fn_syst_dbg_level_q,  "serial debug log level 0..3|OFF|ERR|INFO|VERB (resets to 0 on *RST)" },
    { "SYSTem:LOCK[:STATe]",           0, pOnOff,     1, fn_syst_lock_state, NULL, 0, fn_syst_lock_state_q, "local touch lockout ON|OFF|1|0 (? returns effective lock incl. busy ops)" },
    { "SYSTem:LOCK:REASon",            0, NULL,       0, NULL,               NULL, 0, fn_syst_lock_reason_q,"NONE or active lock reasons: REMOTE,I2C_STRESS,AUD_CAP,AUD_BENCH" },
    { "SYSTem:LOG:COUNt",              0, NULL, 0, NULL,            NULL, 0, fn_syst_log_count_q,  "buffered event count and total dropped count" },
    { "SYSTem:LOG:POP",                0, NULL, 0, NULL,            NULL, 0, fn_syst_log_pop_q,    "pop oldest event log line or EMPTY" },
    { "SYSTem:LOG:CLEar",              0, NULL, 0, fn_syst_log_clear, NULL, 0, NULL,               "clear buffered event log and drop counters" },
    { "SYSTem:COMMunicate:BLE:STATe",  0, NULL, 0, NULL,            NULL, 0, fn_syst_ble_state_q,  "BLE link state, MTU, notify" },
    { "SYSTem:COMMunicate:BLE:PEER",   0, NULL, 0, NULL,            NULL, 0, fn_syst_ble_peer_q,   "connected central peer MAC and address type" },
    { "SYSTem:COMMunicate:BLE:ACL",    0, NULL, 0, NULL,            NULL, 0, fn_syst_ble_acl_q,    "BLE peer-MAC allowlist status" },
    { "SYSTem:COMMunicate:BLE:ACL:ADD",0, pMicStr, 1, fn_syst_ble_acl_add, NULL, 0, NULL,         "add MAC or PEER to BLE allowlist (DIAG ON)" },
    { "SYSTem:COMMunicate:BLE:ACL:STATe",0, pOnOff, 1, fn_syst_ble_acl_state, NULL, 0, NULL,       "enable/disable BLE peer-MAC allowlist (DIAG ON)" },
    { "SYSTem:COMMunicate:BLE:ACL:CLEar",0, NULL, 0, fn_syst_ble_acl_clear, NULL, 0, NULL,         "clear and disable BLE peer-MAC allowlist (DIAG ON)" },
    { "MEASure:VOLTage[:DC]",          0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_q,       "VBUS voltage in V" },
    { "MEASure:CURRent[:DC]",          0, NULL, 0, NULL,            NULL, 0, fn_meas_curr_q,       "IBUS current in A (signed)" },
    { "MEASure:POWer",                 0, NULL, 0, NULL,            NULL, 0, fn_meas_pow_q,        "power in W" },
    { "MEASure:RESistance",            0, NULL, 0, NULL,            NULL, 0, fn_meas_res_q,        "load resistance V/I in Ohm" },
    { "MEASure:VOLTage:MINimum",       0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_min_q,   "session min VBUS in V" },
    { "MEASure:VOLTage:MAXimum",       0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_max_q,   "session max VBUS in V" },
    { "MEASure:CURRent:MAXimum",       0, NULL, 0, NULL,            NULL, 0, fn_meas_curr_max_q,   "session max |I| in A" },
    { "MEASure:POWer:MAXimum",         0, NULL, 0, NULL,            NULL, 0, fn_meas_pow_max_q,    "session max power in W" },
    { "MEASure:VOLTage:RIPPle",        0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_ripp_q,  "ripple Vpp in V" },
    { "MEASure:FREQuency:RIPPle",      0, NULL, 0, NULL,            NULL, 0, fn_meas_freq_ripp_q,  "estimated ripple frequency in Hz (zero-crossing)" },
    { "MEASure:VOLTage:DPLus",         0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_dplus_q, "USB D+ voltage in V" },
    { "MEASure:VOLTage:DMINus",        0, NULL, 0, NULL,            NULL, 0, fn_meas_volt_dminus_q,"USB D- voltage in V" },
    { "MEASure:TEMPerature",           0, NULL, 0, NULL,            NULL, 0, fn_meas_temp_q,       "NTC temperature in degC" },
    { "MEASure:PRESsure",              0, NULL, 0, NULL,            NULL, 0, fn_meas_pres_q,       "barometric pressure in hPa" },
    { "MEASure:ALTitude",              0, NULL, 0, NULL,            NULL, 0, fn_meas_alt_q,        "barometric altitude in m" },
    { "SENSe:PRESsure:ZERO",           0, NULL, 0, fn_sens_pres_zero, NULL, 0, NULL,             "set sea-level ref to current pressure (0 m)" },
    { "DISPlay:ROTation",              0, pRotMode,  1, fn_disp_rot,      NULL, 0, fn_disp_rot_q,        "screen rotation AUTO|0|90|180|270" },
    { "DISPlay:HOME[:LAYout]",         0, pRotMode,  1, fn_disp_home,     NULL, 0, fn_disp_home_q,       "HOME layout HERO|MINMax|BIG or 1|0|2 (saved to flash); ? -> name" },
    { "DISPlay:THEMe",                 0, pRotMode,  1, fn_disp_theme,    NULL, 0, fn_disp_theme_q,      "colour theme by name or number (saved to flash); ? -> name" },
    { "DISPlay:THEMe:CATalog",         0, NULL,      0, NULL,             NULL, 0, fn_disp_theme_cat_q,  "list of colour themes" },
    { "DISPlay:FONT",                  0, pRotMode,  1, fn_disp_font,     NULL, 0, fn_disp_font_q,       "UI font SMOoth|PIXel (saved to flash)" },
    { "DISPlay:UNITs",                 0, pOnOff,    1, fn_disp_units,    NULL, 0, fn_disp_units_q,      "V / A / W letters on HOME ON|OFF|1|0 (saved to flash)" },
    { "DISPlay:TEXT[:DATA]",           0, pDispText, 3, fn_disp_text,     NULL, 0, fn_disp_text_q,       "operator popup: text[,sec[,vib_ms]]; ? -> ACTIVE,REM_S,ACK" },
    { "DISPlay:TEXT:CLEar",            0, NULL,      0, fn_disp_text_clr, NULL, 0, NULL,                 "close active operator popup without setting ACK" },
    { "SENSe:CHARge",                  0, NULL, 0, NULL,            NULL, 0, fn_sens_charge_q,     "active bank charge in Ah" },
    { "SENSe:ENERgy",                  0, NULL, 0, NULL,            NULL, 0, fn_sens_energy_q,     "active bank energy in Wh" },
    { "SENSe:TIME",                    0, NULL, 0, NULL,            NULL, 0, fn_sens_time_q,       "load runtime in s (|I| >= 1 mA)" },
    { "SENSe:TIME:SESSion",            0, NULL, 0, NULL,            NULL, 0, fn_sens_time_session_q, "session time since boot/reset in s" },
    { "SENSe:ACCumulator:RESet",       0, NULL, 0, fn_sens_acc_reset, NULL, 0, NULL,               "reset active bank Ah/Wh/time and min/max" },
    { "SENSe:CURRent:ZERO",            0, NULL, 0, fn_sens_curr_zero, NULL, 0, NULL,               "capture zero-current offset" },
    { "SENSe:CURRent:ZERO:TIME",       0, NULL, 0, NULL,            NULL, 0, fn_sens_curr_zero_time_q, "timestamp (ms) and synced flag of last current zero" },
    { "SENSe:CURRent:DEADband",        0, pCurrDb, 1, fn_sens_curr_db, NULL, 0, fn_sens_curr_db_q, "hysteretic current dead-band in mA (0.00..10.00, DEF 1.00; resets on *RST)" },
    { "SENSe:CURRent:REVerse",         0, pOnOff, 1, fn_sens_curr_rev, NULL, 0, fn_sens_curr_rev_q, "fix reversed current sign ON|OFF, ends AUTO; ? = direction in effect (survives *RST; persist via CAL:STOR)" },
    { "SENSe:CURRent:REVerse:AUTO",    0, pOnOff, 1, fn_sens_curr_rev_auto, NULL, 0, fn_sens_curr_rev_auto_q, "current sign from board type ON|OFF, DEF ON (survives *RST; persist via CAL:STOR)" },
    { "SENSe:CURRent:REVerse:BOARD",   0, NULL, 0, NULL, NULL, 0, fn_sens_curr_rev_board_q, "detected board, current direction OK|PENDING|FALLBACK" },
    { "SENSe:PEAK:VOLTage:TIME",       0, NULL, 0, NULL,            NULL, 0, fn_sens_peak_volt_time_q, "timestamp (ms) and synced flag of session VBUS max" },
    { "SENSe:PEAK:CURRent:TIME",       0, NULL, 0, NULL,            NULL, 0, fn_sens_peak_curr_time_q, "timestamp (ms) and synced flag of session |I| max" },
    { "SENSe:AVERage:COUNt",           0, pAvgCount, 1, fn_sens_avg_count, NULL, 0, fn_sens_avg_count_q, "INA226 averaging count (1,4,16,64,128)" },
    { "SENSe:AVERage:CTIMe",           0, pAvgCtime, 2, fn_sens_avg_ctime, NULL, 0, fn_sens_avg_ctime_q, "INA226 VBUS,VSHUNT conversion times in us (140..8244, DEF 1100; resets on *RST)" },
    { "SENSe:SAMPling:RATE",           0, pSampRate, 1, fn_sens_samp_rate, NULL, 0, fn_sens_samp_rate_q, "INA226 sampler rate in Hz (10..500 exact 1ms divisors, DEF 100; resets on *RST)" },
    { "SENSe:SAMPling:STATus",         0, NULL,      0, NULL,              NULL, 0, fn_sens_samp_status_q, "INA226 sampler pacing status: CFG,REAL,PER_US,LOOP_MAX_US,YIELD" },
    { "SENSe:VIBration:STATe",         0, pOnOff,    1, fn_sens_vib_state, NULL, 0, fn_sens_vib_state_q, "400 Hz SC7A20 FIFO vibration monitor ON|OFF|1|0" },
    { "SENSe:VIBration:RANGe",         0, pVibThr,   1, fn_sens_vib_range, NULL, 0, fn_sens_vib_range_q, "SC7A20 full-scale range in g (2|4|8|16)" },
    { "SENSe:VIBration:THReshold",     0, pVibThr,   1, fn_sens_vib_thr,   NULL, 0, fn_sens_vib_thr_q,   "vibration rattle RMS threshold in mg (10..range*1000)" },
    { "SENSe:VIBration:STATus",        0, NULL,      0, NULL,              NULL, 0, fn_sens_vib_status_q,"vibration monitor status, range, sample rate, overruns" },
    { "MEASure:VIBration:RMS",         0, NULL,      0, NULL,              NULL, 0, fn_meas_vib_rms_q,   "last 100 ms high-pass vibration RMS in mg" },
    { "MEASure:VIBration:PEAK",        0, NULL,      0, NULL,              NULL, 0, fn_meas_vib_peak_q,  "last 100 ms high-pass vibration peak in mg" },
    { "MEASure:VIBration:ACCel",       0, NULL,      0, NULL,              NULL, 0, fn_meas_vib_accel_q, "latest scaled SC7A20 ax,ay,az,|g| in mg" },
    { "MEASure:ORIentation",           0, NULL,      0, NULL,              NULL, 0, fn_meas_ori_q,       "pitch,roll,tilt in deg (0.1 res; REL when tared; -241 if no IMU)" },
    { "MEASure:ORIentation:STATe",     0, NULL,      0, NULL,              NULL, 0, fn_meas_ori_stat_q,  "attitude state: TRACK|LEVEL|MOTION|NOIMU,REL0|1" },
    { "SENSe:ORIentation:ZERO",        0, NULL,      0, fn_sens_ori_zero,  NULL, 0, NULL,                "capture volatile orientation tare (REL1; cleared on *RST)" },
    { "SENSe:ORIentation:ZERO:CLEar",  0, NULL,      0, fn_sens_ori_zero_clear, NULL, 0, NULL,           "clear volatile orientation tare (REL0)" },
    { "SENSe:ACCel:CALibration",       0, pAccCal,   6, fn_sens_acc_cal,   NULL, 0, fn_sens_acc_cal_q,    "6-pos SC7A20 cal ox,oy,oz(mg),gx,gy,gz (survives *RST; persist via CAL:STOR)" },
    { "SENSe:ACCel:CALibration:CLEar", 0, NULL,      0, fn_sens_acc_cal_clr, NULL, 0, NULL,               "reset SC7A20 cal to 0,0,0,1,1,1" },
    { "SENSe:RIPPle:CALibration",      0, pRippCal,  4, fn_sens_ripp_cal,  NULL, 0, fn_sens_ripp_cal_q,   "ripple Vpp cal gain,off_mv[,f_hp_hz,f_lp_hz] (survives *RST; persist via CAL:STOR)" },
    { "SENSe:RIPPle:CALibration:CLEar",0, NULL,      0, fn_sens_ripp_cal_clr, NULL, 0, NULL,              "reset ripple Vpp cal to 1.0000,0.00,0.0,0.0" },
    { "CALibration:STORe",             0, NULL,      0, fn_cal_store,      NULL, 0, NULL,                 "persist active RAM calibration to T3C1 on-device flash + vault" },
    { "CALibration:LOAD",              0, NULL,      0, fn_cal_load,       NULL, 0, NULL,                 "reload saved T3C1 flash calibration into active RAM (or identity if blank)" },
    { "CALibration:STATus",            0, NULL,      0, NULL,              NULL, 0, fn_cal_status_q,      "persisted T3C1 flash cal status: VALID,SEQ,MASK,SRC,IMU_TS,RIPP_TS,TRIM_TS" },
    { "CALibration:OEM",               0, NULL,      0, NULL,              NULL, 0, fn_cal_oem_q,         "read-only factory KV00 INA226 cal: VALID,VGAIN,IGAIN,VOFF_V,IZERO_A" },
    { "SENSe:MICrophone:STATe",        0, pOnOff,    1, fn_sens_mic_state, NULL, 0, fn_sens_mic_state_q, "microphone 3-zone acoustic sentinel ON|OFF|1|0 (opt-in, not persisted)" },
    { "SENSe:MICrophone:GAIN",         0, pMicInt,   1, fn_sens_mic_gain,  NULL, 0, fn_sens_mic_gain_q,  "microphone analog PGA gain 0..5 (ADA_CON1[26:24])" },
    { "SENSe:MICrophone:SRATe",        0, pMicInt,   1, fn_sens_mic_srate, NULL, 0, fn_sens_mic_srate_q, "microphone ADC sample rate Hz (8000..48000)" },
    { "SENSe:MICrophone:DCC",          0, pMicInt,   1, fn_sens_mic_dcc,   NULL, 0, fn_sens_mic_dcc_q,   "microphone hardware DC-blocker level (0..15)" },
    { "SENSe:MICrophone:FFT:SIZE",     0, pMicInt,   1, fn_sens_mic_fft_size, NULL, 0, fn_sens_mic_fft_size_q, "microphone FFT size (64|128|256|512)" },
    { "SENSe:MICrophone:FFT:WINDow",   0, pMicStr,   1, fn_sens_mic_fft_win,  NULL, 0, fn_sens_mic_fft_win_q,  "microphone FFT window (RECT|HANN)" },
    { "SENSe:MICrophone:LIMit:LOW",    0, pMicInt,   1, fn_sens_mic_low,   NULL, 0, fn_sens_mic_low_q,   "acoustic LOW/MID threshold in dBrel (0..104, < HIGH)" },
    { "SENSe:MICrophone:LIMit:HIGH",   0, pMicInt,   1, fn_sens_mic_high,  NULL, 0, fn_sens_mic_high_q,  "acoustic MID/HIGH threshold in dBrel (1..105, > LOW)" },
    { "SENSe:MICrophone:HYSTeresis",   0, pMicInt,   1, fn_sens_mic_hyst,  NULL, 0, fn_sens_mic_hyst_q,  "acoustic zone hysteresis in dBrel (0..20)" },
    { "SENSe:MICrophone:DWELl",        0, pMicInt,   1, fn_sens_mic_dwell, NULL, 0, fn_sens_mic_dwell_q, "acoustic zone transition dwell time in ms (0..10000)" },
    { "SENSe:MICrophone:STATus",       0, NULL,      0, NULL,              NULL, 0, fn_sens_mic_status_q,"microphone acoustic sentinel status, thresholds, rate, FFT" },
    { "MEASure:MICrophone:LEVel",      0, NULL,      0, NULL,              NULL, 0, fn_meas_mic_level_q, "acoustic relative level in dBrel (0..105; full-band RMS)" },
    { "MEASure:MICrophone:ZONE",       0, NULL,      0, NULL,              NULL, 0, fn_meas_mic_zone_q,  "acoustic zone: OFF|LOW|MID|HIGH" },
    { "MEASure:MICrophone:FREQuency",  0, NULL,      0, NULL,              NULL, 0, fn_meas_mic_freq_q,  "dominant acoustic peak frequency in Hz (0.1 Hz res)" },
    { "MEASure:MICrophone:SPECtrum",   0, NULL,      0, NULL,              NULL, 0, fn_meas_mic_spec_q,  "32-band FFT spectrum CSV (0..100 across 0..Fs/2)" },
    { "AUDio:CAPture:MODE",            0, pMicStr,   1, fn_aud_cap_mode,   NULL, 0, fn_aud_cap_mode_q,   "audio capture mode: ONESHOT|STREAM" },
    { "AUDio:CAPture:FORMat",          0, pMicStr,   1, fn_aud_cap_form,   NULL, 0, fn_aud_cap_form_q,   "audio capture codec: ADPCM|PCM16" },
    { "AUDio:CAPture:DURation",        0, pMicInt,   1, fn_aud_cap_dur,    NULL, 0, fn_aud_cap_dur_q,    "ONESHOT capture duration in ms (500..15000, C3-bounded)" },
    { "AUDio:CAPture:STARt",           0, NULL,      0, fn_aud_cap_start,  NULL, 0, NULL,                "start armed audio capture (requires local REC ARM & 6E400005)" },
    { "AUDio:CAPture:STOP",            0, NULL,      0, fn_aud_cap_stop,   NULL, 0, NULL,                "stop active audio capture / transfer cleanly" },
    { "AUDio:CAPture:STATus",          0, NULL,      0, NULL,              NULL, 0, fn_aud_cap_stat_q,   "CSV: STATE,MODE,CODEC,RATE,ARM,ARM_REM,BYTES,SAMPLES,DROPS,XFER_MS" },
    { "MMEMory:STATus",                0, NULL,      0, NULL,              NULL, 0, fn_mmem_stat_q,      "LittleFS status: MOUNTED,USED_BLK,TOTAL_BLK,FREE_B,TOTAL_B" },
    { "MMEMory:CATalog",               0, NULL,      0, NULL,              pMmemDirOpt, 1, fn_mmem_cat_q,"catalog directory (default /log): used_b,free_b[,\"name,F|D,size_b\"]" },
    { "MMEMory:DATA:HEX",              0, NULL,      0, NULL,              pMmemHex, 3, fn_mmem_hex_q,   "read 1..96 bytes as uppercase hex: read_len,eof,HEX" },
    { "MMEMory:DELete",                0, pMmemPath, 1, fn_mmem_del,       NULL, 0, NULL,                "delete file on LittleFS (-256 missing, -221 active log)" },
    { "MMEMory:FORMat",                0, NULL,      0, fn_mmem_form,      NULL, 0, NULL,                "format 704 KiB LittleFS partition (requires SYST:DIAG ON)" },
    { "DATA:LOG:INTerval",             0, pDlogInt,  1, fn_dlog_int,       NULL, 0, fn_dlog_int_q,       "standalone logger interval in ms (100..60000, DEF 1000)" },
    { "DATA:LOG:MODE",                 0, pMicStr,   1, fn_dlog_mode,      NULL, 0, fn_dlog_mode_q,      "standalone logger full policy: CIRCular|CIRC|STOP (DEF CIRC)" },
    { "DATA:LOG:MAXSize",              0, pDlogMaxSize, 1, fn_dlog_maxsize,NULL, 0, fn_dlog_maxsize_q,   "max /log/meas.bin size in bytes (16384..655360, DEF 524288)" },
    { "DATA:LOG:EVENts",               0, pOnOff,    1, fn_dlog_events,    NULL, 0, fn_dlog_events_q,    "mirror event log to /log/events.csv ON|OFF|1|0 (resets OFF on *RST)" },
    { "DATA:LOG:STARt",                0, NULL,      0, fn_dlog_start,     NULL, 0, NULL,                "start standalone flash measurement logger" },
    { "DATA:LOG:STOP",                 0, NULL,      0, fn_dlog_stop,      NULL, 0, NULL,                "stop standalone flash measurement logger and flush staged records" },
    { "DATA:LOG:CLEar",                0, NULL,      0, fn_dlog_clear,     NULL, 0, NULL,                "remove /log/meas.{bin,old} and /log/events.{csv,old} (-221 while active)" },
    { "DATA:LOG:STATus",               0, NULL,      0, NULL,              NULL, 0, fn_dlog_stat_q,      "logger status: ACTIVE,INT_MS,MODE,RECS,BYTES,DROPS,EVENTS" },
    { "DATA:LOG:READ",                 0, NULL,      0, NULL,              pDlogRead, 2, fn_dlog_read_q, "read 1..3 logged records: ret_n,total[;idx,ts_ms,syn,V,A,W,C]" },
    { "TRACe:STATus",                  0, NULL,      0, NULL,              NULL, 0, fn_trace_stat_q,      "raw Tier-1 trace status: count,cap,rate_hz,span_ms" },
    { "TRACe:DATA",                    0, NULL,      0, NULL,              pTraceData, 2, fn_trace_data_q,"read 1..12 raw Tier-1 samples: ret_n,total[;v_mv,i_ma]..." },
    { "FETCh",                         0, NULL, 0, NULL,            NULL, 0, fn_fetch_q,           "CSV: V,A,W,Ah,Wh,D+,D-,C" },
    { "DIAG:TOUCh:TAP",                0, pDiagTap,   2, fn_diag_tap,   NULL, 0, NULL,             "DIAG (unlock): inject logical touch tap x,y" },
    { "DIAG:TOUCh:SWIPe",              0, pDiagSwipe, 4, fn_diag_swipe, NULL, 0, NULL,             "DIAG (unlock): inject logical touch swipe" },
    { "DIAG:KEY",                      0, pDiagKey,   1, fn_diag_key,   NULL, 0, NULL,             "DIAG (unlock): inject button L|R (LR blocked)" },
    { "DIAG:UI:PAGE",                  0, pDiagPage,  1, fn_diag_page,  NULL, 0, NULL,             "DIAG (unlock): jump directly to UI page" },
    { "DIAG:UI:STATe",                 0, NULL,       0, NULL,          NULL, 0, fn_diag_state_q,  "DIAG (read-only): query UI page, rotation, draw count" },
    { "DIAG:ROTate",                   0, pRotMode,   1, fn_diag_rot,   NULL, 0, fn_disp_rot_q,    "DIAG (set unlock / ? read-only): screen rotation AUTO|0|90|180|270" },
    { "DIAG:I2C:SCAN",                 0, NULL,       0, NULL,          pDiagI2cBus, 1, fn_diag_i2c_scan_q, "DIAG (unlock): scan I2C BUS0|BUS1 for active devices" },
    { "DIAG:I2C:MODE",                 0, pDiagI2cModeSet, 3, fn_diag_i2c_mode, pDiagI2cBus, 1, fn_diag_i2c_mode_q, "DIAG (set unlock / ? read-only): I2C backend SOFT|HW0|HWP11 and kHz" },
    { "DIAG:I2C:STRess",               0, pDiagI2cStress, 2, fn_diag_i2c_stress, NULL, 0, NULL,    "DIAG (unlock): start time-bounded I2C stress run (1..50000)" },
    { "DIAG:I2C:STRess:ABORt",         0, NULL,       0, fn_diag_i2c_stress_abort, NULL, 0, NULL,  "DIAG (unlock): abort active I2C stress run" },
    { "DIAG:I2C:STATs",                0, NULL,       0, NULL,          pDiagI2cBus, 1, fn_diag_i2c_stats_q, "DIAG (read-only): query I2C stress/bus counters and effective kHz" },
    { "DIAG:I2C:STATs:RESet",          0, pDiagI2cBusOpt, 1, fn_diag_i2c_stats_reset, NULL, 0, NULL, "DIAG (unlock): reset I2C counters for one or both buses" },
    { "DIAG:MEMory",                   0, NULL,       0, NULL,          NULL, 0, fn_diag_mem_q,    "DIAG (read-only): RAM breakdown (BSS, DATA, DCODE, HEAP, components, STACKS)" },
    { "DIAG:LOG:BURSt",                0, pDiagLogBurst, 1, fn_diag_log_burst, NULL, 0, NULL,      "DIAG (unlock): push N synthetic events (1..128) to test overflow" },
    { "DIAG:VIB:HOLD",                 0, pDiagVibHold,  1, fn_diag_vib_hold,  NULL, 0, NULL,      "DIAG (unlock): pause sampler 10..500 ms to test SC7A20 FIFO overrun" },
    { "DIAG:VIB:MOTOR",                0, pDiagVibMotor, 2, fn_diag_vib_motor, NULL, 0, NULL,      "DIAG (unlock): buzz haptic motor 20..500 ms with blank=0|1" },
    { "DIAG:MIC:REGS",                 0, NULL,          0, NULL,              NULL, 0, fn_diag_mic_regs_q, "DIAG (read-only): read BR35 ADA_CON0/ADA_CON1/ADC_CON1 mic registers" },
    { "DIAG:MIC:PREG",                 0, pMicInt,       1, fn_diag_mic_preg,  NULL, 0, NULL,               "DIAG (unlock): call audio_adc_mic_0dB_en(0|1) for silicon verification" },
    { "DIAG:MIC:WAKE",                 0, pOnOff,        1, fn_diag_mic_wake,  NULL, 0, NULL,               "DIAG (unlock): toggle t3_audio IRQ wake-latency probe ON|OFF" },
    { "DIAG:MIC:BENCh",                0, NULL,          0, NULL,              NULL, 0, fn_diag_mic_bench_q,"DIAG (unlock): run 64/128/256/512 FFT timing + ISR/wake/stack/dBrel stats" },
    { "DIAG:DCAChe:FILL",              0, NULL,          0, NULL,              NULL, 0, fn_diag_dcache_fill_q,  "DIAG (unlock): fill 8192 B .dcache_bss pool with test pattern" },
    { "DIAG:DCAChe:CHECk",             0, NULL,          0, NULL,              NULL, 0, fn_diag_dcache_check_q, "DIAG (unlock): verify 8192 B .dcache_bss test pattern integrity" },
    { "DIAG:MIC:BL",                   0, pMicInt,       1, fn_diag_mic_bl,    NULL, 0, NULL,                   "DIAG (unlock): set LCD backlight PWM percent 0..100" },
    { "DIAG:AUDio:BENCh",              0, pDiagAudBench, 2, fn_diag_aud_bench, NULL, 0, fn_diag_aud_bench_q,    "DIAG (set unlock / ? read-only): 6E400005 notify throughput benchmark" },
    { "DIAG:AUDio:DROP",               0, NULL,          0, fn_diag_aud_drop,  NULL, 0, NULL,                   "DIAG (unlock): inject forced capture drop to verify DROPPED_BEFORE" },
    { "DIAG:AUDio:EXPIre",             0, NULL,          0, fn_diag_aud_expire,NULL, 0, NULL,                   "DIAG (unlock): expire REC ARM immediately to test mid-capture abort" },
    { "DIAG:LCD:INFO",                 0, NULL,          0, NULL,              NULL, 0, fn_diag_lcd_info_q,     "DIAG (read-only): inspect DBI clock regs and last frame/strip stats" },
    { "DIAG:LCD:BENCh",                0, NULL,          0, NULL,              NULL, 0, fn_diag_lcd_bench_q,    "DIAG (unlock): run 3-strip LCD DMA/SEM/legacy timing benchmark" },
};

static const scpi_table_t s_t3_table = { "T3", s_t3_cmds, NUM_OF(s_t3_cmds) };

int t3_scpi_global_init(const t3_scpi_config_t *cfg)
{
    if (!cfg) {
        return -1;
    }
    s_ops = cfg->meas_ops;
    s_ops_ctx = cfg->meas_ctx;

    snprintf(s_idn_buf, sizeof(s_idn_buf), "ATORCH,T3,%s,%s",
             cfg->serial,
             cfg->fw_version);

    scpi_cfg_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.pcIdn     = s_idn_buf;
    scfg.ChanFirst = 1;
    scfg.ChanLast  = 1;
    scfg.ErrDepth  = 16;
    scfg.nChan     = cfg->num_chans ? cfg->num_chans : 1;
    scfg.pfRst     = hook_rst;
    scfg.pfTst     = hook_tst;

    if (xScpiStart(&scfg) != 0) {
        return -1;
    }
    if (xScpiAdd(&s_t3_table) != 0) {
        return -1;
    }
    return 0;
}

void t3_scpi_chan_init(t3_scpi_chan_t *ch, uint8_t chan_id,
                       t3_scpi_write_fn write_fn, void *tx_ctx)
{
    if (!ch) {
        return;
    }
    memset(ch, 0, sizeof(*ch));
    ch->ctx.pfWrite = write_fn;
    ch->ctx.pvUd    = tx_ctx;
    ch->ctx.Chan    = chan_id;
    vScpiEseSet(chan_id, 0); /* IEEE 488.2 power-on ESE = 0 (R1-18) */
    vScpiAsmInit(&ch->line_asm);
}

void t3_scpi_chan_reset_rx(t3_scpi_chan_t *ch)
{
    if (!ch) {
        return;
    }
    vScpiAsmInit(&ch->line_asm);
}

void t3_scpi_chan_feed(t3_scpi_chan_t *ch, const uint8_t *data, size_t len)
{
    if (!ch || !data || len == 0) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        int rv = xScpiAsmFeed(&ch->line_asm, data[i]);
        if (rv != scpiASM_MORE) {
            (void)xScpiAsmRun(&ch->ctx, &ch->line_asm, rv, -1);
        }
    }
}

uint32_t t3_scpi_static_ram_bytes(void)
{
    return (uint32_t)(sizeof(s_ops) + sizeof(s_ops_ctx) + sizeof(s_idn_buf) +
                      sizeof(t3_scpi_chan_t));
}
