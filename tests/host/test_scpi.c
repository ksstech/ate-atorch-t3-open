/*
 * Host unit test suite for ATORCH T3 SCPI core (ksstech/scpi)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t3_scpi.h"
#include "t3_rx_ring.h"
#include "t3_i2c_diag.h"
#include "t3_dbg.h"
#include "t3_version.h"
#include "t3_time.h"
#include "t3_evlog.h"
#include "t3_vib.h"
#include "t3_mic.h"
#include "t3_fft.h"
#include "t3_audio_cap.h"
#include "t3_mem_diag.h"
#include "t3_gfx_strip.h"
#include "t3_att.h"
#include "t3_nvcal.h"
#include "t3_fs.h"
#include "t3_help.h"
#include "t3_ota.h"
#include "t3_ble_acl.h"
#include "graph_cascade.h"
#include "graph_view.h"
#include "t3_ui_style.h"
#include "t3_font_smooth.h"

/* Static 704 KiB backing store for LittleFS 1 -> 0 NOR simulator (0x140000..0x1EFFFF). */
static uint8_t s_lfs_nor_mem[T3_FS_SIZE_BYTES];

/* Realistic 1 -> 0 NOR flash simulator covering ONLY:
 *   - LittleFS: 0x140000..0x1EFFFF (704 KiB = 176 x 4 KiB)
 *   - Sector A: 0x1F0000..0x1F0FFF (4 KiB)
 *   - Sector B: 0x1F1000..0x1F1FFF (4 KiB)
 *   - Vault:    0x1FE000..0x1FEFFF (4 KiB)
 * Rejects any read/write/erase outside those bounds; writes perform flash[i] &= src[i]. */
typedef struct {
    uint8_t *lfs_mem;
    uint8_t  sec_a[T3_NVCAL_SECTOR_BYTES];
    uint8_t  sec_b[T3_NVCAL_SECTOR_BYTES];
    uint8_t  sec_v[T3_NVCAL_SECTOR_BYTES];
    uint32_t read_calls;
    uint32_t write_calls;
    uint32_t erase_calls;
    uint32_t erase_a_calls;
    uint32_t erase_b_calls;
    uint32_t erase_v_calls;
    uint32_t lfs_read_calls;
    uint32_t lfs_prog_calls;
    uint32_t lfs_erase_calls;
    uint32_t oob_rejects;
    int      fail_write_after; /* -1 = off; >= 0 = fail once write_calls reaches limit */
    int      fail_read;
    int      fail_erase;
} nor_sim_t;

static void nor_sim_init(nor_sim_t *sim)
{
    memset(sim, 0, sizeof(*sim));
    sim->lfs_mem = s_lfs_nor_mem;
    memset(sim->lfs_mem, 0xFF, T3_FS_SIZE_BYTES);
    memset(sim->sec_a, 0xFF, sizeof(sim->sec_a));
    memset(sim->sec_b, 0xFF, sizeof(sim->sec_b));
    memset(sim->sec_v, 0xFF, sizeof(sim->sec_v));
    sim->fail_write_after = -1;
}

static uint8_t *nor_sim_map_byte(nor_sim_t *sim, uint32_t addr)
{
    if (addr >= T3_NVCAL_ADDR_A && addr < T3_NVCAL_ADDR_B) {
        return &sim->sec_a[addr - T3_NVCAL_ADDR_A];
    }
    if (addr >= T3_NVCAL_ADDR_B && addr < T3_NVCAL_ADDR_AB_END) {
        return &sim->sec_b[addr - T3_NVCAL_ADDR_B];
    }
    if (addr >= T3_NVCAL_ADDR_VAULT && addr < T3_NVCAL_ADDR_VAULT_END) {
        return &sim->sec_v[addr - T3_NVCAL_ADDR_VAULT];
    }
    return NULL;
}

static int nor_sim_read_cb(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    if (!sim || !buf || !t3_nvcal_range_valid(addr, len)) {
        if (sim) sim->oob_rejects++;
        return -1;
    }
    if (sim->fail_read) return -1;
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t *p = nor_sim_map_byte(sim, addr + i);
        if (!p) {
            sim->oob_rejects++;
            return -1;
        }
        buf[i] = *p;
    }
    sim->read_calls++;
    return 0;
}

static int nor_sim_write_cb(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    if (!sim || !buf || !t3_nvcal_range_valid(addr, len)) {
        if (sim) sim->oob_rejects++;
        return -1;
    }
    if (sim->fail_write_after >= 0 && (int)sim->write_calls >= sim->fail_write_after) {
        return -1;
    }
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t *p = nor_sim_map_byte(sim, addr + i);
        if (!p) {
            sim->oob_rejects++;
            return -1;
        }
        *p = (uint8_t)(*p & buf[i]); /* strict 1 -> 0 NOR flash bit-AND */
    }
    sim->write_calls++;
    return 0;
}

static int nor_sim_erase_4k_cb(void *ctx, uint32_t addr)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    if (!sim || !t3_nvcal_erase_addr_valid(addr)) {
        if (sim) sim->oob_rejects++;
        return -1;
    }
    if (sim->fail_erase) return -1;
    if (addr == T3_NVCAL_ADDR_A) {
        memset(sim->sec_a, 0xFF, sizeof(sim->sec_a));
        sim->erase_a_calls++;
    } else if (addr == T3_NVCAL_ADDR_B) {
        memset(sim->sec_b, 0xFF, sizeof(sim->sec_b));
        sim->erase_b_calls++;
    } else {
        memset(sim->sec_v, 0xFF, sizeof(sim->sec_v));
        sim->erase_v_calls++;
    }
    sim->erase_calls++;
    return 0;
}

static const t3_nvcal_ops_t k_nor_sim_ops = {
    .read     = nor_sim_read_cb,
    .write    = nor_sim_write_cb,
    .erase_4k = nor_sim_erase_4k_cb,
};

static int lfs_sim_check_abs(nor_sim_t *sim, uint32_t rel_off, uint32_t len, uint32_t *out_abs)
{
    if (!sim || !sim->lfs_mem || !t3_fs_rel_range_valid(rel_off, len)) {
        if (sim) sim->oob_rejects++;
        return -1;
    }
    uint32_t abs_addr = T3_FS_BASE_ADDR + rel_off;
    if (abs_addr < T3_FS_BASE_ADDR || abs_addr > (T3_FS_END_ADDR - len)) {
        sim->oob_rejects++;
        return -1;
    }
    *out_abs = abs_addr;
    return 0;
}

static int lfs_nor_sim_read_cb(void *ctx, uint32_t rel_off, uint8_t *buf, uint32_t len)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    uint32_t abs_addr = 0U;
    if (!buf || lfs_sim_check_abs(sim, rel_off, len, &abs_addr) != 0) {
        return -1;
    }
    if (sim->fail_read) return -1;
    memcpy(buf, &sim->lfs_mem[abs_addr - T3_FS_BASE_ADDR], len);
    sim->lfs_read_calls++;
    return 0;
}

static int lfs_nor_sim_prog_cb(void *ctx, uint32_t rel_off, const uint8_t *buf, uint32_t len)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    uint32_t abs_addr = 0U;
    if (!buf || lfs_sim_check_abs(sim, rel_off, len, &abs_addr) != 0) {
        return -1;
    }
    if (sim->fail_write_after >= 0 && (int)sim->lfs_prog_calls >= sim->fail_write_after) {
        return -1;
    }
    uint8_t *dst = &sim->lfs_mem[abs_addr - T3_FS_BASE_ADDR];
    for (uint32_t i = 0U; i < len; i++) {
        dst[i] = (uint8_t)(dst[i] & buf[i]); /* strict 1 -> 0 NOR flash bit-AND */
    }
    sim->lfs_prog_calls++;
    return 0;
}

static int lfs_nor_sim_erase_4k_cb(void *ctx, uint32_t rel_off)
{
    nor_sim_t *sim = (nor_sim_t *)ctx;
    if (!sim || !sim->lfs_mem || !t3_fs_rel_erase_valid(rel_off)) {
        if (sim) sim->oob_rejects++;
        return -1;
    }
    uint32_t abs_addr = T3_FS_BASE_ADDR + rel_off;
    if (abs_addr < T3_FS_BASE_ADDR || abs_addr >= T3_FS_END_ADDR) {
        sim->oob_rejects++;
        return -1;
    }
    if (sim->fail_erase) return -1;
    memset(&sim->lfs_mem[rel_off], 0xFF, T3_FS_BLOCK_SIZE);
    sim->lfs_erase_calls++;
    return 0;
}

typedef struct {
    t3_meas_snapshot_t snap;
    t3_ble_link_info_t ble;
    int                reset_acc_calls;
    int                zero_curr_calls;
    int                reset_def_calls;
    int                ripple_calls;
    int                zero_alt_calls;
    int                self_test_rc;
    int16_t            rot_cfg_deg;
    uint16_t           rot_active_deg;
    uint8_t            home_layout;
    uint8_t            theme;
    uint8_t            units;
    t3_time_state_t    time_st;
    uint32_t           now_raw_ms;
    t3_evlog_t         evlog;
    t3_vib_state_t     vib;
    int                vib_fail_rc;
    t3_mic_state_t     mic;
    int                mic_fail_rc;
    int                mic_fft_fail_rc;
    t3_fft_result_t    mic_fft_res;
    t3_aud_cap_cfg_t   aud_cfg;
    uint8_t            aud_state;
    uint8_t            aud_armed;
    uint8_t            aud_cccd_en;
    uint8_t            diag_mic_bl;
    uint8_t            diag_aud_drops;
    uint8_t            diag_aud_expires;
    uint8_t            diag_mic_preg;
    uint8_t            diag_mic_wake;
    uint16_t           diag_vib_hold_ms;
    uint16_t           diag_vib_motor_ms;
    uint8_t            diag_vib_motor_blank;
    t3_att_state_t     att;
    t3_att_cal_t       acc_cal;
    t3_ripple_cal_t    ripp_cal;
    t3_trim_cal_t      trim_cal;
    uint8_t             i_rev_auto; /* board default direction */
    t3_oem_cal_t       oem_cal;
    uint8_t            oem_cal_valid;
    uint8_t            cal_ram_mask;
    uint32_t           cal_imu_ts;
    uint32_t           cal_ripp_ts;
    uint32_t           cal_trim_ts;
    nor_sim_t          nor_sim;
    t3_nvcal_engine_t  nvcal;
    t3_fs_engine_t     fs;
    uint32_t           fs_wake_calls;
    t3_popup_state_t   popup;
    t3_curr_db_t       curr_db;
    uint16_t           ina_vbus_ct_us;
    uint16_t           ina_vshunt_ct_us;
    uint16_t           samp_rate_hz;
    uint8_t            diag_unlocked;
    uint8_t            dbg_level;
    uint8_t            rem_locked;
    uint8_t            aud_bench_active;
    int                diag_locked_calls;
    int32_t            diag_last_locked_cmd;
    int                diag_lcd_info_calls;
    int                diag_lcd_probe_calls;
    uint8_t            diag_bl_dirty;
    uint8_t            diag_preg_dirty;
    uint8_t            diag_i2c_dirty;
    uint8_t            diag_rot_active;
    int16_t            diag_rot_saved_deg;
    int                diag_tap_calls;
    int16_t            diag_last_x, diag_last_y;
    int                diag_swipe_calls;
    int                diag_key_calls;
    uint8_t            diag_last_key;
    char               diag_last_page[24];
    int                diag_fail_rc;
    uint8_t            i2c_drv[2];
    uint16_t           i2c_khz[2];
    t3_i2c_stats_t     i2c_stats[2];
    int                i2c_running;
    int                i2c_abort_calls;
    int                i2c_reset_calls;
    int8_t             i2c_last_reset_bus;
    t3_mem_peak_t      mem_peak;
    t3_stack_stat_t    stack_stats[T3_TASK_COUNT];
} mock_state_t;

typedef struct {
    char   buf[8192];
    size_t len;
} tx_capture_t;

static int mock_get_snapshot(void *ctx, t3_meas_snapshot_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->snap;
    return 0;
}

static int mock_reset_acc(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->reset_acc_calls++;
    uint64_t ts = 0; uint8_t syn = 0;
    t3_time_now(&m->time_st, m->now_raw_ms, &ts, &syn);
    m->snap.charge_uas = 0;
    m->snap.energy_uws = 0;
    m->snap.active_time_ms = 0;
    m->snap.session_time_ms = 0ULL;
    m->snap.vbus_min_uv = m->snap.vbus_uv;
    m->snap.vbus_max_uv = m->snap.vbus_uv;
    m->snap.vbus_max_ts_ms = ts;
    m->snap.vbus_max_synced = syn;
    m->snap.ibus_max_ua = 0;
    m->snap.ibus_max_ts_ms = 0ULL;
    m->snap.ibus_max_synced = 0U;
    m->snap.power_max_uw = 0;
    m->snap.max_loop_ms = 0;
    m->snap.heap_min_free_sampled = m->snap.heap_free_b;
    return 0;
}

static int mock_zero_curr(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->zero_curr_calls++;
    t3_time_now(&m->time_st, m->now_raw_ms, &m->snap.last_zero_ts_ms, &m->snap.last_zero_synced);
    m->snap.ibus_ua = 0;
    m->snap.power_uw = 0;
    return 0;
}

static int mock_set_curr_db(void *ctx, uint16_t db_ua)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (db_ua > T3_CURR_DEADBAND_MAX_UA) return -222;
    t3_curr_db_set(&m->curr_db, db_ua);
    return 0;
}

static int mock_get_curr_db(void *ctx, uint16_t *db_ua)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *db_ua = m->curr_db.deadband_ua;
    return 0;
}

static int mock_set_avg(void *ctx, uint16_t avg)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int rc = t3_ina_check_rate_compat(m->samp_rate_hz, avg, m->ina_vbus_ct_us, m->ina_vshunt_ct_us);
    if (rc != 0) return rc;
    m->snap.ina_avg_count = avg;
    return 0;
}

static int mock_set_ina_ctime(void *ctx, uint16_t vb, uint16_t vs)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (t3_ina_ct_code(vb) < 0 || t3_ina_ct_code(vs) < 0) return -222;
    int rc = t3_ina_check_rate_compat(m->samp_rate_hz, m->snap.ina_avg_count, vb, vs);
    if (rc != 0) return rc;
    m->ina_vbus_ct_us   = vb;
    m->ina_vshunt_ct_us = vs;
    return 0;
}

static int mock_get_ina_ctime(void *ctx, uint16_t *vb, uint16_t *vs)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (vb) *vb = m->ina_vbus_ct_us;
    if (vs) *vs = m->ina_vshunt_ct_us;
    return 0;
}

static int mock_set_samp_rate(void *ctx, uint16_t rate_hz)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int rc = t3_ina_check_rate_compat(rate_hz, m->snap.ina_avg_count,
                                      m->ina_vbus_ct_us, m->ina_vshunt_ct_us);
    if (rc != 0) return rc;
    m->samp_rate_hz = rate_hz;
    return 0;
}

static int mock_get_samp_rate(void *ctx, uint16_t *rate_hz)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (rate_hz) *rate_hz = m->samp_rate_hz;
    return 0;
}

static int mock_get_samp_status(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    uint32_t per_us = (uint32_t)t3_ina_rate_period_ms(m->samp_rate_hz) * 1000U;
    int w = snprintf(buf, cap, "CFG=%u,REAL=%u,PER_US=%u,LOOP_MAX_US=620,YIELD=0",
                     (unsigned)m->samp_rate_hz, (unsigned)m->samp_rate_hz, (unsigned)per_us);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int mock_trigger_ripple(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->ripple_calls++;
    return 0;
}

static int mock_get_ble(void *ctx, t3_ble_link_info_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->ble;
    return 0;
}

static void mock_diag_restore_side_effects(mock_state_t *m)
{
    m->i2c_running = 0U;
    m->aud_bench_active = 0U;
    if (m->diag_bl_dirty) {
        m->diag_bl_dirty = 0U;
        m->diag_mic_bl   = 100U;
    }
    if (m->diag_preg_dirty) {
        m->diag_preg_dirty = 0U;
        m->diag_mic_preg   = 0U;
    }
    if (m->diag_i2c_dirty) {
        m->diag_i2c_dirty = 0U;
        m->i2c_drv[0] = T3_I2C_DRV_SOFT; m->i2c_khz[0] = 100U;
        m->i2c_drv[1] = T3_I2C_DRV_HW0;  m->i2c_khz[1] = 400U;
    }
    if (m->diag_rot_active) {
        m->diag_rot_active = 0U;
        m->rot_cfg_deg     = m->diag_rot_saved_deg;
        m->rot_active_deg  = (m->rot_cfg_deg < 0) ? 0U : (uint16_t)m->rot_cfg_deg;
    }
}

static int mock_reset_def(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->reset_def_calls++;
    m->snap.ina_avg_count = 4;
    m->ina_vbus_ct_us     = T3_INA_CT_DEF_US;
    m->ina_vshunt_ct_us   = T3_INA_CT_DEF_US;
    m->snap.max_loop_ms = 0;
    m->snap.session_time_ms = 0ULL;
    if (m->mic.enabled) {
        t3_mic_set_enabled(&m->mic, 0, t3_time_uptime_ms(&m->time_st, m->now_raw_ms));
    }
    m->mic.sample_rate = T3_MIC_DEFAULT_SRATE;
    m->mic.dcc         = T3_MIC_DEFAULT_DCC;
    m->mic.fft_size    = T3_MIC_DEFAULT_FFT_SIZE;
    m->mic.fft_window  = T3_MIC_DEFAULT_FFT_WIN;
    t3_att_zero_clear(&m->att);
    t3_popup_clear(&m->popup, 1U);
    t3_curr_db_init(&m->curr_db);
    m->ina_vbus_ct_us   = T3_INA_CT_DEF_US;
    m->ina_vshunt_ct_us = T3_INA_CT_DEF_US;
    m->samp_rate_hz     = T3_SAMP_RATE_DEF_HZ;
    mock_diag_restore_side_effects(m);
    m->aud_state     = T3_AUD_STATE_IDLE;
    m->diag_unlocked = 0U;
    if (m->rem_locked) {
        m->rem_locked = 0U;
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK", 0, (int32_t)T3_LOCK_SRC_RST);
    }
    m->dbg_level     = 0U;
    g_t3_dbg_level   = 0U;
    t3_fs_log_on_rst(&m->fs, m->now_raw_ms);
    return 0;
}

static int mock_self_test(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return m->self_test_rc;
}

static int mock_att_get(void *ctx, t3_att_state_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->att;
    return 0;
}

static int mock_att_zero(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_att_zero(&m->att);
}

static int mock_att_zero_clear(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_att_zero_clear(&m->att);
    return 0;
}

static uint32_t mock_now_epoch_s(mock_state_t *m)
{
    uint64_t ts_ms  = 0ULL;
    uint8_t  synced = 0U;
    t3_time_now(&m->time_st, m->now_raw_ms, &ts_ms, &synced);
    return synced ? (uint32_t)(ts_ms / 1000ULL) : 0U;
}

static int mock_acc_cal_set(void *ctx, const t3_att_cal_t *cal)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int rc = t3_att_cal_set(&m->acc_cal, cal->ox, cal->oy, cal->oz, cal->gx, cal->gy, cal->gz);
    if (rc != 0) return rc;
    m->cal_ram_mask |= (uint8_t)T3_NVCAL_MASK_IMU;
    m->cal_imu_ts    = mock_now_epoch_s(m);
    t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                  T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_IMU_CAL", 1, 0);
    return 0;
}

static int mock_acc_cal_get(void *ctx, t3_att_cal_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->acc_cal;
    return 0;
}

static int mock_acc_cal_clear(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_att_cal_init(&m->acc_cal);
    m->cal_ram_mask &= (uint8_t)~T3_NVCAL_MASK_IMU;
    m->cal_imu_ts    = 0U;
    t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                  T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_IMU_CAL", 0, 0);
    return 0;
}

static int mock_ripp_cal_set(void *ctx, const t3_ripple_cal_t *cal)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int rc = t3_ripple_cal_set(&m->ripp_cal, cal->vpp_gain, cal->vpp_off_mv,
                               cal->f_hp_hz, cal->f_lp_hz);
    if (rc != 0) return rc;
    m->cal_ram_mask |= (uint8_t)T3_NVCAL_MASK_RIPPLE;
    m->cal_ripp_ts   = mock_now_epoch_s(m);
    t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                  T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_RIP_CAL", 1, 0);
    return 0;
}

static int mock_ripp_cal_get(void *ctx, t3_ripple_cal_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->ripp_cal;
    return 0;
}

static int mock_ripp_cal_clear(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_ripple_cal_init(&m->ripp_cal);
    m->cal_ram_mask &= (uint8_t)~T3_NVCAL_MASK_RIPPLE;
    m->cal_ripp_ts   = 0U;
    t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                  T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_RIP_CAL", 0, 0);
    return 0;
}

static uint8_t mock_i_reverse(const mock_state_t *m)
{
    return t3_meas_i_reverse_eff(m->trim_cal.i_rev_mode, m->i_rev_auto);
}

static int mock_curr_rev_set(void *ctx, uint8_t mode)
{
    mock_state_t *m = (mock_state_t *)ctx;
    uint8_t old_rev = mock_i_reverse(m);
    m->trim_cal.i_rev_mode = mode;
    if (mock_i_reverse(m) != old_rev) t3_meas_flip_current(&m->snap);
    m->cal_ram_mask |= (uint8_t)T3_NVCAL_MASK_TRIM;
    m->cal_trim_ts   = mock_now_epoch_s(m);
    return 0;
}

static int mock_curr_rev_get(void *ctx, uint8_t *reverse)
{
    *reverse = mock_i_reverse((mock_state_t *)ctx);
    return 0;
}

static int mock_curr_rev_board_get(void *ctx, uint8_t *board, uint8_t *i_dir)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *board = m->i_rev_auto ? T3_BOARD_BMP280 : T3_BOARD_UNKNOWN;
    *i_dir = m->snap.i_dir;
    return 0;
}

static int mock_curr_rev_auto_get(void *ctx, uint8_t *is_auto)
{
    *is_auto = (((mock_state_t *)ctx)->trim_cal.i_rev_mode == T3_I_REV_AUTO) ? 1U : 0U;
    return 0;
}

static int mock_cal_store(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int rc = t3_nvcal_save(&m->nvcal, m->cal_ram_mask,
                           &m->acc_cal, m->cal_imu_ts,
                           &m->ripp_cal, m->cal_ripp_ts,
                           &m->trim_cal, m->cal_trim_ts);
    if (rc != 0) {
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_ERR, T3_EVSRC_SYS, "NVCAL_ERR", rc, 1);
        return -200;
    }
    t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                  T3_EVSEV_INFO, T3_EVSRC_SYS, "NVCAL_SAVE",
                  (int32_t)m->nvcal.persisted.seq, (int32_t)m->nvcal.persisted.valid_mask);
    return 0;
}

static int mock_cal_load(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    uint8_t old_rev = mock_i_reverse(m);
    int rc = t3_nvcal_load(&m->nvcal, &m->acc_cal, &m->ripp_cal, &m->trim_cal);
    if (rc != 0) {
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_ERR, T3_EVSRC_SYS, "NVCAL_ERR", rc, 0);
        return -200;
    }
    if (mock_i_reverse(m) != old_rev) t3_meas_flip_current(&m->snap);
    m->cal_ram_mask = m->nvcal.persisted.valid ? m->nvcal.persisted.valid_mask : 0U;
    m->cal_imu_ts   = m->nvcal.persisted.valid ? m->nvcal.persisted.imu_epoch_s : 0U;
    m->cal_ripp_ts  = m->nvcal.persisted.valid ? m->nvcal.persisted.ripp_epoch_s : 0U;
    m->cal_trim_ts  = m->nvcal.persisted.valid ? m->nvcal.persisted.trim_epoch_s : 0U;
    if (m->nvcal.persisted.valid) {
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_INFO, T3_EVSRC_SYS, "NVCAL_LOAD",
                      (int32_t)m->nvcal.persisted.seq, (int32_t)m->nvcal.persisted.valid_mask);
    }
    return 0;
}

static int mock_cal_get_status(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_nvcal_format_status(&m->nvcal.persisted, buf, cap);
}

static int mock_cal_get_oem(void *ctx, uint8_t *out_valid, t3_oem_cal_t *out_cal)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out_valid = m->oem_cal_valid;
    *out_cal   = m->oem_cal;
    return 0;
}

static int mock_popup_show(void *ctx, const char *text, int32_t seconds, int32_t vib_ms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_popup_show(&m->popup, text, seconds, vib_ms, m->now_raw_ms);
}

static int mock_popup_get(void *ctx, uint8_t *active, uint16_t *rem_s, uint8_t *ack)
{
    mock_state_t *m = (mock_state_t *)ctx;
    uint16_t gv = 0U;
    (void)t3_popup_tick(&m->popup, m->now_raw_ms, &gv);
    if (active) *active = m->popup.active;
    if (rem_s)  *rem_s  = t3_popup_rem_s(&m->popup, m->now_raw_ms);
    if (ack)    *ack    = m->popup.ack;
    return 0;
}

static int mock_popup_clear(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    (void)t3_popup_clear(&m->popup, 0U);
    return 0;
}

static int mock_set_rotation(void *ctx, int16_t deg)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_rot_active    = 0U;
    m->diag_rot_saved_deg = deg;
    m->rot_cfg_deg = deg;
    m->rot_active_deg = (deg < 0) ? 0 : (uint16_t)deg;
    return 0;
}

static int mock_diag_set_rotation(void *ctx, int16_t deg)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (!m->diag_rot_active) {
        m->diag_rot_saved_deg = m->rot_cfg_deg;
        m->diag_rot_active    = 1U;
    }
    m->rot_cfg_deg    = deg;
    m->rot_active_deg = (deg < 0) ? 0 : (uint16_t)deg;
    return 0;
}

static int mock_get_rotation(void *ctx, int16_t *cfg_deg, uint16_t *active_deg)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (cfg_deg) *cfg_deg = m->rot_cfg_deg;
    if (active_deg) *active_deg = m->rot_active_deg;
    return 0;
}

static int mock_zero_altitude(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->zero_alt_calls++;
    m->snap.altitude_dm = 0;
    return 0;
}

static int mock_diag_set_unlocked(void *ctx, uint8_t unlock, uint8_t src)
{
    mock_state_t *m = (mock_state_t *)ctx;
    (void)src;
    if (!unlock) {
        mock_diag_restore_side_effects(m);
    }
    m->diag_unlocked = unlock ? 1U : 0U;
    return 0;
}

static int mock_diag_get_unlocked(void *ctx, uint8_t *unlocked)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (unlocked) *unlocked = m->diag_unlocked;
    return 0;
}

static void mock_diag_log_locked(void *ctx, int32_t cmd_id)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_locked_calls++;
    m->diag_last_locked_cmd = cmd_id;
}

static void mock_emit_event(mock_state_t *m, uint8_t sev, uint8_t src,
                            const char *tag, int32_t v1, int32_t v2)
{
    uint64_t ts_ms = 0ULL;
    uint8_t synced = 0U;
    t3_time_now(&m->time_st, m->now_raw_ms, &ts_ms, &synced);
    (void)t3_evlog_push(&m->evlog, ts_ms, synced, sev, src, tag, v1, v2);
    if (m->fs.events_enabled) {
        t3_evlog_entry_t mev;
        memset(&mev, 0, sizeof(mev));
        mev.ts_ms  = ts_ms;
        mev.v1     = v1;
        mev.v2     = v2;
        mev.synced = synced ? 1U : 0U;
        mev.sev    = (sev > 7U) ? 7U : sev;
        mev.src    = (src > 3U) ? 0U : src;
        size_t i = 0U;
        const char *st = (tag && tag[0]) ? tag : "EVENT";
        while (st[i] != '\0' && i < (T3_EVLOG_TAG_MAX - 1U)) {
            unsigned char c = (unsigned char)st[i];
            mev.tag[i] = (c < 0x21U || c > 0x7EU || c == ',') ? '_' : (char)c;
            i++;
        }
        mev.tag[i] = '\0';
        t3_fs_stage_event(&m->fs, &mev);
    }
}

static int mock_fs_read_cb(void *ctx, uint32_t rel_off, uint8_t *buf, uint32_t len)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return lfs_nor_sim_read_cb(&m->nor_sim, rel_off, buf, len);
}
static int mock_fs_prog_cb(void *ctx, uint32_t rel_off, const uint8_t *buf, uint32_t len)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return lfs_nor_sim_prog_cb(&m->nor_sim, rel_off, buf, len);
}
static int mock_fs_erase_cb(void *ctx, uint32_t rel_off)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return lfs_nor_sim_erase_4k_cb(&m->nor_sim, rel_off);
}
static void mock_fs_wake_cb(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->fs_wake_calls++;
}
static void mock_fs_event_cb(void *ctx, uint8_t sev, uint8_t src, const char *tag,
                             int32_t v1, int32_t v2)
{
    mock_emit_event((mock_state_t *)ctx, sev, src, tag, v1, v2);
}

static const t3_fs_ops_t k_mock_fs_ops = {
    .read       = mock_fs_read_cb,
    .prog       = mock_fs_prog_cb,
    .erase_4k   = mock_fs_erase_cb,
    .lock       = NULL,
    .unlock     = NULL,
    .wake_flush = mock_fs_wake_cb,
    .on_event   = mock_fs_event_cb,
};

static int mock_fs_get_status(void *ctx, char *buf, size_t cap)
{
    return t3_fs_format_status(&((mock_state_t *)ctx)->fs, buf, cap);
}
static int mock_fs_catalog(void *ctx, const char *dir, char *buf, size_t cap)
{
    return t3_fs_catalog(&((mock_state_t *)ctx)->fs, dir, buf, cap);
}
static int mock_fs_read_hex(void *ctx, const char *path, int32_t off, int32_t len,
                            char *buf, size_t cap)
{
    return t3_fs_read_hex(&((mock_state_t *)ctx)->fs, path, off, len, buf, cap);
}
static int mock_fs_delete(void *ctx, const char *path)
{
    return t3_fs_delete(&((mock_state_t *)ctx)->fs, path);
}
static int mock_fs_format(void *ctx)
{
    return t3_fs_format(&((mock_state_t *)ctx)->fs);
}
static int mock_dlog_set_interval(void *ctx, int32_t ms)
{
    return t3_fs_log_set_interval(&((mock_state_t *)ctx)->fs, ms, 0U);
}
static int mock_dlog_get_interval(void *ctx, uint32_t *ms)
{
    *ms = t3_fs_log_get_interval(&((mock_state_t *)ctx)->fs);
    return 0;
}
static int mock_dlog_set_mode(void *ctx, uint8_t mode)
{
    return t3_fs_log_set_mode(&((mock_state_t *)ctx)->fs, mode, 0U);
}
static int mock_dlog_get_mode(void *ctx, uint8_t *mode)
{
    *mode = t3_fs_log_get_mode(&((mock_state_t *)ctx)->fs);
    return 0;
}
static int mock_dlog_set_maxsize(void *ctx, int32_t bytes)
{
    return t3_fs_log_set_maxsize(&((mock_state_t *)ctx)->fs, bytes, 0U);
}
static int mock_dlog_get_maxsize(void *ctx, uint32_t *bytes)
{
    *bytes = t3_fs_log_get_maxsize(&((mock_state_t *)ctx)->fs);
    return 0;
}
static int mock_dlog_set_events(void *ctx, uint8_t en)
{
    return t3_fs_log_set_events(&((mock_state_t *)ctx)->fs, en, 0U);
}
static int mock_dlog_get_events(void *ctx, uint8_t *en)
{
    *en = t3_fs_log_get_events(&((mock_state_t *)ctx)->fs);
    return 0;
}
static int mock_dlog_start(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_fs_log_start(&m->fs, m->now_raw_ms);
}
static int mock_dlog_stop(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_fs_log_stop(&m->fs, m->now_raw_ms, 0);
}
static int mock_dlog_clear(void *ctx)
{
    return t3_fs_log_clear(&((mock_state_t *)ctx)->fs);
}
static int mock_dlog_get_status(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_fs_log_status(&m->fs, m->now_raw_ms, buf, cap);
}
static int mock_dlog_read(void *ctx, int32_t start_idx, int32_t count, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_fs_log_read(&m->fs, m->now_raw_ms, start_idx, count, buf, cap);
}

static uint8_t mock_help_diag_cb(void *ctx)
{
    return ((mock_state_t *)ctx)->diag_unlocked ? 1U : 0U;
}

static int mock_help_topics(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_help_format_topics(buf, cap);
}

static int mock_help_query(void *ctx, const char *topic, int32_t start_line, char *buf, size_t cap)
{
    (void)ctx;
    return t3_help_query_topic(topic, start_line, buf, cap);
}

static int mock_dbg_set_level(void *ctx, uint8_t level, uint8_t src)
{
    mock_state_t *m = (mock_state_t *)ctx;
    (void)src;
    if (level > (uint8_t)T3_DBG_VERB) return -222;
    m->dbg_level   = level;
    g_t3_dbg_level = level;
    return 0;
}

static int mock_dbg_get_level(void *ctx, uint8_t *level)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (level) *level = m->dbg_level;
    return 0;
}

static uint8_t mock_lock_mask(const mock_state_t *m)
{
    uint8_t aud_cap = (m->aud_state != T3_AUD_STATE_IDLE) ? 1U : 0U;
    return t3_lock_eval(m->rem_locked, m->i2c_running, aud_cap, m->aud_bench_active);
}

static int mock_lock_set_remote(void *ctx, uint8_t locked, uint8_t src)
{
    mock_state_t *m = (mock_state_t *)ctx;
    uint8_t want = locked ? 1U : 0U;
    uint8_t prev = m->rem_locked;
    m->rem_locked = want;
    if (want != prev) {
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK", (int32_t)want, (int32_t)src);
    }
    return 0;
}

static int mock_lock_get_mask(void *ctx, uint8_t *mask)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (mask) *mask = mock_lock_mask(m);
    return 0;
}

static int mock_diag_lcd_info(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_lcd_info_calls++;
    int w = snprintf(buf, cap, "DPI=0x00000108,RE=0,FRM=1234/2345,FB=150");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int mock_diag_lcd_probe(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_lcd_probe_calls++;
    int w = snprintf(buf, cap, "DPI=0x00000108,RE=0,DMA=900,SEM=950,LEG=1800,FRM=1234/2345,FB=150");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int mock_diag_tap(void *ctx, int16_t x, int16_t y)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->diag_fail_rc) return m->diag_fail_rc;
    m->diag_tap_calls++;
    m->diag_last_x = x;
    m->diag_last_y = y;
    return 0;
}

static int mock_diag_swipe(void *ctx, int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    mock_state_t *m = (mock_state_t *)ctx;
    (void)x1; (void)y1; (void)x2; (void)y2;
    if (m->diag_fail_rc) return m->diag_fail_rc;
    m->diag_swipe_calls++;
    return 0;
}

static int mock_diag_key(void *ctx, uint8_t key_mask)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->diag_fail_rc) return m->diag_fail_rc;
    m->diag_key_calls++;
    m->diag_last_key = key_mask;
    return 0;
}

static int mock_diag_page(void *ctx, const char *page_name)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->diag_fail_rc) return m->diag_fail_rc;
    snprintf(m->diag_last_page, sizeof(m->diag_last_page), "%s", page_name);
    return 0;
}

static int mock_diag_state(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    snprintf(buf, cap, "PAGE=%s,ROT=%u,LOCK=%u,HOME=%u",
             m->diag_last_page[0] ? m->diag_last_page : "HOME",
             (unsigned)m->rot_active_deg,
             (unsigned)(mock_lock_mask(m) ? 1U : 0U),
             (unsigned)m->home_layout);
    return 0;
}

static int mock_set_home_layout(void *ctx, uint8_t layout, uint8_t src)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (layout >= T3_HOME_COUNT) return -1;
    if (layout != m->home_layout) {
        m->home_layout = layout;
        t3_evlog_push(&m->evlog, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), 0,
                      T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_HOME", (int32_t)layout, (int32_t)src);
    }
    return 0;
}

static int mock_get_home_layout(void *ctx, uint8_t *layout)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (!layout) return -1;
    *layout = m->home_layout;
    return 0;
}

static int mock_set_theme(void *ctx, uint8_t theme) { ((mock_state_t *)ctx)->theme = theme; return 0; }
static int mock_get_theme(void *ctx, uint8_t *theme) { *theme = ((mock_state_t *)ctx)->theme; return 0; }
static int mock_set_units(void *ctx, uint8_t on) { ((mock_state_t *)ctx)->units = on; return 0; }
static int mock_get_units(void *ctx, uint8_t *on) { *on = ((mock_state_t *)ctx)->units; return 0; }

static int mock_diag_i2c_scan(void *ctx, uint8_t bus, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    static const uint8_t b0[] = { 0x15U };
    static const uint8_t b1[] = { 0x19U, 0x20U, 0x40U };
    const uint8_t *a = (bus == 0U) ? b0 : b1;
    uint8_t n = (bus == 0U) ? 1U : 3U;
    return (t3_i2c_format_scan(m->i2c_drv[bus], m->i2c_khz[bus], a, n, buf, cap) >= 0) ? 0 : -200;
}

static int mock_diag_i2c_set_mode(void *ctx, uint8_t bus, uint8_t drv, uint16_t khz)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->i2c_running) return -221;
    if (drv == T3_I2C_DRV_HW0 && m->i2c_drv[1U - bus] == T3_I2C_DRV_HW0) {
        m->i2c_drv[1U - bus] = T3_I2C_DRV_SOFT;
        m->i2c_khz[1U - bus] = 100;
    }
    m->i2c_drv[bus] = drv;
    m->i2c_khz[bus] = khz;
    m->i2c_stats[bus].drv = drv;
    m->i2c_stats[bus].khz = khz;
    m->diag_i2c_dirty     = 1U;
    return 0;
}

static int mock_diag_i2c_get_mode(void *ctx, uint8_t bus, uint8_t *drv, uint16_t *khz)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *drv = m->i2c_drv[bus];
    *khz = m->i2c_khz[bus];
    return 0;
}

static int mock_diag_i2c_stress_start(void *ctx, uint8_t bus, uint32_t count)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->i2c_running) return -221;
    m->i2c_running = 1;
    m->i2c_stats[bus].state      = T3_I2C_STRESS_RUNNING;
    m->i2c_stats[bus].target_cnt = count;
    m->i2c_stats[bus].done_cnt   = 0;
    return 0;
}

static int mock_diag_i2c_stress_abort(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->i2c_abort_calls++;
    m->i2c_running = 0;
    if (m->i2c_stats[0].state == T3_I2C_STRESS_RUNNING) m->i2c_stats[0].state = T3_I2C_STRESS_ABORTED;
    if (m->i2c_stats[1].state == T3_I2C_STRESS_RUNNING) m->i2c_stats[1].state = T3_I2C_STRESS_ABORTED;
    return 0;
}

static int mock_diag_i2c_get_stats(void *ctx, uint8_t bus, t3_i2c_stats_t *out)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *out = m->i2c_stats[bus];
    out->drv = m->i2c_drv[bus];
    out->khz = m->i2c_khz[bus];
    out->thru_khz = t3_i2c_calc_thru_khz(out->ina_avg_us);
    return 0;
}

static int mock_diag_i2c_reset_stats(void *ctx, int8_t bus)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->i2c_running) return -221;
    m->i2c_reset_calls++;
    m->i2c_last_reset_bus = bus;
    if (bus < 0 || bus == 0) memset(&m->i2c_stats[0], 0, sizeof(m->i2c_stats[0]));
    if (bus < 0 || bus == 1) memset(&m->i2c_stats[1], 0, sizeof(m->i2c_stats[1]));
    return 0;
}

static int mock_diag_get_mem(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_mem_comp_t mc;
    memset(&mc, 0, sizeof(mc));
    mc.bss_b            = 60000;
    mc.data_b           = 2000;
    mc.dcode_b          = 4000;
    mc.heap_total_b     = m->snap.heap_total_b;
    mc.heap_used_b      = m->snap.heap_total_b - m->snap.heap_free_b;
    mc.heap_free_b      = m->snap.heap_free_b;
    mc.min_free_sampled = m->snap.heap_min_free_sampled;
    mc.sampler_b        = 7000;
    mc.ui_b             = 17000;
    mc.ble_b            = 600;
    mc.scpi_b           = t3_scpi_static_ram_bytes();
    mc.evlog_b          = (uint32_t)sizeof(t3_evlog_t);
    mc.stacks_b         = 14336;
    return (t3_mem_format_diag(&mc, buf, cap) >= 0) ? 0 : -200;
}

static int g_test_mem_probe_hits = 0;
static void test_mem_probe_cb(void) { g_test_mem_probe_hits++; }

static int mock_diag_get_mem_peak(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return (t3_mem_format_peak(&m->mem_peak, buf, cap) >= 0) ? 0 : -200;
}

static int mock_diag_get_stack(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return (t3_stack_format_all(m->stack_stats, buf, cap) >= 0) ? 0 : -200;
}

static int mock_diag_log_burst(void *ctx, uint32_t count)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (count < 1U || count > 128U) return -222;
    uint64_t ts = 0; uint8_t syn = 0;
    t3_time_now(&m->time_st, m->now_raw_ms, &ts, &syn);
    for (uint32_t i = 1U; i <= count; i++) {
        mock_emit_event(m, T3_EVSEV_DEBUG, T3_EVSRC_SYS,
                        "DIAG_BURST", (int32_t)i, (int32_t)count);
    }
    (void)ts; (void)syn;
    return 0;
}

static int mock_diag_vib_hold(void *ctx, uint16_t hold_ms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_vib_hold_ms = hold_ms;
    return 0;
}

static int mock_diag_vib_motor(void *ctx, uint16_t ms, uint8_t blank)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_vib_motor_ms    = ms;
    m->diag_vib_motor_blank = blank;
    return 0;
}

static int mock_diag_mic_regs(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    int w = snprintf(buf, cap, "ADA_CON0=0x00000000,ADA_CON1=0x%08X,PGA=%u,BIT24=0",
                     ((unsigned)m->mic.gain & 0x7U) << 24, (unsigned)m->mic.gain);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int mock_time_set_date(void *ctx, int32_t y, int32_t mo, int32_t d)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_time_set_date(&m->time_st, m->now_raw_ms, y, mo, d);
}
static int mock_time_get_date(void *ctx, int32_t *y, int32_t *mo, int32_t *d)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_time_get_date(&m->time_st, m->now_raw_ms, y, mo, d);
    return 0;
}
static int mock_time_set_hms(void *ctx, int32_t h, int32_t mi, int32_t s)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_time_set_hms(&m->time_st, m->now_raw_ms, h, mi, s);
}
static int mock_time_get_hms(void *ctx, int32_t *h, int32_t *mi, int32_t *s)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_time_get_hms(&m->time_st, m->now_raw_ms, h, mi, s);
    return 0;
}
static int mock_time_set_epoch_ms(void *ctx, uint64_t epoch_ms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_time_set_epoch_ms(&m->time_st, m->now_raw_ms, epoch_ms);
}
static int mock_time_get_epoch_ms(void *ctx, uint64_t *epoch_ms, uint8_t *synced)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_time_now(&m->time_st, m->now_raw_ms, epoch_ms, synced);
    return 0;
}

static int mock_time_get_uptime_ms(void *ctx, uint64_t *uptime_ms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *uptime_ms = t3_time_uptime_ms(&m->time_st, m->now_raw_ms);
    return 0;
}

static int mock_log_pop(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_evlog_entry_t ev;
    if (!t3_evlog_pop(&m->evlog, &ev)) return 0;
    return (t3_evlog_format_line(&ev, buf, cap) >= 0) ? 1 : -200;
}

static int mock_log_stats(void *ctx, uint32_t *queued, uint32_t *total_drops)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_evlog_stats(&m->evlog, queued, total_drops);
    return 0;
}

static int mock_log_clear(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_evlog_clear(&m->evlog);
    return 0;
}

static int mock_vib_set_state(void *ctx, uint8_t en)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->vib_fail_rc != 0) {
        return m->vib_fail_rc;
    }
    t3_vib_set_enabled(&m->vib, en, t3_time_uptime_ms(&m->time_st, m->now_raw_ms));
    return 0;
}

static int mock_vib_get_state(void *ctx, uint8_t *en)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *en = m->vib.enabled;
    return 0;
}

static int mock_vib_set_thr(void *ctx, int32_t thr)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return t3_vib_set_threshold(&m->vib, thr);
}

static int mock_vib_get_thr(void *ctx, uint16_t *thr)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *thr = m->vib.threshold_mg;
    return 0;
}

static int mock_vib_set_range(void *ctx, int32_t rg)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->vib_fail_rc != 0) return m->vib_fail_rc;
    return t3_vib_set_range(&m->vib, rg, NULL);
}
static int mock_vib_get_range(void *ctx, uint8_t *rg)
{
    *rg = ((mock_state_t *)ctx)->vib.range_g;
    return 0;
}
static int mock_vib_get_status(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    return (t3_vib_format_status(&m->vib, t3_time_uptime_ms(&m->time_st, m->now_raw_ms), buf, cap) >= 0) ? 0 : -200;
}

static int mock_vib_get_meas(void *ctx, uint8_t *en, uint16_t *rms, uint16_t *peak)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *en = m->vib.enabled;
    *rms = m->vib.last_rms_mg;
    *peak = m->vib.last_peak_mg;
    return 0;
}

static int mock_mic_set_state(void *ctx, uint8_t en)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fail_rc != 0) return m->mic_fail_rc;
    if (!en && m->aud_state != T3_AUD_STATE_IDLE) return -221;
    t3_mic_set_enabled(&m->mic, en, t3_time_uptime_ms(&m->time_st, m->now_raw_ms));
    return 0;
}
static int mock_mic_get_state(void *ctx, uint8_t *en)  { *en = ((mock_state_t *)ctx)->mic.enabled; return 0; }
static int mock_mic_set_gain(void *ctx, int32_t g)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fail_rc != 0) return m->mic_fail_rc;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    return t3_mic_set_gain(&m->mic, g, t3_time_uptime_ms(&m->time_st, m->now_raw_ms));
}
static int mock_mic_get_gain(void *ctx, uint8_t *g)    { *g = ((mock_state_t *)ctx)->mic.gain; return 0; }
static int mock_mic_set_low(void *ctx, int32_t v)      { return t3_mic_set_low(&((mock_state_t *)ctx)->mic, v); }
static int mock_mic_get_low(void *ctx, int16_t *v)     { *v = ((mock_state_t *)ctx)->mic.low_dbrel; return 0; }
static int mock_mic_set_high(void *ctx, int32_t v)     { return t3_mic_set_high(&((mock_state_t *)ctx)->mic, v); }
static int mock_mic_get_high(void *ctx, int16_t *v)    { *v = ((mock_state_t *)ctx)->mic.high_dbrel; return 0; }
static int mock_mic_set_hyst(void *ctx, int32_t v)     { return t3_mic_set_hyst(&((mock_state_t *)ctx)->mic, v); }
static int mock_mic_get_hyst(void *ctx, int16_t *v)    { *v = ((mock_state_t *)ctx)->mic.hyst_dbrel; return 0; }
static int mock_mic_set_dwell(void *ctx, int32_t v)    { return t3_mic_set_dwell(&((mock_state_t *)ctx)->mic, v); }
static int mock_mic_get_dwell(void *ctx, uint32_t *v)  { *v = ((mock_state_t *)ctx)->mic.dwell_ms; return 0; }
static int mock_mic_get_status(void *ctx, char *buf, size_t cap)
{
    return (t3_mic_format_status(&((mock_state_t *)ctx)->mic, buf, cap) >= 0) ? 0 : -200;
}
static int mock_mic_get_meas(void *ctx, uint8_t *en, uint8_t *lvl, uint8_t *zone)
{
    mock_state_t *m = (mock_state_t *)ctx;
    *en = m->mic.enabled;
    *lvl = m->mic.last_dbrel;
    *zone = m->mic.enabled ? m->mic.zone : (uint8_t)T3_MIC_ZONE_OFF;
    return 0;
}
static int mock_mic_set_srate(void *ctx, int32_t sr)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fail_rc != 0) return m->mic_fail_rc;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    return t3_mic_set_srate(&m->mic, sr, t3_time_uptime_ms(&m->time_st, m->now_raw_ms));
}
static int mock_mic_get_srate(void *ctx, uint16_t *sr) { *sr = ((mock_state_t *)ctx)->mic.sample_rate; return 0; }
static int mock_mic_set_dcc(void *ctx, int32_t dcc)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fail_rc != 0) return m->mic_fail_rc;
    return t3_mic_set_dcc(&m->mic, dcc);
}
static int mock_mic_get_dcc(void *ctx, uint8_t *dcc)   { *dcc = ((mock_state_t *)ctx)->mic.dcc; return 0; }
static int mock_mic_set_fft_size(void *ctx, int32_t sz)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    return t3_mic_set_fft_size(&m->mic, sz);
}
static int mock_mic_get_fft_size(void *ctx, uint16_t *sz){ *sz = ((mock_state_t *)ctx)->mic.fft_size; return 0; }
static int mock_mic_set_fft_win(void *ctx, uint8_t w)  { return t3_mic_set_fft_window(&((mock_state_t *)ctx)->mic, w); }
static int mock_mic_get_fft_win(void *ctx, uint8_t *w) { *w = ((mock_state_t *)ctx)->mic.fft_window; return 0; }
static int mock_mic_get_fft_freq(void *ctx, uint32_t *hz_deci)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fft_fail_rc != 0) return m->mic_fft_fail_rc;
    if (!m->mic.enabled || !m->mic_fft_res.valid) return -221;
    *hz_deci = m->mic_fft_res.peak_hz_deci;
    return 0;
}
static int mock_mic_get_fft_spec(void *ctx, uint8_t bins32[32])
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic_fft_fail_rc != 0) return m->mic_fft_fail_rc;
    if (!m->mic.enabled || !m->mic_fft_res.valid) return -221;
    t3_fft_bins64_to_32(m->mic_fft_res.bins64, bins32);
    return 0;
}
static int mock_aud_cap_set_mode(void *ctx, uint8_t mode)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    m->aud_cfg.mode = mode;
    return 0;
}
static int mock_aud_cap_get_mode(void *ctx, uint8_t *mode)
{
    *mode = ((mock_state_t *)ctx)->aud_cfg.mode;
    return 0;
}
static int mock_aud_cap_set_codec(void *ctx, uint8_t codec)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    m->aud_cfg.codec = codec;
    return 0;
}
static int mock_aud_cap_get_codec(void *ctx, uint8_t *codec)
{
    *codec = ((mock_state_t *)ctx)->aud_cfg.codec;
    return 0;
}
static int mock_aud_cap_set_dur(void *ctx, int32_t dur_ms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    if (dur_ms < (int32_t)T3_AUD_CAP_MIN_DUR_MS || dur_ms > (int32_t)T3_AUD_CAP_MAX_DUR_MS) return -222;
    if (m->aud_cfg.mode == T3_AUD_MODE_ONESHOT) {
        if (t3_aud_cap_oneshot_bytes(m->mic.sample_rate, m->aud_cfg.codec, (uint16_t)dur_ms) > T3_AUD_CAP_MAX_BYTES) {
            return -222;
        }
    }
    m->aud_cfg.duration_ms = (uint16_t)dur_ms;
    return 0;
}
static int mock_aud_cap_get_dur(void *ctx, uint16_t *dur_ms)
{
    *dur_ms = ((mock_state_t *)ctx)->aud_cfg.duration_ms;
    return 0;
}
static int mock_aud_cap_start(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->aud_state != T3_AUD_STATE_IDLE) return -221;
    int rc = t3_aud_cap_validate_start(&m->aud_cfg, m->mic.enabled, m->mic.sample_rate,
                                       m->aud_armed, m->aud_cccd_en, m->ble.mtu,
                                       m->snap.heap_free_b, t3_aud_cap_stream_ceiling_bps(),
                                       NULL, NULL);
    if (rc != 0) return rc;
    m->aud_state = T3_AUD_STATE_REC;
    return 0;
}
static int mock_aud_cap_stop(void *ctx)
{
    ((mock_state_t *)ctx)->aud_state = T3_AUD_STATE_IDLE;
    return 0;
}
static int mock_aud_cap_status(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    t3_aud_cap_status_t st;
    memset(&st, 0, sizeof(st));
    st.state       = m->aud_state;
    st.mode        = m->aud_cfg.mode;
    st.codec       = m->aud_cfg.codec;
    st.sample_rate = m->mic.sample_rate;
    st.armed       = m->aud_armed;
    st.arm_rem_sec = m->aud_armed ? 1800U : 0U;
    return (t3_aud_format_status(&st, buf, cap) >= 0) ? 0 : -200;
}
static int mock_diag_mic_set_preg(void *ctx, uint8_t en)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_mic_preg   = en;
    m->diag_preg_dirty = 1U;
    return 0;
}
static int mock_diag_mic_wake_probe(void *ctx, uint8_t en)
{
    ((mock_state_t *)ctx)->diag_mic_wake = en;
    return 0;
}
static int mock_diag_mic_bench(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    int w = snprintf(buf, cap,
                     "SYS=192000000,FFT_US=10/20/40/90,FFT_CYC=1920/3840/7680/17280,ISR=100/12/18,WAKE=100/45/120,STK=384,V4=51,V5=51");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int mock_diag_dcache_fill(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic.enabled || m->aud_state != (uint8_t)T3_AUD_STATE_IDLE) return -221;
    int w = snprintf(buf, cap, "ADDR=0x00374208,LEN=8192");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int mock_diag_dcache_check(void *ctx, char *buf, size_t cap)
{
    mock_state_t *m = (mock_state_t *)ctx;
    if (m->mic.enabled || m->aud_state != (uint8_t)T3_AUD_STATE_IDLE) return -221;
    int w = snprintf(buf, cap, "OK,ADDR=0x00374208,LEN=8192,BAD=0");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int mock_diag_mic_set_bl(void *ctx, uint8_t pct)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_mic_bl   = pct;
    m->diag_bl_dirty = 1U;
    return 0;
}
static int mock_diag_aud_bench_start(void *ctx, uint16_t plen, uint16_t dms)
{
    mock_state_t *m = (mock_state_t *)ctx;
    (void)plen; (void)dms;
    m->aud_bench_active = 1U;
    return 0;
}
static int mock_diag_aud_bench_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    int w = snprintf(buf, cap, "ACT=0,MTU=517,LEN=238,PKTS=100,BYTES=23800,MS=1000,KBPS=190.4,FULL=0");
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int mock_diag_aud_force_drop(void *ctx)
{
    ((mock_state_t *)ctx)->diag_aud_drops++;
    return 0;
}
static int mock_diag_aud_force_expire(void *ctx)
{
    mock_state_t *m = (mock_state_t *)ctx;
    m->diag_aud_expires++;
    m->aud_armed = 0U;
    return 0;
}

static const t3_meas_ops_t s_mock_ops = {
    .get_snapshot       = mock_get_snapshot,
    .reset_accumulators = mock_reset_acc,
    .zero_current       = mock_zero_curr,
    .set_curr_deadband  = mock_set_curr_db,
    .get_curr_deadband  = mock_get_curr_db,
    .set_avg_count      = mock_set_avg,
    .set_ina_ctime      = mock_set_ina_ctime,
    .get_ina_ctime      = mock_get_ina_ctime,
    .set_samp_rate      = mock_set_samp_rate,
    .get_samp_rate      = mock_get_samp_rate,
    .get_samp_status    = mock_get_samp_status,
    .trigger_ripple     = mock_trigger_ripple,
    .get_ble_info       = mock_get_ble,
    .reset_defaults     = mock_reset_def,
    .self_test          = mock_self_test,
    .set_rotation       = mock_set_rotation,
    .get_rotation       = mock_get_rotation,
    .zero_altitude      = mock_zero_altitude,
    .time_set_date      = mock_time_set_date,
    .time_get_date      = mock_time_get_date,
    .time_set_hms       = mock_time_set_hms,
    .time_get_hms       = mock_time_get_hms,
    .time_set_epoch_ms  = mock_time_set_epoch_ms,
    .time_get_epoch_ms  = mock_time_get_epoch_ms,
    .time_get_uptime_ms = mock_time_get_uptime_ms,
    .log_pop            = mock_log_pop,
    .log_stats          = mock_log_stats,
    .log_clear          = mock_log_clear,
    .vib_set_state      = mock_vib_set_state,
    .vib_get_state      = mock_vib_get_state,
    .vib_set_range      = mock_vib_set_range,
    .vib_get_range      = mock_vib_get_range,
    .vib_set_threshold  = mock_vib_set_thr,
    .vib_get_threshold  = mock_vib_get_thr,
    .vib_get_status     = mock_vib_get_status,
    .vib_get_meas       = mock_vib_get_meas,
    .mic_set_state      = mock_mic_set_state,
    .mic_get_state      = mock_mic_get_state,
    .mic_set_gain       = mock_mic_set_gain,
    .mic_get_gain       = mock_mic_get_gain,
    .mic_set_low        = mock_mic_set_low,
    .mic_get_low        = mock_mic_get_low,
    .mic_set_high       = mock_mic_set_high,
    .mic_get_high       = mock_mic_get_high,
    .mic_set_hyst       = mock_mic_set_hyst,
    .mic_get_hyst       = mock_mic_get_hyst,
    .mic_set_dwell      = mock_mic_set_dwell,
    .mic_get_dwell      = mock_mic_get_dwell,
    .mic_get_status     = mock_mic_get_status,
    .mic_get_meas       = mock_mic_get_meas,
    .mic_set_srate      = mock_mic_set_srate,
    .mic_get_srate      = mock_mic_get_srate,
    .mic_set_dcc        = mock_mic_set_dcc,
    .mic_get_dcc        = mock_mic_get_dcc,
    .mic_set_fft_size   = mock_mic_set_fft_size,
    .mic_get_fft_size   = mock_mic_get_fft_size,
    .mic_set_fft_window = mock_mic_set_fft_win,
    .mic_get_fft_window = mock_mic_get_fft_win,
    .mic_get_fft_freq   = mock_mic_get_fft_freq,
    .mic_get_fft_spec   = mock_mic_get_fft_spec,
    .aud_cap_set_mode   = mock_aud_cap_set_mode,
    .aud_cap_get_mode   = mock_aud_cap_get_mode,
    .aud_cap_set_codec  = mock_aud_cap_set_codec,
    .aud_cap_get_codec  = mock_aud_cap_get_codec,
    .aud_cap_set_dur    = mock_aud_cap_set_dur,
    .aud_cap_get_dur    = mock_aud_cap_get_dur,
    .aud_cap_start      = mock_aud_cap_start,
    .aud_cap_stop       = mock_aud_cap_stop,
    .aud_cap_status     = mock_aud_cap_status,
    .att_get            = mock_att_get,
    .att_zero           = mock_att_zero,
    .att_zero_clear     = mock_att_zero_clear,
    .acc_cal_set        = mock_acc_cal_set,
    .acc_cal_get        = mock_acc_cal_get,
    .acc_cal_clear      = mock_acc_cal_clear,
    .ripp_cal_set       = mock_ripp_cal_set,
    .ripp_cal_get       = mock_ripp_cal_get,
    .ripp_cal_clear     = mock_ripp_cal_clear,
    .curr_rev_set       = mock_curr_rev_set,
    .curr_rev_get       = mock_curr_rev_get,
    .curr_rev_auto_get  = mock_curr_rev_auto_get,
    .curr_rev_board_get = mock_curr_rev_board_get,
    .cal_store          = mock_cal_store,
    .cal_load           = mock_cal_load,
    .cal_get_status     = mock_cal_get_status,
    .cal_get_oem        = mock_cal_get_oem,
    .popup_show         = mock_popup_show,
    .popup_get          = mock_popup_get,
    .popup_clear        = mock_popup_clear,
    .diag_set_unlocked  = mock_diag_set_unlocked,
    .diag_get_unlocked  = mock_diag_get_unlocked,
    .diag_log_locked    = mock_diag_log_locked,
    .dbg_set_level      = mock_dbg_set_level,
    .dbg_get_level      = mock_dbg_get_level,
    .lock_set_remote    = mock_lock_set_remote,
    .lock_get_mask      = mock_lock_get_mask,
    .diag_touch_tap     = mock_diag_tap,
    .diag_touch_swipe   = mock_diag_swipe,
    .diag_key           = mock_diag_key,
    .diag_set_page      = mock_diag_page,
    .diag_set_rotation  = mock_diag_set_rotation,
    .diag_get_ui_state  = mock_diag_state,
    .diag_i2c_scan        = mock_diag_i2c_scan,
    .diag_i2c_set_mode    = mock_diag_i2c_set_mode,
    .diag_i2c_get_mode    = mock_diag_i2c_get_mode,
    .diag_i2c_stress_start = mock_diag_i2c_stress_start,
    .diag_i2c_stress_abort = mock_diag_i2c_stress_abort,
    .diag_i2c_get_stats   = mock_diag_i2c_get_stats,
    .diag_i2c_reset_stats = mock_diag_i2c_reset_stats,
    .diag_get_mem         = mock_diag_get_mem,
    .diag_get_mem_peak    = mock_diag_get_mem_peak,
    .diag_get_stack       = mock_diag_get_stack,
    .diag_log_burst       = mock_diag_log_burst,
    .diag_vib_hold        = mock_diag_vib_hold,
    .diag_vib_motor       = mock_diag_vib_motor,
    .diag_mic_regs        = mock_diag_mic_regs,
    .diag_mic_set_preg    = mock_diag_mic_set_preg,
    .diag_mic_wake_probe  = mock_diag_mic_wake_probe,
    .diag_mic_bench       = mock_diag_mic_bench,
    .diag_dcache_fill     = mock_diag_dcache_fill,
    .diag_dcache_check    = mock_diag_dcache_check,
    .diag_mic_set_bl      = mock_diag_mic_set_bl,
    .diag_aud_bench_start = mock_diag_aud_bench_start,
    .diag_aud_bench_status = mock_diag_aud_bench_status,
    .diag_aud_force_drop  = mock_diag_aud_force_drop,
    .diag_aud_force_expire = mock_diag_aud_force_expire,
    .diag_lcd_info        = mock_diag_lcd_info,
    .diag_lcd_probe       = mock_diag_lcd_probe,
    .set_home_layout      = mock_set_home_layout,
    .get_home_layout      = mock_get_home_layout,
    .set_theme            = mock_set_theme,
    .get_theme            = mock_get_theme,
    .set_units            = mock_set_units,
    .get_units            = mock_get_units,
    .fs_get_status        = mock_fs_get_status,
    .fs_catalog           = mock_fs_catalog,
    .fs_read_hex          = mock_fs_read_hex,
    .fs_delete            = mock_fs_delete,
    .fs_format            = mock_fs_format,
    .dlog_set_interval    = mock_dlog_set_interval,
    .dlog_get_interval    = mock_dlog_get_interval,
    .dlog_set_mode        = mock_dlog_set_mode,
    .dlog_get_mode        = mock_dlog_get_mode,
    .dlog_set_maxsize     = mock_dlog_set_maxsize,
    .dlog_get_maxsize     = mock_dlog_get_maxsize,
    .dlog_set_events      = mock_dlog_set_events,
    .dlog_get_events      = mock_dlog_get_events,
    .dlog_start           = mock_dlog_start,
    .dlog_stop            = mock_dlog_stop,
    .dlog_clear           = mock_dlog_clear,
    .dlog_get_status      = mock_dlog_get_status,
    .dlog_read            = mock_dlog_read,
    .help_topics          = mock_help_topics,
    .help_query           = mock_help_query,
};

static int cap_write(const void *data, int len, void *ud)
{
    tx_capture_t *c = (tx_capture_t *)ud;
    if (len <= 0) return 0;
    size_t n = (size_t)len;
    if (c->len + n >= sizeof(c->buf)) {
        n = sizeof(c->buf) - 1 - c->len;
    }
    memcpy(c->buf + c->len, data, n);
    c->len += n;
    c->buf[c->len] = '\0';
    return len;
}

static void cap_clear(tx_capture_t *c)
{
    c->len = 0;
    c->buf[0] = '\0';
}

static int g_pass = 0;

static void send_and_expect(t3_scpi_chan_t *ch, tx_capture_t *cap,
                            const char *cmd, const char *expected)
{
    cap_clear(cap);
    t3_scpi_chan_feed(ch, (const uint8_t *)cmd, strlen(cmd));
    if (strcmp(cap->buf, expected) != 0) {
        fprintf(stderr, "FAIL: cmd=%s\n  got:      [%s]\n  expected: [%s]\n",
                cmd, cap->buf, expected);
        exit(1);
    }
    g_pass++;
}

static void init_mock_defaults(mock_state_t *m)
{
    memset(m, 0, sizeof(*m));
    m->snap.seq            = 42;
    m->snap.timestamp_ms   = 123456;
    m->snap.ina_valid      = 1;
    m->snap.temp_valid     = 1;
    m->snap.baro_valid     = 1;
    m->snap.ripple_valid   = 1;
    m->snap.vbus_uv        = 5012345;
    m->snap.ibus_ua        = 1250000;
    m->snap.power_uw       = 6265431;
    m->snap.ina_avg_count  = 4;
    m->snap.vbus_min_uv    = 4950000;
    m->snap.vbus_max_uv    = 5120000;
    m->snap.ibus_max_ua    = 2100000;
    m->snap.power_max_uw   = 10500000;
    m->snap.charge_uas     = 360000000ULL; /* 0.100000 Ah */
    m->snap.energy_uws     = 1800000000ULL;/* 0.500000 Wh */
    m->snap.active_time_ms = 65432;
    m->snap.dp_uv          = 601200;
    m->snap.dm_uv          = 598800;
    m->snap.temp_deci_c    = 314;
    m->snap.pressure_pa    = 101325;
    m->snap.altitude_dm    = 1456; /* 145.6 m */
    m->snap.ripple_vpp_uv  = 42500;
    m->snap.ripple_freq_hz = 1250;
    m->ble.connected       = true;
    m->ble.mtu             = 247;
    m->ble.notify_en       = true;
    m->self_test_rc        = 0;
    m->rot_cfg_deg         = -1;
    m->now_raw_ms          = 123456U;
    t3_time_init(&m->time_st, m->now_raw_ms);
    t3_vib_init(&m->vib);
    t3_mic_init(&m->mic);
    t3_att_init(&m->att);
    t3_att_cal_init(&m->acc_cal);
    t3_ripple_cal_init(&m->ripp_cal);
    t3_trim_cal_init(&m->trim_cal);
    m->oem_cal.v_gain     = 0.999085f;
    m->oem_cal.i_gain     = 0.996016f;
    m->oem_cal.v_offset_v = 0.009665f;
    m->oem_cal.i_zero_a   = 0.000500f;
    m->oem_cal_valid      = 1U;
    nor_sim_init(&m->nor_sim);
    t3_nvcal_init(&m->nvcal, &k_nor_sim_ops, &m->nor_sim);
    t3_fs_init(&m->fs, &k_mock_fs_ops, m);
    assert(t3_help_init(mock_help_diag_cb, NULL, NULL, m) == (int)T3_HELP_TOPIC_COUNT);
    t3_curr_db_init(&m->curr_db);
    m->ina_vbus_ct_us   = T3_INA_CT_DEF_US;
    m->ina_vshunt_ct_us = T3_INA_CT_DEF_US;
    m->samp_rate_hz     = T3_SAMP_RATE_DEF_HZ;
    t3_aud_cap_cfg_init(&m->aud_cfg);
    m->aud_state   = T3_AUD_STATE_IDLE;
    m->aud_armed   = 0U;
    m->aud_cccd_en = 1U;
    m->snap.heap_free_b = 91904U;
    m->i2c_drv[0]          = T3_I2C_DRV_HW0;
    m->i2c_khz[0]          = 100;
    m->i2c_drv[1]          = T3_I2C_DRV_HWP11;
    m->i2c_khz[1]          = 400;
    m->i2c_stats[1].tx_ok  = 1234;
    m->i2c_stats[1].ina_avg_us = 260;
    m->rot_active_deg      = 0;
    m->home_layout         = T3_HOME_DEFAULT;
    m->units               = T3_UNITS_DEFAULT;
    m->theme               = T3_THEME_DEFAULT;
    g_t3_dbg_level         = 0U;
}

typedef struct {
    int fail_at;
    int calls;
    int delays;
} mock_init_seq_t;

static int mock_init_write(void *ctx, uint8_t reg, uint8_t val)
{
    (void)reg; (void)val;
    mock_init_seq_t *s = (mock_init_seq_t *)ctx;
    int idx = s->calls++;
    return (idx == s->fail_at) ? -1 : 0;
}

static void mock_init_delay(uint8_t ms)
{
    (void)ms;
}

/* Independent full-frame 240x240 reference rasterizers for P0 t3_gfx_strip verification */
static void ref_px(uint16_t *fb, int x, int y, uint16_t col)
{
    if (x >= 0 && x < 240 && y >= 0 && y < 240) {
        fb[y * 240 + x] = col;
    }
}

static void ref_fb_circle(uint16_t *fb, int cx, int cy, int r,
                          uint16_t col, uint8_t dashed, uint8_t filled)
{
    if (r < 0) return;
    if (r == 0) { ref_px(fb, cx, cy, col); return; }
    int x = r, y = 0, d = 1 - r;
    uint32_t step = 0U;
    while (x >= y) {
        if (filled) {
            for (int px = cx - x; px <= cx + x; px++) {
                ref_px(fb, px, cy + y, col);
                ref_px(fb, px, cy - y, col);
            }
            for (int px = cx - y; px <= cx + y; px++) {
                ref_px(fb, px, cy + x, col);
                ref_px(fb, px, cy - x, col);
            }
        } else if (!dashed || (((step >> 2) & 1U) == 0U)) {
            ref_px(fb, cx + x, cy + y, col); ref_px(fb, cx - x, cy + y, col);
            ref_px(fb, cx + x, cy - y, col); ref_px(fb, cx - x, cy - y, col);
            ref_px(fb, cx + y, cy + x, col); ref_px(fb, cx - y, cy + x, col);
            ref_px(fb, cx + y, cy - x, col); ref_px(fb, cx - y, cy - x, col);
        }
        y++;
        if (d < 0) d += 2 * y + 1;
        else { x--; d += 2 * (y - x) + 1; }
        step++;
    }
}

static void ref_fb_line(uint16_t *fb, int x0, int y0, int x1, int y1,
                        uint16_t col, uint8_t dashed)
{
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    uint32_t step = 0U;
    for (;;) {
        if (!dashed || ((step & 7U) < 4U)) ref_px(fb, x0, y0, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
        step++;
    }
}

static void ref_fb_poly_fill(uint16_t *fb, const int16_t *vx, const int16_t *vy,
                             int n, uint16_t col)
{
    int xs[16];
    for (int y = 0; y < 240; y++) {
        int nx = 0;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            int ax = vx[i], ay = vy[i], bx = vx[j], by = vy[j];
            if (ay == by) continue;
            if (ay > by) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
            if (y >= ay && y < by) {
                double xf = (double)ax + ((double)(y - ay) * (double)(bx - ax)) / (double)(by - ay);
                xs[nx++] = (int)floor(xf + 0.5);
            }
        }
        for (int i = 1; i < nx; i++) {
            int k = xs[i], p = i - 1;
            while (p >= 0 && xs[p] > k) { xs[p + 1] = xs[p]; p--; }
            xs[p + 1] = k;
        }
        for (int k = 0; k + 1 < nx; k += 2) {
            for (int x = xs[k]; x <= xs[k + 1]; x++) ref_px(fb, x, y, col);
        }
    }
}

/* G4: Wire t3_handoff_wait() test callbacks directly to real t3_handoff_slot_t helpers */
typedef struct {
    t3_handoff_slot_t *slot;
    uint16_t           ticks;
    int16_t            pickup_at; /* tick when sampler picks up (-1 = never) */
    int16_t            finish_at; /* tick when sampler completes (-1 = never) */
    int                finish_hw_ok;
    int                last_complete_act;
} mock_ho_t;

static int mock_ho_done(void *ctx)
{
    mock_ho_t *m = (mock_ho_t *)ctx;
    return t3_handoff_slot_is_done(m->slot);
}

static int mock_ho_cancel(void *ctx)
{
    mock_ho_t *m = (mock_ho_t *)ctx;
    return t3_handoff_slot_cancel_if_pending(m->slot);
}

/* F5: stub ops returning -240 to enforce strict -200 vs pass-through SCPI contracts. */
static int f5_void_m240(void *ctx) { (void)ctx; return -240; }
static int f5_str_m240(void *ctx, char *b, size_t c) { (void)ctx; (void)b; (void)c; return -240; }
static int f5_u8_m240(void *ctx, uint8_t v) { (void)ctx; (void)v; return -240; }

static int mock_ho_busy(void *ctx)
{
    mock_ho_t *m = (mock_ho_t *)ctx;
    return m->slot->busy ? 1 : 0;
}

static void mock_ho_delay(void *ctx)
{
    mock_ho_t *m = (mock_ho_t *)ctx;
    m->ticks++;
    if (m->pickup_at >= 0 && (int)m->ticks == (int)m->pickup_at) {
        (void)t3_handoff_slot_pickup(m->slot, NULL, NULL);
    }
    if (m->finish_at >= 0 && (int)m->ticks == (int)m->finish_at && m->slot->busy) {
        m->last_complete_act = t3_handoff_slot_complete(m->slot, m->finish_hw_ok);
    }
}

/* --- v0.6.0 Phase 5 OTA 2 MiB 1->0 NOR Simulator & Test Helpers --- */
static uint8_t s_nor2m[0x200000U];
typedef struct {
    uint8_t *mem;
    t3_fs_engine_t fs;
    t3_ota_t ota;
    uint8_t  diag_unlocked;
    uint8_t  ota_armed;
    uint32_t wdt_pets;
    uint32_t reboots;
    uint32_t paints;
    uint32_t prog_calls;
    uint32_t erase_calls;
    uint32_t in_fs_spinlock;
    int32_t  last_locked_cid;
    uint32_t syst_reboots;
    uint32_t crash_clears;
    uint8_t  crash_cleared;
} ota_sim_t;
static ota_sim_t s_osim;

static uint32_t ota_test_crc32(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFU;
    for (uint32_t i = 0U; i < n; i++) {
        c ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            c = (c >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(c & 1U)));
        }
    }
    return c ^ 0xFFFFFFFFU;
}
static uint16_t ota_test_crc16(const uint8_t *p, uint32_t n) {
    uint16_t c = 0U;
    for (uint32_t i = 0U; i < n; i++) {
        c ^= (uint16_t)((uint16_t)p[i] << 8);
        for (int b = 0; b < 8; b++) {
            c = (c & 0x8000U) ? (uint16_t)(((c << 1) ^ 0x1021U) & 0xFFFFU)
                              : (uint16_t)((c << 1) & 0xFFFFU);
        }
    }
    return c;
}
static void ota_test_lfsr32(uint8_t *dst, const uint8_t *src, uint32_t rel) {
    uint16_t s = (uint16_t)((0x8D07U ^ (rel >> 2)) & 0xFFFFU);
    for (uint32_t i = 0U; i < 32U; i++) {
        dst[i] = (uint8_t)(src[i] ^ (uint8_t)(s & 0xFFU));
        s = (s & 0x8000U) ? (uint16_t)(((s << 1) ^ 0x1021U) & 0xFFFFU)
                          : (uint16_t)((s << 1) & 0xFFFFU);
    }
}
static void ota_test_wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void ota_test_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void ota_sim_fs_lock(void *ctx)   { ((ota_sim_t *)ctx)->in_fs_spinlock++; }
static void ota_sim_fs_unlock(void *ctx) { ota_sim_t *s = (ota_sim_t *)ctx; assert(s->in_fs_spinlock > 0U); s->in_fs_spinlock--; }
static int ota_sim_fs_read(void *ctx, uint32_t rel, uint8_t *b, uint32_t len) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    assert(s->in_fs_spinlock == 0U && rel + len <= T3_FS_SIZE_BYTES);
    memcpy(b, s->mem + T3_FS_BASE_ADDR + rel, len);
    return 0;
}
static int ota_sim_fs_prog(void *ctx, uint32_t rel, const uint8_t *b, uint32_t len) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    assert(s->in_fs_spinlock == 0U && rel + len <= T3_FS_SIZE_BYTES);
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t cur = s->mem[T3_FS_BASE_ADDR + rel + i];
        assert((cur & b[i]) == b[i]);
        s->mem[T3_FS_BASE_ADDR + rel + i] = (uint8_t)(cur & b[i]);
    }
    return 0;
}
static int ota_sim_fs_erase(void *ctx, uint32_t rel) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    assert(s->in_fs_spinlock == 0U && (rel & 0xFFFU) == 0U && rel + 4096U <= T3_FS_SIZE_BYTES);
    memset(s->mem + T3_FS_BASE_ADDR + rel, 0xFF, 4096U);
    return 0;
}
/* Flash that breaks at write or erase number s_cut_at (1 = the next one): a torn write, then either
 * errors for good (power loss) or one error only. */
static uint32_t s_cut_at, s_cut_ops;
static uint8_t  s_cut_once;
static int cut_now(void) {
    if (s_cut_at == 0U) return 0;
    s_cut_ops++;
    return s_cut_once ? (s_cut_ops == s_cut_at) : (s_cut_ops >= s_cut_at);
}
static int cut_fs_prog(void *ctx, uint32_t rel, const uint8_t *b, uint32_t len) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    int cut = cut_now();
    if (cut) len = (s_cut_ops == s_cut_at) ? len / 2U : 0U;
    for (uint32_t i = 0U; i < len; i++) s->mem[T3_FS_BASE_ADDR + rel + i] &= b[i];
    return cut ? -1 : 0;
}
static int cut_fs_erase(void *ctx, uint32_t rel) {
    return cut_now() ? -1 : ota_sim_fs_erase(ctx, rel);
}
static int ota_sim_raw_read(void *ctx, uint32_t abs_a, uint8_t *b, uint32_t len) {
    (void)ctx;
    assert(abs_a + len <= 0x200000U);
    memcpy(b, s_osim.mem + abs_a, len);
    return 0;
}
static int ota_sim_res_erase(void *ctx, uint32_t abs_a) {
    (void)ctx;
    assert(abs_a >= T3_OTA_RES_BACKUP_BASE && abs_a < T3_OTA_RES_BACKUP_END && (abs_a & 0xFFFU) == 0U);
    memset(s_osim.mem + abs_a, 0xFF, 4096U);
    return 0;
}
static int ota_sim_res_prog(void *ctx, uint32_t abs_a, const uint8_t *b, uint32_t len) {
    (void)ctx;
    assert(abs_a >= T3_OTA_RES_BACKUP_BASE && abs_a + len <= T3_OTA_RES_BACKUP_END);
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t cur = s_osim.mem[abs_a + i];
        assert((cur & b[i]) == b[i]);
        s_osim.mem[abs_a + i] = (uint8_t)(cur & b[i]);
    }
    return 0;
}
static int ota_sim_ram_erase(void *ctx, uint32_t abs_a) {
    (void)ctx;
    assert(abs_a >= T3_OTA_SLOT_BASE && abs_a < T3_OTA_SLOT_END && (abs_a & 0xFFFU) == 0U);
    memset(s_osim.mem + abs_a, 0xFF, 4096U);
    s_osim.erase_calls++;
    return 0;
}
static int ota_sim_ram_prog(void *ctx, uint32_t abs_a, const uint8_t *b, uint32_t len) {
    (void)ctx;
    assert(abs_a >= T3_OTA_SLOT_BASE && abs_a + len <= T3_OTA_SLOT_END);
    for (uint32_t i = 0U; i < len; i++) {
        uint8_t cur = s_osim.mem[abs_a + i];
        assert((cur & b[i]) == b[i]);
        s_osim.mem[abs_a + i] = (uint8_t)(cur & b[i]);
    }
    s_osim.prog_calls++;
    return 0;
}
static void ota_sim_ram_wdt(void *ctx) { (void)ctx; s_osim.wdt_pets++; }
static void ota_sim_ram_reboot(void *ctx) { (void)ctx; s_osim.reboots++; }
static int ota_sim_enter_commit(void *ctx, const t3_ota_commit_plan_t *plan) {
    (void)ctx;
    t3_ota_ram_nor_t nor = {
        .read_raw = ota_sim_raw_read,
        .erase_4k = ota_sim_ram_erase,
        .prog_page = ota_sim_ram_prog,
        .wdt_pet = ota_sim_ram_wdt,
        .reboot = ota_sim_ram_reboot,
    };
    return t3_ota_commit_core((t3_ota_commit_plan_t *)(uintptr_t)plan, &nor);
}
static void ota_sim_stop_periph(void *ctx) { (void)ctx; }
static void ota_sim_paint_comm(void *ctx) { (void)ctx; s_osim.paints++; }
static int ota_sim_storage_is_protected(void)
{
    return t3_fs_delete(&s_osim.fs, "/ota/stage.bin") == -221 &&
           t3_fs_delete(&s_osim.fs, "ota//stage.bin") == -221 &&
           t3_fs_format(&s_osim.fs) == -221;
}
static uint32_t s_ota_pauses, s_ota_cancel_in; /* cancel a verify at the n-th pause */
static void ota_sim_delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx; (void)ms;
    s_ota_pauses++;
    assert(ota_sim_storage_is_protected()); /* what SCPI could try while a verify or install runs */
    if (s_ota_cancel_in && --s_ota_cancel_in == 0U) s_osim.ota.cancel = 1U;
}
static int ota_scpi_begin(void *ctx, uint32_t tl, uint32_t crc, uint8_t cl) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    if (!s->diag_unlocked && !s->ota_armed) return -221;
    return t3_ota_begin(&s->ota, tl, crc, cl);
}
static int ota_scpi_data(void *ctx, uint32_t off, const char *b64, size_t bl) {
    int mm = 0;
    return t3_ota_data(&((ota_sim_t *)ctx)->ota, off, b64, bl, &mm);
}
static int ota_scpi_pos(void *ctx, char *buf, size_t cap) {
    return t3_ota_pos(&((ota_sim_t *)ctx)->ota, buf, cap);
}
static int ota_scpi_verify(void *ctx, char *buf, size_t cap) {
    t3_ota_verify_info_t info; char det[64];
    if (t3_ota_verify(&((ota_sim_t *)ctx)->ota, &info, det, sizeof(det)) == 0) {
        snprintf(buf, cap, "1,%lu,0x%08lX,0x%04X,%lu,\"%s\"",
                 (unsigned long)info.app_len, (unsigned long)info.app_crc32,
                 (unsigned)info.app_dcrc1, (unsigned long)info.extent_cnt, det);
    } else {
        snprintf(buf, cap, "0,0,0x00000000,0x0000,0,\"%s\"", det);
    }
    return 0;
}
static int ota_scpi_commit(void *ctx) { return t3_ota_commit(&((ota_sim_t *)ctx)->ota); }
static int ota_scpi_abort(void *ctx) {
    ota_sim_t *s = (ota_sim_t *)ctx; s->ota_armed = 0U;
    return t3_ota_abort(&s->ota);
}
static int ota_scpi_status(void *ctx, char *buf, size_t cap) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    return t3_ota_status(&s->ota, (s->diag_unlocked || s->ota_armed) ? 1U : 0U, buf, cap);
}
static int ota_scpi_diag_set(void *ctx, uint8_t u, uint8_t src) {
    (void)src; ((ota_sim_t *)ctx)->diag_unlocked = u ? 1U : 0U; return 0;
}
static int ota_scpi_diag_get(void *ctx, uint8_t *u) {
    *u = ((ota_sim_t *)ctx)->diag_unlocked; return 0;
}
static void ota_scpi_diag_log_locked(void *ctx, int32_t cid) {
    ((ota_sim_t *)ctx)->last_locked_cid = cid;
}
static int ota_scpi_syst_reboot(void *ctx) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    if (!s->diag_unlocked && !s->ota_armed) return -221;
    s->syst_reboots++;
    return 0;
}
static int ota_scpi_diag_ota_last(void *ctx, char *buf, size_t cap) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    snprintf(buf, cap, "MAGIC=0x4F54,STAGE=5,RC=0,DETAIL=0x01856015,BOOTS=%lu",
             (unsigned long)s->reboots);
    return 0;
}
static int ota_scpi_diag_crash_status(void *ctx, char *buf, size_t cap) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    if (s->crash_cleared) {
        snprintf(buf, cap, "VALID=0,BOOTS=1,STAGE=0x00000000,FLAGS=0x0000,EXCPT_LEN=0,LOG_LEN=0,\"none\"");
    } else {
        snprintf(buf, cap, "VALID=1,BOOTS=2,STAGE=0x00000000,FLAGS=0x0000,EXCPT_LEN=9,LOG_LEN=12,\"WDT reset\"");
    }
    return 0;
}
static int ota_scpi_diag_crash_clear(void *ctx) {
    ota_sim_t *s = (ota_sim_t *)ctx;
    s->crash_cleared = 1U;
    s->crash_clears++;
    return 0;
}
static void ota_test_b64_enc(const uint8_t *in, size_t n, char *out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0U;
    for (size_t i = 0U; i < n; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16) |
                     ((i + 1U < n) ? ((uint32_t)in[i + 1U] << 8) : 0U) |
                     ((i + 2U < n) ? (uint32_t)in[i + 2U] : 0U);
        out[j++] = T[(v >> 18) & 63U];
        out[j++] = T[(v >> 12) & 63U];
        out[j++] = (i + 1U < n) ? T[(v >> 6) & 63U] : '=';
        out[j++] = (i + 2U < n) ? T[v & 63U] : '=';
    }
    out[j] = '\0';
}
static size_t ota_test_lzma1_encode(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap) {
    assert(out_cap >= 13U + in_len * 2U + 16U);
    out[0] = 0x5DU;
    ota_test_wr32(&out[1], 32768U);
    ota_test_wr32(&out[5], (uint32_t)in_len);
    ota_test_wr32(&out[9], 0U);
    size_t op = 13U;
    uint16_t probs[1846U + (768U << 3)];
    for (size_t i = 0U; i < sizeof(probs) / sizeof(probs[0]); i++) probs[i] = 1024U;
    uint64_t low = 0ULL;
    uint32_t range = 0xFFFFFFFFU;
    uint32_t cache_size = 1U;
    uint8_t  cache = 0U;
    #define RC_SHIFT() do { \
        if ((uint32_t)low < 0xFF000000U || (low >> 32) != 0ULL) { \
            uint8_t temp = cache; \
            do { \
                out[op++] = (uint8_t)(temp + (uint8_t)(low >> 32)); \
                temp = 0xFFU; \
            } while (--cache_size != 0U); \
            cache = (uint8_t)((uint32_t)low >> 24); \
        } \
        cache_size++; \
        low = (uint64_t)((uint32_t)low << 8); \
    } while (0)
    #define RC_BIT(pidx, bit) do { \
        uint32_t pr = probs[(pidx)]; \
        uint32_t bnd = (range >> 11) * pr; \
        if ((bit) == 0U) { \
            range = bnd; \
            probs[(pidx)] = (uint16_t)(pr + ((2048U - pr) >> 5)); \
        } else { \
            low += bnd; \
            range -= bnd; \
            probs[(pidx)] = (uint16_t)(pr - (pr >> 5)); \
        } \
        if (range < (1U << 24)) { range <<= 8; RC_SHIFT(); } \
    } while (0)
    uint8_t prev = 0U;
    for (size_t pos = 0U; pos < in_len; pos++) {
        uint32_t ps = (uint32_t)pos & 3U;
        RC_BIT(ps, 0U);
        uint32_t base = 1846U + 768U * ((uint32_t)prev >> 5);
        uint32_t sym = (uint32_t)in[pos] | 0x100U;
        uint32_t m = 1U;
        for (int b = 7; b >= 0; b--) {
            uint32_t bit = (sym >> b) & 1U;
            RC_BIT(base + m, bit);
            m = (m << 1) | bit;
        }
        prev = in[pos];
    }
    for (int i = 0; i < 5; i++) RC_SHIFT();
    #undef RC_BIT
    #undef RC_SHIFT
    return op;
}
static void ota_test_build_slot(uint8_t *slot_out, uint32_t *out_slot_len,
                                const uint8_t *app, uint32_t app_len,
                                const uint8_t *res, uint32_t res_len,
                                uint32_t vm_size) {
    uint32_t used = 0x100U + app_len + res_len;
    uint32_t padded = (used + 4095U) & ~4095U;
    uint8_t *plain = (uint8_t *)malloc(padded);
    assert(plain != NULL);
    memset(plain, 0xFF, padded);
    memset(plain, 0xFF, 0x100U);
    ota_test_wr32(&plain[4], 0U);
    ota_test_wr32(&plain[8], 0x100U + app_len);
    memcpy(&plain[16], "app_area_head\0\0\0", 16);
    uint16_t dcrc1 = ota_test_crc16(app, app_len);
    ota_test_wr16(&plain[32 + 2], dcrc1);
    ota_test_wr32(&plain[32 + 4], 0x100U);
    ota_test_wr32(&plain[32 + 8], app_len);
    memcpy(&plain[32 + 16], "app.bin\0\0\0\0\0\0\0\0\0", 16);
    ota_test_wr16(&plain[32 + 0], ota_test_crc16(&plain[34], 30U));
    ota_test_wr32(&plain[64 + 4], 0x00138000U);
    ota_test_wr32(&plain[64 + 8], vm_size);
    memcpy(&plain[64 + 16], "VM\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
    ota_test_wr16(&plain[64 + 0], ota_test_crc16(&plain[66], 30U));
    memcpy(&plain[0x100U], app, app_len);
    if (res_len > 0U) memcpy(&plain[0x100U + app_len], res, res_len);
    uint16_t dcrc0 = ota_test_crc16(&plain[0x20U], (0x100U + app_len) - 0x20U);
    ota_test_wr16(&plain[2], dcrc0);
    ota_test_wr16(&plain[0], ota_test_crc16(&plain[2], 30U));
    for (uint32_t rel = 0U; rel < padded; rel += 32U) {
        ota_test_lfsr32(&slot_out[rel], &plain[rel], rel);
    }
    *out_slot_len = padded;
    free(plain);
}

static t3_ble_acl_t s_test_acl;
static int test_acl_peer_q(void *c, char *b, size_t n) { (void)c; return t3_ble_acl_get_peer(&s_test_acl, b, n); }
static int test_acl_q(void *c, char *b, size_t n)      { (void)c; return t3_ble_acl_get_status(&s_test_acl, b, n); }
static int test_acl_add(void *c, const char *a)        { (void)c; return t3_ble_acl_add(&s_test_acl, a); }
static int test_acl_set(void *c, uint8_t e)            { (void)c; return t3_ble_acl_set_state(&s_test_acl, e); }
static int test_acl_clr(void *c)                       { (void)c; return t3_ble_acl_clear(&s_test_acl); }
static void acl_scpi_diag_log_locked(void *ctx, int32_t cid) { (void)ctx; assert(cid == 27); }

typedef struct { int bmp_id_ok, bmp_ack, ens_ack; } mock_board_bus_t;
static int mock_bmp_id_ok(void *ctx) { return ((mock_board_bus_t *)ctx)->bmp_id_ok; }
static int mock_bmp_ack(void *ctx)   { return ((mock_board_bus_t *)ctx)->bmp_ack; }
static int mock_ens_ack(void *ctx)   { return ((mock_board_bus_t *)ctx)->ens_ack; }
static uint8_t mock_identify(mock_board_bus_t *bus)
{
    return t3_board_identify(bus, mock_bmp_id_ok, mock_bmp_ack, mock_ens_ack);
}

static int g4_mock_trace_stat(void *ctx, uint32_t *cnt, uint32_t *cap,
                              uint16_t *rate, uint32_t *span)
{
    const graph_cascade_t *cas = (const graph_cascade_t *)ctx;
    if (!cas) return -1;
    if (cnt)  *cnt  = cas->u32T1Count;
    if (cap)  *cap  = cas->sCfg.u32T1Cap;
    if (rate) *rate = cas->u16ActiveRate_hz;
    if (span) *span = cas->u16ActiveRate_hz ? ((cas->u32T1Count * 1000U) / cas->u16ActiveRate_hz) : 0U;
    return 0;
}

static int g4_mock_trace_read(void *ctx, uint32_t idx, int32_t *v_mv, int32_t *i_ma)
{
    const graph_cascade_t *cas = (const graph_cascade_t *)ctx;
    int32_t vals[graphCASCADE_MAX_CH];
    uint8_t mask = 0U;
    if (!cas || !bGraphCascadeReadRaw(cas, idx, vals, &mask)) return -1;
    if (v_mv) *v_mv = vals[0];
    if (i_ma) *i_ma = vals[1];
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--verify-t3o1") == 0) {
        FILE *f1 = fopen(argv[2], "rb");
        FILE *f2 = fopen(argv[3], "rb");
        assert(f1 && f2);
        fseek(f1, 0, SEEK_END); long sz1 = ftell(f1); fseek(f1, 0, SEEK_SET);
        fseek(f2, 0, SEEK_END); long sz2 = ftell(f2); fseek(f2, 0, SEEK_SET);
        assert(sz1 > 64 && sz2 > 0);
        uint8_t *t3o1 = (uint8_t *)malloc((size_t)sz1);
        uint8_t *app = (uint8_t *)malloc((size_t)sz2);
        assert(t3o1 && app);
        assert(fread(t3o1, 1, (size_t)sz1, f1) == (size_t)sz1);
        assert(fread(app, 1, (size_t)sz2, f2) == (size_t)sz2);
        fclose(f1); fclose(f2);

        memset(&s_osim, 0, sizeof(s_osim));
        s_osim.mem = s_nor2m;
        memset(s_osim.mem, 0xFF, 0x200000U);
        static const t3_fs_ops_t k_fs_ops = {
            .read = ota_sim_fs_read, .prog = ota_sim_fs_prog, .erase_4k = ota_sim_fs_erase,
        };
        static const t3_ota_ops_t k_ota_ops = {
            .raw_read = ota_sim_raw_read,
            .res_backup_erase_4k = ota_sim_res_erase,
            .res_backup_prog = ota_sim_res_prog,
            .enter_ram_commit = ota_sim_enter_commit,
            .stop_peripherals = ota_sim_stop_periph,
            .paint_committing = ota_sim_paint_comm,
            .delay_ms = ota_sim_delay_ms,
        };
        t3_fs_init(&s_osim.fs, &k_fs_ops, &s_osim);
        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
        t3_ota_init(&s_osim.ota, &s_osim.fs, &k_ota_ops, &s_osim);

        const uint32_t old_len = 49152U, res_len = 54048U;
        uint8_t *old_app = (uint8_t *)malloc(old_len);
        uint8_t *oem_res = (uint8_t *)malloc(res_len);
        assert(old_app && oem_res);
        for (uint32_t i = 0U; i < old_len; i++) old_app[i] = (uint8_t)(i ^ 0x5AU);
        for (uint32_t i = 0U; i < res_len; i++) oem_res[i] = (uint8_t)((i * 11U + 3U) & 0xFFU);
        oem_res[res_len - 1U] = 0x33U;
        uint32_t old_slot_len = 0U;
        ota_test_build_slot(s_osim.mem + T3_OTA_SLOT_BASE, &old_slot_len,
                            old_app, old_len, oem_res, res_len, 0x000BA000U);

        uint32_t fcrc = ota_test_crc32(t3o1, (uint32_t)sz1);
        assert(t3_ota_begin(&s_osim.ota, (uint32_t)sz1, fcrc, 0U) == 0);
        char b64[256];
        for (uint32_t off = 0U; off < (uint32_t)sz1; ) {
            uint32_t ch = ((uint32_t)sz1 - off > T3_OTA_MAX_CHUNK_B) ? T3_OTA_MAX_CHUNK_B : ((uint32_t)sz1 - off);
            ota_test_b64_enc(t3o1 + off, ch, b64);
            int mm = 0;
            assert(t3_ota_data(&s_osim.ota, off, b64, strlen(b64), &mm) == 0 && mm == 0);
            off += ch;
        }
        t3_ota_verify_info_t info; char det[64];
        assert(t3_ota_verify(&s_osim.ota, &info, det, sizeof(det)) == 0);
        assert(info.app_len == (uint32_t)sz2);
        assert(t3_ota_commit(&s_osim.ota) == 0);

        uint32_t ref_len = 0U;
        uint8_t *ref_slot = (uint8_t *)malloc(T3_OTA_SLOT_MAX_SIZE);
        assert(ref_slot != NULL);
        memset(ref_slot, 0xFF, T3_OTA_SLOT_MAX_SIZE);
        ota_test_build_slot(ref_slot, &ref_len, app, (uint32_t)sz2, oem_res, res_len, T3_OTA_VM_SIZE);
        assert(memcmp(s_osim.mem + T3_OTA_SLOT_BASE, ref_slot, T3_OTA_SLOT_MAX_SIZE) == 0);
        free(ref_slot); free(old_app); free(oem_res); free(t3o1); free(app);
        printf("[test_scpi] --verify-t3o1 PASS (%ld B -> %ld B)\n", sz1, sz2);
        return 0;
    }
    mock_state_t mock;
    init_mock_defaults(&mock);

    t3_scpi_config_t cfg = {
        .serial     = "000001",
        .fw_version = "0.1.0-scpi",
        .num_chans  = 2,
        .meas_ops   = &s_mock_ops,
        .meas_ctx   = &mock,
    };
    assert(t3_scpi_global_init(&cfg) == 0);

    tx_capture_t cap;
    t3_scpi_chan_t ch;
    t3_scpi_chan_init(&ch, 0, cap_write, &cap);

    /* 1. IEEE 488.2 mandatory commands */
    send_and_expect(&ch, &cap, "*ESE?\n", "0\n"); /* IEEE 488.2 power-on ESE = 0 (R1-18) */
    send_and_expect(&ch, &cap, "*IDN?\n", "ATORCH,T3,000001,0.1.0-scpi\n");
    send_and_expect(&ch, &cap, "*OPC?\n", "1\n");
    send_and_expect(&ch, &cap, "*TST?\n", "0\n");
    mock.self_test_rc = 1;
    send_and_expect(&ch, &cap, "*TST?\n", "1\n");
    mock.self_test_rc = 0;

    send_and_expect(&ch, &cap, "*ESE 32\n", "");
    send_and_expect(&ch, &cap, "*ESE?\n", "32\n");
    send_and_expect(&ch, &cap, "*SRE 16\n", "");
    send_and_expect(&ch, &cap, "*SRE?\n", "16\n");
    send_and_expect(&ch, &cap, "*OPC\n", "");
    send_and_expect(&ch, &cap, "*ESR?\n", "1\n");
    send_and_expect(&ch, &cap, "*ESR?\n", "0\n");
    send_and_expect(&ch, &cap, "*WAI\n", "");
    send_and_expect(&ch, &cap, "*STB?\n", "0\n");
    send_and_expect(&ch, &cap, "*RST\n", "");
    assert(mock.reset_def_calls == 1);

    /* 2. SYSTem commands */
    send_and_expect(&ch, &cap, "SYST:VERS?\n", "1999.0\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
    send_and_expect(&ch, &cap, "SYST:ERR:COUN?\n", "0\n");
    send_and_expect(&ch, &cap, "SYST:UPT?\n", "123.456\n");
    send_and_expect(&ch, &cap, "SYST:COMM:BLE:STAT?\n", "CONNECTED,MTU=247,NOTIFY=1\n");
    mock.ble.connected = false;
    send_and_expect(&ch, &cap, "SYSTem:COMMunicate:BLE:STATe?\n", "DISCONNECTED\n");
    mock.ble.connected = true;

    /* 3. MEASure commands (short, long, optional :DC) */
    send_and_expect(&ch, &cap, "MEAS:VOLT?\n", "5.012345\n");
    send_and_expect(&ch, &cap, "MEASure:VOLTage:DC?\n", "5.012345\n");
    send_and_expect(&ch, &cap, "MEAS:CURR?\n", "1.250000\n");
    send_and_expect(&ch, &cap, "MEASure:CURRent:DC?\n", "1.250000\n");
    send_and_expect(&ch, &cap, "MEAS:POW?\n", "6.265431\n");
    send_and_expect(&ch, &cap, "MEAS:RES?\n", "4.0099\n");
    send_and_expect(&ch, &cap, "MEAS:VOLT:MIN?\n", "4.950000\n");
    send_and_expect(&ch, &cap, "MEAS:VOLT:MAX?\n", "5.120000\n");
    send_and_expect(&ch, &cap, "MEAS:CURR:MAX?\n", "2.100000\n");
    send_and_expect(&ch, &cap, "MEAS:POW:MAX?\n", "10.500000\n");
    send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.042500\n");
    send_and_expect(&ch, &cap, "MEAS:FREQ:RIPP?\n", "1250.0\n");
    assert(mock.ripple_calls == 2);
    send_and_expect(&ch, &cap, "MEAS:VOLT:DPL?\n", "0.6012\n");
    send_and_expect(&ch, &cap, "MEAS:VOLT:DMIN?\n", "0.5988\n");
    send_and_expect(&ch, &cap, "MEAS:TEMP?\n", "31.4\n");
    send_and_expect(&ch, &cap, "MEAS:PRES?\n", "1013.25\n");

    /* Signed negative current */
    mock.snap.ibus_ua = -500000;
    send_and_expect(&ch, &cap, "MEAS:CURR?\n", "-0.500000\n");
    send_and_expect(&ch, &cap, "MEAS:RES?\n", "10.0247\n");
    mock.snap.ibus_ua = 1250000;

    /* 4. FETCh? CSV */
    send_and_expect(&ch, &cap, "FETCh?\n",
                    "5.012345,1.250000,6.265431,0.100000,0.500000,0.6012,0.5988,31.4\n");

    /* 5. SENSe commands */
    send_and_expect(&ch, &cap, "SENS:CHAR?\n", "0.100000\n");
    send_and_expect(&ch, &cap, "SENS:ENER?\n", "0.500000\n");
    send_and_expect(&ch, &cap, "SENS:TIME?\n", "65.432\n");
    send_and_expect(&ch, &cap, "SENS:AVER:COUN?\n", "4\n");
    send_and_expect(&ch, &cap, "SENS:AVER:COUN 16\n", "");
    send_and_expect(&ch, &cap, "SENS:AVER:COUN?\n", "16\n");
    send_and_expect(&ch, &cap, "SENS:AVER:COUN DEF\n", "");
    send_and_expect(&ch, &cap, "SENS:AVER:COUN?\n", "4\n");
    send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
    assert(mock.reset_acc_calls == 1);
    send_and_expect(&ch, &cap, "SENS:CHAR?\n", "0.000000\n");
    send_and_expect(&ch, &cap, "SENS:CURR:ZERO\n", "");
    assert(mock.zero_curr_calls == 1);

    /* 6. Error conditions */
    /* MEAS:RES? with I == 0 -> empty line + -200 */
    send_and_expect(&ch, &cap, "MEAS:RES?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");

    /* MEAS:PRES? with missing barometer -> empty line + -241 */
    mock.snap.baro_valid = 0;
    send_and_expect(&ch, &cap, "MEAS:PRES?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");
    mock.snap.baro_valid = 1;

    /* Invalid AVG count -> -222 */
    send_and_expect(&ch, &cap, "SENS:AVER:COUN 7\n", "");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");

    /* Undefined header -> empty line + -113 */
    send_and_expect(&ch, &cap, "FOO:BAR?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR:COUN?\n", "1\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-113,\"Undefined header\"\n");

    /* Control char -> -102 */
    {
        const uint8_t bad[] = { 'M', 'E', 0x01, 'S', '\n' };
        cap_clear(&cap);
        t3_scpi_chan_feed(&ch, bad, sizeof(bad));
        assert(cap.len == 0);
        g_pass++;
    }
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-102,\"Syntax error\"\n");

    /* Line overflow (> scpiLINE_MAX=256) -> -363 + clean recovery */
    {
        uint8_t big[300];
        memset(big, 'A', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\n';
        cap_clear(&cap);
        t3_scpi_chan_feed(&ch, big, sizeof(big));
        assert(cap.len == 0);
        g_pass++;
    }
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
    send_and_expect(&ch, &cap, "*IDN?\n", "ATORCH,T3,000001,0.1.0-scpi\n");

    /* *CLS clears error queue */
    send_and_expect(&ch, &cap, "NO:SUCH:CMD\n", "");
    send_and_expect(&ch, &cap, "SYST:ERR:COUN?\n", "1\n");
    send_and_expect(&ch, &cap, "*CLS\n", "");
    send_and_expect(&ch, &cap, "SYST:ERR:COUN?\n", "0\n");

    /* 7. Compound command & fragmented BLE chunking + CRLF */
    mock.snap.ibus_ua = 1250000;
    {
        const char *msg = "MEAS:VOLT?;:MEAS:CURR?\r\n";
        cap_clear(&cap);
        for (size_t i = 0; i < strlen(msg); i += 5) {
            size_t n = strlen(msg) - i;
            if (n > 5) n = 5;
            t3_scpi_chan_feed(&ch, (const uint8_t *)(msg + i), n);
        }
        if (strcmp(cap.buf, "5.012345\n1.250000\n") != 0) {
            fprintf(stderr, "FAIL: fragmented compound got [%s]\n", cap.buf);
            return 1;
        }
        g_pass++;
    }

    /* 8. SYST:HELP:HEAD? returns non-empty header list */
    cap_clear(&cap);
    t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:HELP:HEAD?\n", 16);
    assert(strstr(cap.buf, "MEASure:VOLTage[:DC]") != NULL);
    assert(strstr(cap.buf, "FETCh") != NULL);
    g_pass++;

    /* 9. Altitude, pressure zero, and display rotation (incl. AUX rejection, R1-06) */
    send_and_expect(&ch, &cap, "MEAS:ALT?\n", "145.6\n");
    send_and_expect(&ch, &cap, "SENS:PRES:ZERO\n", "");
    assert(mock.zero_alt_calls == 1);
    send_and_expect(&ch, &cap, "MEAS:ALT?\n", "0.0\n");
    mock.snap.baro_valid = 0;
    send_and_expect(&ch, &cap, "MEAS:ALT?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");
    mock.snap.baro_valid = 1;

    send_and_expect(&ch, &cap, "DISP:ROT?\n", "AUTO,0\n");
    send_and_expect(&ch, &cap, "DISP:ROT 90\n", "");
    send_and_expect(&ch, &cap, "DISP:ROT?\n", "90,90\n");
    send_and_expect(&ch, &cap, "DISP:ROT 270\n", "");
    send_and_expect(&ch, &cap, "DISP:ROT?\n", "270,270\n");
    send_and_expect(&ch, &cap, "DISP:ROT AUTO\n", "");
    send_and_expect(&ch, &cap, "DISP:ROT?\n", "AUTO,0\n");
    send_and_expect(&ch, &cap, "DISP:ROT AUX\n", "");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");

    /* 10. ina_valid == 0 -> -200 Execution error on INA-backed queries (R1-24) */
    mock.snap.ina_valid = 0;
    send_and_expect(&ch, &cap, "MEAS:VOLT?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    send_and_expect(&ch, &cap, "MEAS:CURR?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    send_and_expect(&ch, &cap, "MEAS:POW?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    send_and_expect(&ch, &cap, "MEAS:RES?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    send_and_expect(&ch, &cap, "FETC?\n", "\n");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    mock.snap.ina_valid = 1;

    /* 12. DIAG:* commands (R1-13, R1-20, R1-24; P2b runtime unlock) */
    send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
    send_and_expect(&ch, &cap, "DIAG:TOUCh:TAP 120,220\n", "");
    assert(mock.diag_tap_calls == 1 && mock.diag_last_x == 120 && mock.diag_last_y == 220);
    send_and_expect(&ch, &cap, "DIAG:TOUCh:SWIPe 10,120,220,120\n", "");
    assert(mock.diag_swipe_calls == 1);
    send_and_expect(&ch, &cap, "DIAG:KEY L\n", "");
    assert(mock.diag_key_calls == 1 && mock.diag_last_key == 1);
    send_and_expect(&ch, &cap, "DIAG:KEY R\n", "");
    assert(mock.diag_key_calls == 2 && mock.diag_last_key == 2);
    /* Security (R1-20): DIAG:KEY LR must be rejected so BLE cannot enter UBOOT */
    send_and_expect(&ch, &cap, "DIAG:KEY LR\n", "");
    assert(mock.diag_key_calls == 2);
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
    send_and_expect(&ch, &cap, "DIAG:UI:PAGE GRAPH_VI\n", "");
    send_and_expect(&ch, &cap, "DIAG:ROT 180\n", "");
    send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=GRAPH_VI,ROT=180,LOCK=0,HOME=1\n");
    /* Queue-full error propagation (R1-13) */
    mock.diag_fail_rc = -1;
    send_and_expect(&ch, &cap, "DIAG:TOUCh:TAP 10,10\n", "");
    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
    mock.diag_fail_rc = 0;
    send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");

    /* 13. SYST:DIAG:LOOP? (release + DIAG, resets on SENS:ACC:RES & *RST, R2-04) */
    mock.snap.max_loop_ms = 17;
    send_and_expect(&ch, &cap, "SYST:DIAG:LOOP?\n", "17\n");
    send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
    send_and_expect(&ch, &cap, "SYST:DIAG:LOOP?\n", "0\n");
    mock.snap.max_loop_ms = 23;
    send_and_expect(&ch, &cap, "SYSTem:DIAGnostic:LOOP?\n", "23\n");
    send_and_expect(&ch, &cap, "*RST\n", "");
    send_and_expect(&ch, &cap, "SYST:DIAG:LOOP?\n", "0\n");

    /* 14. Pure SPSC RX ring overflow, exact-LF overflow, connect-reset, wrap-around (R2-01) */
    {
        uint8_t rbuf[16];
        t3_rx_ring_t ring;
        assert(t3_rx_ring_init(&ring, rbuf, 15) == -1); /* non-pow2 rejected */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);

        /* Helper: drain ring into real SCPI channel */
        #define DRAIN_RING(R, CH) do {                                         \
            uint8_t _b = 0;                                                    \
            t3_rx_pop_t _ev;                                                   \
            while ((_ev = t3_rx_ring_pop((R), &_b)) != T3_RX_POP_EMPTY) {      \
                if (_ev == T3_RX_POP_RESET) {                                  \
                    t3_scpi_chan_reset_rx((CH));                               \
                } else if (_ev == T3_RX_POP_OVERFLOW) {                        \
                    t3_scpi_chan_reset_rx((CH));                               \
                    vScpiError(&(CH)->ctx, -363, NULL);                        \
                } else {                                                       \
                    t3_scpi_chan_feed((CH), &_b, 1);                           \
                }                                                              \
            }                                                                  \
        } while (0)

        /* 14a. Overflow mid-line with complete line before it:
         * "*OPC?\n" (6 B) + "MEAS:VOLTA" (10 B) fills 16 B ring; "GE?\n" overflows & is dropped.
         * Expect: *OPC? executes ("1\n"), truncated MEAS:VOLTA discarded + -363, next *IDN? runs!
         */
        cap_clear(&cap);
        const char *m1 = "*OPC?\nMEAS:VOLTAGE?\n";
        t3_rx_ring_push(&ring, (const uint8_t *)m1, strlen(m1));
        DRAIN_RING(&ring, &ch);
        assert(strcmp(cap.buf, "1\n") == 0);
        cap_clear(&cap);
        const char *m2 = "*IDN?\n";
        t3_rx_ring_push(&ring, (const uint8_t *)m2, strlen(m2));
        DRAIN_RING(&ring, &ch);
        assert(strcmp(cap.buf, "ATORCH,T3,000001,0.1.0-scpi\n") == 0);
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 14b. Overflow exactly at LF:
         * "*OPC?\nMEAS:VOLT?" = 16 B (full); next byte "\n" overflows at exact LF!
         * Drain first 6 bytes (*OPC?\n), then push "*OPC?\n" before tail reaches ovf_pos.
         */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        cap_clear(&cap);
        const char *m3 = "*OPC?\nMEAS:VOLT?";
        assert(t3_rx_ring_push(&ring, (const uint8_t *)m3, 16) == 16);
        assert(t3_rx_ring_push(&ring, (const uint8_t *)"\n", 1) == 0);
        for (int k = 0; k < 6; k++) {
            uint8_t b = 0;
            assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_BYTE);
            t3_scpi_chan_feed(&ch, &b, 1);
        }
        assert(strcmp(cap.buf, "1\n") == 0);
        /* Space freed; push next valid command before consumer reaches gap */
        assert(t3_rx_ring_push(&ring, (const uint8_t *)"*OPC?\n", 6) == 6);
        cap_clear(&cap);
        DRAIN_RING(&ring, &ch);
        assert(strcmp(cap.buf, "1\n") == 0); /* MEAS:VOLT? discarded, second *OPC? ran */
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 14c. Connect-reset during pending pre-connect data with post-connect command already pushed */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        cap_clear(&cap);
        t3_rx_ring_push(&ring, (const uint8_t *)"STALE", 5);
        t3_rx_ring_mark_reset(&ring);
        t3_rx_ring_push(&ring, (const uint8_t *)"*OPC?\n", 6);
        DRAIN_RING(&ring, &ch);
        assert(strcmp(cap.buf, "1\n") == 0);
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 14d. Wrap-around across ring capacity AND uint32_t 0xFFFFFFFF -> 0x00000000 */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        ring.head = 0xFFFFFFFAU;
        ring.tail = 0xFFFFFFFAU;
        cap_clear(&cap);
        for (int iter = 0; iter < 5; iter++) {
            const char *c = "*OPC?\n";
            assert(t3_rx_ring_push(&ring, (const uint8_t *)c, 6) == 6);
            DRAIN_RING(&ring, &ch);
        }
        assert(strcmp(cap.buf, "1\n1\n1\n1\n1\n") == 0);
        /* Overflow across uint32_t wrap */
        ring.head = 0xFFFFFFFAU;
        ring.tail = 0xFFFFFFFAU;
        cap_clear(&cap);
        const char *m4 = "*OPC?\n1234567890OVERFLOW\n";
        t3_rx_ring_push(&ring, (const uint8_t *)m4, strlen(m4));
        DRAIN_RING(&ring, &ch);
        assert(strcmp(cap.buf, "1\n") == 0);
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 14e. R3-01 adversarial repro: overflow-queue saturation (>8 gaps) never splices lines */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        {
            uint8_t sixteen_a[16];
            memset(sixteen_a, 'A', sizeof(sixteen_a));
            assert(t3_rx_ring_push(&ring, sixteen_a, 16) == 16);
            for (int k = 0; k < 9; k++) {
                t3_rx_ring_push(&ring, (const uint8_t *)"x\n", 2);
                uint8_t b = 0;
                assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_BYTE && b == 'A');
            }
            /* ovf_q is now full (8 entries) and gap_pending=1; "CMD\n" must be refused completely */
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"CMD\n", 4) == 0);
            /* Drain frees all 8 ovf_q slots and pops trailing truncated 'x' */
            cap_clear(&cap);
            DRAIN_RING(&ring, &ch);
            assert(cap.len == 0); /* no spliced command executed */
            /* Next valid command triggers the deferred 9th <OVF> BEFORE "*OPC?\n" */
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"*OPC?\n", 6) == 6);
            cap_clear(&cap);
            DRAIN_RING(&ring, &ch);
            assert(strcmp(cap.buf, "1\n") == 0);
            /* Verify -363 errors were queued and clear queue */
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
            send_and_expect(&ch, &cap, "*CLS\n", "");
            g_pass++;
        }

        /* 14f. R3-01 mid-line saturation: partial line without LF dropped through next LF */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        {
            uint8_t sixteen_a[16];
            memset(sixteen_a, 'A', sizeof(sixteen_a));
            assert(t3_rx_ring_push(&ring, sixteen_a, 16) == 16);
            for (int k = 0; k < 9; k++) {
                t3_rx_ring_push(&ring, (const uint8_t *)"x\n", 2);
                uint8_t b = 0;
                assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_BYTE);
            }
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"PARTIAL", 7) == 0);
            DRAIN_RING(&ring, &ch);
            /* "_TAIL\n" must be dropped after recording deferred gap; "*OPC?\n" executes cleanly */
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"_TAIL\n*OPC?\n", 12) == 6);
            cap_clear(&cap);
            DRAIN_RING(&ring, &ch);
            assert(strcmp(cap.buf, "1\n") == 0);
            send_and_expect(&ch, &cap, "*CLS\n", "");
            g_pass++;
        }

        /* 14g. R3-02 adversarial repro: post-reset overflow at exact reset_pos produces <RST><OVF> */
        assert(t3_rx_ring_init(&ring, rbuf, sizeof(rbuf)) == 0);
        {
            uint8_t sixteen_a[16];
            memset(sixteen_a, 'A', sizeof(sixteen_a));
            assert(t3_rx_ring_push(&ring, sixteen_a, 16) == 16);
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"zz\n", 3) == 0);
            t3_rx_ring_mark_reset(&ring);
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"NEWCMD\n", 7) == 0);

            /* Expect <RST> followed by <OVF>, then empty */
            uint8_t b = 0;
            assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_RESET);
            t3_scpi_chan_reset_rx(&ch);
            assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_OVERFLOW);
            t3_scpi_chan_reset_rx(&ch);
            vScpiError(&ch.ctx, -363, NULL);
            assert(t3_rx_ring_pop(&ring, &b) == T3_RX_POP_EMPTY);

            /* Next command runs cleanly and -363 is present in error queue */
            assert(t3_rx_ring_push(&ring, (const uint8_t *)"*OPC?\n", 6) == 6);
            cap_clear(&cap);
            DRAIN_RING(&ring, &ch);
            assert(strcmp(cap.buf, "1\n") == 0);
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-363,\"Input buffer overrun\"\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }
        #undef DRAIN_RING
    }

    /* 15. v0.4 P0 pure-C t3_i2c_diag helpers (unified build) */
    {
        uint8_t bus = 99, drv = 99;
        assert(t3_i2c_parse_bus("BUS0", &bus) == 0 && bus == 0);
        assert(t3_i2c_parse_bus("bus1", &bus) == 0 && bus == 1);
        assert(t3_i2c_parse_bus("BUS2", &bus) == -224);
        assert(t3_i2c_parse_drv("soft", &drv) == 0 && drv == T3_I2C_DRV_SOFT);
        assert(t3_i2c_parse_drv("HW0", &drv) == 0 && drv == T3_I2C_DRV_HW0);
        assert(t3_i2c_parse_drv("HWP11", &drv) == 0 && drv == T3_I2C_DRV_HWP11);
        assert(t3_i2c_parse_drv("SPI0", &drv) == -224);
        assert(t3_i2c_validate_mode(0, T3_I2C_DRV_HW0, 100) == 0);
        assert(t3_i2c_validate_mode(0, T3_I2C_DRV_HWP11, 400) == -224);
        assert(t3_i2c_validate_mode(1, T3_I2C_DRV_HWP11, 400) == 0);
        assert(t3_i2c_validate_mode(1, T3_I2C_DRV_HWP11, 250) == -222);
        assert(t3_i2c_validate_stress_count(0) == -222);
        assert(t3_i2c_validate_stress_count(1) == 0);
        assert(t3_i2c_validate_stress_count(50000) == 0);
        assert(t3_i2c_validate_stress_count(50001) == -222);
        assert(t3_i2c_calc_thru_khz(0) == 0);
        assert(t3_i2c_calc_thru_khz(240) == 400);
        assert(t3_i2c_calc_thru_khz(260) == 369);
        assert(t3_i2c_calc_thru_khz(1200) == 80);
        g_pass++;

        char buf[220];
        uint8_t addrs[] = { 0x19U, 0x20U, 0x40U };
        assert(t3_i2c_format_scan(T3_I2C_DRV_HWP11, 400, addrs, 3, buf, sizeof(buf)) > 0);
        assert(strcmp(buf, "HWP11,400kHz,DEVS=0x19:SC7A20;0x20:ENS220;0x40:INA226") == 0);
        assert(t3_i2c_format_scan(T3_I2C_DRV_HW0, 100, NULL, 0, buf, sizeof(buf)) > 0);
        assert(strcmp(buf, "HW0,100kHz,DEVS=NONE") == 0);
        t3_i2c_stats_t st;
        memset(&st, 0, sizeof(st));
        st.state = T3_I2C_STRESS_DONE;
        st.drv = T3_I2C_DRV_HWP11;
        st.khz = 400;
        st.done_cnt = 10000;
        st.target_cnt = 10000;
        st.tx_ok = 40000;
        st.ina_avg_us = 250;
        st.thru_khz = t3_i2c_calc_thru_khz(250);
        assert(t3_i2c_format_stats(&st, buf, sizeof(buf)) > 0);
        assert(strstr(buf, "STATE=DONE,DRV=HWP11,KHZ=400,DONE=10000/10000,OK=40000,") != NULL);
        assert(strstr(buf, "REC=0,ELAPSED_MS=0,AVG_US=0,MAX_US=0,INA_AVG_US=250,THRU_KHZ=384,CLK_REINIT=0,BUSOFF=0") != NULL);
        g_pass++;
    }

    /* 16. v0.4 P0 DIAG:I2C:* SCPI commands (read-only locked; disruptive unlocked) */
    {
        /* Read-only queries succeed while locked */
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS1\n", "HWP11,400\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:STATs? BUS1\n",
                        "STATE=IDLE,DRV=HWP11,KHZ=400,DONE=0/0,OK=1234,NACK=0,TMO=0,LOCK=0,MISM=0,REC=0,ELAPSED_MS=0,AVG_US=0,MAX_US=0,INA_AVG_US=260,THRU_KHZ=369,CLK_REINIT=0,BUSOFF=0\n");
        /* Disruptive SCAN? rejected with -221 while locked */
        send_and_expect(&ch, &cap, "DIAG:I2C:SCAN? BUS1\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
        send_and_expect(&ch, &cap, "DIAG:I2C:SCAN? BUS1\n",
                        "HWP11,400kHz,DEVS=0x19:SC7A20;0x20:ENS220;0x40:INA226\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:SCAN? BUS0\n",
                        "HW0,100kHz,DEVS=0x15:CST816D\n");
        /* Exclusive HW0 switch from BUS0 to BUS1 reverts BUS0 to SOFT */
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS1,HW0,400\n", "");
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS1\n", "HW0,400\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS0\n", "SOFT,100\n");
        /* Invalid HWP11 on BUS0 -> -224; bad kHz -> -222 */
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS0,HWP11,400\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS1,HWP11,250\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        /* Stress bounds & -221 settings conflict while RUNNING */
        send_and_expect(&ch, &cap, "DIAG:I2C:STRESS BUS1,0\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:STRESS BUS1,10000\n", "");
        send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS1,SOFT,100\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:STRESS BUS0,100\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:I2C:STATs:RESet BUS1\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        /* Abort + reset stats (single bus and both buses) */
        send_and_expect(&ch, &cap, "DIAG:I2C:STRESS:ABORt\n", "");
        assert(mock.i2c_abort_calls == 1);
        send_and_expect(&ch, &cap, "DIAG:I2C:STATs:RESet BUS1\n", "");
        assert(mock.i2c_last_reset_bus == 1);
        send_and_expect(&ch, &cap, "DIAG:I2C:STATs:RESet\n", "");
        assert(mock.i2c_last_reset_bus == -1);
        send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 17. v0.4 P1 pure-C t3_time and SCPI SYST:DATE / TIME / EPOCH / SYNCed? */
    {
        /* 17a. Pure-C epoch parser & validation */
        uint64_t ep = 0;
        assert(t3_time_parse_epoch_str("1797415200", &ep) == 0 && ep == 1797415200000ULL);
        assert(t3_time_parse_epoch_str("1797415200.5", &ep) == 0 && ep == 1797415200500ULL);
        assert(t3_time_parse_epoch_str("1797415200.05", &ep) == 0 && ep == 1797415200050ULL);
        assert(t3_time_parse_epoch_str("1797415200.123", &ep) == 0 && ep == 1797415200123ULL);
        assert(t3_time_parse_epoch_str("1797415200.1234", &ep) == -222);
        assert(t3_time_parse_epoch_str("1797415200.", &ep) == -222);
        assert(t3_time_parse_epoch_str("-100", &ep) == -222);
        assert(t3_time_parse_epoch_str("100", &ep) == -222); /* < year 2000 */
        assert(t3_time_parse_epoch_str("4200000000", &ep) == -222); /* > year 2099 */
        assert(t3_time_parse_epoch_str("abc", &ep) == -222);
        g_pass++;

        /* 17b. P3-02: boot-seeded 64-bit uptime & 32-bit wrap across 0xFFFFFFF0 -> 0x00000020 */
        t3_time_state_t ts;
        t3_time_init(&ts, 0xFFFFFFF0U);
        uint64_t now_v = 0;
        uint8_t syn = 1;
        t3_time_now(&ts, 0xFFFFFFF0U, &now_v, &syn);
        assert(syn == 0 && now_v == 0xFFFFFFF0ULL);
        t3_time_now(&ts, 0x00000020U, &now_v, &syn);
        assert(syn == 0 && now_v == 0x100000020ULL); /* +48 ms past 32-bit wrap! */
        /* Verify non-zero init offset (5000 ms) */
        t3_time_state_t ts_off;
        t3_time_init(&ts_off, 5000U);
        assert(t3_time_uptime_ms(&ts_off, 5000U) == 5000ULL);
        assert(t3_time_uptime_ms(&ts_off, 6250U) == 6250ULL);
        /* 2024-02-29T23:59:59.980Z -> +48 ms -> 2024-03-01T00:00:00.028Z (leap year!) */
        assert(t3_time_set_epoch_ms(&ts, 0x00000020U, 1709251199980ULL) == 0);
        t3_time_now(&ts, 0x00000050U, &now_v, &syn);
        assert(syn == 1 && now_v == 1709251200028ULL);
        char iso[32];
        assert(t3_time_format_iso(now_v, iso, sizeof(iso)) == 24);
        assert(strcmp(iso, "2024-03-01T00:00:00.028Z") == 0);
        char u64b[24];
        assert(t3_time_format_u64(0ULL, u64b, sizeof(u64b)) == 1 && strcmp(u64b, "0") == 0);
        assert(t3_time_format_u64(1797423456129ULL, u64b, sizeof(u64b)) == 13 &&
               strcmp(u64b, "1797423456129") == 0);
        assert(t3_time_format_u64(18446744073709551615ULL, u64b, sizeof(u64b)) == 20 &&
               strcmp(u64b, "18446744073709551615") == 0);
        assert(t3_time_format_u64(1797423456129ULL, u64b, 8) == -1);
        g_pass++;

        /* 17c. SCPI unsynced initial state, DATE/TIME sync, invalid dates/times, EPOCH */
        send_and_expect(&ch, &cap, "SYST:TIME:SYNC?\n", "0\n");
        send_and_expect(&ch, &cap, "SYST:TIME:EPOCH?\n", "0.000\n");
        send_and_expect(&ch, &cap, "SYST:DATE?\n", "2000,01,01\n");
        /* Invalid dates & times -> -222 */
        send_and_expect(&ch, &cap, "SYST:DATE 2026,2,29\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SYST:DATE 2026,4,31\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SYST:TIME 24,0,0\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SYST:TIME:EPOCH 123\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        /* Setting DATE alone does not mark synced until TIME is also set */
        send_and_expect(&ch, &cap, "SYST:DATE 2024,2,29\n", "");
        send_and_expect(&ch, &cap, "SYST:TIME:SYNC?\n", "0\n");
        send_and_expect(&ch, &cap, "SYST:TIME 12,34,56\n", "");
        send_and_expect(&ch, &cap, "SYST:TIME:SYNC?\n", "1\n");
        send_and_expect(&ch, &cap, "SYST:DATE?\n", "2024,02,29\n");
        send_and_expect(&ch, &cap, "SYST:TIME?\n", "12,34,56\n");
        /* Advance simulated clock by 4000 ms -> 12:35:00 */
        mock.now_raw_ms += 4000U;
        send_and_expect(&ch, &cap, "SYST:TIME?\n", "12,35,00\n");
        /* Sync via fractional EPOCH: 2026-12-16T12:00:00.250Z = 1797422400.250 */
        send_and_expect(&ch, &cap, "SYST:TIME:EPOCH 1797422400.250\n", "");
        send_and_expect(&ch, &cap, "SYST:TIME:SYNC?\n", "1\n");
        send_and_expect(&ch, &cap, "SYST:DATE?\n", "2026,12,16\n");
        send_and_expect(&ch, &cap, "SYST:TIME?\n", "12,00,00\n");
        mock.now_raw_ms += 750U;
        send_and_expect(&ch, &cap, "SYST:TIME:EPOCH?\n", "1797422401.000\n");
        send_and_expect(&ch, &cap, "SYST:TIME?\n", "12,00,01\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 17d. P1-01 regression: out-of-order older raw_ms ignored + 2-caller jitter fuzz */
        {
            t3_time_state_t oo;
            t3_time_init(&oo, 1000U);
            assert(t3_time_set_epoch_ms(&oo, 1000U, 1797421435000ULL) == 0);
            uint64_t t1 = 0, t2 = 0;
            uint8_t s1 = 0, s2 = 0;
            t3_time_now(&oo, 1010U, &t1, &s1);
            assert(s1 == 1 && t1 == 1797421435010ULL);
            /* Stale older reading 1008 ms MUST NOT wrap +49.71 days or move backwards */
            t3_time_now(&oo, 1008U, &t2, &s2);
            assert(s2 == 1 && t2 == 1797421435010ULL);
            assert(oo.uptime_ms == 1010ULL);
            /* Subsequent forward reading continues normally */
            t3_time_now(&oo, 1025U, &t2, &s2);
            assert(t2 == 1797421435025ULL);

            /* 32-bit wrap across 0xFFFFFFF0 -> 0x20 still adds 48 ms, and stale 0xFFFFFFFC after wrap is ignored */
            t3_time_state_t wr;
            t3_time_init(&wr, 0xFFFFFFF0U);
            assert(t3_time_tick(&wr, 0x00000020U) == 0x100000020ULL);
            assert(t3_time_tick(&wr, 0xFFFFFFFCU) == 0x100000020ULL);
            assert(t3_time_tick(&wr, 0x00000030U) == 0x100000030ULL);

            /* Deterministic PRNG fuzz: 2 interleaved callers with +/- 50 ms jitter over 5000 steps */
            t3_time_state_t fz;
            const uint32_t start_raw = 0xFFFF8000U; /* also exercises 32-bit wrap mid-fuzz */
            t3_time_init(&fz, start_raw);
            uint32_t rng = 0x13579BDFU;
            uint64_t true_elapsed = 0ULL;
            uint64_t max_reading = 0ULL;
            uint64_t prev_up = (uint64_t)start_raw;
            for (int step = 0; step < 5000; step++) {
                rng = rng * 1664525U + 1013904223U;
                uint32_t adv = (rng >> 24) % 25U; /* 0..24 ms advance */
                true_elapsed += adv;
                rng = rng * 1664525U + 1013904223U;
                uint32_t lag = (rng >> 24) % 50U; /* caller B stale by up to 49 ms */
                uint64_t reading = (true_elapsed >= lag) ? (true_elapsed - lag) : 0ULL;
                if (reading > max_reading) max_reading = reading;
                uint32_t raw = start_raw + (uint32_t)reading;
                uint64_t up = t3_time_tick(&fz, raw);
                assert(up >= prev_up);
                assert(up <= (uint64_t)start_raw + max_reading);
                prev_up = up;
            }
            assert(prev_up == (uint64_t)start_raw + max_reading);
            g_pass++;
        }

        /* 17e. P1-02 & P1-03: peak & zero timestamp queries + reset clearing/restamping */
        {
            mock.snap.vbus_max_ts_ms  = 1797422401000ULL;
            mock.snap.vbus_max_synced = 1;
            mock.snap.ibus_max_ts_ms  = 1797422400500ULL;
            mock.snap.ibus_max_synced = 1;
            mock.snap.last_zero_ts_ms = 5500ULL;
            mock.snap.last_zero_synced = 0;
            send_and_expect(&ch, &cap, "SENS:PEAK:VOLT:TIME?\n", "1797422401000,1\n");
            send_and_expect(&ch, &cap, "SENS:PEAK:CURR:TIME?\n", "1797422400500,1\n");
            send_and_expect(&ch, &cap, "SENS:CURR:ZERO:TIME?\n", "5500,0\n");

            /* Zero current stamps last_zero_ts_ms with synced epoch */
            mock.now_raw_ms += 250U; /* 1797422401.250 */
            send_and_expect(&ch, &cap, "SENS:CURR:ZERO\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:ZERO:TIME?\n", "1797422401250,1\n");

            /* SENS:ACC:RES restamps VBUS peak to reset time and zeros IBUS peak timestamp */
            mock.now_raw_ms += 500U; /* 1797422401.750 */
            send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
            send_and_expect(&ch, &cap, "SENS:PEAK:VOLT:TIME?\n", "1797422401750,1\n");
            send_and_expect(&ch, &cap, "SENS:PEAK:CURR:TIME?\n", "0,0\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }
    }

    /* 18. v0.4 P2 pure-C t3_mem_diag + SYST:DIAG:MEM? + gated DIAG:MEM? */
    {
        uint32_t floor_b = 0;
        t3_mem_sample_update(80000U, &floor_b);
        assert(floor_b == 80000U);
        t3_mem_sample_update(72000U, &floor_b);
        assert(floor_b == 72000U);
        t3_mem_sample_update(76000U, &floor_b);
        assert(floor_b == 72000U);

        char mbuf[224];
        assert(t3_mem_format_release(76000U, 72000U, 120000U, mbuf, sizeof(mbuf)) > 0);
        assert(strcmp(mbuf, "76000,72000,120000") == 0);
        assert(t3_mem_format_release(76000U, 72000U, 120000U, mbuf, 8) == -1);
        t3_mem_comp_t mc;
        memset(&mc, 0, sizeof(mc));
        mc.bss_b = 60000; mc.data_b = 2000; mc.dcode_b = 4000;
        mc.heap_total_b = 120000; mc.heap_used_b = 44000; mc.heap_free_b = 76000;
        mc.min_free_sampled = 72000; mc.sampler_b = 7000; mc.ui_b = 17000;
        mc.ble_b = 600; mc.scpi_b = 400; mc.evlog_b = 2080; mc.stacks_b = 14336;
        assert(t3_mem_format_diag(&mc, mbuf, sizeof(mbuf)) > 0);
        assert(strcmp(mbuf, "BSS=60000,DATA=2000,DCODE=4000,HEAP_TOT=120000,HEAP_USED=44000,HEAP_FREE=76000,MIN_SAMPLED=72000,SAMPLER=7000,UI=17000,BLE=600,SCPI=400,EVLOG=2080,STACKS=14336") == 0);
        g_pass++;

        mock.snap.heap_total_b          = 120000U;
        mock.snap.heap_free_b           = 76000U;
        mock.snap.heap_min_free_sampled = 72000U;
        send_and_expect(&ch, &cap, "SYST:DIAG:MEM?\n", "76000,72000,120000\n");
        send_and_expect(&ch, &cap, "SYSTem:DIAGnostic:MEMory?\n", "76000,72000,120000\n");
        /* SENS:ACC:RES resets min_free_sampled to current free */
        send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
        send_and_expect(&ch, &cap, "SYST:DIAG:MEM?\n", "76000,76000,120000\n");

        /* Read-only DIAG:MEM? succeeds even while locked */
        cap_clear(&cap);
        const char *q = "DIAG:MEM?\n";
        t3_scpi_chan_feed(&ch, (const uint8_t *)q, strlen(q));
        assert(strstr(cap.buf, "BSS=60000,DATA=2000,DCODE=4000,HEAP_TOT=120000,HEAP_USED=44000,HEAP_FREE=76000,MIN_SAMPLED=76000,SAMPLER=7000,UI=17000,BLE=600,SCPI=") != NULL);
        assert(strstr(cap.buf, ",STACKS=14336\n") != NULL);
        assert(t3_scpi_static_ram_bytes() > 0U);
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* 18b. Peak heap probe hook, t3_mem_format_peak, SYST:DIAG:MEM:PEAK? & *RST/ACC:RES invariance */
        {
            g_test_mem_probe_hits = 0;
            t3_mem_probe_register(NULL);
            t3_mem_probe(); /* NULL hook is a no-op */
            assert(g_test_mem_probe_hits == 0);
            t3_mem_probe_register(test_mem_probe_cb);
            t3_mem_probe();
            t3_mem_probe();
            assert(g_test_mem_probe_hits == 2);
            t3_mem_probe_register(NULL);
            t3_mem_probe();
            assert(g_test_mem_probe_hits == 2);

            /* Format SAME=1, SAME=0, zero/uninit port, small buffer, NULL */
            t3_mem_peak_t pk;
            memset(&pk, 0, sizeof(pk));
            pk.free_b = 76000U; pk.floor_b = 34000U; pk.total_b = 118336U;
            pk.port_free_b = 76000U; pk.port_min_b = 32000U; pk.probes = 3U;
            assert(t3_mem_format_peak(&pk, mbuf, sizeof(mbuf)) > 0);
            assert(strcmp(mbuf, "FREE=76000,FLOOR=34000,PEAK_USED=84336,TOTAL=118336,PORT_FREE=76000,PORT_MIN=32000,PORT_PEAK=86336,SAME=1,PROBES=3") == 0);

            pk.port_free_b = 75900U;
            assert(t3_mem_format_peak(&pk, mbuf, sizeof(mbuf)) > 0);
            assert(strstr(mbuf, ",SAME=0,PROBES=3") != NULL);

            pk.port_free_b = 0U; pk.port_min_b = 0U;
            assert(t3_mem_format_peak(&pk, mbuf, sizeof(mbuf)) > 0);
            assert(strstr(mbuf, ",PORT_FREE=0,PORT_MIN=0,PORT_PEAK=0,SAME=0,PROBES=3") != NULL);
            assert(t3_mem_format_peak(&pk, mbuf, 16) == -1);
            assert(t3_mem_format_peak(NULL, mbuf, sizeof(mbuf)) == -1);

            /* SCPI SYST:DIAG:MEM:PEAK? (read-only, Release; floor unaffected by SENS:ACC:RES or *RST) */
            mock.mem_peak.free_b      = 76000U;
            mock.mem_peak.floor_b     = 34000U;
            mock.mem_peak.total_b     = 118336U;
            mock.mem_peak.port_free_b = 76000U;
            mock.mem_peak.port_min_b  = 32000U;
            mock.mem_peak.probes      = 4U;
            send_and_expect(&ch, &cap, "SYST:DIAG:MEM:PEAK?\n",
                            "FREE=76000,FLOOR=34000,PEAK_USED=84336,TOTAL=118336,PORT_FREE=76000,PORT_MIN=32000,PORT_PEAK=86336,SAME=1,PROBES=4\n");
            send_and_expect(&ch, &cap, "SYSTem:DIAGnostic:MEMory:PEAK?\n",
                            "FREE=76000,FLOOR=34000,PEAK_USED=84336,TOTAL=118336,PORT_FREE=76000,PORT_MIN=32000,PORT_PEAK=86336,SAME=1,PROBES=4\n");
            send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG:MEM:PEAK?\n",
                            "FREE=76000,FLOOR=34000,PEAK_USED=84336,TOTAL=118336,PORT_FREE=76000,PORT_MIN=32000,PORT_PEAK=86336,SAME=1,PROBES=4\n");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG:MEM:PEAK?\n",
                            "FREE=76000,FLOOR=34000,PEAK_USED=84336,TOTAL=118336,PORT_FREE=76000,PORT_MIN=32000,PORT_PEAK=86336,SAME=1,PROBES=4\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass += 5;
        }

        /* 18c. Pure-C99 stack HWM scanner (clean, partial, saturated, not painted) & SYST:DIAG:STACk? */
        {
            uint32_t fake_stk[64];
            t3_stack_stat_t st;
            uintptr_t fake_anchor = (uintptr_t)&fake_stk[64] + 32U;

            /* 1) Clean (all painted words untouched) */
            for (int i = 0; i < 64; i++) fake_stk[i] = T3_STACK_PAINT_PAT;
            t3_stack_scan_buf(fake_stk, 64U, fake_anchor, 192U, &st);
            assert(st.painted == 1U && st.saturated == 0U);
            assert(st.free_b == 64U * 4U && st.used_b == 32U && st.size_b == 192U * 4U);

            /* 2) Partial (words 40..63 overwritten -> 40 words = 160 B untouched) */
            fake_stk[40] = 0x12345678UL;
            fake_stk[63] = 0xCAFEBABEUL;
            t3_stack_scan_buf(fake_stk, 64U, fake_anchor, 192U, &st);
            assert(st.painted == 1U && st.saturated == 0U);
            assert(st.free_b == 40U * 4U && st.used_b == (24U * 4U + 32U) && st.size_b == 192U * 4U);

            /* 3) Saturated (lowest painted word [0] overwritten) */
            fake_stk[0] = 0xDEADBEEFUL;
            t3_stack_scan_buf(fake_stk, 64U, fake_anchor, 192U, &st);
            assert(st.painted == 1U && st.saturated == 1U);
            assert(st.free_b == 0U && st.used_b == (64U * 4U + 32U) && st.size_b == 192U * 4U);

            /* 4) Not painted (NULL / 0 words) */
            t3_stack_scan_buf(NULL, 0U, 0U, 512U, &st);
            assert(st.painted == 0U && st.saturated == 0U);
            assert(st.free_b == 0U && st.used_b == 0U && st.size_b == 512U * 4U);

            /* 5) Monotonic HWM recording, CSW sync, saturation latch & slot export */
            t3_stack_reset_slots();
            t3_stack_set_os_ops(NULL);
            t3_stack_task_register(T3_TASK_SAMPLER, (uintptr_t)0x00405000UL);
            t3_stack_record_hwm(T3_TASK_SAMPLER, 1100U, 0U, 0U);
            t3_stack_record_hwm(T3_TASK_SAMPLER,  900U, 0U, 1U); /* lower value must not regress HWM */
            t3_stack_record_hwm(T3_TASK_AUDIO,   1990U, 0U, 0U); /* within 64 B of 2048 -> saturated */
            t3_stack_record_hwm(T3_TASK_SCPI,    2400U, 1U, 1U); /* explicit paint saturation */
            t3_stack_stat_t live[T3_TASK_COUNT];
            t3_stack_scan_all(live);
            assert(live[T3_TASK_SAMPLER].painted == 1U && live[T3_TASK_SAMPLER].used_b == 1100U);
            assert(live[T3_TASK_SAMPLER].free_b == 4096U - 1100U && live[T3_TASK_SAMPLER].saturated == 0U);
            assert(live[T3_TASK_AUDIO].used_b == 1990U && live[T3_TASK_AUDIO].saturated == 1U);
            assert(live[T3_TASK_SCPI].used_b == 2400U && live[T3_TASK_SCPI].saturated == 1U);
            assert(live[T3_TASK_UI].painted == 0U && live[T3_TASK_UI].used_b == 0U && live[T3_TASK_UI].free_b == 0U);
            t3_stack_reset_slots();

            /* Format + bounds check + 32-bit static RAM <= 64 B invariant (48 B on 32-bit, 96 B on 64-bit) */
            t3_stack_stat_t all[T3_TASK_COUNT] = {
                { 1200U, 2384U, 4096U, 1U, 0U },
                {  800U,  736U, 2048U, 1U, 0U },
                { 2200U, 3432U, 6144U, 1U, 0U },
                { 3600U,    0U, 4096U, 1U, 1U },
            };
            assert(t3_stack_format_all(all, mbuf, sizeof(mbuf)) > 0);
            assert(strcmp(mbuf, "SAMPLER=1200/2384/4096/0,AUDIO=800/736/2048/0,SCPI=2200/3432/6144/0,UI=3600/0/4096/1") == 0);
            assert(t3_stack_format_all(all, mbuf, 16) == -1);
            assert(t3_stack_format_all(NULL, mbuf, sizeof(mbuf)) == -1);
            assert(t3_stack_static_ram_bytes() <= ((sizeof(uintptr_t) == 4U) ? 64U : 96U));

            /* SCPI SYST:DIAG:STAC? & SYSTem:DIAGnostic:STACk? (read-only, Release) */
            memcpy(mock.stack_stats, all, sizeof(all));
            send_and_expect(&ch, &cap, "SYST:DIAG:STAC?\n",
                            "SAMPLER=1200/2384/4096/0,AUDIO=800/736/2048/0,SCPI=2200/3432/6144/0,UI=3600/0/4096/1\n");
            send_and_expect(&ch, &cap, "SYSTem:DIAGnostic:STACk?\n",
                            "SAMPLER=1200/2384/4096/0,AUDIO=800/736/2048/0,SCPI=2200/3432/6144/0,UI=3600/0/4096/1\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass += 7;
        }
    }

    /* 19. v0.4 P3 pure-C MPSC t3_evlog + property fuzzer + SYST:LOG:* SCPI */
    {
        /* 19a. Formatting, sanitization, 64-bit timestamps, peek/consume */
        t3_evlog_t q;
        t3_evlog_init(&q, NULL, NULL, NULL);
        assert(t3_evlog_push(&q, 1797423836983ULL, 1, T3_EVSEV_NOTICE, T3_EVSRC_PWR,
                             "CURR,ZERO!", -12345, 678) == 0);
        t3_evlog_entry_t ev;
        t3_evlog_peek_tok_t tok;
        assert(t3_evlog_peek(&q, &ev, &tok) == 1);
        char lbuf[T3_EVLOG_LINE_MAX];
        assert(t3_evlog_format_line(&ev, lbuf, sizeof(lbuf)) > 0);
        assert(strcmp(lbuf, "1797423836983,1,5,PWR,CURR_ZERO!,-12345,678") == 0);
        /* Peek does not consume */
        assert(t3_evlog_peek(&q, &ev, &tok) == 1);
        t3_evlog_consume(&q, &tok, 1U);
        assert(t3_evlog_pop(&q, &ev) == 0);
        g_pass++;

        /* 19b. Circular overwrite-oldest (70 into 64) -> EVLOG_DROP,6,0 FIRST (ts from evicted #6),
         * followed by newest 64 entries (#7..#70). */
        t3_evlog_clear(&q);
        for (int i = 1; i <= 70; i++) {
            int rc = t3_evlog_push(&q, 1000ULL + (uint64_t)i, (uint8_t)(i & 1), T3_EVSEV_INFO,
                                   T3_EVSRC_SYS, "SEQ", i, 70);
            assert(rc == (i <= 64 ? 0 : 1));
        }
        uint32_t qn = 0, td = 0;
        t3_evlog_stats(&q, &qn, &td);
        assert(qn == 65U && td == 6U);
        assert(t3_evlog_pop(&q, &ev) == 1);
        assert(strcmp(ev.tag, "EVLOG_DROP") == 0 && ev.v1 == 6 && ev.v2 == 0 && ev.sev == T3_EVSEV_WARN);
        assert(ev.ts_ms == 1006ULL && ev.synced == 0U); /* timestamp & synced from newest evicted slot #6 */
        for (int i = 7; i <= 70; i++) {
            assert(t3_evlog_pop(&q, &ev) == 1);
            assert(strcmp(ev.tag, "SEQ") == 0 && ev.v1 == i);
        }
        assert(t3_evlog_pop(&q, &ev) == 0);
        g_pass++;

        /* 19c. Race-free peek + concurrent eviction + consume:
         * Fill 64 slots (#1..#64), peek #1, then push #65 and #66 (evicting #1 and #2).
         * When #1's notify succeeds, consume(tok, 1) cancels #1's drop -> only #2 is reported in EVLOG_DROP,1,0
         * with #2's timestamp, followed by #3..#66. */
        t3_evlog_clear(&q);
        for (int i = 1; i <= 64; i++) {
            assert(t3_evlog_push(&q, 2000ULL + (uint64_t)i, 1, T3_EVSEV_INFO, T3_EVSRC_SYS, "M", i, 0) == 0);
        }
        assert(t3_evlog_peek(&q, &ev, &tok) == 1 && ev.v1 == 1);
        assert(t3_evlog_push(&q, 2065ULL, 1, T3_EVSEV_INFO, T3_EVSRC_SYS, "M", 65, 0) == 1);
        assert(t3_evlog_push(&q, 2066ULL, 1, T3_EVSEV_INFO, T3_EVSRC_SYS, "M", 66, 0) == 1);
        t3_evlog_consume(&q, &tok, 1U);
        assert(t3_evlog_pop(&q, &ev) == 1 && strcmp(ev.tag, "EVLOG_DROP") == 0 && ev.v1 == 1 && ev.ts_ms == 2002ULL);
        for (int i = 3; i <= 66; i++) {
            assert(t3_evlog_pop(&q, &ev) == 1 && strcmp(ev.tag, "M") == 0 && ev.v1 == i);
        }
        assert(t3_evlog_pop(&q, &ev) == 0);
        t3_evlog_stats(&q, &qn, &td);
        assert(qn == 0U && td == 1U);

        /* 19c2. Folded P5 nit: aborted 23B-MTU multi-chunk consume(delivered=0) counts as EVLOG_DROP,1 */
        t3_evlog_clear(&q);
        assert(t3_evlog_push(&q, 5555ULL, 1, T3_EVSEV_INFO, T3_EVSRC_SYS, "LOST", 1, 0) == 0);
        assert(t3_evlog_push(&q, 5556ULL, 1, T3_EVSEV_INFO, T3_EVSRC_SYS, "KEEP", 2, 0) == 0);
        assert(t3_evlog_peek(&q, &ev, &tok) == 1 && ev.v1 == 1);
        t3_evlog_consume(&q, &tok, 0U);
        /* 19c3. P6-05 nit 5: aborted send of EVLOG_DROP summary itself (is_drop && !delivered)
         * must retain pending_drops so EVLOG_DROP,1 is re-sent on the next peek/pop. */
        assert(t3_evlog_peek(&q, &ev, &tok) == 1 && strcmp(ev.tag, "EVLOG_DROP") == 0 && ev.v1 == 1);
        t3_evlog_consume(&q, &tok, 0U);
        assert(t3_evlog_pop(&q, &ev) == 1 && strcmp(ev.tag, "EVLOG_DROP") == 0 && ev.v1 == 1 && ev.ts_ms == 5555ULL);
        assert(t3_evlog_pop(&q, &ev) == 1 && strcmp(ev.tag, "KEEP") == 0 && ev.v1 == 2);
        assert(t3_evlog_pop(&q, &ev) == 0);
        g_pass++;

        /* 19d. 50,000-op MPSC overwrite-oldest property fuzzer across uint32_t head/tail wrap,
         * interleaving producer bursts with in-flight peek -> (random success/fail) -> consume.
         * Verifies: strictly increasing seq (no dups), exact gap == EVLOG_DROP.n, delivered + drops == pushes. */
        t3_evlog_init(&q, NULL, NULL, NULL);
        q.head = 0xFFFFFFF0U;
        q.tail = 0xFFFFFFF0U;
        uint32_t rng = 0xDEADBEEFU;
        uint64_t total_pushes = 0ULL;
        uint64_t real_emitted = 0ULL;
        uint64_t drop_sum_emitted = 0ULL;
        int32_t  last_seq = 0;
        int32_t  next_seq = 1;
        int32_t  pending_gap_reported = 0;
        int      has_inflight = 0;
        t3_evlog_entry_t inflight_ev;
        t3_evlog_peek_tok_t inflight_tok;
        memset(&inflight_ev, 0, sizeof(inflight_ev));
        memset(&inflight_tok, 0, sizeof(inflight_tok));

        for (int op = 0; op < 50000; op++) {
            rng = rng * 1664525U + 1013904223U;
            uint32_t mode = (rng >> 24) % 10U;
            if (mode < 5U) {
                /* Burst push 1..8 events (including while a BLE notify is in-flight!) */
                uint32_t burst = 1U + ((rng >> 16) % 8U);
                for (uint32_t k = 0; k < burst; k++) {
                    (void)t3_evlog_push(&q, 1700000000000ULL + total_pushes, 1,
                                        T3_EVSEV_INFO, T3_EVSRC_PWR, "FZ", next_seq++, 0);
                    total_pushes++;
                }
            } else if (mode == 5U) {
                /* Start an in-flight peek if none active */
                if (!has_inflight && t3_evlog_peek(&q, &inflight_ev, &inflight_tok)) {
                    has_inflight = 1;
                }
            } else if (mode == 6U || mode == 7U) {
                /* Complete in-flight notify: mode 6 = BLE_BUFFER_FULL fail, mode 7 = TX success */
                if (has_inflight) {
                    if (mode == 7U) {
                        t3_evlog_consume(&q, &inflight_tok, 1U);
                        if (strcmp(inflight_ev.tag, "EVLOG_DROP") == 0) {
                            assert(inflight_ev.v1 > 0);
                            pending_gap_reported += inflight_ev.v1;
                            drop_sum_emitted += (uint64_t)inflight_ev.v1;
                        } else {
                            assert(strcmp(inflight_ev.tag, "FZ") == 0);
                            assert(inflight_ev.v1 > last_seq);
                            assert(pending_gap_reported == (inflight_ev.v1 - last_seq - 1));
                            pending_gap_reported = 0;
                            last_seq = inflight_ev.v1;
                            real_emitted++;
                        }
                    }
                    has_inflight = 0;
                }
            } else if (!has_inflight) {
                /* Pop 1..3 events directly (SYST:LOG:POP? path) */
                uint32_t drain = 1U + ((rng >> 16) % 3U);
                for (uint32_t k = 0; k < drain; k++) {
                    if (!t3_evlog_pop(&q, &ev)) break;
                    if (strcmp(ev.tag, "EVLOG_DROP") == 0) {
                        assert(ev.v1 > 0);
                        pending_gap_reported += ev.v1;
                        drop_sum_emitted += (uint64_t)ev.v1;
                    } else {
                        assert(strcmp(ev.tag, "FZ") == 0);
                        assert(ev.v1 > last_seq);
                        assert(pending_gap_reported == (ev.v1 - last_seq - 1));
                        pending_gap_reported = 0;
                        last_seq = ev.v1;
                        real_emitted++;
                    }
                }
            }
        }
        /* Final drain & exact conservation law verification */
        has_inflight = 0;
        while (t3_evlog_pop(&q, &ev)) {
            if (strcmp(ev.tag, "EVLOG_DROP") == 0) {
                assert(ev.v1 > 0);
                pending_gap_reported += ev.v1;
                drop_sum_emitted += (uint64_t)ev.v1;
            } else {
                assert(ev.v1 > last_seq);
                assert(pending_gap_reported == (ev.v1 - last_seq - 1));
                pending_gap_reported = 0;
                last_seq = ev.v1;
                real_emitted++;
            }
        }
        assert(pending_gap_reported == (next_seq - 1) - last_seq);
        t3_evlog_stats(&q, &qn, &td);
        assert(qn == 0U);
        assert(drop_sum_emitted == (uint64_t)td);
        assert(real_emitted + drop_sum_emitted == total_pushes);
        g_pass++;

        /* 19e. SCPI SYST:LOG:COUNt? / POP? / CLEar + gated DIAG:LOG:BURSt */
        t3_evlog_init(&mock.evlog, NULL, NULL, NULL);
        send_and_expect(&ch, &cap, "SYST:LOG:COUN?\n", "0,0\n");
        send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "EMPTY\n");
        assert(t3_evlog_push(&mock.evlog, 1797422401750ULL, 1, T3_EVSEV_NOTICE,
                             T3_EVSRC_PWR, "CURR_ZERO", 25000, 0) == 0);
        send_and_expect(&ch, &cap, "SYST:LOG:COUN?\n", "1,0\n");
        send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "1797422401750,1,5,PWR,CURR_ZERO,25000,0\n");
        send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "EMPTY\n");
        assert(t3_evlog_push(&mock.evlog, 1234ULL, 0, T3_EVSEV_INFO, T3_EVSRC_SYS, "BOOT", 0, 0) == 0);
        send_and_expect(&ch, &cap, "SYST:LOG:CLE\n", "");
        send_and_expect(&ch, &cap, "SYST:LOG:COUN?\n", "0,0\n");

        send_and_expect(&ch, &cap, "DIAG:LOG:BURSt 10\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
        send_and_expect(&ch, &cap, "DIAG:LOG:BURSt 0\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "DIAG:LOG:BURSt 129\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "DIAG:LOG:BURSt 70\n", "");
        send_and_expect(&ch, &cap, "SYST:LOG:COUN?\n", "65,6\n");
        /* Circular overwrite-oldest: EVLOG_DROP,6,0 comes FIRST, then newest 64 (#7..#70) */
        cap_clear(&cap);
        t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
        assert(strstr(cap.buf, ",4,SYS,EVLOG_DROP,6,0\n") != NULL);
        for (int i = 7; i <= 70; i++) {
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            char exp_tok[32];
            snprintf(exp_tok, sizeof(exp_tok), ",SYS,DIAG_BURST,%d,70\n", i);
            assert(strstr(cap.buf, exp_tok) != NULL);
        }
        send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "EMPTY\n");
        send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 20. v0.4 P4 pure-C t3_vib DSP/state-machine + SCPI SENS:VIB / MEAS:VIB */
    {
        t3_vib_state_t vs;
        t3_vib_init(&vs);
        assert(t3_vib_set_threshold(&vs, 9) == -222);
        assert(t3_vib_set_threshold(&vs, 2001) == -222);
        assert(t3_vib_set_threshold(&vs, 80) == 0);
        t3_vib_set_enabled(&vs, 1, 10000ULL);

        /* 20a. Static gravity on negative axis (-1000 mg) -> 0 RMS, 0 events, batch mean = (-1000,0,0) */
        t3_vib_xyz_t quiet[40];
        for (int i = 0; i < 40; i++) {
            quiet[i].ax = -1000; quiet[i].ay = 0; quiet[i].az = 0;
        }
        t3_vib_xyz_t mean;
        t3_vib_events_t ev;
        for (int w = 0; w < 5; w++) {
            assert(t3_vib_process_batch(&vs, quiet, 40, 0, 0, 10100ULL + (uint64_t)w * 100ULL, &mean, &ev) == 1);
            assert(mean.ax == -1000 && mean.ay == 0 && mean.az == 0);
            assert(ev.flags == 0U && vs.active == 0U);
        }
        assert(vs.last_rms_mg == 0U && vs.total_samples == 200U);
        g_pass++;

        /* 20b. Motor-buzz blanking (V04-09): strong shake while blanked=1 emits 0 events */
        t3_vib_xyz_t shake[40];
        for (int i = 0; i < 40; i++) {
            int16_t d = (i & 1) ? 500 : -500;
            shake[i].ax = (int16_t)(-1000 + d); shake[i].ay = d; shake[i].az = 0;
        }
        assert(t3_vib_process_batch(&vs, shake, 40, 0, 1, 10600ULL, &mean, &ev) == 1);
        assert(ev.flags == 0U && vs.active == 0U);
        assert(t3_vib_process_batch(&vs, shake, 40, 0, 1, 10700ULL, &mean, &ev) == 1);
        assert(ev.flags == 0U && vs.active == 0U);
        g_pass++;

        /* 20c. Sustained rattle (unblanked, 150 mg AC) -> VIB_START on 2nd window, then 5 quiet -> VIB_STOP */
        t3_vib_xyz_t rattle[40];
        for (int i = 0; i < 40; i++) {
            int16_t d = (i & 1) ? 150 : -150;
            rattle[i].ax = (int16_t)(-1000 + d); rattle[i].ay = 0; rattle[i].az = 0;
        }
        t3_vib_process_batch(&vs, rattle, 40, 0, 0, 10800ULL, &mean, &ev);
        assert(ev.flags == 0U && vs.active == 0U); /* 1 window not enough yet */
        t3_vib_process_batch(&vs, rattle, 40, 0, 0, 10900ULL, &mean, &ev);
        assert((ev.flags & T3_VIB_EV_START) != 0U && vs.active == 1U);
        for (int q = 0; q < 4; q++) {
            t3_vib_process_batch(&vs, quiet, 40, 0, 0, 11000ULL + (uint64_t)q * 100ULL, &mean, &ev);
            assert(ev.flags == 0U && vs.active == 1U);
        }
        t3_vib_process_batch(&vs, quiet, 40, 0, 0, 11400ULL, &mean, &ev);
        assert((ev.flags & T3_VIB_EV_STOP) != 0U && vs.active == 0U && ev.stop_dur_ms == 500U);
        g_pass++;

        /* 20d. Sharp tap (>= 400 mg) -> immediate VIB_SHOCK + VIB_START; OVRN -> VIB_OVRN */
        t3_vib_process_batch(&vs, shake, 40, 1, 0, 12000ULL, &mean, &ev);
        assert((ev.flags & (T3_VIB_EV_SHOCK | T3_VIB_EV_START | T3_VIB_EV_OVRN)) ==
               (T3_VIB_EV_SHOCK | T3_VIB_EV_START | T3_VIB_EV_OVRN));
        assert(vs.ovrn_cnt == 1U);
        char sbuf[160];
        assert(t3_vib_format_status(&vs, 11000ULL + 1000ULL, sbuf, sizeof(sbuf)) > 0);
        assert(strstr(sbuf, "STATE=ON,ACTIVE=1,RANGE=2,THR=80,") != NULL);
        assert(strstr(sbuf, ",OVRN=1") != NULL);
        g_pass++;

        /* 20d2. P4-01: 90-degree tilt convergence with Q8 HPF at minimum THR=10 mg:
         * flat (z=1000 mg) for 2 s, then still 90-deg tilt (x=1000 mg, z=0) for 2 s.
         * Must trigger VIB_START on tilt, settle to |hp| <= 2 mg / last_rms <= 3, and emit VIB_STOP. */
        {
            t3_vib_state_t vt;
            t3_vib_init(&vt);
            assert(t3_vib_set_threshold(&vt, 10) == 0);
            t3_vib_set_enabled(&vt, 1, 20000ULL);
            t3_vib_xyz_t flat[40], tilted[40];
            for (int i = 0; i < 40; i++) {
                flat[i].ax = 0; flat[i].ay = 0; flat[i].az = 1000;
                tilted[i].ax = 1000; tilted[i].ay = 0; tilted[i].az = 0;
            }
            int saw_start = 0, saw_stop = 0;
            uint64_t t_ms = 20000ULL;
            for (int w = 0; w < 20; w++) {
                t_ms += 100ULL;
                t3_vib_process_batch(&vt, flat, 40, 0, 0, t_ms, &mean, &ev);
                assert(ev.flags == 0U && vt.active == 0U);
            }
            for (int w = 0; w < 20; w++) {
                t_ms += 100ULL;
                t3_vib_process_batch(&vt, tilted, 40, 0, 0, t_ms, &mean, &ev);
                if (ev.flags & T3_VIB_EV_START) saw_start = 1;
                if (ev.flags & T3_VIB_EV_STOP)  saw_stop = 1;
            }
            int32_t hx = 1000 - (vt.lpf_x_q8 / 256);
            int32_t hy = 0    - (vt.lpf_y_q8 / 256);
            int32_t hz = 0    - (vt.lpf_z_q8 / 256);
            if (hx < 0) hx = -hx;
            if (hy < 0) hy = -hy;
            if (hz < 0) hz = -hz;
            assert(saw_start == 1 && saw_stop == 1);
            assert(vt.active == 0U);
            assert(hx <= 2 && hy <= 2 && hz <= 2);
            assert(vt.last_rms_mg <= 3U);
            g_pass++;
        }

        /* 20e. SCPI commands (release + gated DIAGS + P4-02 hardware error propagation) */
        send_and_expect(&ch, &cap, "SENS:VIB:STAT?\n", "0\n");
        mock.vib_fail_rc = -240;
        send_and_expect(&ch, &cap, "SENS:VIB:STAT ON\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-240,\"Hardware error\"\n");
        send_and_expect(&ch, &cap, "SENS:VIB:STAT?\n", "0\n");
        mock.vib_fail_rc = 0;
        send_and_expect(&ch, &cap, "MEAS:VIB:RMS?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
        send_and_expect(&ch, &cap, "SENS:VIB:STAT BAD\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
        send_and_expect(&ch, &cap, "SENS:VIB:THR 5\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SENS:VIB:THR 120\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:THR?\n", "120\n");
        send_and_expect(&ch, &cap, "SENS:VIB:STAT ON\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:STAT?\n", "1\n");
        send_and_expect(&ch, &cap, "MEAS:VIB:RMS?\n", "0\n");
        send_and_expect(&ch, &cap, "MEAS:VIB:PEAK?\n", "0\n");
        cap_clear(&cap);
        t3_scpi_chan_feed(&ch, (const uint8_t *)"SENS:VIB:STATus?\n", 17);
        assert(strstr(cap.buf, "STATE=ON,ACTIVE=0,RANGE=2,THR=120,") != NULL);
        send_and_expect(&ch, &cap, "SENS:VIB:STAT 0\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:STAT?\n", "0\n");
        send_and_expect(&ch, &cap, "DIAG:VIB:HOLD 120\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:VIB:MOTOR 200,1\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
        send_and_expect(&ch, &cap, "DIAG:VIB:HOLD 120\n", "");
        assert(mock.diag_vib_hold_ms == 120U);
        send_and_expect(&ch, &cap, "DIAG:VIB:MOTOR 200,1\n", "");
        assert(mock.diag_vib_motor_ms == 200U && mock.diag_vib_motor_blank == 1U);
        send_and_expect(&ch, &cap, "DIAG:VIB:HOLD 5\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 21. v0.4 P5 pure-C t3_mic 3-zone acoustic sentinel + SCPI SENS:MIC / MEAS:MIC */
    {
        t3_mic_state_t ms;
        t3_mic_init(&ms);
        assert(ms.enabled == 0U && ms.zone == T3_MIC_ZONE_OFF);
        assert(ms.low_dbrel == 40 && ms.high_dbrel == 70 && ms.hyst_dbrel == 2 && ms.dwell_ms == 300U);

        /* Validation: range (-222) and low < high conflict (-221) */
        assert(t3_mic_set_low(&ms, -1) == -222);
        assert(t3_mic_set_low(&ms, 105) == -222);
        assert(t3_mic_set_low(&ms, 70) == -221);
        assert(t3_mic_set_high(&ms, 0) == -222);
        assert(t3_mic_set_high(&ms, 106) == -222);
        assert(t3_mic_set_high(&ms, 40) == -221);
        assert(t3_mic_set_hyst(&ms, -1) == -222);
        assert(t3_mic_set_hyst(&ms, 21) == -222);
        assert(t3_mic_set_dwell(&ms, -1) == -222);
        assert(t3_mic_set_dwell(&ms, 10001) == -222);
        g_pass++;

        /* 21a. Turn-on settle transient ignored (400 ms), then initial zone seeded without event */
        t3_mic_set_enabled(&ms, 1, 5000ULL);
        t3_mic_event_t mev;
        assert(t3_mic_update(&ms, 95, 5350ULL, &mev) == 0 && ms.seeded == 0U);
        assert(t3_mic_update(&ms, 30, 5400ULL, &mev) == 0 && ms.seeded == 1U && ms.zone == T3_MIC_ZONE_LOW);

        /* 21b. Hysteresis deadband: LOW->MID requires >= 40 + 2 = 42; 41 stays LOW */
        assert(t3_mic_update(&ms, 41, 5500ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(t3_mic_update(&ms, 41, 6000ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);

        /* 21c. Short spike cancelled before 300 ms dwell -> 0 transitions */
        assert(t3_mic_update(&ms, 55, 6100ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(t3_mic_update(&ms, 55, 6350ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(t3_mic_update(&ms, 35, 6390ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(t3_mic_update(&ms, 55, 6500ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(ms.transitions == 0U);

        /* 21d. Sustained MID (>= 42 for >= 300 ms) -> MIC_MID */
        assert(t3_mic_update(&ms, 55, 6750ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
        assert(t3_mic_update(&ms, 55, 6800ULL, &mev) == 1);
        assert(mev.changed == 1U && mev.prev_zone == T3_MIC_ZONE_LOW &&
               mev.new_zone == T3_MIC_ZONE_MID && mev.level_dbrel == 55 && mev.bound_dbrel == 40);
        assert(ms.zone == T3_MIC_ZONE_MID && ms.transitions == 1U);

        /* 21e. MID->HIGH requires > 70 + 2 = 72 for >= 300 ms; 72 stays MID */
        assert(t3_mic_update(&ms, 72, 7200ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_MID);
        assert(t3_mic_update(&ms, 80, 7300ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_MID);
        assert(t3_mic_update(&ms, 80, 7600ULL, &mev) == 1);
        assert(mev.new_zone == T3_MIC_ZONE_HIGH && mev.bound_dbrel == 70 && ms.transitions == 2U);

        /* 21f. Direct HIGH->LOW drop (< 40 - 2 = 38 for >= 300 ms) -> MIC_LOW */
        assert(t3_mic_update(&ms, 37, 8000ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_HIGH);
        assert(t3_mic_update(&ms, 37, 8300ULL, &mev) == 1);
        assert(mev.new_zone == T3_MIC_ZONE_LOW && mev.bound_dbrel == 40 && ms.transitions == 3U);

        /* Status formatting */
        char mbuf[160];
        assert(t3_mic_format_status(&ms, mbuf, sizeof(mbuf)) > 0);
        assert(strcmp(mbuf, "STATE=ON,ZONE=LOW,LEV=37,GAIN=5,LOW=40,HIGH=70,HYST=2,DWELL=300,TRANS=3,SR=16000,DCC=8,FFT=256/HANN") == 0);
        g_pass++;

        /* 21g. SCPI commands + *RST disables mic + -240 hardware error */
        send_and_expect(&ch, &cap, "SENS:MIC:STAT?\n", "0\n");
        send_and_expect(&ch, &cap, "MEAS:MIC:ZONE?\n", "OFF\n");
        send_and_expect(&ch, &cap, "MEAS:MIC:LEV?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
        mock.mic_fail_rc = -240;
        send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-240,\"Hardware error\"\n");
        mock.mic_fail_rc = 0;

        send_and_expect(&ch, &cap, "SENS:MIC:LIM:LOW 35\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:LIM:LOW?\n", "35\n");
        send_and_expect(&ch, &cap, "SENS:MIC:LIM:HIGH 65\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:LIM:HIGH?\n", "65\n");
        send_and_expect(&ch, &cap, "SENS:MIC:LIM:LOW 65\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SENS:MIC:HYST 3\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:HYST?\n", "3\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DWEL 250\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:DWEL?\n", "250\n");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT?\n", "1\n");
        /* Feed sample past settle period in mock */
        t3_mic_update(&mock.mic, 50, t3_time_uptime_ms(&mock.time_st, mock.now_raw_ms) + 500ULL, NULL);
        send_and_expect(&ch, &cap, "MEAS:MIC:LEV?\n", "50\n");
        send_and_expect(&ch, &cap, "MEAS:MIC:ZONE?\n", "MID\n");
        send_and_expect(&ch, &cap, "SENS:MIC:STATus?\n",
                        "STATE=ON,ZONE=MID,LEV=50,GAIN=5,LOW=35,HIGH=65,HYST=3,DWELL=250,TRANS=0,SR=16000,DCC=8,FFT=256/HANN\n");
        /* *RST must disable opt-in mic */
        send_and_expect(&ch, &cap, "*RST\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT?\n", "0\n");
        send_and_expect(&ch, &cap, "MEAS:MIC:ZONE?\n", "OFF\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 22. v0.4 P6: SC7A20 full-scale ranges (2/4/8/16g), threshold clamping, drop-first-window,
     *     BR35 mic gain (0..6) re-seed with 0 MIC_* transitions, and MEAS:VIB:ACCel? */
    {
        t3_vib_state_t vr;
        t3_vib_init(&vr);
        uint8_t clamped = 0;
        assert(t3_vib_set_range(&vr, 3, &clamped) == -222);
        assert(t3_vib_set_range(&vr, 8, &clamped) == 0 && clamped == 0U && vr.range_g == 8U);
        assert(t3_vib_set_threshold(&vr, 8001) == -222);
        assert(t3_vib_set_threshold(&vr, 3500) == 0 && vr.threshold_mg == 3500U);
        /* Lowering range from 8g -> 2g clamps THR 3500 -> 2000 mg */
        assert(t3_vib_set_range(&vr, 2, &clamped) == 0 && clamped == 1U && vr.threshold_mg == 2000U);

        /* P6 cond 1: range switch while streaming drops first window BEFORE seeding LPF
         * so even a huge +8656 mg stale-scale sample at index 0 cannot poison window #2 */
        t3_vib_set_threshold(&vr, 50);
        t3_vib_set_enabled(&vr, 1, 30000ULL);
        t3_vib_xyz_t step_b[40], quiet_b[40];
        for (int i = 0; i < 40; i++) {
            step_b[i].ax = (i & 1) ? 1500 : -1500; step_b[i].ay = 0; step_b[i].az = 1000;
            quiet_b[i].ax = 0; quiet_b[i].ay = 0; quiet_b[i].az = 1000;
        }
        step_b[0].ax = 0; step_b[0].ay = 0; step_b[0].az = 8656;
        t3_vib_events_t vev;
        t3_vib_xyz_t vmean;
        assert(t3_vib_set_range(&vr, 16, &clamped) == 0);
        t3_vib_process_batch(&vr, step_b, 40, 0, 0, 30100ULL, &vmean, &vev);
        assert(vev.flags == 0U && vr.active == 0U && vr.lpf_seeded == 0U);
        t3_vib_process_batch(&vr, quiet_b, 40, 0, 0, 30200ULL, &vmean, &vev);
        assert(vev.flags == 0U && vr.active == 0U && vr.last_rms_mg == 0U && vr.last_peak_mg == 0U);
        g_pass++;

        /* P6 cond 3: mic gain change while enabled re-seeds after 400 ms with 0 MIC_* events */
        t3_mic_state_t mg;
        t3_mic_init(&mg);
        assert(t3_mic_set_gain(&mg, -1, 40000ULL) == -222);
        assert(t3_mic_set_gain(&mg, 6, 40000ULL) == -222);
        t3_mic_set_enabled(&mg, 1, 40000ULL);
        t3_mic_event_t mev;
        assert(t3_mic_update(&mg, 30, 40450ULL, &mev) == 0 && mg.zone == T3_MIC_ZONE_LOW);
        /* Step gain -> level jumps from 30 (LOW) to 85 (HIGH); must re-seed with ZERO event */
        assert(t3_mic_set_gain(&mg, 2, 40500ULL) == 0 && mg.gain == 2U);
        assert(t3_mic_update(&mg, 85, 40850ULL, &mev) == 0); /* still settling (<400ms) */
        assert(t3_mic_update(&mg, 85, 40950ULL, &mev) == 0 && mev.changed == 0U);
        assert(mg.zone == T3_MIC_ZONE_HIGH && mg.transitions == 0U);
        g_pass++;

        /* SCPI SENS:VIB:RANGe, MEAS:VIB:ACCel?, SENS:MIC:GAIN */
        send_and_expect(&ch, &cap, "SENS:VIB:RANG?\n", "2\n");
        send_and_expect(&ch, &cap, "SENS:VIB:RANG 16\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:RANG?\n", "16\n");
        send_and_expect(&ch, &cap, "SENS:VIB:THR 12000\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:THR?\n", "12000\n");
        send_and_expect(&ch, &cap, "SENS:VIB:RANG 4\n", "");
        send_and_expect(&ch, &cap, "SENS:VIB:THR?\n", "4000\n"); /* auto-clamped */
        send_and_expect(&ch, &cap, "SENS:VIB:THR 4001\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&ch, &cap, "SENS:VIB:RANG 3\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        mock.snap.accel_valid = 1;
        mock.snap.accel_x = 0; mock.snap.accel_y = 600; mock.snap.accel_z = 800;
        send_and_expect(&ch, &cap, "MEAS:VIB:ACC?\n", "0,600,800,1000\n");
        send_and_expect(&ch, &cap, "SENS:MIC:GAIN?\n", "5\n");
        send_and_expect(&ch, &cap, "SENS:MIC:GAIN 3\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:GAIN?\n", "3\n");
        send_and_expect(&ch, &cap, "SENS:MIC:GAIN 6\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        /* Read-only DIAG:MIC:REGS? succeeds while locked */
        send_and_expect(&ch, &cap, "DIAG:MIC:REGS?\n", "ADA_CON0=0x00000000,ADA_CON1=0x03000000,PGA=3,BIT24=0\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 23. v0.5 P1: Pure-C Radix-2 integer FFT (64/128/256/512), Hann sidelobe suppression,
     *     v0.4 vs v0.5 dBrel continuity (<= +-2 dB), SRATe/DCC/FFT SCPI commands,
     *     rate-switch re-seed (0 MIC_*), MEAS:MIC:FREQ?/SPEC? error codes & DIAGS gates */
    {
        static const uint16_t k_sizes[4] = {64U, 128U, 256U, 512U};
        t3_fft_work_t work;
        t3_fft_result_t res;
        int16_t pcm[512];

        /* 23a. Synthetic sine accuracy across all 4 FFT sizes & multiple sample rates (<= 0.5 bin) */
        const uint16_t fs_list[2] = {16000U, 48000U};
        const double   f_list[2]  = {1250.0, 5625.0};
        for (int fi = 0; fi < 2; fi++) {
            uint16_t fs = fs_list[fi];
            double target_hz = f_list[fi];
            for (int si = 0; si < 4; si++) {
                uint16_t n = k_sizes[si];
                for (uint16_t i = 0; i < n; i++) {
                    double s = 12000.0 * sin(2.0 * 3.14159265358979323846 * target_hz * (double)i / (double)fs);
                    pcm[i] = (int16_t)(s + 500.0); /* include +500 DC offset to verify DC removal */
                }
                memset(&res, 0, sizeof(res));
                assert(t3_fft_compute(pcm, n, fs, (uint8_t)T3_FFT_WIN_HANN, &work, &res) == 0);
                assert(res.valid == 1U && res.fft_size == n && res.sample_rate == fs);
                double bin_hz = (double)fs / (double)n;
                double meas_hz = (double)res.peak_hz_deci / 10.0;
                double err_bins = fabs(meas_hz - target_hz) / bin_hz;
                assert(err_bins <= 0.5);
                uint8_t dbr = t3_fft_compute_dbrel(pcm, n);
                assert(dbr >= 90U && dbr <= 98U);
                g_pass++;
            }
        }

        /* 23b. Hann sidelobe suppression vs RECT on off-bin (half-bin) tone */
        {
            uint16_t fs = 16000U, n = 256U;
            double f_half = 16.5 * ((double)fs / (double)n); /* 1031.25 Hz: worst-case leakage */
            for (uint16_t i = 0; i < n; i++) {
                pcm[i] = (int16_t)(16000.0 * sin(2.0 * 3.14159265358979323846 * f_half * (double)i / (double)fs));
            }
            t3_fft_result_t r_rect, r_hann;
            memset(&r_rect, 0, sizeof(r_rect));
            memset(&r_hann, 0, sizeof(r_hann));
            assert(t3_fft_compute(pcm, n, fs, (uint8_t)T3_FFT_WIN_RECT, &work, &r_rect) == 0);
            float rect_far = sqrtf((float)work.mag_sq[40]) * work.mag_scale; /* far from bin 16.5 */
            assert(t3_fft_compute(pcm, n, fs, (uint8_t)T3_FFT_WIN_HANN, &work, &r_hann) == 0);
            float hann_far = sqrtf((float)work.mag_sq[40]) * work.mag_scale;
            assert(hann_far < rect_far * 0.1f); /* > 20 dB lower far sidelobe under Hann */
            g_pass++;
        }

        /* 23c. C5: v0.4 4x-decimated (64-pt) vs v0.5 un-decimated (256-pt) dBrel within +-2 dB */
        {
            int16_t full256[256];
            int16_t dec64[64];
            /* Multi-tone voice-band signal (350 Hz + 820 Hz + 1450 Hz) + deterministic noise */
            uint32_t lfsr = 0x12345678U;
            for (int i = 0; i < 256; i++) {
                lfsr = lfsr * 1664525U + 1013904223U;
                double noise = (double)((int16_t)(lfsr >> 16)) * 0.02;
                double sig = 1200.0 * sin(2.0 * 3.14159265358979323846 * 350.0 * i / 16000.0)
                           +  800.0 * sin(2.0 * 3.14159265358979323846 * 820.0 * i / 16000.0)
                           +  500.0 * sin(2.0 * 3.14159265358979323846 * 1450.0 * i / 16000.0)
                           + noise;
                full256[i] = (int16_t)sig;
            }
            for (int i = 0; i < 64; i++) {
                dec64[i] = full256[i * 4];
            }
            uint8_t db_v4 = t3_fft_compute_dbrel(dec64, 64);
            uint8_t db_v5 = t3_fft_compute_dbrel(full256, 256);
            int diff = (int)db_v5 - (int)db_v4;
            assert(diff >= -2 && diff <= 2);
            g_pass++;
        }

        /* 23d. C2: pure-C rate-switch re-seed with 0 MIC_* transition events */
        {
            t3_mic_state_t ms;
            t3_mic_init(&ms);
            assert(ms.sample_rate == 16000U && ms.dcc == 8U && ms.fft_size == 256U && ms.fft_window == 1U);
            assert(t3_mic_set_srate(&ms, 10000, 1000ULL) == -222);
            assert(t3_mic_set_srate(&ms, 96000, 1000ULL) == -222);
            assert(t3_mic_set_dcc(&ms, -1) == -222 && t3_mic_set_dcc(&ms, 16) == -222);
            assert(t3_mic_set_fft_size(&ms, 100) == -222 && t3_mic_set_fft_size(&ms, 1024) == -222);
            t3_mic_set_enabled(&ms, 1, 50000ULL);
            t3_mic_event_t mev;
            assert(t3_mic_update(&ms, 25, 50450ULL, &mev) == 0 && ms.zone == T3_MIC_ZONE_LOW);
            assert(t3_mic_set_srate(&ms, 48000, 50500ULL) == 0 && ms.sample_rate == 48000U);
            assert(t3_mic_update(&ms, 90, 50850ULL, &mev) == 0 && ms.seeded == 0U);
            assert(t3_mic_update(&ms, 90, 50950ULL, &mev) == 0 && mev.changed == 0U);
            assert(ms.zone == T3_MIC_ZONE_HIGH && ms.transitions == 0U);
            g_pass++;
        }

        /* 23e. SCPI SENS:MIC:SRATe/DCC/FFT:SIZE/FFT:WINDow + MEAS:MIC:FREQ?/SPEC? */
        send_and_expect(&ch, &cap, "SENS:MIC:STAT OFF\n", "");
        send_and_expect(&ch, &cap, "MEAS:MIC:FREQ?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "MEAS:MIC:SPEC?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

        send_and_expect(&ch, &cap, "SENS:MIC:SRAT?\n", "16000\n");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 48000\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT?\n", "48000\n");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 44100\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT?\n", "44100\n");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 12345\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");

        send_and_expect(&ch, &cap, "SENS:MIC:DCC?\n", "8\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC 0\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC?\n", "0\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC 15\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC?\n", "15\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC 16\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");

        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE?\n", "256\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE 512\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE?\n", "512\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE 100\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");

        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND?\n", "HANN\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND RECT\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND?\n", "RECT\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND HANN\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND?\n", "HANN\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND BLACKMAN\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");

        /* Populate synthetic 1000 Hz tone into mock FFT result and verify MEAS:MIC:FREQ? & SPEC? */
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 16000\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
        for (uint16_t i = 0; i < 256U; i++) {
            pcm[i] = (int16_t)(10000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 16000.0));
        }
        assert(t3_fft_compute(pcm, 256U, 16000U, (uint8_t)T3_FFT_WIN_HANN, &work, &mock.mic_fft_res) == 0);
        send_and_expect(&ch, &cap, "MEAS:MIC:FREQ?\n", "1000.0\n");

        cap.len = 0; cap.buf[0] = '\0';
        t3_scpi_chan_feed(&ch, (const uint8_t *)"MEAS:MIC:SPEC?\n", 15);
        int commas = 0;
        for (size_t i = 0; i < cap.len; i++) {
            if (cap.buf[i] == ',') commas++;
        }
        assert(commas == 31); /* exact 32 CSV bands */
        g_pass++;

        /* Timeout simulation -> -200, no stale reply */
        mock.mic_fft_fail_rc = -200;
        send_and_expect(&ch, &cap, "MEAS:MIC:FREQ?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
        mock.mic_fft_fail_rc = 0;

        /* *RST resets SRATe/DCC/FFT/STAT cleanly through serialized setters (P1-06) */
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 48000\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC 12\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE 512\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND RECT\n", "");
        send_and_expect(&ch, &cap, "*RST\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT?\n", "0\n");
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT?\n", "16000\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC?\n", "8\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE?\n", "256\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:WIND?\n", "HANN\n");

        /* 23f. Full-scale adversarial FFT patterns across all N (64..512) & RECT/HANN (Nit #1) */
        for (int si = 0; si < 4; si++) {
            uint16_t n = k_sizes[si];
            for (int win = 0; win <= 1; win++) {
                for (int pat = 0; pat < 6; pat++) {
                    uint32_t rng = 0xCAFEBABEU ^ ((uint32_t)n << 4) ^ (uint32_t)pat;
                    for (uint16_t i = 0; i < n; i++) {
                        switch (pat) {
                        case 0: /* rail-to-rail Nyquist */
                            pcm[i] = (i & 1U) ? 32767 : -32768;
                            break;
                        case 1: /* one-cycle full-scale square */
                            pcm[i] = (i < (n / 2U)) ? 32767 : -32768;
                            break;
                        case 2: /* half/half step (all -32768 then all +32767) */
                            pcm[i] = (i < (n / 2U)) ? -32768 : 32767;
                            break;
                        case 3: /* 37-cycle full-scale sine (wraps safely) */
                            pcm[i] = (int16_t)(32767.0 * sin(2.0 * 3.14159265358979323846 * 37.0 * (double)i / (double)n));
                            break;
                        case 4: /* full-scale deterministic random */
                            rng = rng * 1664525U + 1013904223U;
                            pcm[i] = (int16_t)(rng >> 16);
                            break;
                        default: /* single rail impulse */
                            pcm[i] = (i == 0U) ? -32768 : 0;
                            break;
                        }
                    }
                    memset(&res, 0, sizeof(res));
                    assert(t3_fft_compute(pcm, n, 48000U, (uint8_t)win, &work, &res) == 0);
                    assert(res.valid == 1U && t3_fft_compute_dbrel(pcm, n) <= 105U);
                    for (uint32_t b = 0U; b < T3_FFT_BINS_DISPLAY; b++) {
                        assert(res.bins64[b] <= 100U);
                    }
                }
            }
            g_pass++;
        }

        send_and_expect(&ch, &cap, "DIAG:MIC:PREG 1\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:MIC:WAKE ON\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:MIC:BENCH?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:DCACHE:FILL?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:DCACHE:CHECK?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
        send_and_expect(&ch, &cap, "DIAG:MIC:PREG 1\n", "");
        assert(mock.diag_mic_preg == 1U);
        send_and_expect(&ch, &cap, "DIAG:MIC:WAKE ON\n", "");
        assert(mock.diag_mic_wake == 1U);
        cap.len = 0; cap.buf[0] = '\0';
        t3_scpi_chan_feed(&ch, (const uint8_t *)"DIAG:MIC:BENCH?\n", 16);
        assert(strstr(cap.buf, "FFT_US=") != NULL && strstr(cap.buf, "WAKE=") != NULL);
        g_pass++;
        send_and_expect(&ch, &cap, "DIAG:DCACHE:FILL?\n", "ADDR=0x00374208,LEN=8192\n");
        send_and_expect(&ch, &cap, "DIAG:DCACHE:CHECK?\n", "OK,ADDR=0x00374208,LEN=8192,BAD=0\n");
        send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 24. Shipped scpiCHAN_MAX=1 verify (P2 Nit #1) & P2-01 REC ARM state machine + reason codes */
    {
        assert(scpiCHAN_MAX == 1);
        g_pass++;

        t3_rec_arm_t arm;
        uint32_t rem = 99U;
        uint8_t exp = 99U;
        t3_rec_arm_init(&arm);
        assert(t3_rec_arm_check(&arm, 1000U, &rem, &exp) == 0U && rem == 0U && exp == 0U);
        /* Disarm while already disarmed -> 0 (no duplicate REC_DISARM log) */
        assert(t3_rec_arm_disarm(&arm) == 0);

        /* Reason 0: TAP arm & disarm */
        assert(T3_REC_ARM_REASON_TAP == 0);
        assert(t3_rec_arm_set(&arm, 10000U) == 1);
        assert(t3_rec_arm_set(&arm, 10500U) == 0); /* already armed */
        assert(t3_rec_arm_check(&arm, 10500U + 60000U, &rem, &exp) == 1U && rem == 1740U && exp == 0U);
        assert(t3_rec_arm_disarm(&arm) == 1);
        assert(t3_rec_arm_disarm(&arm) == 0);

        /* Reason 1: BLE disconnect immediate disarm */
        assert(T3_REC_ARM_REASON_BLE_DISC == 1);
        assert(t3_rec_arm_set(&arm, 20000U) == 1);
        assert(t3_rec_arm_disarm(&arm) == 1);
        assert(t3_rec_arm_check(&arm, 20050U, &rem, &exp) == 0U && exp == 0U);

        /* Reason 2: *RST disarm */
        assert(T3_REC_ARM_REASON_RST == 2);
        assert(t3_rec_arm_set(&arm, 30000U) == 1);
        assert(t3_rec_arm_disarm(&arm) == 1);

        /* Reason 3: 30-min lazy expiry fires exp=1 ONCE (handles u32 wrap too) */
        assert(T3_REC_ARM_REASON_EXPIRY == 3);
        uint32_t t0 = 0xFFFF0000U;
        assert(t3_rec_arm_set(&arm, t0) == 1);
        assert(t3_rec_arm_check(&arm, t0 + T3_REC_ARM_TIMEOUT_MS - 1U, &rem, &exp) == 1U && exp == 0U);
        assert(t3_rec_arm_check(&arm, t0 + T3_REC_ARM_TIMEOUT_MS, &rem, &exp) == 0U && rem == 0U && exp == 1U);
        /* Subsequent check must NOT re-fire expired */
        assert(t3_rec_arm_check(&arm, t0 + T3_REC_ARM_TIMEOUT_MS + 1000U, &rem, &exp) == 0U && exp == 0U);
        g_pass++;
    }

    /* 25. v0.5 P3: CRC-16/CCITT-FALSE, IMA-ADPCM SNR, T3A1 framing, SPSC ring, TXQ, SCPI AUDio:* */
    {
        /* 25a. CRC-16/CCITT-FALSE check vector ("123456789" -> 0x29B1) */
        const uint8_t chk[] = "123456789";
        assert(t3_crc16_ccitt_false(chk, 9U) == 0x29B1U);
        /* Split update matches single-shot */
        uint16_t c1 = t3_crc16_ccitt_false(chk, 4U);
        uint16_t c2 = t3_crc16_ccitt_false_update(c1, chk + 4, 5U);
        assert(c2 == 0x29B1U);
        g_pass++;

        /* 25b. IMA-ADPCM round-trip SNR > 35 dB (1 kHz + multi-tone @ 44.1 kHz, plus 440 Hz @ 16 kHz) */
        int16_t src1k[T3_AUD_CAP_ADPCM_BLOCK_SMP];
        int16_t srcmt[T3_AUD_CAP_ADPCM_BLOCK_SMP];
        int16_t src16k[T3_AUD_CAP_ADPCM_BLOCK_SMP];
        int16_t dec[T3_AUD_CAP_ADPCM_BLOCK_SMP];
        uint8_t enc[T3_AUD_CAP_DATA_PAYLOAD_MAX];
        for (uint16_t i = 0U; i < T3_AUD_CAP_ADPCM_BLOCK_SMP; i++) {
            double t44 = (double)i / 44100.0;
            double t16 = (double)i / 16000.0;
            src1k[i]  = (int16_t)(24000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * t44));
            srcmt[i]  = (int16_t)(9000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 * t44) +
                                  7000.0 * sin(2.0 * 3.14159265358979323846 * 880.0 * t44) +
                                  5000.0 * sin(2.0 * 3.14159265358979323846 * 1320.0 * t44));
            src16k[i] = (int16_t)(24000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 * t16));
        }
        const int16_t *sigs[3] = { src1k, srcmt, src16k };
        for (int s = 0; s < 3; s++) {
            uint16_t elen = t3_ima_encode_block(sigs[s], T3_AUD_CAP_ADPCM_BLOCK_SMP, enc, sizeof(enc));
            assert(elen == T3_AUD_CAP_DATA_PAYLOAD_MAX); /* 4 + 220 = 224 B */
            uint16_t dcnt = t3_ima_decode_block(enc, elen, dec, T3_AUD_CAP_ADPCM_BLOCK_SMP);
            assert(dcnt == T3_AUD_CAP_ADPCM_BLOCK_SMP);
            assert(dec[0] == sigs[s][0]);
            double sig_p = 0.0, err_p = 0.0;
            for (uint16_t i = 0U; i < dcnt; i++) {
                double sv = (double)sigs[s][i];
                double ev = (double)dec[i] - sv;
                sig_p += sv * sv;
                err_p += ev * ev;
            }
            double snr_db = 10.0 * log10(sig_p / (err_p + 1e-9));
            assert(snr_db > 35.0);
        }
        g_pass++;

        /* 25c. Per-packet independent ADPCM decode across a dropped packet (C6) */
        uint8_t pkt0[T3_AUD_CAP_PKT_SIZE], pkt2[T3_AUD_CAP_PKT_SIZE];
        uint16_t e0 = t3_ima_encode_block(src1k, T3_AUD_CAP_ADPCM_BLOCK_SMP, enc, sizeof(enc));
        uint16_t p0len = t3_aud_pack_data(pkt0, sizeof(pkt0), 65535U, 1U,
                                          T3_AUD_FLAG_START | T3_AUD_FLAG_CODEC_ADPCM,
                                          16000U, enc, e0);
        assert(p0len == T3_AUD_CAP_PKT_SIZE);
        /* Drop seq=0; send seq=1 (u16 wrap!) with DROPPED_BEFORE */
        uint16_t e2 = t3_ima_encode_block(srcmt, T3_AUD_CAP_ADPCM_BLOCK_SMP, enc, sizeof(enc));
        uint16_t p2len = t3_aud_pack_data(pkt2, sizeof(pkt2), 1U, 1U,
                                          T3_AUD_FLAG_DROPPED_BEFORE | T3_AUD_FLAG_CODEC_ADPCM,
                                          16000U, enc, e2);
        assert(p2len == T3_AUD_CAP_PKT_SIZE);
        uint16_t vseq = 0, vsr = 0, vplen = 0;
        uint8_t vsess = 0, vfl = 0;
        assert(t3_aud_verify_packet(pkt0, p0len, &vseq, &vsess, &vfl, &vsr, &vplen) == 0);
        assert(vseq == 65535U && vsess == 1U && (vfl & T3_AUD_FLAG_START) && vsr == 16000U && vplen == 224U);
        assert(t3_aud_verify_packet(pkt2, p2len, &vseq, &vsess, &vfl, &vsr, &vplen) == 0);
        assert(vseq == 1U && (vfl & T3_AUD_FLAG_DROPPED_BEFORE));
        /* Independent decode of pkt2 without pkt1 succeeds cleanly */
        assert(t3_ima_decode_block(pkt2 + T3_AUD_CAP_HDR_LEN, vplen, dec, T3_AUD_CAP_ADPCM_BLOCK_SMP) == T3_AUD_CAP_ADPCM_BLOCK_SMP);
        assert(dec[0] == srcmt[0]);
        /* Bit-flip rejected by CRC-16 */
        pkt2[20] ^= 0x01U;
        assert(t3_aud_verify_packet(pkt2, p2len, NULL, NULL, NULL, NULL, NULL) == -4);
        g_pass++;

        /* 25d. END / ABORT trailer strictly 4 B total_samples regardless of codec bit (R2-5) */
        uint8_t tr[T3_AUD_CAP_TRAILER_LEN];
        uint16_t tlen = t3_aud_pack_trailer(tr, 2U, 1U,
                                            T3_AUD_FLAG_END | T3_AUD_FLAG_ABORT | T3_AUD_FLAG_CODEC_ADPCM,
                                            16000U, 80000U);
        assert(tlen == T3_AUD_CAP_TRAILER_LEN);
        assert(t3_aud_verify_packet(tr, tlen, &vseq, &vsess, &vfl, &vsr, &vplen) == 0);
        assert(vplen == 4U && (vfl & T3_AUD_FLAG_END) && (vfl & T3_AUD_FLAG_ABORT) && (vfl & T3_AUD_FLAG_CODEC_ADPCM));
        uint32_t tot_s = (uint32_t)tr[14] | ((uint32_t)tr[15] << 8) |
                         ((uint32_t)tr[16] << 16) | ((uint32_t)tr[17] << 24);
        assert(tot_s == 80000U);
        g_pass++;

        /* 25e. Reserved END/ABORT TX slot never dropped under full TX queue (R3-4) */
        t3_aud_pkt_slot_t qslots[T3_AUD_CAP_TX_Q_CAP];
        t3_aud_txq_t txq;
        t3_aud_txq_init(&txq, qslots, T3_AUD_CAP_TX_Q_CAP);
        for (uint16_t i = 0U; i < T3_AUD_CAP_TX_Q_CAP; i++) {
            assert(t3_aud_txq_push_data(&txq, pkt0, p0len) == 1);
        }
        /* Queue full: 17th data packet drops & sets drop_sticky */
        assert(t3_aud_txq_push_data(&txq, pkt0, p0len) == 0);
        assert(txq.tx_drops == 1U && txq.drop_sticky == 1U);
        /* Reserved trailer still accepted! */
        t3_aud_txq_set_trailer(&txq, tr);
        uint8_t out_p[T3_AUD_CAP_PKT_SIZE];
        uint8_t is_tr = 0U;
        for (uint16_t i = 0U; i < T3_AUD_CAP_TX_Q_CAP; i++) {
            assert(t3_aud_txq_pop(&txq, out_p, sizeof(out_p), &is_tr) == p0len && is_tr == 0U);
        }
        assert(t3_aud_txq_pop(&txq, out_p, sizeof(out_p), &is_tr) == T3_AUD_CAP_TRAILER_LEN && is_tr == 1U);
        assert(memcmp(out_p, tr, T3_AUD_CAP_TRAILER_LEN) == 0);
        assert(t3_aud_txq_pop(&txq, out_p, sizeof(out_p), &is_tr) == 0U);
        g_pass++;

        /* 25f. SPSC PCM ring: 1,000x start/stop lifetime (R3-3) + N-blocks-per-single-wake drain (P1-R2) */
        static int16_t r_back[T3_AUD_CAP_RING_SAMPLES];
        t3_pcm_ring_t ring;
        t3_pcm_ring_init(&ring, r_back, T3_AUD_CAP_RING_SAMPLES);
        int16_t blk256[256];
        int16_t pop256[256];
        for (int iter = 0; iter < 1000; iter++) {
            assert(t3_pcm_ring_push_isr(&ring, blk256, 256U) == 0); /* stopped -> ignored */
            t3_pcm_ring_start(&ring);
            for (int k = 0; k < 256; k++) blk256[k] = (int16_t)(iter + k);
            assert(t3_pcm_ring_push_isr(&ring, blk256, 256U) == 1);
            assert(t3_pcm_ring_pop(&ring, pop256, 256U) == 256U);
            assert(pop256[0] == (int16_t)iter && pop256[255] == (int16_t)(iter + 255));
            t3_pcm_ring_stop(&ring);
            assert(t3_pcm_ring_push_isr(&ring, blk256, 256U) == 0);
        }
        /* N=8 coalesced blocks pushed before single consumer wake -> drain until empty */
        t3_pcm_ring_start(&ring);
        for (int b = 0; b < 8; b++) {
            for (int k = 0; k < 256; k++) blk256[k] = (int16_t)(b * 1000 + k);
            assert(t3_pcm_ring_push_isr(&ring, blk256, 256U) == 1);
        }
        assert(ring.hwm == 2048U && ring.overruns == 0U);
        uint32_t drained = 0U, got_n = 0U;
        while ((got_n = t3_pcm_ring_pop(&ring, pop256, 256U)) > 0U) {
            int b = (int)(drained / 256U);
            assert(pop256[0] == (int16_t)(b * 1000) && pop256[255] == (int16_t)(b * 1000 + 255));
            drained += got_n;
        }
        assert(drained == 2048U && t3_pcm_ring_used(&ring) == 0U);
        /* Overrun + HWM check */
        for (int b = 0; b < 17; b++) {
            int ok = t3_pcm_ring_push_isr(&ring, blk256, 256U);
            if (b < 16) assert(ok == 1);
            else        assert(ok == 0);
        }
        assert(ring.hwm == 4096U && ring.overruns == 1U && ring.drop_sticky == 1U);
        t3_pcm_ring_stop(&ring);
        g_pass++;

        /* 25g. Start validation: C1 arm, C6 MTU, C3 ONESHOT cap & heap floor, C7 STREAM ceiling & 300s */
        t3_aud_cap_cfg_t acfg;
        t3_aud_cap_cfg_init(&acfg);
        uint32_t ab = 0U, tsmp = 0U;
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 0, 1, 517, 91904, 12000, &ab, &tsmp) == -221); /* unarmed */
        assert(t3_aud_cap_validate_start(&acfg, 0, 16000, 1, 1, 517, 91904, 12000, &ab, &tsmp) == -221); /* mic off */
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 0, 517, 91904, 12000, &ab, &tsmp) == -221); /* cccd off */
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 1, 23,  91904, 12000, &ab, &tsmp) == -221); /* MTU too small */
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 1, 517, 40000, 12000, &ab, &tsmp) == -200); /* < 32 KiB floor */
        acfg.duration_ms = 6500U;
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 1, 517, 91904, 12000, &ab, &tsmp) == 0);
        assert(ab <= T3_AUD_CAP_MAX_BYTES && tsmp == 104000U);
        acfg.duration_ms = 7000U; /* exceeds 53,248 B at 16 kHz ADPCM */
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 1, 517, 91904, 12000, &ab, &tsmp) == -222);
        acfg.mode = T3_AUD_MODE_STREAM;
        acfg.codec = T3_AUD_CODEC_ADPCM;
        assert(t3_aud_cap_validate_start(&acfg, 1, 16000, 1, 1, 517, 91904, 14000, &ab, &tsmp) == 0);
        assert(tsmp == 16000U * 300U); /* 300 s STREAM safety ceiling */
        assert(t3_aud_cap_validate_start(&acfg, 1, 24000, 1, 1, 517, 91904, 14000, &ab, &tsmp) == 0); /* 24 kHz ADPCM 12.95 KB/s <= 14 KB/s */
        assert(t3_aud_cap_validate_start(&acfg, 1, 32000, 1, 1, 517, 91904, 14000, &ab, &tsmp) == -221); /* 32 kHz ADPCM 17.27 KB/s > 14 KB/s */
        acfg.codec = T3_AUD_CODEC_PCM16;
        assert(t3_aud_cap_validate_start(&acfg, 1, 8000, 1, 1, 517, 91904, 14000, &ab, &tsmp) == -221); /* 8 kHz PCM16 17.0 KB/s > 14 KB/s */
        g_pass++;

        /* 25h. SCPI AUDio:CAPture:* commands, C2 capture-active lock & Release -113 DIAGS gates */
        mock.snap.heap_free_b = 91904U;
        mock.ble.mtu          = 517U;
        mock.aud_cccd_en      = 1U;
        send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:MODE?\n", "ONESHOT\n");
        send_and_expect(&ch, &cap, "AUD:CAP:FORM?\n", "ADPCM\n");
        send_and_expect(&ch, &cap, "AUD:CAP:DUR?\n", "5000\n");
        send_and_expect(&ch, &cap, "AUD:CAP:DUR 6500\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:DUR?\n", "6500\n");
        send_and_expect(&ch, &cap, "AUD:CAP:DUR 7000\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        /* Unarmed STARt -> -221 */
        mock.aud_armed = 0U;
        send_and_expect(&ch, &cap, "AUD:CAP:STAR\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        /* Armed STARt -> OK */
        mock.aud_armed = 1U;
        send_and_expect(&ch, &cap, "AUD:CAP:STAR\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:STAT?\n", "REC,ONESHOT,ADPCM,16000,1,1800,0,0,0,0\n");
        /* C2 capture-active lock: SRATe, FFT:SIZE, GAIN, MIC OFF -> -221; DCC allowed */
        send_and_expect(&ch, &cap, "SENS:MIC:SRAT 32000\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SENS:MIC:FFT:SIZE 512\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SENS:MIC:GAIN 10\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SENS:MIC:STAT OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC 8\n", "");
        send_and_expect(&ch, &cap, "SENS:MIC:DCC?\n", "8\n");
        send_and_expect(&ch, &cap, "AUD:CAP:STOP\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:STAT?\n", "IDLE,ONESHOT,ADPCM,16000,1,1800,0,0,0,0\n");
        send_and_expect(&ch, &cap, "AUD:CAP:MODE STREAM\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:MODE?\n", "STREAM\n");
        send_and_expect(&ch, &cap, "AUD:CAP:FORM PCM16\n", "");
        send_and_expect(&ch, &cap, "AUD:CAP:FORM?\n", "PCM16\n");
        send_and_expect(&ch, &cap, "AUD:CAP:MODE BOGUS\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
        send_and_expect(&ch, &cap, "DIAG:MIC:BL 100\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:AUD:BENCH 238,5000\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:AUD:DROP\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ch, &cap, "DIAG:AUD:EXPIRE\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        /* Read-only DIAG:AUD:BENCH? works while locked */
        cap.len = 0; cap.buf[0] = '\0';
        t3_scpi_chan_feed(&ch, (const uint8_t *)"DIAG:AUD:BENCH?\n", 16);
        assert(strstr(cap.buf, "KBPS=") != NULL);
        send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
        send_and_expect(&ch, &cap, "DIAG:MIC:BL 100\n", "");
        assert(mock.diag_mic_bl == 100U);
        send_and_expect(&ch, &cap, "DIAG:AUD:BENCH 238,5000\n", "");
        send_and_expect(&ch, &cap, "DIAG:AUD:DROP\n", "");
        assert(mock.diag_aud_drops == 1U);
        send_and_expect(&ch, &cap, "DIAG:AUD:EXPIRE\n", "");
        assert(mock.diag_aud_expires == 1U && mock.aud_armed == 0U);
        send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 26. Tier 1-C: NTC open/short fault (-241) and sensor init failure sequence checks */
    {
        /* NTC fault: temp_valid=0 -> MEAS:TEMP? and FETCh? both queue -241; MEAS:VOLT? still OK */
        mock.snap.temp_valid = 0U;
        mock.snap.temp_deci_c = -300;
        send_and_expect(&ch, &cap, "MEAS:TEMP?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");
        send_and_expect(&ch, &cap, "FETCh?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");
        send_and_expect(&ch, &cap, "MEAS:VOLT?\n", "5.012345\n");
        mock.snap.temp_valid = 1U;
        mock.snap.temp_deci_c = 285;
        send_and_expect(&ch, &cap, "MEAS:TEMP?\n", "28.5\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;

        /* Sensor init sequence: partial failure at step 0, middle, or last MUST leave inited==0 */
        static const t3_reg_init_step_t steps[4] = {
            { 0x06U, 0x08U, 5U },
            { 0x06U, 0x80U, 0U },
            { 0x07U, 0x08U, 0U },
            { 0x06U, 0x13U, 20U },
        };
        for (int fail_idx = 0; fail_idx < 4; fail_idx++) {
            uint8_t inited = 0U;
            mock_init_seq_t ms = { .fail_at = fail_idx, .calls = 0, .delays = 0 };
            assert(t3_sensor_run_init_seq(steps, 4U, mock_init_write, mock_init_delay, &ms, &inited) == -1);
            assert(inited == 0U);
            assert(ms.calls == fail_idx + 1);
        }
        /* Full success sets inited==1 after all 4 writes */
        {
            uint8_t inited = 0U;
            mock_init_seq_t ms = { .fail_at = -1, .calls = 0, .delays = 0 };
            assert(t3_sensor_run_init_seq(steps, 4U, mock_init_write, mock_init_delay, &ms, &inited) == 0);
            assert(inited == 1U);
            assert(ms.calls == 4);
        }
        g_pass++;
    }

    /* 26b. Board detection: failed probes are UNKNOWN, retried, then warned about while AUTO is used */
    {
        mock_board_bus_t bus = { .bmp_id_ok = 1, .bmp_ack = 1, .ens_ack = 0 };
        assert(mock_identify(&bus) == T3_BOARD_BMP280);
        bus.bmp_id_ok = 0; /* ID read failed on a BMP280 board: not a confirmed ENS220 */
        assert(mock_identify(&bus) == T3_BOARD_UNKNOWN);
        bus.bmp_ack = 0;   /* nothing answers */
        assert(mock_identify(&bus) == T3_BOARD_UNKNOWN);
        bus.ens_ack = 1;
        assert(mock_identify(&bus) == T3_BOARD_ENS220);
        bus.bmp_ack = 1;   /* SDA stuck low: every address seems to answer */
        assert(mock_identify(&bus) == T3_BOARD_UNKNOWN);

        t3_board_guard_t g = { 0U, 0U };
        assert(t3_board_guard_step(&g, T3_BOARD_BMP280, T3_I_REV_AUTO) == T3_BOARD_ACT_NONE);
        assert(t3_board_guard_step(&g, T3_BOARD_ENS220, T3_I_REV_AUTO) == T3_BOARD_ACT_NONE);
        assert(g.tries == 0U);
        for (unsigned i = 0; i < T3_BOARD_RETRY_MAX; i++) {
            assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_ON) == T3_BOARD_ACT_RETRY);
            assert(g.tries == i); /* counted only once the probe is done */
            g.tries++;
        }
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_ON) == T3_BOARD_ACT_NONE);
        /* Keeps asking until shown, then stays quiet until AUTO is chosen again */
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_AUTO) == T3_BOARD_ACT_WARN);
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_AUTO) == T3_BOARD_ACT_WARN);
        g.warned = 1U;
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_AUTO) == T3_BOARD_ACT_NONE);
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_OFF) == T3_BOARD_ACT_NONE);
        assert(t3_board_guard_step(&g, T3_BOARD_UNKNOWN, T3_I_REV_AUTO) == T3_BOARD_ACT_WARN);
        assert(t3_meas_i_dir_state(T3_BOARD_BMP280, T3_I_REV_AUTO, 0U) == T3_I_DIR_OK);
        assert(t3_meas_i_dir_state(T3_BOARD_UNKNOWN, T3_I_REV_ON, 0U) == T3_I_DIR_OK);
        assert(t3_meas_i_dir_state(T3_BOARD_UNKNOWN, T3_I_REV_AUTO, 0U) == T3_I_DIR_PENDING);
        assert(t3_meas_i_dir_state(T3_BOARD_UNKNOWN, T3_I_REV_AUTO, T3_BOARD_RETRY_MAX) == T3_I_DIR_FALLBACK);
        t3_adv_state_t adv;
        t3_adv_init(&adv);
        assert(t3_adv_show(&adv, NULL, T3_BOARD_UNK_TEXT, T3_BOARD_UNK_MS, 1U, 0U) == 0 && adv.line_cnt == 3U);
        g_pass++;
    }

    /* 27. Tier 1-D: Vibration peak-squared single-isqrt equivalence across full range + clamp */
    {
        t3_vib_state_t vst;
        t3_vib_init(&vst);
        t3_vib_set_enabled(&vst, 1U, 1000ULL);

        /* Reference per-sample integer floor-sqrt (identical to old per-sample path) */
        int32_t ref_lx = 0, ref_ly = 0, ref_lz = 0;
        uint8_t ref_seeded = 0U;
        t3_vib_xyz_t batch[T3_VIB_WIN_SAMPLES];
        const int16_t cases[4][3] = {
            { 10, -15, 1000 },       /* small */
            { 850, -620, 1400 },     /* medium */
            { 15000, -14000, 12000 },/* large */
            { 32000, -32000, 32000 } /* > 55k / saturating edge */
        };
        for (int c = 0; c < 4; c++) {
            uint16_t ref_pk = 0U;
            for (uint8_t i = 0; i < T3_VIB_WIN_SAMPLES; i++) {
                int16_t sgn = (i & 1U) ? 1 : -1;
                int16_t ax = (int16_t)(cases[c][0] * sgn);
                int16_t ay = (int16_t)(cases[c][1] * ((i % 3U == 0U) ? 1 : -1));
                int16_t az = (int16_t)((i == 17U && c == 3) ? -32768 : cases[c][2]);
                batch[i].ax = ax; batch[i].ay = ay; batch[i].az = az;
                if (!ref_seeded) {
                    ref_lx = (int32_t)ax * 256;
                    ref_ly = (int32_t)ay * 256;
                    ref_lz = (int32_t)az * 256;
                    ref_seeded = 1U;
                } else {
                    ref_lx += ((int32_t)ax * 256 - ref_lx) / 32;
                    ref_ly += ((int32_t)ay * 256 - ref_ly) / 32;
                    ref_lz += ((int32_t)az * 256 - ref_lz) / 32;
                }
                int32_t hx = (int32_t)ax - (ref_lx / 256);
                int32_t hy = (int32_t)ay - (ref_ly / 256);
                int32_t hz = (int32_t)az - (ref_lz / 256);
                uint64_t sq = (uint64_t)((int64_t)hx * hx + (int64_t)hy * hy + (int64_t)hz * hz);
                uint64_t r = (uint64_t)sqrt((double)sq);
                while ((r + 1ULL) * (r + 1ULL) <= sq) r++;
                while (r * r > sq) r--;
                if (r > 65535ULL) r = 65535ULL;
                if ((uint16_t)r > ref_pk) ref_pk = (uint16_t)r;
            }
            /* Feed in 20-sample batches (t3_vib_process_batch takes <= 32) */
            t3_vib_xyz_t mean;
            t3_vib_events_t ev;
            t3_vib_process_batch(&vst, batch, 20U, 0U, 0U, 2000ULL + (uint64_t)c * 100ULL, &mean, &ev);
            t3_vib_process_batch(&vst, batch + 20, 20U, 0U, 0U, 2050ULL + (uint64_t)c * 100ULL, &mean, &ev);
            assert(vst.last_peak_mg == ref_pk);
        }
        g_pass++;
    }

    /* 28. H1/H2: session_time_ms formatting, Q/E decade formatting, SENSe:TIME:SESSion? & reset semantics */
    {
        char buf[32], ah[16], wh[16];

        /* 28a. Session time <d>d<hh>h<mm>m<ss>s boundary cases */
        assert(t3_time_format_dhms(0ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "0d00h00m00s") == 0);
        assert(t3_time_format_dhms(59ULL * 1000ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "0d00h00m59s") == 0);
        assert(t3_time_format_dhms(3599ULL * 1000ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "0d00h59m59s") == 0);
        assert(t3_time_format_dhms(86399ULL * 1000ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "0d23h59m59s") == 0);
        assert(t3_time_format_dhms(86400ULL * 1000ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "1d00h00m00s") == 0);
        assert(t3_time_format_dhms(999ULL * 86400ULL * 1000ULL, buf, sizeof(buf)) > 0 && strcmp(buf, "999d00h00m00s") == 0);
        assert(t3_time_format_dhms((999ULL * 86400ULL + 86399ULL) * 1000ULL, buf, sizeof(buf)) > 0 &&
               strcmp(buf, "999d23h59m59s") == 0 && strlen(buf) == 13U);
        assert(t3_time_format_dhms(1500ULL * 86400ULL * 1000ULL, buf, sizeof(buf)) > 0 &&
               strcmp(buf, "999d23h59m59s") == 0);
        g_pass++;

        /* 28b. Q/E formatting at each decade: 3 decimals up to 99.999Ah / 999.999Wh, combined <= 19 chars */
        const uint64_t ah_cases[4] = {
            0ULL,
            9999ULL * 3600000ULL,
            99999ULL * 3600000ULL,
            100000ULL * 3600000ULL
        };
        const char *ah_exp[4] = { "0.000Ah", "9.999Ah", "99.999Ah", "100.00Ah" };
        for (int i = 0; i < 4; i++) {
            assert(t3_fmt_ah(ah_cases[i], ah, sizeof(ah)) > 0);
            assert(strcmp(ah, ah_exp[i]) == 0);
        }
        const uint64_t wh_cases[3] = {
            0ULL,
            999999ULL * 3600000ULL,
            1000000ULL * 3600000ULL
        };
        const char *wh_exp[3] = { "0.000Wh", "999.999Wh", "1000.00Wh" };
        for (int i = 0; i < 3; i++) {
            assert(t3_fmt_wh(wh_cases[i], wh, sizeof(wh)) > 0);
            assert(strcmp(wh, wh_exp[i]) == 0);
        }
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 3; j++) {
                assert(t3_fmt_ah(ah_cases[i], ah, sizeof(ah)) > 0);
                assert(t3_fmt_wh(wh_cases[j], wh, sizeof(wh)) > 0);
                assert(strlen(ah) + 1U + strlen(wh) <= 19U);
            }
        }
        g_pass++;

        /* 28c. SENSe:TIME:SESSion? vs SENSe:TIME?, SENS:CURR:ZERO preserves session time, SENS:ACC:RES & *RST clear it */
        mock.snap.active_time_ms  = 12345U;
        mock.snap.session_time_ms = 4320000123ULL; /* 50 days > 49.7 day u32 wrap */
        send_and_expect(&ch, &cap, "SENS:TIME?\n", "12.345\n");
        send_and_expect(&ch, &cap, "SENS:TIME:SESS?\n", "4320000.123\n");
        send_and_expect(&ch, &cap, "SENS:CURR:ZERO\n", "");
        send_and_expect(&ch, &cap, "SENS:TIME:SESS?\n", "4320000.123\n");
        send_and_expect(&ch, &cap, "SENS:ACC:RES\n", "");
        send_and_expect(&ch, &cap, "SENS:TIME?\n", "0.000\n");
        send_and_expect(&ch, &cap, "SENS:TIME:SESS?\n", "0.000\n");
        mock.snap.session_time_ms = 98765ULL;
        send_and_expect(&ch, &cap, "SENS:TIME:SESS?\n", "98.765\n");
        send_and_expect(&ch, &cap, "*RST\n", "");
        send_and_expect(&ch, &cap, "SENS:TIME:SESS?\n", "0.000\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 29. v0.5.1 P0: Pure-C99 t3_gfx_strip pixel-identical verification vs 240x240 reference */
    {
        enum { FW = 240, FH = 240 };
        static uint16_t fb_ref[FW * FH];
        static uint16_t fb_tiled[FW * FH];
        static uint16_t strip_buf[FW * 24];
        const int strip_heights[4] = { 1, 7, 21, 24 };

        /* Helper lambda-like macro: draw the exact same primitive sequence into full-frame
         * reference (sy=0, sh=240) and compare against tiled strips of heights 1, 7, 21, 24. */
        /* 29a. Circles: solid, dashed, filled, r=0, reticle rings, clipped off-screen */
        {
            const struct { int cx, cy, r; uint16_t col; uint8_t dashed, filled; } circs[] = {
                {  82, 118,  0, 0xFFFFU, 0, 0 },
                {  82, 118,  0, 0x07E0U, 0, 1 },
                {  82, 118,  4, 0xFD20U, 0, 1 },
                {  82, 118,  7, 0xFD20U, 0, 0 },
                {  82, 118, 13, 0x4208U, 1, 0 },
                {  82, 118, 26, 0x4208U, 1, 0 },
                {  82, 118, 40, 0x7BEFU, 1, 0 },
                {  82, 118, 53, 0x4208U, 1, 0 },
                {  82, 118, 66, 0x07FFU, 0, 0 },
                {  -5,  10, 18, 0xF800U, 0, 1 },
                { 244, 232, 20, 0x001FU, 1, 0 },
                { 120,  -8, 15, 0xFFE0U, 0, 0 },
            };
            memset(fb_ref, 0, sizeof(fb_ref));
            for (size_t i = 0; i < sizeof(circs) / sizeof(circs[0]); i++) {
                ref_fb_circle(fb_ref, circs[i].cx, circs[i].cy, circs[i].r,
                              circs[i].col, circs[i].dashed, circs[i].filled);
            }
            /* Sanity: non-empty output and centre pixel plotted */
            assert(fb_ref[118 * FW + 82] == 0xFD20U);
            assert(fb_ref[52 * FW + 82] == 0x07FFU);
            assert(fb_ref[184 * FW + 82] == 0x07FFU);

            for (int hi = 0; hi < 4; hi++) {
                int sh_step = strip_heights[hi];
                memset(fb_tiled, 0, sizeof(fb_tiled));
                for (int sy = 0; sy < FH; sy += sh_step) {
                    int sh = (sy + sh_step <= FH) ? sh_step : (FH - sy);
                    memset(strip_buf, 0, (size_t)(FW * sh) * sizeof(uint16_t));
                    t3_strip_t st = { strip_buf, FW, (int16_t)sy, (int16_t)sh };
                    for (size_t i = 0; i < sizeof(circs) / sizeof(circs[0]); i++) {
                        t3_strip_circle(&st, circs[i].cx, circs[i].cy, circs[i].r,
                                        circs[i].col, circs[i].dashed, circs[i].filled);
                    }
                    memcpy(&fb_tiled[sy * FW], strip_buf, (size_t)(FW * sh) * sizeof(uint16_t));
                }
                assert(memcmp(fb_ref, fb_tiled, sizeof(fb_ref)) == 0);
            }
            g_pass++;
        }

        /* 29b. Lines: all 8 octants, horizontal, vertical, single-px, dashed, clipped off-screen */
        {
            const struct { int x0, y0, x1, y1; uint16_t col; uint8_t dashed; } lines[] = {
                {  82, 118,  82, 118, 0xFFFFU, 0 }, /* single pixel */
                {  16, 118, 148, 118, 0x39E7U, 0 }, /* horizontal solid */
                { 148, 119,  16, 119, 0x39E7U, 1 }, /* horizontal dashed reversed */
                {  82,  52,  82, 184, 0x39E7U, 0 }, /* vertical solid */
                { 120,  96, 120, 165, 0x07E0U, 1 }, /* vertical dashed gravity arrow */
                {  82, 118, 140,  90, 0xFD20U, 0 }, /* octant 0 (shallow +x -y) */
                {  82, 118, 100,  55, 0xFD20U, 1 }, /* octant 1 (steep +x -y, dashed) */
                {  82, 118,  60,  54, 0x07FFU, 0 }, /* octant 2 (steep -x -y) */
                {  82, 118,  20,  95, 0x07FFU, 1 }, /* octant 3 (shallow -x -y, dashed) */
                {  82, 118,  22, 142, 0xF81FU, 0 }, /* octant 4 (shallow -x +y) */
                {  82, 118,  62, 180, 0xF81FU, 1 }, /* octant 5 (steep -x +y, dashed) */
                {  82, 118, 102, 182, 0xFFE0U, 0 }, /* octant 6 (steep +x +y) */
                {  82, 118, 145, 140, 0xFFE0U, 1 }, /* octant 7 (shallow +x +y, dashed) */
                { -20,  30, 260, 210, 0xF800U, 0 }, /* clipped both X ends */
                { 180, -15,  50, 255, 0x07E0U, 1 }, /* clipped both Y ends, dashed */
            };
            memset(fb_ref, 0, sizeof(fb_ref));
            for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
                ref_fb_line(fb_ref, lines[i].x0, lines[i].y0, lines[i].x1, lines[i].y1,
                            lines[i].col, lines[i].dashed);
            }
            /* Sanity: endpoints present */
            assert(fb_ref[118 * FW + 16] == 0x39E7U);
            assert(fb_ref[118 * FW + 148] == 0x39E7U);

            for (int hi = 0; hi < 4; hi++) {
                int sh_step = strip_heights[hi];
                memset(fb_tiled, 0, sizeof(fb_tiled));
                for (int sy = 0; sy < FH; sy += sh_step) {
                    int sh = (sy + sh_step <= FH) ? sh_step : (FH - sy);
                    memset(strip_buf, 0, (size_t)(FW * sh) * sizeof(uint16_t));
                    t3_strip_t st = { strip_buf, FW, (int16_t)sy, (int16_t)sh };
                    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
                        t3_strip_line(&st, lines[i].x0, lines[i].y0, lines[i].x1, lines[i].y1,
                                      lines[i].col, lines[i].dashed);
                    }
                    memcpy(&fb_tiled[sy * FW], strip_buf, (size_t)(FW * sh) * sizeof(uint16_t));
                }
                assert(memcmp(fb_ref, fb_tiled, sizeof(fb_ref)) == 0);
            }
            g_pass++;
        }

        /* 29c. Polygon scanline fill: rect, diamond, CW/CCW skewed 3D quads, concave 6-gon, clipped */
        {
            const int16_t rect_x[4] = { 20, 60, 60, 20 };
            const int16_t rect_y[4] = { 30, 30, 70, 70 };
            const int16_t qcw_x[4]  = { 105, 152, 138, 90 };
            const int16_t qcw_y[4]  = {  62,  78, 128, 112 };
            const int16_t qccw_x[4] = { 105,  90, 138, 152 }; /* reversed winding of qcw */
            const int16_t qccw_y[4] = {  62, 112, 128,  78 };
            const int16_t tri_x[3]  = { 190, 235, 175 };
            const int16_t tri_y[3]  = {  40, 110, 135 };
            const int16_t conc_x[6] = {  30,  90,  65,  95,  25,  50 };
            const int16_t conc_y[6] = { 150, 155, 185, 220, 215, 185 };
            const int16_t clip_x[4] = { -15,  25,  15, -25 };
            const int16_t clip_y[4] = { 180, 195, 250, 235 };

            /* Verify CW and CCW winding produce identical pixels */
            static uint16_t fb_cw[FW * FH], fb_ccw[FW * FH];
            memset(fb_cw, 0, sizeof(fb_cw));
            memset(fb_ccw, 0, sizeof(fb_ccw));
            t3_strip_t s_cw  = { fb_cw,  FW, 0, FH };
            t3_strip_t s_ccw = { fb_ccw, FW, 0, FH };
            t3_strip_poly_fill(&s_cw,  qcw_x,  qcw_y,  4, 0x019FU);
            t3_strip_poly_fill(&s_ccw, qccw_x, qccw_y, 4, 0x019FU);
            assert(memcmp(fb_cw, fb_ccw, sizeof(fb_cw)) == 0);
            assert(fb_cw[95 * FW + 120] == 0x019FU); /* interior filled */
            assert(fb_cw[50 * FW + 120] == 0x0000U); /* exterior untouched */

            /* Independent double-precision full-frame reference vs tiled across strip heights 1, 7, 21, 24 */
            memset(fb_ref, 0, sizeof(fb_ref));
            ref_fb_poly_fill(fb_ref, rect_x, rect_y, 4, 0x03DFU);
            ref_fb_poly_fill(fb_ref, qcw_x,  qcw_y,  4, 0x019FU);
            ref_fb_poly_fill(fb_ref, tri_x,  tri_y,  3, 0xFD20U);
            ref_fb_poly_fill(fb_ref, conc_x, conc_y, 6, 0x07E0U);
            ref_fb_poly_fill(fb_ref, clip_x, clip_y, 4, 0xF800U);
            /* Exact rectangle fill height (half-open y in [30, 70) -> 40 rows) */
            assert(fb_ref[30 * FW + 40] == 0x03DFU);
            assert(fb_ref[69 * FW + 40] == 0x03DFU);
            assert(fb_ref[70 * FW + 40] == 0x0000U);

            for (int hi = 0; hi < 4; hi++) {
                int sh_step = strip_heights[hi];
                memset(fb_tiled, 0, sizeof(fb_tiled));
                for (int sy = 0; sy < FH; sy += sh_step) {
                    int sh = (sy + sh_step <= FH) ? sh_step : (FH - sy);
                    memset(strip_buf, 0, (size_t)(FW * sh) * sizeof(uint16_t));
                    t3_strip_t st = { strip_buf, FW, (int16_t)sy, (int16_t)sh };
                    t3_strip_poly_fill(&st, rect_x, rect_y, 4, 0x03DFU);
                    t3_strip_poly_fill(&st, qcw_x,  qcw_y,  4, 0x019FU);
                    t3_strip_poly_fill(&st, tri_x,  tri_y,  3, 0xFD20U);
                    t3_strip_poly_fill(&st, conc_x, conc_y, 6, 0x07E0U);
                    t3_strip_poly_fill(&st, clip_x, clip_y, 4, 0xF800U);
                    memcpy(&fb_tiled[sy * FW], strip_buf, (size_t)(FW * sh) * sizeof(uint16_t));
                }
                assert(memcmp(fb_ref, fb_tiled, sizeof(fb_ref)) == 0);
            }
            g_pass++;
        }

        /* 29d. Null / invalid / degenerate guards (no crash under ASan/UBSan) */
        {
            t3_strip_t bad = { NULL, FW, 0, 24 };
            int16_t vx[3] = { 10, 20, 15 }, vy[3] = { 10, 10, 10 };
            t3_strip_circle(NULL, 10, 10, 5, 0xFFFFU, 0, 0);
            t3_strip_circle(&bad, 10, 10, -1, 0xFFFFU, 0, 0);
            t3_strip_line(NULL, 0, 0, 10, 10, 0xFFFFU, 0);
            t3_strip_poly_fill(&bad, vx, vy, 3, 0xFFFFU);
            t3_strip_t ok = { strip_buf, FW, 0, 24 };
            t3_strip_poly_fill(&ok, vx, vy, 2, 0xFFFFU);  /* n < 3 */
            t3_strip_poly_fill(&ok, vx, vy, 9, 0xFFFFU);  /* n > max */
            t3_strip_poly_fill(&ok, vx, vy, 3, 0xFFFFU);  /* zero-area horizontal */
            g_pass++;
        }
    }

    /* 30. v0.5.1 P0b: Pure-C99 t3_att engine (6 measured poses, accuracy table, IIR, hyst, motion, tare, rot, 3D) */
    {
        assert(sizeof(t3_att_state_t) <= 36U);

        /* 30a. First 6 rows: live measured SC7A20 poses from docs/scpi/v0.5.1-plan.md §2.1 */
        {
            const struct {
                int16_t ax, ay, az;
                int16_t exp_p, exp_r, exp_t; /* 0.1 deg, or T3_ATT_ROLL_MASKED */
                int     exp_dx_sgn, exp_dy_sgn; /* -1, 0, +1 */
            } meas6[6] = {
                /* 1. Flat, screen up */
                {   -2,    9,  1074,     5,     1,    5,  0,  0 },
                /* 2. Flat, screen down */
                {    3,   18,  -921,    11, -1798, 1789,  0, +1 },
                /* 3. IN end up, vertical (ay=+1030 -> pitch ~ +86.3 deg, roll masked, pip DOWN to OUT) */
                {   18, 1030,    64,   863, T3_ATT_ROLL_MASKED, 864,  0, +1 },
                /* 4. OUT end up, vertical (ay=-968, az=+211 -> pitch ~ -77.7 deg, pip UP to IN) */
                {   -5, -968,   211,  -777,    14,  777,  0, -1 },
                /* 5. Left (HID) edge down / Right edge up (ax=+1000 -> roll ~ -82.8, pip LEFT) */
                { 1000,    1,   126,     1,  -828,  828, -1,  0 },
                /* 6. Right edge down / Left (HID) edge up (ax=-995 -> roll ~ +86.6, pip RIGHT) */
                { -995,    5,    60,     3,   865,  866, +1,  0 },
            };
            for (int i = 0; i < 6; i++) {
                t3_att_state_t st;
                t3_att_init(&st);
                t3_att_update(&st, meas6[i].ax, meas6[i].ay, meas6[i].az, 0U, 40U, 1U);
                assert(abs((int)st.pitch_d10 - (int)meas6[i].exp_p) <= 2);
                if (meas6[i].exp_r == T3_ATT_ROLL_MASKED) {
                    assert(st.roll_d10 == T3_ATT_ROLL_MASKED);
                    assert((st.flags & T3_ATT_F_ROLL_MASKED) != 0U);
                } else {
                    assert(abs((int)st.roll_d10 - (int)meas6[i].exp_r) <= 2);
                }
                assert(abs((int)st.tilt_d10 - (int)meas6[i].exp_t) <= 2);
                int16_t px = 0, py = 0;
                t3_att_pip_xy(&st, 82, 118, 66, &px, &py);
                if (meas6[i].exp_dx_sgn > 0) assert(px > 140);
                if (meas6[i].exp_dx_sgn < 0) assert(px < 24);
                if (meas6[i].exp_dy_sgn > 0) assert(py > 170);
                if (meas6[i].exp_dy_sgn < 0) assert(py < 66);
                if (i == 0) {
                    /* Flat screen up: LEVEL (< 1.0 deg), not MOTION (|1074-1000| = 74 <= 100) */
                    assert(strcmp(t3_att_state_str(&st), "LEVEL") == 0);
                }
            }
            g_pass++;
        }

        /* 30b. Ideal vector table: 0, +/-10, +/-45, +/-80, +/-85 (masked), +/-90, upside-down, gain cancel */
        {
            const struct {
                int16_t ax, ay, az;
                int16_t exp_p, exp_r, exp_t;
            } ideal[] = {
                {     0,     0,  1000,    0,    0,    0 },
                {     0,     0,  1150,    0,    0,    0 }, /* +15% common-mode gain cancels */
                {     0,   174,   985,  100,    0,  100 }, /* +10 deg pitch (IN up) */
                {     0,  -174,   985, -100,    0,  100 }, /* -10 deg pitch (OUT up) */
                {   174,     0,   985,    0, -100,  100 }, /* -10 deg roll (right down) */
                {  -174,     0,   985,    0,  100,  100 }, /* +10 deg roll (left down) */
                {     0,   707,   707,  450,    0,  450 }, /* +45 deg pitch */
                {   707,     0,   707,    0, -450,  450 }, /* -45 deg roll */
                {     0,   985,   174,  800,    0,  800 }, /* +80 deg pitch (not masked: 80.0 <= 80.0) */
                {     0,   996,    87,  850, T3_ATT_ROLL_MASKED,  850 }, /* +85 deg masked */
                {     0,  -996,    87, -850, T3_ATT_ROLL_MASKED,  850 }, /* -85 deg masked */
                {     0,  1000,     0,  900, T3_ATT_ROLL_MASKED,  900 }, /* +90 deg */
                {     0, -1000,     0, -900, T3_ATT_ROLL_MASKED,  900 }, /* -90 deg */
                {  1000,     0,     0,    0, -900,  900 }, /* right edge 90 deg */
                { -1000,     0,     0,    0,  900,  900 }, /* left edge 90 deg */
                {     0,     0, -1000,    0, 1800, 1800 }, /* upside-down */
            };
            for (size_t i = 0; i < sizeof(ideal) / sizeof(ideal[0]); i++) {
                t3_att_state_t st;
                t3_att_init(&st);
                t3_att_update(&st, ideal[i].ax, ideal[i].ay, ideal[i].az, 0U, 40U, 1U);
                assert(abs((int)st.pitch_d10 - (int)ideal[i].exp_p) <= 1);
                if (ideal[i].exp_r == T3_ATT_ROLL_MASKED) {
                    assert(st.roll_d10 == T3_ATT_ROLL_MASKED);
                } else {
                    int dr = abs((int)st.roll_d10 - (int)ideal[i].exp_r);
                    if (dr > 1800) dr = 3600 - dr; /* +/-180 deg equivalence */
                    assert(dr <= 1);
                }
                assert(abs((int)st.tilt_d10 - (int)ideal[i].exp_t) <= 1);
            }
            g_pass++;
        }

        /* 30c. Measured-offset accuracy table (Note 1: X_off=+2.5, Y_off=+31.0, Z_off=+76.5 mg)
         * Reproduces expected absolute pitch/tilt error at 0, 15, 30, 45, 60, 90 deg on this unit. */
        {
            const double angles[6] = { 0.0, 15.0, 30.0, 45.0, 60.0, 90.0 };
            /* Expected absolute tilt error in tenths of a degree (within +/-0.2 deg) */
            const int exp_err_d10[6] = { 17, 6, 7, 17, 29, 44 };
            for (int i = 0; i < 6; i++) {
                double rad = angles[i] * (3.14159265358979323846 / 180.0);
                int16_t ax = (int16_t)llround(0.0 + 2.5);
                int16_t ay = (int16_t)llround(1000.0 * sin(rad) + 31.0);
                int16_t az = (int16_t)llround(1000.0 * cos(rad) + 76.5);
                t3_att_state_t st;
                t3_att_init(&st);
                t3_att_update(&st, ax, ay, az, 0U, 40U, 1U);
                int err_d10 = abs((int)st.tilt_d10 - (int)llround(angles[i] * 10.0));
                assert(abs(err_d10 - exp_err_d10[i]) <= 2);
            }
            g_pass++;
        }

        /* 30d. IIR filter (alpha=0.3 @ 25 Hz, alpha=0.8 @ 5 Hz) and 0.05 deg hysteresis */
        {
            t3_att_state_t st;
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U); /* seed at (0,0,1000) */
            t3_att_update(&st, 0, 1000, 1000, 0U, 40U, 1U); /* 1 step @ alpha=0.3 -> fy=300 */
            assert(fabsf(st.fy - 300.0f) < 0.5f);

            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1000, 0U, 200U, 0U);
            t3_att_update(&st, 0, 1000, 1000, 0U, 200U, 0U); /* 1 step @ alpha=0.8 -> fy=800 */
            assert(fabsf(st.fy - 800.0f) < 0.5f);

            /* Hysteresis test: start at +10.0 deg, jitter +/-0.07 deg must hold +10.0 deg,
             * crossing +10.08 deg steps to +10.1 deg, then +10.03 deg holds +10.1 deg. */
            t3_att_init(&st);
            const double d2r = 3.14159265358979323846 / 180.0;
            /* Use large scale (10000 mg) for sub-0.01 deg angle resolution */
            t3_att_update(&st, 0, (int16_t)llround(10000.0 * sin(10.00 * d2r)),
                          (int16_t)llround(10000.0 * cos(10.00 * d2r)), 0U, 40U, 1U);
            assert(st.pitch_d10 == 100);
            /* Converge filter to +10.07 deg (< 10.075 threshold) -> must still hold 100 */
            for (int k = 0; k < 25; k++) {
                t3_att_update(&st, 0, (int16_t)llround(10000.0 * sin(10.07 * d2r)),
                              (int16_t)llround(10000.0 * cos(10.07 * d2r)), 0U, 40U, 1U);
            }
            assert(st.pitch_d10 == 100);
            /* Move to +10.08 deg (>= 10.075 threshold) -> must step to 101 */
            for (int k = 0; k < 25; k++) {
                t3_att_update(&st, 0, (int16_t)llround(10000.0 * sin(10.08 * d2r)),
                              (int16_t)llround(10000.0 * cos(10.08 * d2r)), 0U, 40U, 1U);
            }
            assert(st.pitch_d10 == 101);
            /* Drop back to +10.03 deg (diff = -0.07 < 0.075) -> must still hold 101 */
            for (int k = 0; k < 25; k++) {
                t3_att_update(&st, 0, (int16_t)llround(10000.0 * sin(10.03 * d2r)),
                              (int16_t)llround(10000.0 * cos(10.03 * d2r)), 0U, 40U, 1U);
            }
            assert(st.pitch_d10 == 101);
            /* Drop to +10.02 deg (diff = -0.08 >= 0.075) -> steps cleanly back to 100 */
            for (int k = 0; k < 25; k++) {
                t3_att_update(&st, 0, (int16_t)llround(10000.0 * sin(10.02 * d2r)),
                              (int16_t)llround(10000.0 * cos(10.02 * d2r)), 0U, 40U, 1U);
            }
            assert(st.pitch_d10 == 100);
            g_pass++;
        }

        /* 30e. Motion detector: <=100 mg holds, >100 mg <=200 ms holds, >200 ms trips MOTION, recovers */
        {
            t3_att_state_t st;
            t3_att_init(&st);
            for (int k = 0; k < 10; k++) {
                t3_att_update(&st, 0, 0, 1099, 0U, 40U, 1U); /* +99 mg <= 100 */
                assert((st.flags & T3_ATT_F_MOTION) == 0U);
            }
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1250, 0U, 40U, 1U);  /* 40 ms */
            assert((st.flags & T3_ATT_F_MOTION) == 0U);
            t3_att_update(&st, 0, 0, 1250, 0U, 160U, 1U); /* 200 ms exact (not > 200) */
            assert((st.flags & T3_ATT_F_MOTION) == 0U);
            t3_att_update(&st, 0, 0, 1250, 0U, 40U, 1U);  /* 240 ms > 200 -> MOTION */
            assert((st.flags & T3_ATT_F_MOTION) != 0U);
            assert(strcmp(t3_att_state_str(&st), "MOTION") == 0);
            /* Settle back to 1000 mg -> clears MOTION */
            for (int k = 0; k < 15; k++) {
                t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
            }
            assert((st.flags & T3_ATT_F_MOTION) == 0U);
            assert(strcmp(t3_att_state_str(&st), "LEVEL") == 0);
            g_pass++;
        }

        /* 30f. Tare: exact g0 spherical relative tilt at 60 deg tare + tared/untared pip parity */
        {
            t3_att_state_t st;
            t3_att_init(&st);
            assert(t3_att_zero(&st) == -1); /* fails when !valid */

            /* Tare at 60 deg pitch: g0 = (0, sin60, cos60) = (0, 866, 500) */
            t3_att_update(&st, 0, 866, 500, 0U, 40U, 1U);
            assert(abs((int)st.pitch_d10 - 600) <= 1);
            assert(t3_att_zero(&st) == 0);
            assert((st.flags & T3_ATT_F_TARE_ACTIVE) != 0U);
            assert(st.pitch_d10 == 0 && st.roll_d10 == 0 && st.tilt_d10 == 0);
            assert(strcmp(t3_att_state_str(&st), "LEVEL") == 0);

            /* Tilt to flat (0, 0, 1000): exact spherical angle from 60 deg pitch to 0 deg is 60.0 deg */
            for (int k = 0; k < 30; k++) {
                t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
            }
            assert(abs((int)st.tilt_d10 - 600) <= 1);
            assert(abs((int)st.pitch_d10 - (-600)) <= 1);

            /* Orthogonal tilt from 60 deg pitch: g = (500, 866, 0) -> g.g0 = 0.75, acos(0.75) = 41.4 deg!
             * Note: naive sqrt(dp^2 + dr^2) would be wildly wrong (~90 deg!), proving exact g0 math. */
            for (int k = 0; k < 40; k++) {
                t3_att_update(&st, 500, 866, 0, 0U, 40U, 1U);
            }
            assert(abs((int)st.tilt_d10 - 414) <= 2);

            /* Toggle tared vs untared at the exact same attitude (from flat tare) -> identical pip */
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
            assert(t3_att_zero(&st) == 0);
            const int16_t att_vecs[4][3] = {
                {    0,  342, 940 }, /* IN up (+20 pitch -> pip DOWN) */
                {    0, -342, 940 }, /* OUT up (-20 pitch -> pip UP) */
                {  342,    0, 940 }, /* right down (-20 roll -> pip RIGHT) */
                { -342,    0, 940 }, /* left down (+20 roll -> pip LEFT) */
            };
            for (int i = 0; i < 4; i++) {
                t3_att_state_t su, sr;
                t3_att_init(&su);
                t3_att_update(&su, att_vecs[i][0], att_vecs[i][1], att_vecs[i][2], 0U, 40U, 1U);
                int16_t ux = 0, uy = 0;
                t3_att_pip_xy(&su, 82, 118, 66, &ux, &uy);

                t3_att_init(&sr);
                t3_att_update(&sr, 0, 0, 1000, 0U, 40U, 1U);
                assert(t3_att_zero(&sr) == 0);
                for (int k = 0; k < 35; k++) {
                    t3_att_update(&sr, att_vecs[i][0], att_vecs[i][1], att_vecs[i][2], 0U, 40U, 1U);
                }
                int16_t rx = 0, ry = 0;
                t3_att_pip_xy(&sr, 82, 118, 66, &rx, &ry);
                assert(abs((int)ux - (int)rx) <= 1 && abs((int)uy - (int)ry) <= 1);
                t3_att_zero_clear(&sr);
                assert((sr.flags & T3_ATT_F_TARE_ACTIVE) == 0U);
                t3_att_pip_xy(&sr, 82, 118, 66, &rx, &ry);
                assert(abs((int)ux - (int)rx) <= 1 && abs((int)uy - (int)ry) <= 1);
            }
            g_pass++;
        }

        /* 30g. Rotation-frame transform (0/90/180/270): raising IN (ay=+500) always moves pip toward OUT */
        {
            const uint16_t rots[4] = { 0U, 90U, 180U, 270U };
            /* Expected pip delta sign when raising physical IN (ax=0, ay=+500, az=+866):
             * rot=0 (OUT bottom): +dy; rot=90 (IN left, OUT right): +dx;
             * rot=180 (OUT top): -dy;  rot=270 (IN right, OUT left): -dx */
            const int exp_dx[4] = {  0, +1,  0, -1 };
            const int exp_dy[4] = { +1,  0, -1,  0 };
            for (int i = 0; i < 4; i++) {
                int16_t sx = 0, sy = 0, sz = 0;
                t3_att_transform_rot(300, 400, 866, rots[i], &sx, &sy, &sz);
                assert((int32_t)sx * sx + (int32_t)sy * sy == 300 * 300 + 400 * 400);
                assert(sz == 866);

                t3_att_state_t st;
                t3_att_init(&st);
                t3_att_update(&st, 0, 500, 866, rots[i], 40U, 1U);
                int16_t px = 0, py = 0;
                t3_att_pip_xy(&st, 82, 118, 66, &px, &py);
                if (exp_dx[i] > 0) assert(px > 100 && abs((int)py - 118) <= 1);
                if (exp_dx[i] < 0) assert(px <  64 && abs((int)py - 118) <= 1);
                if (exp_dy[i] > 0) assert(py > 136 && abs((int)px -  82) <= 1);
                if (exp_dy[i] < 0) assert(py < 100 && abs((int)px -  82) <= 1);
            }
            g_pass++;
        }

        /* 30h. 3D orthographic box projection sanity (viewport bounds, visibility, backmost vertex) */
        {
            t3_att_state_t st;
            t3_att_box3d_t box;
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
            t3_att_project_box3d(&st, 120, 96, &box);
            assert(box.top_visible == 1U);
            assert(box.far_vtx == 4U); /* bottom-left-back vertex behind box at az=-32, el=+24 */
            for (int i = 0; i < 8; i++) {
                assert(box.vx[i] >= 10 && box.vx[i] <= 230);
                assert(box.vy[i] >= 25 && box.vy[i] <= 171);
            }
            /* Upside-down -> top (screen) face hidden */
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, -1000, 0U, 40U, 1U);
            t3_att_project_box3d(&st, 120, 96, &box);
            assert(box.top_visible == 0U);

            /* Invalid / NOIMU check */
            t3_att_set_invalid(&st);
            assert(strcmp(t3_att_state_str(&st), "NOIMU") == 0);
            g_pass++;
        }
    }

    /* 31. v0.5.1 P1: Release SCPI MEAS:ORI?, MEAS:ORI:STAT?, SENS:ORI:ZERO, SENS:ORI:ZERO:CLEar */
    {
        /* 31a. NOIMU -> MEAS:ORI? returns -241, STAT? returns NOIMU,REL0, ZERO returns -241 */
        t3_att_init(&mock.att);
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "NOIMU,REL0\n");
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "\n");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");
        send_and_expect(&ch, &cap, "SENS:ORI:ZERO\n", "");
        send_and_expect(&ch, &cap, "SYST:ERR?\n", "-241,\"Hardware missing\"\n");

        /* 31b. Flat LEVEL, REL0 -> tilted TRACK -> SENS:ORI:ZERO -> REL1 -> ZERO:CLEar -> REL0 */
        t3_att_update(&mock.att, 0, 0, 1000, 0U, 40U, 1U);
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "0.0,0.0,0.0\n");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "LEVEL,REL0\n");

        t3_att_init(&mock.att);
        t3_att_update(&mock.att, 0, 500, 866, 0U, 40U, 1U); /* +30.0 deg pitch */
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "30.0,0.0,30.0\n");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "TRACK,REL0\n");

        send_and_expect(&ch, &cap, "SENS:ORI:ZERO\n", "");
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "0.0,0.0,0.0\n");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "LEVEL,REL1\n");

        send_and_expect(&ch, &cap, "SENS:ORI:ZERO:CLE\n", "");
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "30.0,0.0,30.0\n");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "TRACK,REL0\n");

        /* 31c. *RST clears volatile tare */
        send_and_expect(&ch, &cap, "SENS:ORI:ZERO\n", "");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "LEVEL,REL1\n");
        send_and_expect(&ch, &cap, "*RST\n", "");
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "TRACK,REL0\n");

        /* 31d. Gimbal lock (|pitch| > 80 deg) emits SCPI NAN 9.91E37 for roll */
        t3_att_init(&mock.att);
        t3_att_update(&mock.att, 0, 996, 87, 0U, 40U, 1U); /* +85.0 deg */
        send_and_expect(&ch, &cap, "MEAS:ORI?\n", "85.0,9.91E37,85.0\n");

        /* 31e. MOTION state reported in MEAS:ORI:STAT? */
        t3_att_init(&mock.att);
        t3_att_update(&mock.att, 0, 0, 1250, 0U, 120U, 1U);
        t3_att_update(&mock.att, 0, 0, 1250, 0U, 120U, 1U);
        send_and_expect(&ch, &cap, "MEAS:ORI:STAT?\n", "MOTION,REL0\n");

        send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass++;
    }

    /* 32. v0.5.1 P2b & MOTION refinement: unfiltered oscillation/bump/rest/clear + HOME Proposal 3 */
    {
        /* 32a. MOTION: 4 Hz +/-300 mg oscillation for 1 s trips; single 40 ms bump does not;
         *      60 s rest at flat (1074 +/-10 mg) & face-down (921 +/-10 mg) does not; clears <= 300 ms */
        {
            const double two_pi = 6.28318530717958647692;
            /* 1) 4 Hz +/- 300 mg oscillation for 1 s at 25 Hz (z0 = 1000 and z0 = 1074) */
            const double z0_cases[2] = { 1000.0, 1074.0 };
            for (int c = 0; c < 2; c++) {
                t3_att_state_t st;
                t3_att_init(&st);
                int tripped = 0;
                for (int k = 0; k < 25; k++) {
                    double z = z0_cases[c] + 300.0 * sin(two_pi * 4.0 * ((double)k * 0.04));
                    t3_att_update(&st, 0, 0, (int16_t)llround(z), 0U, 40U, 1U);
                    if (st.flags & T3_ATT_F_MOTION) tripped = 1;
                }
                assert(tripped == 1);
                assert((st.flags & T3_ATT_F_MOTION) != 0U);
                /* 4) Clears within <= 300 ms (<= 7 calm ticks at 40 ms = 280 ms) */
                int clear_ms = 0;
                for (int k = 0; k < 20 && (st.flags & T3_ATT_F_MOTION); k++) {
                    t3_att_update(&st, 0, 0, (int16_t)llround(z0_cases[c]), 0U, 40U, 1U);
                    clear_ms += 40;
                }
                assert((st.flags & T3_ATT_F_MOTION) == 0U);
                assert(clear_ms > 0 && clear_ms <= 300);
            }

            /* 2) Single 40 ms bump does not trip */
            {
                t3_att_state_t st;
                t3_att_init(&st);
                t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
                t3_att_update(&st, 0, 0, 1600, 0U, 40U, 1U);
                assert((st.flags & T3_ATT_F_MOTION) == 0U);
                t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
                assert((st.flags & T3_ATT_F_MOTION) == 0U);
            }

            /* 3) 60 s simulated rest (1500 ticks @ 25 Hz) flat (1074 +/-10 mg) & face-down (921 +/-10 mg) */
            {
                t3_att_state_t st_up, st_dn;
                t3_att_init(&st_up);
                t3_att_init(&st_dn);
                uint32_t rng = 0x12345678U;
                for (int k = 0; k < 1500; k++) {
                    rng = rng * 1664525U + 1013904223U;
                    int16_t n = (int16_t)(((int)(rng >> 16) % 21) - 10); /* -10..+10 mg */
                    t3_att_update(&st_up, 0, 0, (int16_t)(1074 + n), 0U, 40U, 1U);
                    assert((st_up.flags & T3_ATT_F_MOTION) == 0U);
                    t3_att_update(&st_dn, 0, 0, (int16_t)(-921 + n), 0U, 40U, 1U);
                    assert((st_dn.flags & T3_ATT_F_MOTION) == 0U);
                }
            }
            g_pass++;
        }

        /* 32b. HOME Proposal 3: 5-char value formatter across every positive & negative decade */
        {
            struct { int64_t u; const char *exp; } cases[] = {
                {           0LL, "0.000" },
                {     9999000LL, "9.999" },
                {     9999600LL, "10.00" }, /* rounding promotion */
                {    10000000LL, "10.00" },
                {    99990000LL, "99.99" },
                {    99996000LL, "100.0" }, /* rounding promotion */
                {   100000000LL, "100.0" },
                {   999900000LL, "999.9" },
                {   999960000LL, " 1000" }, /* rounding promotion */
                {  1000000000LL, " 1000" },
                {    -1210000LL, "-1.21" },
                {    -9990000LL, "-9.99" },
                {    -9996000LL, "-10.0" }, /* rounding promotion */
                {   -12300000LL, "-12.3" },
                {   -99960000LL, " -100" }, /* rounding promotion */
                {        -100LL, "0.000" }, /* tiny negative rounds to 0.000 without minus */
            };
            char buf[8];
            for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
                int w = t3_fmt_val5(cases[i].u, buf, sizeof(buf));
                assert(w == 5 && strlen(buf) == 5U);
                assert(strcmp(buf, cases[i].exp) == 0);
            }
            g_pass++;
        }

        /* 32c. HOME Proposal 3: signed I min/max & P min tracking, reset, and NOW fallback before first sample */
        {
            t3_meas_snapshot_t s;
            memset(&s, 0, sizeof(s));
            s.vbus_uv = 5000000;
            s.ibus_ua = -1210000;
            s.power_uw = 6050000;
            s.ibus_max_ua = 9999999; /* SCPI absolute max must remain untouched by helper */

            t3_meas_minmax_reset(&s);
            assert(s.minmax_valid == 0U);
            int32_t vmin = 0, vmax = 0, imin = 0, imax = 0;
            int64_t pmin = 0, pmax = 0;
            /* Before first sample after reset: MIN and MAX both display NOW */
            t3_meas_minmax_display(&s, &vmin, &vmax, &imin, &imax, &pmin, &pmax);
            assert(vmin == 5000000 && vmax == 5000000);
            assert(imin == -1210000 && imax == -1210000);
            assert(pmin == 6050000 && pmax == 6050000);

            /* First sample seeds all mins & maxes */
            t3_meas_minmax_sample(&s, 5010000, -1210000, 6062100LL);
            assert(s.minmax_valid == 1U);
            t3_meas_minmax_display(&s, &vmin, &vmax, &imin, &imax, &pmin, &pmax);
            assert(vmin == 5010000 && vmax == 5010000);
            assert(imin == -1210000 && imax == -1210000);
            assert(pmin == 6062100LL && pmax == 6062100LL);

            /* Subsequent samples expand signed I min/max and P min/max independently */
            t3_meas_minmax_sample(&s, 4980000, 2500000, 12450000LL);
            t3_meas_minmax_sample(&s, 5050000, -200000,  1010000LL);
            t3_meas_minmax_display(&s, &vmin, &vmax, &imin, &imax, &pmin, &pmax);
            assert(vmin == 4980000 && vmax == 5050000);
            assert(imin == -1210000 && imax == 2500000);
            assert(pmin == 1010000LL && pmax == 12450000LL);
            assert(s.ibus_max_ua == 9999999); /* unchanged */

            /* Reset clears minmax_valid -> NOW shown again */
            s.vbus_uv = 9000000;
            s.ibus_ua = 100000;
            s.power_uw = 900000LL;
            t3_meas_minmax_reset(&s);
            t3_meas_minmax_display(&s, &vmin, &vmax, &imin, &imax, &pmin, &pmax);
            assert(vmin == 9000000 && vmax == 9000000);
            assert(imin == 100000 && imax == 100000);
            assert(pmin == 900000LL && pmax == 900000LL);
            g_pass++;
        }

        /* 32d. HOME Proposal 3: Time+Pressure and Bottom rows never exceed 19 characters */
        {
            char tbuf[20], bbuf[12], row[32];
            const uint64_t times[] = {
                0ULL,
                (5ULL * 60ULL + 12ULL) * 1000ULL,
                (9ULL * 86400ULL + 86399ULL) * 1000ULL,
                (10ULL * 86400ULL + 3661ULL) * 1000ULL,
                (999ULL * 86400ULL + 86399ULL) * 1000ULL,
                (1500ULL * 86400ULL) * 1000ULL
            };
            const uint32_t press[] = { 0U, 83500U, 101325U, 999900U };
            for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
                for (size_t j = 0; j < sizeof(press) / sizeof(press[0]); j++) {
                    uint8_t bv = (press[j] > 0U) ? 1U : 0U;
                    int tot = t3_fmt_home_time_baro(times[i], bv, press[j],
                                                    tbuf, sizeof(tbuf), bbuf, sizeof(bbuf));
                    assert(tot > 0 && tot <= 19);
                    assert(strlen(tbuf) + 1U + strlen(bbuf) <= 19U);
                }
            }
            /* Check exact nominal formatting ("HhMMmSS" + "835HPA") */
            assert(t3_fmt_home_time_baro((5ULL * 60ULL + 12ULL) * 1000ULL, 1U, 83500U,
                                         tbuf, sizeof(tbuf), bbuf, sizeof(bbuf)) <= 19);
            assert(strcmp(tbuf, "0h05m12") == 0 && strcmp(bbuf, "835HPA") == 0);
            assert(t3_fmt_home_time_baro(0ULL, 0U, 0U, tbuf, sizeof(tbuf), bbuf, sizeof(bbuf)) <= 19);
            assert(strcmp(tbuf, "0h00m00") == 0 && strcmp(bbuf, "--HPA") == 0);
            assert(t3_fmt_home_time_baro((26ULL * 3600ULL + 3ULL * 60ULL + 4ULL) * 1000ULL, 1U, 101325U,
                                         tbuf, sizeof(tbuf), bbuf, sizeof(bbuf)) <= 19);
            assert(strcmp(tbuf, "26h03m04") == 0 && strcmp(bbuf, "1013HPA") == 0);
            assert(t3_fmt_home_time_baro((150000ULL * 3600ULL) * 1000ULL, 1U, 999900U,
                                         tbuf, sizeof(tbuf), bbuf, sizeof(bbuf)) == 19);
            assert(strcmp(tbuf, "99999h59m59") == 0 && strcmp(bbuf, "9999HPA") == 0);

            /* Bottom row: nominal, fault, negative/high temp, high D+/D- */
            assert(t3_fmt_home_bottom(2380000, 2350000, 1U, 274, row, sizeof(row)) == 19);
            assert(strcmp(row, "D+2.38 D-2.35 27.4C") == 0);
            assert(t3_fmt_home_bottom(2380000, 2350000, 0U, 0, row, sizeof(row)) == 19);
            assert(strcmp(row, "D+2.38 D-2.35   --C") == 0);
            const int32_t d_cases[] = { -500000, 0, 2380000, 9999000, 12000000, 20000000 };
            const int16_t t_cases[] = { -405, -100, -52, -1, 0, 52, 274, 999, 1000, 1254 };
            for (size_t i = 0; i < sizeof(d_cases) / sizeof(d_cases[0]); i++) {
                for (size_t j = 0; j < sizeof(t_cases) / sizeof(t_cases[0]); j++) {
                    int w = t3_fmt_home_bottom(d_cases[i], d_cases[i], 1U, t_cases[j], row, sizeof(row));
                    assert(w > 0 && w <= 19 && strlen(row) <= 19U);
                }
            }
            g_pass++;
        }
    }

    /* 33. v0.5.1 H1 + Phase 2d (DISPlay:TEXT) + Phase 2e (ATT ring markers & tilt tag) */
    {
        /* 33a. H1: INA226 settle window (3 valid conversions AND >= 300 ms, whichever is later);
         *      0 V first sample after boot or INA config change never reaches MIN. */
        {
            t3_meas_snapshot_t s;
            t3_minmax_settle_t stl;
            memset(&s, 0, sizeof(s));
            t3_meas_minmax_reset(&s);
            t3_minmax_settle_arm(&stl, 1000U);

            /* 0 V first sample at t+10 ms (1st conv, < 300 ms) -> NOT fed to MIN */
            assert(t3_minmax_settle_step(&stl, 1010U) == 0);
            /* 2nd conv at t+20 ms -> still settling */
            assert(t3_minmax_settle_step(&stl, 1020U) == 0);
            /* 3rd conv at t+30 ms (< 300 ms) -> still settling ("whichever is later") */
            assert(t3_minmax_settle_step(&stl, 1030U) == 0);
            /* 4th conv at t+299 ms -> still settling */
            assert(t3_minmax_settle_step(&stl, 1299U) == 0);
            assert(s.minmax_valid == 0U);
            /* Settled at t+300 ms with real 5.020 V -> MIN becomes 5.020 V, never 0 V */
            assert(t3_minmax_settle_step(&stl, 1300U) == 1);
            t3_meas_minmax_sample(&s, 5020000, 15000, 75300LL);
            assert(s.minmax_valid == 1U && s.vbus_min_uv == 5020000);

            /* Slow conversion rate (e.g. AVG=128): 1st conv at t+350 ms still < 3 convs! */
            t3_minmax_settle_arm(&stl, 2000U);
            assert(t3_minmax_settle_step(&stl, 2350U) == 0); /* 1st conv, > 300 ms -> wait */
            assert(t3_minmax_settle_step(&stl, 2700U) == 0); /* 2nd conv -> wait */
            assert(t3_minmax_settle_step(&stl, 3050U) == 1); /* 3rd conv AND >= 300 ms -> settled */
            t3_meas_minmax_sample(&s, 4990000, 20000, 99800LL);
            assert(s.vbus_min_uv == 4990000); /* never poisoned by 0 V transient */
            g_pass++;
        }

        /* 33b. Phase 2d: DISPlay:TEXT validation, countdown -> GO, ACK only on tap,
         *      replace, CLEar without ACK, *RST clears, BLE disconnect does NOT clear. */
        {
            assert(sizeof(t3_popup_state_t) <= 128U);
            t3_popup_init(&mock.popup);
            mock.now_raw_ms = 10000U;

            /* Validation errors */
            send_and_expect(&ch, &cap, "DISP:TEXT \"\"\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
            send_and_expect(&ch, &cap, "DISP:TEXT \"1234567890123456789012345\"\n", ""); /* 25 chars */
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "DISP:TEXT \"L1|L2|L3|L4|L5\"\n", ""); /* 5 lines */
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "DISP:TEXT \"OK\",601\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "DISP:TEXT \"OK\",5,501\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            /* Non-printable ASCII rejected directly by validator */
            assert(t3_popup_validate("BAD\x07" "BELL", NULL) == -224);
            assert(t3_popup_validate("BAD\x7F", NULL) == -224);

            /* Countdown state machine: 3-line text, 10 s, 150 ms vib */
            send_and_expect(&ch, &cap, "DISP:TEXT:DATA \"Line 1|Line 2|Hold still\",10,150\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,10,0\n");
            mock.now_raw_ms = 15500U; /* 4.5 s left -> ceiling 5 s */
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,5,0\n");
            mock.now_raw_ms = 20000U; /* reached 0 -> stays active in GO, ACK still 0 */
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,0,0\n");

            /* BLE disconnect does NOT clear active popup */
            mock.ble.connected = 0;
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,0,0\n");
            mock.ble.connected = 1;

            /* Only a tap sets ACK=1 and closes popup */
            assert(t3_popup_ack(&mock.popup) == 1);
            assert(t3_popup_ack(&mock.popup) == 0); /* second tap not consumed */
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "0,0,1\n");

            /* New TEXT replaces active/acked popup and resets ACK to 0 */
            send_and_expect(&ch, &cap, "DISP:TEXT \"Step 2\",5\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,5,0\n");
            send_and_expect(&ch, &cap, "DISP:TEXT \"Step 2b\",20\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,20,0\n");

            /* DISP:TEXT:CLEar closes without setting ACK */
            send_and_expect(&ch, &cap, "DISP:TEXT:CLE\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "0,0,0\n");

            /* *RST clears active popup */
            send_and_expect(&ch, &cap, "DISP:TEXT \"Hold\",30\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "1,30,0\n");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "0,0,0\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 33c. Phase 2e: ATT 2D ring marker positions (within +/-1 px of ring) and tilt tag rule */
        {
            const int CX = 82, CY = 118;
            const int radii[5] = { 13, 26, 40, 53, 66 };
            for (int i = 0; i < 5; i++) {
                int16_t mx = 0, my = 0;
                t3_att_ring_marker_xy(CX, CY, radii[i], &mx, &my);
                double dx = (double)(mx - CX);
                double dy = (double)(CY - my);
                double dist = sqrt(dx * dx + dy * dy);
                assert(fabs(dist - (double)radii[i]) <= 1.0);
                assert(mx > CX && my < CY); /* upper-right diagonal */
            }

            /* Tag hidden when NO IMU or LEVEL */
            t3_att_state_t st;
            t3_att_tag_box_t tag;
            t3_att_init(&st);
            assert(t3_att_tilt_tag_box(&st, CX, CY, CX, CY, &tag) == 0 && tag.visible == 0U);
            t3_att_update(&st, 0, 0, 1000, 0U, 40U, 1U);
            assert((st.flags & T3_ATT_F_LEVEL) != 0U);
            assert(t3_att_tilt_tag_box(&st, CX, CY, CX, CY, &tag) == 0 && tag.visible == 0U);

            /* ~10 deg tilt -> outward tag (inward == 0), within clamp bounds */
            t3_att_init(&st);
            t3_att_update(&st, -174, 0, 985, 0U, 40U, 1U); /* ~10.0 deg roll right */
            int16_t px = 0, py = 0;
            t3_att_pip_xy(&st, CX, CY, 66, &px, &py);
            assert(t3_att_tilt_tag_box(&st, CX, CY, px, py, &tag) == 1 && tag.visible == 1U);
            assert(tag.inward == 0U && tag.cx > px);
            assert(tag.cx >= 17 && tag.cx <= 147 && tag.cy >= 48 && tag.cy <= 188);
            assert(tag.h == 11 && tag.x0 >= 1 && tag.x0 + tag.w <= 159);

            /* ~70 deg tilt -> outward > 58 px from centre -> flips inward (inward == 1) */
            t3_att_init(&st);
            t3_att_update(&st, -940, 0, 342, 0U, 40U, 1U); /* ~70.0 deg roll right */
            t3_att_pip_xy(&st, CX, CY, 66, &px, &py);
            assert(t3_att_tilt_tag_box(&st, CX, CY, px, py, &tag) == 1 && tag.visible == 1U);
            assert(tag.inward == 1U && tag.cx < px);
            assert(tag.cx >= 17 && tag.cx <= 147 && tag.cy >= 48 && tag.cy <= 188);
            assert(tag.x0 >= 1 && tag.x0 + tag.w <= 159);
            g_pass++;
        }

        /* 34. Phase 2f: exhaustive MENU/GRAPHS (2x3) and VIBMENU (2x2) tile hit-zone tests */
        {
            int cnt2x3[6] = { 0 };
            int cnt2x2[4] = { 0 };
            for (int y = -2; y < 242; y++) {
                for (int x = -2; x < 242; x++) {
                    int h3 = t3_menu_hit_2x3(x, y);
                    int h2 = t3_menu_hit_2x2(x, y);
                    int in_area = (x >= 0 && x < 240 && y >= 22 && y < 214);
                    if (in_area) {
                        /* Every (x, y) in tile area maps to exactly one valid tile; zero gaps */
                        assert(h3 >= 0 && h3 < 6);
                        assert(h2 >= 0 && h2 < 4);
                        int exp_col = (x < 120) ? 0 : 1;
                        int exp_r3  = (y < 88) ? 0 : ((y < 152) ? 1 : 2);
                        int exp_r2  = (y < 119) ? 0 : 1;
                        assert(h3 == exp_r3 * 2 + exp_col);
                        assert(h2 == exp_r2 * 2 + exp_col);
                        cnt2x3[h3]++;
                        cnt2x2[h2]++;
                    } else {
                        assert(h3 == -1);
                        assert(h2 == -1);
                    }
                }
            }
            /* Verify exact partition of 240 * 192 = 46,080 pixels with zero overlap */
            int sum3 = 0, sum2 = 0;
            for (int i = 0; i < 6; i++) {
                int exp_h = (i < 2) ? 66 : ((i < 4) ? 64 : 62);
                assert(cnt2x3[i] == 120 * exp_h);
                sum3 += cnt2x3[i];
            }
            for (int i = 0; i < 4; i++) {
                assert(cnt2x2[i] == ((i < 2) ? (120 * 97) : (120 * 95)));
                sum2 += cnt2x2[i];
            }
            assert(sum3 == 240 * 192);
            assert(sum2 == 240 * 192);
            /* Spot-check exact boundary edges */
            assert(t3_menu_hit_2x3(119, 87) == 0 && t3_menu_hit_2x3(120, 87) == 1);
            assert(t3_menu_hit_2x3(119, 88) == 2 && t3_menu_hit_2x3(120, 88) == 3);
            assert(t3_menu_hit_2x3(119, 151) == 2 && t3_menu_hit_2x3(119, 152) == 4);
            assert(t3_menu_hit_2x3(120, 213) == 5 && t3_menu_hit_2x3(120, 214) == -1);
            assert(t3_menu_hit_2x2(119, 118) == 0 && t3_menu_hit_2x2(120, 118) == 1);
            assert(t3_menu_hit_2x2(119, 119) == 2 && t3_menu_hit_2x2(120, 119) == 3);
            assert(t3_menu_hit_2x2(0, 21) == -1 && t3_menu_hit_2x2(0, 22) == 0);
            g_pass++;
        }

        /* 35. v0.5.2 P1 Item 2 / G4: bounded t3_handoff_wait() wired directly to t3_handoff_slot_t */
        {
            static const t3_handoff_ops_t ho_ops = {
                mock_ho_done, mock_ho_cancel, mock_ho_busy, mock_ho_delay
            };
            t3_handoff_slot_t s;
            memset(&s, 0, sizeof(s));

            /* 35a: immediate completion (0 ticks) */
            mock_ho_t m = { &s, 0U, -1, -1, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &m, 25U, 50U) == T3_HANDOFF_OK);
            assert(m.ticks == 0U);
            g_pass++;

            /* 35b: picked up at tick 1, finishes at tick 3 (within req_ticks=25) */
            memset(&s, 0, sizeof(s));
            t3_handoff_slot_submit(&s, 1, 0U);
            m = (mock_ho_t){ &s, 0U, 1, 3, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &m, 25U, 50U) == T3_HANDOFF_OK);
            assert(m.ticks == 3U && !s.pending && !s.busy);
            g_pass++;

            /* 35c: never picked up -> cancelled atomically after req_ticks */
            memset(&s, 0, sizeof(s));
            t3_handoff_slot_submit(&s, 1, 0U);
            m = (mock_ho_t){ &s, 0U, -1, -1, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &m, 10U, 20U) == T3_HANDOFF_CANCELLED);
            assert(m.ticks == 10U && !s.pending && !s.busy);
            g_pass++;

            /* 35d: picked up at tick 10 (boundary), busy finishes after 4 drain ticks */
            memset(&s, 0, sizeof(s));
            t3_handoff_slot_submit(&s, 1, 0U);
            m = (mock_ho_t){ &s, 0U, 10, 14, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &m, 10U, 20U) == T3_HANDOFF_DRAINED);
            assert(m.ticks == 14U && !s.pending && !s.busy);
            g_pass++;

            /* 35e: stuck busy beyond busy_ticks -> bounded exit, zero hang */
            memset(&s, 0, sizeof(s));
            t3_handoff_slot_submit(&s, 1, 0U);
            m = (mock_ho_t){ &s, 0U, 5, -1, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &m, 10U, 20U) == T3_HANDOFF_BUSY_TIMEOUT);
            assert(m.ticks == 30U && !s.pending && s.busy == 1U);
            assert(t3_handoff_wait(NULL, &m, 10U, 20U) == T3_HANDOFF_BUSY_TIMEOUT);
            g_pass++;

            /* 35f (F1 + M-1/M-2/M-3 + G4): full production slot-model test driving one real
             * t3_handoff_slot_t directly through t3_handoff_wait(), submit, pickup,
             * finalize_timeout, complete, and eval_finish. */
            t3_handoff_slot_t slot;
            memset(&slot, 0, sizeof(slot));
            int32_t pv = 0, err_v2 = 0;
            uint8_t ps = 0U;

            /* Step 1: Caller A submits want=4 (SCPI src=0), sampler picks up -> busy=1,
             * t3_handoff_wait stalls past busy_ticks -> BUSY_TIMEOUT -> finalize_timeout sets
             * timed_out=1 -> eval_finish returns -240 (v2=-3). */
            t3_handoff_slot_submit(&slot, 4, 0U);
            assert(t3_handoff_slot_pickup(&slot, &pv, &ps) == 1);
            assert(pv == 4 && ps == 0U && !slot.pending && slot.busy == 1U && slot.timed_out == 0U);
            mock_ho_t mA = { &slot, 0U, -1, -1, 1, 0 };
            t3_handoff_status_t stA = t3_handoff_wait(&ho_ops, &mA, 5U, 8U);
            assert(stA == T3_HANDOFF_BUSY_TIMEOUT);
            stA = t3_handoff_slot_finalize_timeout(&slot, stA);
            assert(stA == T3_HANDOFF_BUSY_TIMEOUT && slot.timed_out == 1U && slot.busy == 1U);
            assert(t3_handoff_eval_finish(stA, 4, 2, 2, &err_v2) == -240 && err_v2 == -3);

            /* Step 2: Caller B submits want=8 (UI src=1) on SAME live slot while A is still busy.
             * Sampler refuses pickup while busy; t3_handoff_wait -> CANCELLED_BUSY via real
             * t3_handoff_slot_cancel_if_pending(), leaving A's busy=1 and timed_out=1 intact! */
            t3_handoff_slot_submit(&slot, 8, 1U);
            assert(t3_handoff_slot_pickup(&slot, &pv, &ps) == 0); /* refused while A busy */
            mock_ho_t mB = { &slot, 0U, -1, 15, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &mB, 10U, 20U) == T3_HANDOFF_CANCELLED_BUSY);
            assert(mB.ticks == 10U && !slot.pending && slot.busy == 1U && slot.timed_out == 1U);
            assert(t3_handoff_eval_finish(T3_HANDOFF_CANCELLED_BUSY, 8, 8, 8, &err_v2) == -240 && err_v2 == -4);

            /* Step 3: Caller A finally finishes late -> t3_handoff_slot_complete emits +1 (late apply)
             * and clears busy & timed_out. Also verify -1 on late HW failure. */
            assert(t3_handoff_slot_complete(&slot, 1) == 1);
            assert(!slot.busy && !slot.timed_out && t3_handoff_slot_is_done(&slot) == 1);
            t3_handoff_slot_submit(&slot, 16, 0U);
            assert(t3_handoff_slot_pickup(&slot, &pv, &ps) == 1);
            assert(t3_handoff_slot_finalize_timeout(&slot, T3_HANDOFF_BUSY_TIMEOUT) == T3_HANDOFF_BUSY_TIMEOUT);
            assert(t3_handoff_slot_complete(&slot, 0) == -1);
            assert(!slot.busy && !slot.timed_out);

            /* Step 4 (M-1 boundary race): Caller C hits BUSY_TIMEOUT in t3_handoff_wait(),
             * and sampler completes C's op BEFORE finalize_timeout re-acquires s_snap_mutex.
             * finalize_timeout MUST see !busy and promote to DRAINED so normal readback & CFG_* run! */
            t3_handoff_slot_submit(&slot, 4, 0U);
            assert(t3_handoff_slot_pickup(&slot, &pv, &ps) == 1);
            /* Sampler completes just before caller re-locks (timed_out was still 0) */
            assert(t3_handoff_slot_complete(&slot, 1) == 0);
            t3_handoff_status_t stC = t3_handoff_slot_finalize_timeout(&slot, T3_HANDOFF_BUSY_TIMEOUT);
            assert(stC == T3_HANDOFF_DRAINED && slot.timed_out == 0U);
            assert(t3_handoff_eval_finish(stC, 4, 4, 4, &err_v2) == 0);

            /* Step 5 (M-2 CANCELLED readback & distinct v2=-6 pickup timeout):
             * Unstarted request cancelled when slot idle -> if HW already holds want -> 0;
             * if HW does not hold want -> -240 with v2=-6 (distinct from MIC_HW_ERR -2). */
            t3_handoff_slot_submit(&slot, 4, 0U);
            mock_ho_t mD = { &slot, 0U, -1, -1, 1, 0 };
            assert(t3_handoff_wait(&ho_ops, &mD, 4U, 8U) == T3_HANDOFF_CANCELLED);
            assert(t3_handoff_eval_finish(T3_HANDOFF_CANCELLED, 4, 4, 4, &err_v2) == 0);
            assert(t3_handoff_eval_finish(T3_HANDOFF_CANCELLED, 8, 4, 4, &err_v2) == -240 && err_v2 == -6);
            /* Normal mismatch still reports actual_hw */
            assert(t3_handoff_eval_finish(T3_HANDOFF_OK, 8, 4, 2, &err_v2) == -240 && err_v2 == 2);
            g_pass++;
        }

        /* 36. v0.5.2 P1 Item 5: static-page repaint cache & 6 invalidation paths */
        {
            t3_ui_cache_t c;
            memset(&c, 0, sizeof(c));
            /* First draw on page -> full repaint */
            t3_ui_dirty_t d = t3_ui_cache_eval(&c, 1U, 0x10U, 0xAAULL, 100ULL, 0);
            assert(d.draw_top == 1U && d.draw_body == 1U && d.draw_dyn == 1U);
            /* Steady-state unchanged -> zero repaint */
            d = t3_ui_cache_eval(&c, 1U, 0x10U, 0xAAULL, 100ULL, 0);
            assert(d.draw_top == 0U && d.draw_body == 0U && d.draw_dyn == 0U);
            /* Path 1: BLE / time_synced / top-bar change -> top only */
            d = t3_ui_cache_eval(&c, 1U, 0x12U, 0xAAULL, 100ULL, 0);
            assert(d.draw_top == 1U && d.draw_body == 0U && d.draw_dyn == 0U);
            /* Path 2: Dynamic row change (e.g., ABOUT uptime 1 Hz) -> dyn only */
            d = t3_ui_cache_eval(&c, 1U, 0x12U, 0xAAULL, 101ULL, 0);
            assert(d.draw_top == 0U && d.draw_body == 0U && d.draw_dyn == 1U);
            /* Path 3: Settings / config / rotation change -> body only (or top+body) */
            d = t3_ui_cache_eval(&c, 1U, 0x12U, 0xABULL, 101ULL, 0);
            assert(d.draw_top == 0U && d.draw_body == 1U && d.draw_dyn == 0U);
            /* Path 4: Page change -> full repaint */
            d = t3_ui_cache_eval(&c, 2U, 0x12U, 0xABULL, 101ULL, 0);
            assert(d.draw_top == 1U && d.draw_body == 1U && d.draw_dyn == 1U);
            /* Path 5: Popup open/close or tile flash via explicit invalidate -> full repaint */
            t3_ui_cache_invalidate(&c);
            d = t3_ui_cache_eval(&c, 2U, 0x12U, 0xABULL, 101ULL, 0);
            assert(d.draw_top == 1U && d.draw_body == 1U && d.draw_dyn == 1U);
            /* Path 6: force_full (s_need_full_clear / s_need_redraw / F4 safety refresh) -> full repaint */
            d = t3_ui_cache_eval(&c, 2U, 0x12U, 0xABULL, 101ULL, 1);
            assert(d.draw_top == 1U && d.draw_body == 1U && d.draw_dyn == 1U);
            g_pass++;
        }

        /* 37 (F5): strict -200 SCPI error mapping vs pass-through contracts */
        {
            t3_meas_ops_t f5_ops = s_mock_ops;
            f5_ops.log_clear          = f5_void_m240;
            f5_ops.zero_altitude      = f5_void_m240;
            f5_ops.reset_accumulators = f5_void_m240;
            f5_ops.zero_current       = f5_void_m240;
            f5_ops.att_zero_clear     = f5_void_m240;
            f5_ops.vib_get_status     = f5_str_m240;
            f5_ops.mic_get_status     = f5_str_m240;
            f5_ops.aud_cap_status     = f5_str_m240;
            f5_ops.aud_cap_start      = f5_void_m240; /* pass-through contract */
            f5_ops.diag_get_ui_state     = f5_str_m240;
            f5_ops.diag_dcache_fill      = f5_str_m240;
            f5_ops.diag_dcache_check     = f5_str_m240;
            f5_ops.diag_mic_set_bl       = f5_u8_m240;
            f5_ops.diag_aud_bench_status = f5_str_m240;
            f5_ops.diag_aud_force_drop   = f5_void_m240;
            f5_ops.diag_aud_force_expire = f5_void_m240;
            f5_ops.diag_lcd_info         = f5_str_m240;
            f5_ops.diag_lcd_probe        = f5_str_m240;
            f5_ops.diag_get_mem          = f5_str_m240; /* pass-through contract */
            t3_scpi_config_t f5_cfg = cfg;
            f5_cfg.meas_ops = &f5_ops;
            assert(t3_scpi_global_init(&f5_cfg) == 0);

            /* Strict handlers MUST map -240 -> -200,"Execution error" */
            const char *strict_cmds[] = {
                "SYST:LOG:CLE\n", "SENS:PRES:ZERO\n", "SENS:ACC:RES\n",
                "SENS:CURR:ZERO\n", "SENS:ORI:ZERO:CLE\n", "SENS:VIB:STATus?\n",
                "SENS:MIC:STATus?\n", "AUD:CAP:STATus?\n",
            };
            for (size_t i = 0; i < sizeof(strict_cmds) / sizeof(strict_cmds[0]); i++) {
                const char *exp_out = strchr(strict_cmds[i], '?') ? "\n" : "";
                send_and_expect(&ch, &cap, strict_cmds[i], exp_out);
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
            }
            /* Pass-through handler preserves -240 */
            send_and_expect(&ch, &cap, "AUD:CAP:START\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-240,\"Error\"\n");
            g_pass++;

            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            const char *strict_diag[] = {
                "DIAG:UI:STATe?\n", "DIAG:DCAChe:FILL?\n", "DIAG:DCAChe:CHeck?\n",
                "DIAG:MIC:BL 50\n", "DIAG:AUD:BENCh?\n", "DIAG:AUD:DROP\n",
                "DIAG:AUD:EXPIre\n", "DIAG:LCD:INFO?\n", "DIAG:LCD:BENCh?\n",
            };
            for (size_t i = 0; i < sizeof(strict_diag) / sizeof(strict_diag[0]); i++) {
                const char *exp_out = strchr(strict_diag[i], '?') ? "\n" : "";
                send_and_expect(&ch, &cap, strict_diag[i], exp_out);
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
            }
            /* Pass-through DIAG handler preserves -240 */
            send_and_expect(&ch, &cap, "DIAG:MEM?\n", "\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-240,\"Error\"\n");
            send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
            g_pass++;
            assert(t3_scpi_global_init(&cfg) == 0);
        }

        /* 38 (P2 Item 6 / B-1): 16-bank ping-pong queue, stalled-consumer overrun rejection,
         * mid-memcpy tear rejection, block conservation, and partial-block snapshot parity */
        {
            t3_aud_pp_t pp;
            t3_aud_pp_init(&pp);
            int16_t banks[T3_AUD_PP_SLOTS][4];
            int16_t out[4];
            volatile uint32_t bsp_wr = 0U;
            assert(T3_AUD_PP_SLOTS == 16U);

            /* Inactive queue ignores ISR pushes */
            assert(t3_aud_pp_push_isr(&pp, banks[0], 4U, 0U) == 0);
            t3_aud_pp_start(&pp);

            /* 38a: Normal steady-state FIFO ordering across 40 wrapped blocks */
            for (uint32_t b = 0U; b < 40U; b++) {
                uint32_t seq = bsp_wr;
                bsp_wr = seq + 1U;
                uint32_t idx = seq & (T3_AUD_PP_SLOTS - 1U);
                for (int k = 0; k < 4; k++) banks[idx][k] = (int16_t)(b * 10 + k);
                assert(t3_aud_pp_push_isr(&pp, banks[idx], 4U, seq) == 1);
                assert(t3_aud_pp_pop_copy(&pp, out, 4U, &bsp_wr) == 4U);
                for (int k = 0; k < 4; k++) assert(out[k] == (int16_t)(b * 10 + k));
            }
            assert(t3_aud_pp_pop_copy(&pp, out, 4U, &bsp_wr) == 0U);
            assert(pp.overruns == 0U && pp.drop_sticky == 0U);

            /* 38b (B-1 blocker proof): Stalled consumer while BSP rotates 25 IRQs through
             * 16 rotating banks. IRQs 0..14 queue (15 banks); IRQs 15..24 are refused by push_isr
             * AND BSP overwrites slots 0..8 (tags 0..8) with blocks 16..24!
             * pop_copy MUST drop tags 0..8 without ever delivering overwritten samples,
             * deliver ONLY intact tags 9..14 strictly in order with zero duplicates,
             * satisfy exact conservation (delivered + overruns == 25), and set drop_sticky
             * both on the skipped prefix AND when block 25 resumes after the 15..24 gap. */
            t3_aud_pp_start(&pp);
            bsp_wr = 0U;
            for (uint32_t b = 0U; b < 25U; b++) {
                uint32_t seq = bsp_wr;
                bsp_wr = seq + 1U; /* claimed BEFORE write, matching t3_bsp.c */
                uint32_t idx = seq & (T3_AUD_PP_SLOTS - 1U);
                for (int k = 0; k < 4; k++) banks[idx][k] = (int16_t)(b * 100 + k);
                int pushed = t3_aud_pp_push_isr(&pp, banks[idx], 4U, seq);
                assert(pushed == ((b < 15U) ? 1 : 0));
            }
            assert(pp.hwm_samples == 15U * 4U);
            assert(pp.overruns == 10U); /* blocks 15..24 refused */
            uint32_t delivered = 0U;
            int16_t prev_blk_id = -1;
            while (t3_aud_pp_pop_copy(&pp, out, 4U, &bsp_wr) == 4U) {
                int16_t blk_id = (int16_t)(out[0] / 100);
                /* Must be untorn (all 4 samples match same block) & strictly increasing */
                for (int k = 0; k < 4; k++) assert(out[k] == (int16_t)(blk_id * 100 + k));
                assert(blk_id > prev_blk_id);
                assert(blk_id >= 9 && blk_id <= 14); /* blocks 0..8 were overwritten by 16..24! */
                prev_blk_id = blk_id;
                delivered++;
            }
            assert(delivered == 6U);              /* blocks 9..14 delivered cleanly */
            assert(pp.overruns == 19U);           /* 10 refused (15..24) + 9 overwritten (0..8) */
            assert(delivered + pp.overruns == 25U); /* exact block conservation! */
            assert(pp.drop_sticky == 1U);

            /* Clear drop_sticky as emit_block does, then push block 25: gap 14->25 MUST re-arm drop_sticky */
            pp.drop_sticky = 0U;
            {
                uint32_t seq = bsp_wr; /* 25 */
                bsp_wr = seq + 1U;
                uint32_t idx = seq & (T3_AUD_PP_SLOTS - 1U);
                for (int k = 0; k < 4; k++) banks[idx][k] = (int16_t)(2500 + k);
                assert(t3_aud_pp_push_isr(&pp, banks[idx], 4U, seq) == 1);
                assert(t3_aud_pp_pop_copy(&pp, out, 4U, &bsp_wr) == 4U);
                assert(out[0] == 2500 && out[3] == 2503);
                assert(pp.drop_sticky == 1U); /* gap 14 -> 25 flagged cleanly! */
            }

            /* 38c (B-1 mid-copy tear / exact boundary): tag=0, bsp_wr=16 -> still intact;
             * bsp_wr=17 (block 16 started writing slot 0) -> MUST drop! */
            t3_aud_pp_start(&pp);
            bsp_wr = 1U;
            banks[0][0] = 777;
            assert(t3_aud_pp_push_isr(&pp, banks[0], 4U, 0U) == 1);
            bsp_wr = T3_AUD_PP_SLOTS + 1U; /* 17: slot 0 overwrite started */
            assert(t3_aud_pp_pop_copy(&pp, out, 4U, &bsp_wr) == 0U);
            assert(pp.overruns == 1U && pp.drop_sticky == 1U);
            t3_aud_pp_stop(&pp);
            assert(t3_aud_pp_push_isr(&pp, banks[0], 4U, 17U) == 0);

            /* 38d (B-1 partial-block snapshot parity): 5 partial 128-sample banks ->
             * gathering 512 samples MUST yield contiguous 128..639 with ZERO repeated samples */
            {
                static int16_t snap_banks[T3_AUD_PP_SLOTS][T3_AUD_PP_BANK_SMP];
                uint16_t snap_lens[T3_AUD_PP_SLOTS];
                int16_t snap_out[512];
                memset(snap_banks, 0, sizeof(snap_banks));
                memset(snap_lens, 0, sizeof(snap_lens));
                for (uint32_t b = 0U; b < 5U; b++) {
                    snap_lens[b] = 128U;
                    for (uint16_t i = 0U; i < 128U; i++) {
                        snap_banks[b][i] = (int16_t)(b * 128U + i);
                    }
                }
                uint32_t oldest = 99U;
                assert(t3_aud_pp_gather_snapshot(snap_banks, snap_lens, 5U, 512U, snap_out, &oldest) == 0);
                assert(oldest == 1U);
                for (uint16_t i = 0U; i < 512U; i++) {
                    assert(snap_out[i] == (int16_t)(128U + i));
                }
                /* Fewer than 512 available samples returns -1 */
                assert(t3_aud_pp_gather_snapshot(snap_banks, snap_lens, 3U, 512U, snap_out, &oldest) == -1);
            }
            g_pass++;
        }

        /* 39 (P2 Item 7): Event-driven audio_task pend timeout policy */
        {
            assert(t3_audio_pend_ticks((uint8_t)T3_AUD_STATE_IDLE) == 0U);
            assert(t3_audio_pend_ticks((uint8_t)T3_AUD_STATE_REC) == 20U);
            assert(t3_audio_pend_ticks((uint8_t)T3_AUD_STATE_SENDING) == 20U);
            g_pass++;
        }

        /* 40 (P2b / D10): Single unified firmware build — runtime unlock, 8 read-only vs
         * 23 disruptive DIAG:* gating, SYST:DEB:LEV, *RST volatility, C2 advisory popup
         * isolation, and top_sig DG pill repaint-cache trigger */
        {
            /* 40a: Single version string & boot defaults */
            assert(strcmp(T3_FW_VERSION, "0.6.3-scpi") == 0);
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:DIAG:STAT?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV?\n", "0\n");
            assert(g_t3_dbg_level == 0U);
            g_pass++;

            /* 40b: Locked state — all 8 read-only DIAG:* queries succeed with 0,"No error" */
            mock.diag_lcd_info_calls  = 0;
            mock.diag_lcd_probe_calls = 0;
            const char *ro_diag[] = {
                "DIAG:UI:STAT?\n",
                "DIAG:ROT?\n",
                "DIAG:I2C:MODE? BUS1\n",
                "DIAG:I2C:STATs? BUS1\n",
                "DIAG:MEM?\n",
                "DIAG:MIC:REGS?\n",
                "DIAG:AUD:BENCh?\n",
                "DIAG:LCD:INFO?\n",
            };
            for (size_t i = 0; i < sizeof(ro_diag) / sizeof(ro_diag[0]); i++) {
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)ro_diag[i], strlen(ro_diag[i]));
                assert(cap.len > 1U && cap.buf[cap.len - 1U] == '\n');
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            }
            assert(mock.diag_lcd_info_calls == 1 && mock.diag_lcd_probe_calls == 0);
            g_pass++;

            /* 40c: Locked state — all 23 disruptive DIAG:* commands return -221 and log
             * DIAG_LOCKED with their distinct cmd_id 1..23 */
            static const struct {
                const char *cmd;
                int32_t     id;
            } locked_cmds[23] = {
                { "DIAG:TOUCh:TAP 10,10\n",          1 },
                { "DIAG:TOUCh:SWIPe 10,10,20,20\n",  2 },
                { "DIAG:KEY L\n",                    3 },
                { "DIAG:UI:PAGE HOME\n",             4 },
                { "DIAG:ROT 90\n",                   5 },
                { "DIAG:I2C:SCAN? BUS1\n",           6 },
                { "DIAG:I2C:MODE BUS1,SOFT,100\n",   7 },
                { "DIAG:I2C:STRess BUS1,10\n",       8 },
                { "DIAG:I2C:STRess:ABORt\n",         9 },
                { "DIAG:I2C:STATs:RESet BUS1\n",    10 },
                { "DIAG:LOG:BURSt 1\n",             11 },
                { "DIAG:VIB:HOLD 50\n",             12 },
                { "DIAG:VIB:MOTOR 50,1\n",          13 },
                { "DIAG:MIC:PREG 1\n",              14 },
                { "DIAG:MIC:WAKE ON\n",             15 },
                { "DIAG:MIC:BENCh?\n",              16 },
                { "DIAG:DCAChe:FILL?\n",            17 },
                { "DIAG:DCAChe:CHECk?\n",           18 },
                { "DIAG:MIC:BL 50\n",               19 },
                { "DIAG:AUD:BENCh 238,1000\n",      20 },
                { "DIAG:AUD:DROP\n",                21 },
                { "DIAG:AUD:EXPIre\n",              22 },
                { "DIAG:LCD:BENCh?\n",              23 },
            };
            mock.diag_locked_calls = 0;
            uint32_t seen_mask = 0U;
            for (int i = 0; i < 23; i++) {
                mock.diag_last_locked_cmd = 0;
                const char *exp_out = strchr(locked_cmds[i].cmd, '?') ? "\n" : "";
                send_and_expect(&ch, &cap, locked_cmds[i].cmd, exp_out);
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
                assert(mock.diag_last_locked_cmd == locked_cmds[i].id);
                seen_mask |= (1U << (uint32_t)locked_cmds[i].id);
            }
            assert(mock.diag_locked_calls == 23);
            assert(seen_mask == ((1U << 24) - 2U)); /* bits 1..23 all set */
            assert(mock.diag_lcd_probe_calls == 0);
            g_pass++;

            /* 40d: Unlock/lock transitions, DIAG:LCD:BENCh? unlocked, *RST re-lock, and
             * peaceful coexistence with SYST:DIAG:LOOP? and SYST:DIAG:MEM? */
            send_and_expect(&ch, &cap, "SYST:DIAG MAYBE\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "1\n");
            send_and_expect(&ch, &cap, "SYST:DIAG:STAT?\n", "1\n");
            send_and_expect(&ch, &cap, "DIAG:LCD:BENCh?\n",
                            "DPI=0x00000108,RE=0,DMA=900,SEM=950,LEG=1800,FRM=1234/2345,FB=150\n");
            assert(mock.diag_lcd_probe_calls == 1);
            send_and_expect(&ch, &cap, "SYST:DIAG:LOOP?\n", "0\n");
            mock.snap.heap_free_b = 76000U;
            mock.snap.heap_min_free_sampled = 76000U;
            mock.snap.heap_total_b = 120000U;
            send_and_expect(&ch, &cap, "SYST:DIAG:MEM?\n", "76000,76000,120000\n");
            send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "0\n");
            send_and_expect(&ch, &cap, "DIAG:LCD:BENCh?\n", "\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "SYST:DIAG:STAT 1\n", "");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV 3\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "1\n");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV?\n", "3\n");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV?\n", "0\n");
            assert(g_t3_dbg_level == 0U);
            g_pass++;

            /* 40e: SYST:DEB:LEV full numeric & keyword matrix + error codes */
            static const struct {
                const char *arg;
                const char *exp;
                uint8_t     num;
            } dbg_ok[] = {
                { "0",       "0\n", 0U },
                { "1",       "1\n", 1U },
                { "2",       "2\n", 2U },
                { "3",       "3\n", 3U },
                { "off",     "0\n", 0U },
                { "ERR",     "1\n", 1U },
                { "Error",   "1\n", 1U },
                { "info",    "2\n", 2U },
                { "VERB",    "3\n", 3U },
                { "verbose", "3\n", 3U },
            };
            for (size_t i = 0; i < sizeof(dbg_ok) / sizeof(dbg_ok[0]); i++) {
                char cmd[48];
                snprintf(cmd, sizeof(cmd), "SYST:DEB:LEV %s\n", dbg_ok[i].arg);
                send_and_expect(&ch, &cap, cmd, "");
                send_and_expect(&ch, &cap, "SYST:DEB:LEV?\n", dbg_ok[i].exp);
                assert(g_t3_dbg_level == dbg_ok[i].num);
            }
            send_and_expect(&ch, &cap, "SYST:DEB:LEV -1\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV 4\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV FOO\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:DEB:LEV?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;

            /* 40f: C2 advisory popup isolation matrix (t3_adv_state_t vs t3_popup_state_t) */
            t3_popup_state_t op_pop;
            t3_adv_state_t   adv;
            char             lbuf[32];
            t3_popup_init(&op_pop);
            t3_adv_init(&adv);

            /* (1) Operator popup active -> advisory dropped, operator popup & ACK untouched */
            assert(t3_popup_show(&op_pop, "OP CHECK", 10, 0, 1000U) == 0);
            assert(op_pop.active == 1U && op_pop.ack == 0U);
            assert(t3_adv_show(&adv, &op_pop, "DIAG UNLOCKED|REMOTE CTRL ON",
                               T3_DIAG_ADV_AUTO_MS, 1U, 1050U) == 1);
            assert(adv.active == 0U && op_pop.active == 1U && op_pop.ack == 0U);

            /* (2) Dismissing advisory NEVER touches operator popup ACK */
            assert(t3_popup_clear(&op_pop, 1U) == 1);
            assert(op_pop.active == 0U && op_pop.ack == 0U);
            assert(t3_adv_show(&adv, &op_pop, "DIAG UNLOCKED|REMOTE CTRL ON",
                               T3_DIAG_ADV_AUTO_MS, 1U, 2000U) == 0);
            assert(adv.active == 1U && adv.accent == 1U && adv.line_cnt == 2U);
            assert(t3_adv_get_line(&adv, 0U, lbuf, sizeof(lbuf)) > 0U &&
                   strcmp(lbuf, "DIAG UNLOCKED") == 0);
            assert(t3_adv_get_line(&adv, 1U, lbuf, sizeof(lbuf)) > 0U &&
                   strcmp(lbuf, "REMOTE CTRL ON") == 0);
            assert(t3_adv_dismiss(&adv) == 1);
            assert(adv.active == 0U && op_pop.ack == 0U);
            assert(t3_adv_dismiss(&adv) == 0);

            /* (3) Operator popup pre-empts active advisory cleanly */
            assert(t3_adv_show(&adv, &op_pop, "DIAG LOCKED|NORMAL MODE",
                               T3_DIAG_ADV_AUTO_MS, 0U, 3000U) == 0);
            assert(adv.active == 1U);
            assert(t3_popup_show(&op_pop, "URGENT", 5, 0, 3100U) == 0);
            t3_adv_clear(&adv);
            assert(adv.active == 0U && op_pop.active == 1U && op_pop.ack == 0U);
            t3_popup_clear(&op_pop, 1U);

            /* (4) 3 s auto-dismiss across uint32_t wrap */
            uint32_t wrap_t0 = 0xFFFFFF00U;
            assert(t3_adv_show(&adv, &op_pop, "DIAG UNLOCKED|LINE2",
                               T3_DIAG_ADV_AUTO_MS, 1U, wrap_t0) == 0);
            assert(adv.line_cnt == 2U);
            assert(t3_adv_get_line(&adv, 1U, lbuf, sizeof(lbuf)) > 0U &&
                   strcmp(lbuf, "LINE2") == 0);
            assert(t3_adv_tick(&adv, wrap_t0 + T3_DIAG_ADV_AUTO_MS - 1U) == 0 && adv.active == 1U);
            assert(t3_adv_tick(&adv, wrap_t0 + T3_DIAG_ADV_AUTO_MS) == 1 && adv.active == 0U);

            /* (5) Second advisory replaces first cleanly without stacking */
            assert(t3_adv_show(&adv, &op_pop, "FIRST|AAA", T3_DIAG_ADV_AUTO_MS, 1U, 10000U) == 0);
            assert(t3_adv_show(&adv, &op_pop, "SECOND|BBB", T3_DIAG_ADV_AUTO_MS, 0U, 10500U) == 0);
            assert(adv.active == 1U && adv.accent == 0U && adv.line_cnt == 2U);
            assert(t3_adv_get_line(&adv, 0U, lbuf, sizeof(lbuf)) > 0U && strcmp(lbuf, "SECOND") == 0);
            assert(t3_adv_get_line(&adv, 1U, lbuf, sizeof(lbuf)) > 0U && strcmp(lbuf, "BBB") == 0);
            g_pass++;

            /* 40g: top_sig DG pill bit (1U << 15) triggers top-bar redraw without body redraw */
            t3_ui_cache_t uc;
            t3_ui_cache_invalidate(&uc);
            uint32_t sig_locked   = (0U << 15) | (2U << 11);
            uint32_t sig_unlocked = (1U << 15) | (2U << 11);
            t3_ui_dirty_t p1 = t3_ui_cache_eval(&uc, 1U, sig_locked, 0x1234ULL, 0ULL, 0);
            assert(p1.draw_top == 1U && p1.draw_body == 1U);
            t3_ui_dirty_t p2 = t3_ui_cache_eval(&uc, 1U, sig_locked, 0x1234ULL, 0ULL, 0);
            assert(p2.draw_top == 0U && p2.draw_body == 0U);
            t3_ui_dirty_t p3 = t3_ui_cache_eval(&uc, 1U, sig_unlocked, 0x1234ULL, 0ULL, 0);
            assert(p3.draw_top == 1U && p3.draw_body == 0U);
            t3_ui_dirty_t p4 = t3_ui_cache_eval(&uc, 1U, sig_locked, 0x1234ULL, 0ULL, 0);
            assert(p4.draw_top == 1U && p4.draw_body == 0U);
            g_pass++;

            /* 40h (G1): DIAG:DCAChe:FILL?/CHECk? rejected with -221 while MIC ON or capture active */
            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
            send_and_expect(&ch, &cap, "DIAG:DCAChe:FILL?\n", "\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "DIAG:DCAChe:CHECk?\n", "\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "SENS:MIC:STAT OFF\n", "");
            send_and_expect(&ch, &cap, "DIAG:DCAChe:FILL?\n", "ADDR=0x00374208,LEN=8192\n");
            send_and_expect(&ch, &cap, "DIAG:DCAChe:CHECk?\n", "OK,ADDR=0x00374208,LEN=8192,BAD=0\n");
            send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;

            /* 40i (G2): Lock (SYST:DIAG OFF) and *RST undo persistent DIAG side effects:
             * backlight -> 100, PREG -> 0, I2C backend -> defaults (BUS0=SOFT/100, BUS1=HW0/400),
             * and DIAG:ROT -> configured DISPlay:ROTation. */
            send_and_expect(&ch, &cap, "DISP:ROT 90\n", "");
            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            send_and_expect(&ch, &cap, "DIAG:MIC:BL 20\n", "");
            send_and_expect(&ch, &cap, "DIAG:MIC:PREG 1\n", "");
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS1,SOFT,100\n", "");
            send_and_expect(&ch, &cap, "DIAG:ROT 180\n", "");
            assert(mock.diag_mic_bl == 20U && mock.diag_mic_preg == 1U);
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS1\n", "SOFT,100\n");
            send_and_expect(&ch, &cap, "DIAG:ROT?\n", "180,180\n");
            /* Re-lock restores all 4 */
            send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
            assert(mock.diag_mic_bl == 100U && mock.diag_mic_preg == 0U);
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS0\n", "SOFT,100\n");
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS1\n", "HW0,400\n");
            send_and_expect(&ch, &cap, "DISP:ROT?\n", "90,90\n");
            /* Same restoration on *RST */
            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            send_and_expect(&ch, &cap, "DIAG:MIC:BL 15\n", "");
            send_and_expect(&ch, &cap, "DIAG:MIC:PREG 1\n", "");
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE BUS0,HW0,100\n", "");
            send_and_expect(&ch, &cap, "DIAG:ROT 270\n", "");
            send_and_expect(&ch, &cap, "*RST\n", "");
            assert(mock.diag_mic_bl == 100U && mock.diag_mic_preg == 0U);
            send_and_expect(&ch, &cap, "SYST:DIAG?\n", "0\n");
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS0\n", "SOFT,100\n");
            send_and_expect(&ch, &cap, "DIAG:I2C:MODE? BUS1\n", "HW0,400\n");
            send_and_expect(&ch, &cap, "DISP:ROT?\n", "90,90\n");
            send_and_expect(&ch, &cap, "DISP:ROT AUTO\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 41 (P3 Commit 1 / D8): OEM KV00 field map & v_offset fixtures (both retail units) */
        {
            static const struct {
                float vg, ig, voff, iz;
            } fixtures[2] = {
                { 0.997478f, 0.997506f, 0.008041f, 0.000500f }, /* Unit A */
                { 0.999085f, 0.996016f, 0.009665f, 0.000500f }, /* Unit B */
            };
            for (int u = 0; u < 2; u++) {
                uint8_t rec[84];
                memset(rec, 0, sizeof(rec));
                rec[0] = 0x3FU; /* FDB_KV_WRITE */
                rec[4] = 'K'; rec[5] = 'V'; rec[6] = '0'; rec[7] = '0';
                rec[16] = 12U;  /* name_len */
                rec[20] = 48U;  /* val_len = 48 LE */
                memcpy(&rec[24], "550c00000001", 12U);
                /* Value floats at +0,+4,+8,+12 (rec[36..51], kv_pos+32..+47) + duplicate at +24..+36 */
                float vals[4] = { fixtures[u].vg, fixtures[u].ig, fixtures[u].voff, fixtures[u].iz };
                memcpy(&rec[36], vals, sizeof(vals));
                memcpy(&rec[60], vals, sizeof(vals));
                uint32_t crc = t3_fdb_crc32_ieee(&rec[16], 68U);
                rec[12] = (uint8_t)(crc & 0xFFU);
                rec[13] = (uint8_t)((crc >> 8) & 0xFFU);
                rec[14] = (uint8_t)((crc >> 16) & 0xFFU);
                rec[15] = (uint8_t)((crc >> 24) & 0xFFU);

                t3_oem_cal_t parsed;
                memset(&parsed, 0, sizeof(parsed));
                assert(t3_oem_cal_parse_kv00(rec, sizeof(rec), 4U, &parsed) == 0);
                assert(fabsf(parsed.v_gain - fixtures[u].vg) < 1e-6f);
                assert(fabsf(parsed.i_gain - fixtures[u].ig) < 1e-6f);
                assert(fabsf(parsed.v_offset_v - fixtures[u].voff) < 1e-6f);
                assert(fabsf(parsed.i_zero_a - fixtures[u].iz) < 1e-6f);

                /* VBUS v_offset application & non-negative clamp */
                int32_t voff_uv = (int32_t)(parsed.v_offset_v * 1e6f);
                int32_t v5 = t3_meas_apply_vbus_uv(3100U, 1612.3f * parsed.v_gain, voff_uv);
                int32_t v5_no_off = t3_meas_apply_vbus_uv(3100U, 1612.3f * parsed.v_gain, 0);
                assert(v5 - v5_no_off == voff_uv);
                assert(t3_meas_apply_vbus_uv(0U, 1612.3f, -15000) == 0);

                /* Deleted status_table != 0x3F rejected */
                rec[0] = 0x1FU;
                assert(t3_oem_cal_parse_kv00(rec, sizeof(rec), 4U, &parsed) == -1);
                rec[0] = 0x3FU;

                /* Corrupt CRC rejected */
                rec[40] ^= 0x01U;
                assert(t3_oem_cal_parse_kv00(rec, sizeof(rec), 4U, &parsed) == -1);
                rec[40] ^= 0x01U;

                /* Out-of-range v_offset (+0.15 V) rejected even with valid CRC */
                float bad_voff = 0.15f;
                memcpy(&rec[44], &bad_voff, 4U);
                uint32_t bcrc = t3_fdb_crc32_ieee(&rec[16], 68U);
                rec[12] = (uint8_t)(bcrc & 0xFFU);
                rec[13] = (uint8_t)((bcrc >> 8) & 0xFFU);
                rec[14] = (uint8_t)((bcrc >> 16) & 0xFFU);
                rec[15] = (uint8_t)((bcrc >> 24) & 0xFFU);
                assert(t3_oem_cal_parse_kv00(rec, sizeof(rec), 4U, &parsed) == -1);
            }
            g_pass++;
        }

        /* 42 (P3 Commit 2 / C4 + D7): Hysteretic current dead-band (v0.5.1 parity at 1.00 mA,
         * hysteresis edges, 0.00 mA passthrough, SCPI SENSe:CURRent:DEADband) & gated-absolute
         * Ah/Wh integration with variable dt_us */
        {
            /* 42a: C4 exact v0.5.1 parity at default 1.00 mA on discrete 500 uA/LSB steps */
            t3_curr_db_t db;
            t3_curr_db_init(&db);
            assert(db.deadband_ua == 1000U && db.in_zero == 1U);
            static const int32_t lsb_seq[] = {
                0, 500, -500, 1000, 500, -1000, -500, 1500, 1000, 500, 0, -1500, -1000, 0
            };
            for (size_t i = 0; i < sizeof(lsb_seq) / sizeof(lsb_seq[0]); i++) {
                int32_t raw = lsb_seq[i];
                int32_t v51 = (raw > -1000 && raw < 1000) ? 0 : raw;
                int32_t v52 = t3_curr_db_apply(&db, raw);
                assert(v52 == v51);
            }

            /* 42b: C4 hysteresis edges at 1.00 mA (exit >= 1000, enter < 750) and 4.00 mA (4000 / 3000) */
            t3_curr_db_init(&db);
            assert(t3_curr_db_apply(&db, 999) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 1000) == 1000 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, 750) == 750 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, -750) == -750 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, 749) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 850) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, -1000) == -1000 && db.in_zero == 0U);

            t3_curr_db_set(&db, 4000U);
            assert(t3_curr_db_apply(&db, 0) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 3999) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 4000) == 4000 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, 3000) == 3000 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, 2999) == 0 && db.in_zero == 1U);

            /* 0.00 mA disables deadband completely */
            t3_curr_db_set(&db, 0U);
            assert(t3_curr_db_apply(&db, 500) == 500 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, -500) == -500 && db.in_zero == 0U);
            g_pass++;

            /* 42c: D7 gated-absolute Ah/Wh integration with variable dt_us (2 ms..50 ms) */
            t3_acc_integ_t acc;
            t3_acc_integ_reset(&acc);
            uint64_t chg_uas = 0ULL, eng_uws = 0ULL, act_ms = 0ULL;
            /* Inside dead-band (in_zero=1) -> zero creep even over 100 s */
            for (int k = 0; k < 1000; k++) {
                t3_acc_integ_step(&acc, 1U, 500, 2500, 100000U, &chg_uas, &eng_uws, &act_ms);
            }
            assert(chg_uas == 0ULL && eng_uws == 0ULL && act_ms == 0U);
            /* Variable dt_us summing to exactly 10.000000 s at 1.000 A, 5.000 W (5,000,000 uW):
             * cycle of {2000, 3000, 5000, 10000, 20000, 10000} us = 50,000 us x 200 = 10 s */
            static const uint32_t dts[6] = { 2000U, 3000U, 5000U, 10000U, 20000U, 10000U };
            for (int rep = 0; rep < 200; rep++) {
                for (int j = 0; j < 6; j++) {
                    t3_acc_integ_step(&acc, 0U, 1000000, 5000000LL, dts[j],
                                      &chg_uas, &eng_uws, &act_ms);
                }
            }
            assert(chg_uas == 10000000ULL);  /* exact 10.000000 As */
            assert(eng_uws == 50000000ULL);  /* exact 50.000000 Ws */
            assert(act_ms == 10000ULL);      /* exact 10,000 ms (uint64_t, M7) */
            assert(acc.chg_rem_uaus == 0ULL && acc.eng_rem_uwus == 0ULL && acc.time_rem_us == 0U);
            g_pass++;

            /* 42e (P3-M3): Real unit non-500 uA step (i_gain=0.996 -> 498 uA/LSB):
             * 2 LSB = 996 uA stays 0 while in_zero, exits at 3 LSB (1494 uA), stays sticky at 996 uA,
             * re-enters 0 at 498 uA (< 750 uA); t3_curr_db_reenter_zero() forces in_zero=1. */
            t3_curr_db_init(&db);
            assert(t3_curr_db_apply(&db, 498) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 996) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, 1494) == 1494 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, 996) == 996 && db.in_zero == 0U); /* sticky band 750..999 uA */
            t3_curr_db_reenter_zero(&db);
            assert(db.in_zero == 1U && db.deadband_ua == 1000U);
            assert(t3_curr_db_apply(&db, 996) == 0 && db.in_zero == 1U);
            assert(t3_curr_db_apply(&db, -1494) == -1494 && db.in_zero == 0U);
            assert(t3_curr_db_apply(&db, -498) == 0 && db.in_zero == 1U);
            g_pass++;

            /* 42d: SCPI SENSe:CURRent:DEADband set/query/MIN/MAX/DEF/errors and *RST */
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "1.00\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD 0\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "0.00\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD 2.5\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "2.50\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD MAX\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "10.00\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD MIN\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "0.00\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD DEF\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "1.00\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD -0.5\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD 10.1\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD BOGUS\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-104,\"Data type error\"\n");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD 5.0\n", "");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SENS:CURR:DEAD?\n", "1.00\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 43 (P3 Commit 3 / C5): INA226 CTIMe config register, period-scaled settle & zero
         * windows across AVG {1,4,16,64,128} x CTIMe {140/140, 1100/1100, 8244/8244},
         * time-based t3_curr_zero_t, and SCPI SENSe:AVERage:CTIMe */
        {
            /* Default AVG=4, 1100/1100 MUST match v0.5.1 CONFIG=0x4327, settle=300, zero=320 */
            assert(t3_ina_config_reg(4U, 1100U, 1100U) == 0x4327U);
            assert(t3_ina_config_reg(1U, 140U, 140U) == 0x4007U);
            assert(t3_ina_config_reg(128U, 8244U, 8244U) == 0x49FFU);
            assert(t3_ina_settle_ms(4U, 1100U, 1100U) == 300U);
            assert(t3_ina_zero_ms(4U, 1100U, 1100U) == 320U);

            /* Full 5 x 3 C5 matrix verification */
            static const uint16_t avgs[5] = { 1U, 4U, 16U, 64U, 128U };
            static const uint16_t cts[3]  = { 140U, 1100U, 8244U };
            static const uint32_t exp_settle[5][3] = {
                {  300U,  300U,   300U }, /* AVG=1:   conv=1/3/17 ms */
                {  300U,  300U,   300U }, /* AVG=4:   conv=2/9/66 ms */
                {  300U,  300U,   792U }, /* AVG=16:  conv=5/36/264 ms */
                {  300U,  423U,  3168U }, /* AVG=64:  conv=18/141/1056 ms */
                {  300U,  846U,  6333U }, /* AVG=128: conv=36/282/2111 ms */
            };
            static const uint32_t exp_zero[5][3] = {
                {  320U,  320U,   320U },
                {  320U,  320U,   320U },
                {  320U,  320U,  1056U },
                {  320U,  564U,  2000U },
                {  320U, 1128U,  2000U },
            };
            for (int ai = 0; ai < 5; ai++) {
                for (int ci = 0; ci < 3; ci++) {
                    uint32_t sm = t3_ina_settle_ms(avgs[ai], cts[ci], cts[ci]);
                    uint32_t zm = t3_ina_zero_ms(avgs[ai], cts[ci], cts[ci]);
                    assert(sm == exp_settle[ai][ci]);
                    assert(zm == exp_zero[ai][ci]);
                }
            }
            g_pass++;

            /* Scaled settle & time-based zero across uint32_t wrap */
            t3_minmax_settle_t st;
            t3_minmax_settle_arm_ms(&st, 0xFFFFFF00U, 564U);
            assert(t3_minmax_settle_step(&st, 0xFFFFFF00U + 100U) == 0);
            assert(t3_minmax_settle_step(&st, 0xFFFFFF00U + 563U) == 0);
            assert(t3_minmax_settle_step(&st, 0xFFFFFF00U + 564U) == 1);

            t3_curr_zero_t cz;
            t3_curr_zero_init(&cz);
            int32_t z_out = 0;
            /* M4: default 100 Hz (step=10 ms), 320 ms window MUST complete on exact count == 32 */
            t3_curr_zero_arm_ex(&cz, 1000U, 320U, 10U);
            int done_at = -1;
            for (int k = 0; k < 40; k++) {
                if (t3_curr_zero_step(&cz, 500, 1000U + (uint32_t)k * 10U, &z_out)) {
                    done_at = k + 1;
                    break;
                }
            }
            assert(done_at == 32 && z_out == 500 && cz.active == 0U);

            /* Scaled zero across uint32_t wrap (step_ms=10: covered = elapsed + 10 >= 564 -> elapsed >= 554) */
            t3_curr_zero_arm_ex(&cz, 0xFFFFFF80U, 564U, 10U);
            assert(t3_curr_zero_step(&cz, 1000, 0xFFFFFF80U + 100U, &z_out) == 0);
            assert(t3_curr_zero_step(&cz, 2000, 0xFFFFFF80U + 553U, &z_out) == 0);
            assert(t3_curr_zero_step(&cz, 3000, 0xFFFFFF80U + 554U, &z_out) == 1 && z_out == 2000);
            assert(cz.active == 0U);
            /* Negative rounding */
            t3_curr_zero_arm_ex(&cz, 1000U, 320U, 10U);
            assert(t3_curr_zero_step(&cz, -100, 1100U, &z_out) == 0);
            assert(t3_curr_zero_step(&cz, -101, 1310U, &z_out) == 1 && z_out == -101);
            g_pass++;

            /* SCPI SENSe:AVERage:CTIMe set/query/MIN/MAX/DEF/errors and *RST */
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "1100,1100\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 588\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "588,588\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 140,8244\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "140,8244\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM MIN\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "140,140\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM MAX\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "8244,8244\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM DEF\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "1100,1100\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 500\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 1100,999\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM FOO\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-104,\"Data type error\"\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 332,204\n", "");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "1100,1100\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 44 (P3 Commit 4 / C3): SENSe:SAMPling:RATE exact 1 ms divisor set and full
         * coupled RATE / AVG / CTIMe -221 conflict matrix + *RST reset */
        {
            /* Pure-C period and compat checks */
            static const uint16_t valid_rates[10] = { 10, 20, 25, 50, 100, 125, 200, 250, 333, 500 };
            static const uint16_t exp_per_ms[10]  = { 100, 50, 40, 20, 10, 8, 5, 4, 3, 2 };
            for (int i = 0; i < 10; i++) {
                assert(t3_ina_rate_period_ms(valid_rates[i]) == exp_per_ms[i]);
            }
            assert(t3_ina_rate_period_ms(0) == 0U);
            assert(t3_ina_rate_period_ms(150) == 0U);
            assert(t3_ina_rate_period_ms(400) == 0U);
            assert(t3_ina_rate_period_ms(1000) == 0U);

            /* Default AVG=4, 1100/1100 -> f_conv=113 Hz: <=100 OK, 125..500 -> -221 */
            assert(t3_ina_conv_rate_hz(4U, 1100U, 1100U) == 113U);
            assert(t3_ina_check_rate_compat(100U, 4U, 1100U, 1100U) == 0);
            assert(t3_ina_check_rate_compat(125U, 4U, 1100U, 1100U) == -221);
            assert(t3_ina_check_rate_compat(500U, 4U, 1100U, 1100U) == -221);
            /* AVG=1, 1100/1100 -> f_conv=454 Hz: 333 OK, 500 -> -221 */
            assert(t3_ina_conv_rate_hz(1U, 1100U, 1100U) == 454U);
            assert(t3_ina_check_rate_compat(333U, 1U, 1100U, 1100U) == 0);
            assert(t3_ina_check_rate_compat(500U, 1U, 1100U, 1100U) == -221);
            /* AVG=1, 588/588 -> f_conv=850 Hz (capped 500): 500 OK */
            assert(t3_ina_check_rate_compat(500U, 1U, 588U, 588U) == 0);
            /* AVG=4, 588/588 -> f_conv=212 Hz: 200 OK, 250 -> -221 */
            assert(t3_ina_check_rate_compat(200U, 4U, 588U, 588U) == 0);
            assert(t3_ina_check_rate_compat(250U, 4U, 588U, 588U) == -221);
            /* AVG=16..128, 1100/1100 -> legacy <= 100 Hz always OK, > 100 -> -221 */
            assert(t3_ina_check_rate_compat(100U, 128U, 8244U, 8244U) == 0);
            assert(t3_ina_check_rate_compat(125U, 16U, 1100U, 1100U) == -221);
            g_pass++;

            /* SCPI RATE / AVG / CTIMe conflict matrix */
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "100\n");
            /* At default AVG=4, 1100/1100: 125 Hz -> -221, 150 Hz -> -222, 10..100 Hz OK */
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE 125\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE 150\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE 50\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "50\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE MIN\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "10\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE DEF\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "100\n");
            /* AVG=1, 1100/1100 -> 333 Hz OK, 500 Hz -> -221 */
            send_and_expect(&ch, &cap, "SENS:AVER:COUN 1\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE 333\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "333\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE 500\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            /* AVG=1, 588/588 -> 500 Hz (MAX) OK */
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 588\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE MAX\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "500\n");
            /* While RATE=500, raising AVG 1->4 or CTIMe 588->1100 must return -221 without mutating */
            send_and_expect(&ch, &cap, "SENS:AVER:COUN 4\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "SENS:AVER:COUN?\n", "1\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 1100\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "588,588\n");
            /* Lowering CTIMe 588->332 while RATE=500 is allowed (faster conversion) */
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM 332\n", "");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "332,332\n");
            /* *RST cleanly restores RATE=100, AVG=4, CTIMe=1100,1100 with zero error */
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SENS:SAMP:RATE?\n", "100\n");
            send_and_expect(&ch, &cap, "SENS:SAMP:STAT?\n", "CFG=100,REAL=100,PER_US=10000,LOOP_MAX_US=620,YIELD=0\n");
            send_and_expect(&ch, &cap, "SENS:AVER:COUN?\n", "4\n");
            send_and_expect(&ch, &cap, "SENS:AVER:CTIM?\n", "1100,1100\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;

            /* 44b (P3-B1): High-rate forced-yield guard & 1 s realised-rate tracker */
            t3_samp_pace_t pace;
            t3_samp_pace_init(&pace, 0xFFFFFF00U, 500U);
            /* Normal tick (< 50% of 2000 us, blocking pend) -> no yield */
            assert(t3_samp_pace_should_yield(&pace, 600U, 2000U, 0U) == 0);
            assert(pace.forced_yields == 0U && pace.max_loop_us == 600U);
            /* Heavy tick (>= 50% of 2000 us, e.g. SC7A20 FIFO drain 1100 us) -> immediate forced yield */
            assert(t3_samp_pace_should_yield(&pace, 1000U, 2000U, 0U) == 1);
            assert(pace.forced_yields == 1U && pace.max_loop_us == 1000U);
            /* Streak of T3_SAMP_MAX_NB_STREAK (4) consecutive non-blocking pends -> forced yield on 4th */
            assert(t3_samp_pace_should_yield(&pace, 600U, 2000U, 1U) == 0);
            assert(t3_samp_pace_should_yield(&pace, 600U, 2000U, 1U) == 0);
            assert(t3_samp_pace_should_yield(&pace, 600U, 2000U, 1U) == 0);
            assert(t3_samp_pace_should_yield(&pace, 600U, 2000U, 1U) == 1);
            assert(pace.forced_yields == 2U && pace.nb_streak == 0U);
            /* Realised-rate 1 s window across uint32_t wrap: 412 samples in 1000 ms -> 412 Hz */
            for (int k = 0; k < 411; k++) {
                t3_samp_pace_record_sample(&pace, 0xFFFFFF00U + (uint32_t)k * 2U);
            }
            t3_samp_pace_record_sample(&pace, 0xFFFFFF00U + 1000U);
            assert(pace.realised_hz == 412U);
            g_pass++;
        }

        /* 45 (v0.5.2 P4): 6-position SC7A20 accelerometer calibration (RAM-only, survives *RST) */
        {
            t3_att_cal_t cal;
            t3_att_cal_init(&cal);
            int16_t cx = 0, cy = 0, cz = 0;
            t3_att_apply_cal(&cal, 12, -31, 1076, &cx, &cy, &cz);
            assert(cx == 12 && cy == -31 && cz == 1076);
            /* Simulated real unit bias (+2.5, +31.0, +76.5 mg; gain 0.995, 1.005, 0.998) */
            assert(t3_att_cal_set(&cal, 2.5f, 31.0f, 76.5f, 0.995f, 1.005f, 0.998f) == 0);
            t3_att_apply_cal(&cal, 3, 31, 1077, &cx, &cy, &cz);
            assert(abs((int)cx) <= 1 && abs((int)cy) <= 1 && abs((int)cz - 999) <= 1);
            /* Range & NaN rejections -> -222 */
            assert(t3_att_cal_set(&cal, 250.1f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f) == -222);
            assert(t3_att_cal_set(&cal, -250.1f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f) == -222);
            assert(t3_att_cal_set(&cal, 0.0f, 0.0f, 0.0f, 0.849f, 1.0f, 1.0f) == -222);
            assert(t3_att_cal_set(&cal, 0.0f, 0.0f, 0.0f, 1.0f, 1.151f, 1.0f) == -222);
            float nan_v = 0.0f / 0.0f;
            assert(t3_att_cal_set(&cal, nan_v, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f) == -222);
            /* Clamping safety at int16 extremes */
            assert(t3_att_cal_set(&cal, -250.0f, 250.0f, 0.0f, 1.15f, 1.15f, 1.0f) == 0);
            t3_att_apply_cal(&cal, 32000, -32000, 0, &cx, &cy, &cz);
            assert(cx == 32767 && cy == -32768 && cz == 0);
            /* SCPI SENS:ACC:CAL query / set / *RST persistence / clear / error codes */
            send_and_expect(&ch, &cap, "SYST:LOG:CLE\n", "");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "0.00,0.00,0.00,1.0000,1.0000,1.0000\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL 2.5,-31.0,76.5,0.9950,1.0050,0.9980\n", "");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "2.50,-31.00,76.50,0.9950,1.0050,0.9980\n");
            /* Preserved across *RST */
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "2.50,-31.00,76.50,0.9950,1.0050,0.9980\n");
            /* Range (-222), missing (-109), non-numeric (-104) leave active cal untouched */
            send_and_expect(&ch, &cap, "SENS:ACC:CAL 300,0,0,1,1,1\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL 0,0,0,0.80,1,1\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL 1,2,3\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-109,\"Missing parameter\"\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL ABC,0,0,1,1,1\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-104,\"Data type error\"\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "2.50,-31.00,76.50,0.9950,1.0050,0.9980\n");
            /* CLEar resets to identity */
            send_and_expect(&ch, &cap, "SENS:ACC:CAL:CLE\n", "");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "0.00,0.00,0.00,1.0000,1.0000,1.0000\n");
            /* Verify CFG_IMU_CAL events logged (1 on set, 0 on clear) */
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,CFG_IMU_CAL,1,0\n") != NULL);
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,CFG_IMU_CAL,0,0\n") != NULL);
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 46 (v0.5.2 P4 / D9): USB [HID] advisory popup C2 isolation, 5 s auto-dismiss & 30 s cooldown */
        {
            t3_popup_state_t op;
            t3_adv_state_t   adv;
            t3_hid_adv_t     hid;
            uint8_t is_live = 99U;

            /* 46a. Boot check waits for T3_HID_ADV_BOOT_MS (1500 ms), then fires with is_live=0 */
            t3_popup_init(&op);
            t3_adv_init(&adv);
            t3_hid_adv_init(&hid, 1000U);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 2499U, &is_live) == 0 && adv.active == 0U);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 2500U, &is_live) == 1);
            assert(is_live == 0U && adv.active == 1U && adv.line_cnt == 4U);
            assert(op.active == 0U && op.ack == 0U); /* DISPlay:TEXT? unaffected (0,0,0) */
            /* Staying attached does not re-fire */
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 3000U, &is_live) == 0);
            /* 5 s auto-dismiss (T3_HID_ADV_AUTO_MS = 5000 ms) */
            assert(t3_adv_tick(&adv, 7499U) == 0 && adv.active == 1U);
            assert(t3_adv_tick(&adv, 7500U) == 1 && adv.active == 0U);
            assert(op.active == 0U && op.ack == 0U);

            /* 46b. Live detach + re-attach inside 30 s cooldown suppressed; at >= 30 s fires with is_live=1 */
            assert(t3_hid_adv_step(&hid, &adv, &op, 0U, 10000U, &is_live) == 0);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 32499U, &is_live) == 0 && adv.active == 0U);
            assert(t3_hid_adv_step(&hid, &adv, &op, 0U, 32500U, &is_live) == 0);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 32500U, &is_live) == 1);
            assert(is_live == 1U && adv.active == 1U);
            /* Tap dismiss closes advisory without touching op.ack */
            assert(t3_adv_dismiss(&adv) == 1 && adv.active == 0U && op.ack == 0U);

            /* 46c. C2: active DISPlay:TEXT operator popup drops incoming HID attach advisory */
            assert(t3_popup_show(&op, "CONNECT LOAD|THEN TAP", 10, 0, 70000U) == 0);
            assert(op.active == 1U && op.ack == 0U);
            assert(t3_hid_adv_step(&hid, &adv, &op, 0U, 71000U, &is_live) == 0);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 72000U, &is_live) == 0);
            assert(adv.active == 0U && op.active == 1U && op.ack == 0U);
            assert(strcmp(op.text, "CONNECT LOAD|THEN TAP") == 0);
            assert(t3_popup_ack(&op) == 1 && op.active == 0U && op.ack == 1U);

            /* 46d. C2: active HID advisory is immediately pre-empted by DISPlay:TEXT & preserves ACK=0 */
            assert(t3_hid_adv_step(&hid, &adv, &op, 0U, 80000U, &is_live) == 0);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 81000U, &is_live) == 1 && adv.active == 1U);
            assert(op.active == 0U && op.ack == 1U);
            /* Tap dismiss of advisory leaves previous op.ack untouched */
            assert(t3_adv_dismiss(&adv) == 1 && adv.active == 0U && op.ack == 1U);
            /* Re-trigger after 30 s cooldown, then verify DISPlay:TEXT pre-empts cleanly */
            assert(t3_hid_adv_step(&hid, &adv, &op, 0U, 111000U, &is_live) == 0);
            assert(t3_hid_adv_step(&hid, &adv, &op, 1U, 111000U, &is_live) == 1 && adv.active == 1U);
            assert(t3_popup_show(&op, "NEXT STEP", 5, 0, 111100U) == 0);
            t3_adv_clear(&adv);
            assert(adv.active == 0U && op.active == 1U && op.ack == 0U);

            /* 46e. SCPI DISPlay:TEXT? reports 0,0,0 while only an advisory is active */
            send_and_expect(&ch, &cap, "DISP:TEXT:CLE\n", "");
            send_and_expect(&ch, &cap, "*RST\n", "");
            assert(t3_adv_show(&adv, &mock.popup, T3_HID_ADV_TEXT, T3_HID_ADV_AUTO_MS, 1U, 200000U) == 0);
            assert(adv.active == 1U);
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "0,0,0\n");
            assert(t3_adv_dismiss(&adv) == 1);
            send_and_expect(&ch, &cap, "DISP:TEXT?\n", "0,0,0\n");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 47 (v0.5.2 P4 / D12): Top-bar red dot & local touch/button lockout matrix */
        {
            char rbuf[48];
            /* 47a. Pure-C99 t3_lock_eval() & reason formatting across all 4 bits */
            assert(t3_lock_eval(0, 0, 0, 0) == T3_LOCK_NONE);
            assert(t3_lock_format_reason(T3_LOCK_NONE, rbuf, sizeof(rbuf)) == 0 && strcmp(rbuf, "NONE") == 0);
            uint8_t m_all = t3_lock_eval(1, 1, 1, 1);
            assert(m_all == (T3_LOCK_REMOTE | T3_LOCK_I2C_STRESS | T3_LOCK_AUD_CAP | T3_LOCK_AUD_BENCH));
            assert(t3_lock_format_reason(m_all, rbuf, sizeof(rbuf)) == 0 &&
                   strcmp(rbuf, "REMOTE,I2C_STRESS,AUD_CAP,AUD_BENCH") == 0);
            assert(t3_lock_format_reason(t3_lock_eval(1, 1, 0, 0), rbuf, sizeof(rbuf)) == 0 &&
                   strcmp(rbuf, "REMOTE,I2C_STRESS") == 0);
            assert(t3_lock_format_reason(t3_lock_eval(0, 0, 1, 0), rbuf, sizeof(rbuf)) == 0 &&
                   strcmp(rbuf, "AUD_CAP") == 0);
            assert(t3_lock_format_reason(t3_lock_eval(0, 0, 0, 1), rbuf, sizeof(rbuf)) == 0 &&
                   strcmp(rbuf, "AUD_BENCH") == 0);

            /* 47b. Blocked-tap C2 advisory rate-limit (5 s), C2 isolation & 3 s local touch hold */
            t3_popup_state_t op;
            t3_adv_state_t   adv;
            t3_lock_ui_t     lu;
            t3_popup_init(&op);
            t3_adv_init(&adv);
            t3_lock_ui_init(&lu);
            /* First blocked tap shows REMOTE advisory; repeat < 5 s suppressed; >= 5 s shown */
            assert(t3_lock_ui_on_blocked(&lu, T3_LOCK_REMOTE, &adv, &op, 1000U) == 1);
            assert(adv.active == 1U && strcmp(adv.text, T3_LOCK_ADV_TEXT_REMOTE) == 0 && op.ack == 0U);
            assert(t3_adv_dismiss(&adv) == 1 && op.ack == 0U);
            assert(t3_lock_ui_on_blocked(&lu, T3_LOCK_REMOTE, &adv, &op, 5999U) == 0 && adv.active == 0U);
            assert(t3_lock_ui_on_blocked(&lu, T3_LOCK_REMOTE, &adv, &op, 6000U) == 1 && adv.active == 1U);
            assert(t3_adv_tick(&adv, 8000U) == 1 && adv.active == 0U);
            /* Active DISPlay:TEXT operator popup blocks advisory & still accepts operator tap ACK while locked */
            assert(t3_popup_show(&op, "OP STEP|TAP TO ACK", 10, 0, 15000U) == 0);
            assert(t3_lock_ui_on_blocked(&lu, T3_LOCK_REMOTE, &adv, &op, 20000U) == 0 && adv.active == 0U);
            uint8_t rem_flag = 1U;
            assert(t3_lock_ui_on_hold_3s(T3_LOCK_REMOTE, &rem_flag, &adv, &op, 23000U) == 0 && rem_flag == 1U);
            assert(t3_popup_ack(&op) == 1 && op.active == 0U && op.ack == 1U);
            /* >= 3.0 s continuous hold with no operator popup clears REMOTE and shows confirmation */
            assert(t3_lock_ui_on_hold_3s(T3_LOCK_REMOTE, &rem_flag, &adv, &op, 25000U) == 2);
            assert(rem_flag == 0U && adv.active == 1U && strcmp(adv.text, T3_LOCK_ADV_TEXT_CLEARED) == 0);
            assert(op.ack == 1U); /* C2: untouched */
            t3_adv_clear(&adv);
            /* >= 3.0 s hold when only auto busy lock is active shows busy notice without disrupting op */
            assert(t3_lock_ui_on_hold_3s(T3_LOCK_I2C_STRESS, &rem_flag, &adv, &op, 26000U) == 1);
            assert(adv.active == 1U && strcmp(adv.text, T3_LOCK_ADV_TEXT_BUSY_3S) == 0);

            /* 47c. top_sig bit 16 triggers top-bar repaint on cached static pages without body redraw */
            t3_ui_cache_t cache;
            t3_ui_cache_invalidate(&cache);
            uint32_t sig_unlocked = 0U | (1U << 15); /* rot=0, DG=1, LOCK=0 */
            uint32_t sig_locked   = sig_unlocked | (1U << 16); /* LOCK=1 */
            t3_ui_dirty_t d0 = t3_ui_cache_eval(&cache, 1U, sig_unlocked, 0x1234ULL, 0ULL, 0);
            assert(d0.draw_top == 1U && d0.draw_body == 1U);
            t3_ui_dirty_t d1 = t3_ui_cache_eval(&cache, 1U, sig_unlocked, 0x1234ULL, 0ULL, 0);
            assert(d1.draw_top == 0U && d1.draw_body == 0U);
            t3_ui_dirty_t d2 = t3_ui_cache_eval(&cache, 1U, sig_locked, 0x1234ULL, 0ULL, 0);
            assert(d2.draw_top == 1U && d2.draw_body == 0U);
            t3_ui_dirty_t d3 = t3_ui_cache_eval(&cache, 1U, sig_unlocked, 0x1234ULL, 0ULL, 0);
            assert(d3.draw_top == 1U && d3.draw_body == 0U);

            /* 47d. SCPI SYST:LOCK / SYST:LOCK? / SYST:LOCK:REAS? / DIAG:UI:STAT? / auto-locks / *RST / BLE disc */
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:LOG:CLE\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "NONE\n");
            send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=GRAPH_VI,ROT=0,LOCK=0,HOME=1\n");
            /* Invalid token -> -224 */
            send_and_expect(&ch, &cap, "SYST:LOCK MAYBE\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
            /* Explicit REMOTE lock ON -> 1, REMOTE, DIAG:UI:STAT? LOCK=1, REM_LOCK(1,0) logged */
            send_and_expect(&ch, &cap, "SYST:LOCK ON\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "1\n");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "REMOTE\n");
            send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=GRAPH_VI,ROT=0,LOCK=1,HOME=1\n");
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,REM_LOCK,1,0\n") != NULL);
            /* Auto-locks compose with REMOTE: start I2C stress + AUD_BENCH */
            send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
            send_and_expect(&ch, &cap, "DIAG:I2C:STR BUS1,100\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "REMOTE,I2C_STRESS\n");
            send_and_expect(&ch, &cap, "DIAG:AUD:BENCH 238,5000\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "REMOTE,I2C_STRESS,AUD_BENCH\n");
            /* BLE disconnect clears REMOTE (v2=3) without clearing active auto-locks */
            assert(mock_lock_set_remote(&mock, 0U, T3_LOCK_SRC_BLE_DISC) == 0);
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "1\n");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "I2C_STRESS,AUD_BENCH\n");
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,REM_LOCK,0,3\n") != NULL);
            /* SYST:LOCK ON + *RST clears REMOTE (v2=1) and aborts stress/cap/bench */
            send_and_expect(&ch, &cap, "SYST:LOCK 1\n", "");
            send_and_expect(&ch, &cap, "SYST:LOG:CLE\n", "");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "0\n");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "NONE\n");
            send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=GRAPH_VI,ROT=0,LOCK=0,HOME=1\n");
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,REM_LOCK,0,1\n") != NULL);
            /* Local 3 s hold audit event (v2=2) */
            send_and_expect(&ch, &cap, "SYST:LOCK ON\n", "");
            send_and_expect(&ch, &cap, "SYST:LOG:CLE\n", "");
            assert(mock_lock_set_remote(&mock, 0U, T3_LOCK_SRC_LOCAL_3S) == 0);
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "0\n");
            cap_clear(&cap);
            t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
            assert(strstr(cap.buf, ",SYS,REM_LOCK,0,2\n") != NULL);
            /* AUD_CAP auto-lock while recording & clear on stop */
            t3_aud_cap_cfg_init(&mock.aud_cfg);
            mock.snap.heap_free_b = 91904U;
            mock.ble.mtu          = 517U;
            mock.aud_cccd_en      = 1U;
            mock.aud_armed        = 1U;
            send_and_expect(&ch, &cap, "SENS:MIC:STAT ON\n", "");
            send_and_expect(&ch, &cap, "AUD:CAP:STAR\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "1\n");
            send_and_expect(&ch, &cap, "SYST:LOCK:REAS?\n", "AUD_CAP\n");
            send_and_expect(&ch, &cap, "AUD:CAP:STOP\n", "");
            send_and_expect(&ch, &cap, "SYST:LOCK?\n", "0\n");
            send_and_expect(&ch, &cap, "*RST\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 48 (v0.5.3 P1.1 & P1.3): AGPLv3 s13 source URL & signed-zero (-0.00) suppression */
        {
            /* P1.1 / R1: canonical lowercase SCPI URL & 37-char uppercase LCD string <= 240 px */
            send_and_expect(&ch, &cap, "SYST:INF:URL?\n",
                            "https://github.com/ksstech/ate-atorch-t3-open\n");
            send_and_expect(&ch, &cap, "SYSTem:INFo:URL?\n",
                            "https://github.com/ksstech/ate-atorch-t3-open\n");
            assert(strlen(T3_SOURCE_UPPER) == 37U);
            assert(strlen(T3_SOURCE_UPPER) * 6U == 222U);
            for (const char *p = T3_SOURCE_UPPER; *p; p++) {
                assert(!(*p >= 'a' && *p <= 'z'));
            }
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;

            /* P1.3: t3_fmt_milli2 / t3_fmt_deci1 / SENS:ACC:CAL? signed-zero suppression */
            char fb[16];
            for (int32_t m = -9; m <= 9; m++) {
                t3_fmt_milli2(fb, sizeof(fb), m);
                assert(strcmp(fb, "0.00") == 0);
            }
            t3_fmt_milli2(fb, sizeof(fb), -10);
            assert(strcmp(fb, "-0.01") == 0);
            t3_fmt_milli2(fb, sizeof(fb), 10);
            assert(strcmp(fb, "0.01") == 0);
            t3_fmt_milli2(fb, sizeof(fb), -100000);
            assert(strcmp(fb, "-100.0") == 0);
            t3_fmt_milli2(fb, sizeof(fb), (-0x7FFFFFFF - 1));
            assert(fb[0] == '-');
            t3_fmt_deci1(fb, sizeof(fb), 0);
            assert(strcmp(fb, "0.0") == 0);
            t3_fmt_deci1(fb, sizeof(fb), -1);
            assert(strcmp(fb, "-0.1") == 0);
            t3_fmt_deci1(fb, sizeof(fb), (-0x7FFFFFFF - 1));
            assert(fb[0] == '-');
            send_and_expect(&ch, &cap, "SENS:ACC:CAL -0.001,-0.004,0.004,1.0,1.0,1.0\n", "");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "0.00,0.00,0.00,1.0000,1.0000,1.0000\n");
            send_and_expect(&ch, &cap, "SENS:ACC:CAL:CLE\n", "");
            send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
            g_pass++;
        }

        /* 49 (v0.5.3 P1.2, P1.4, P1.5): NTC-fault history sentinel, 500 Hz session>=active
         * monotonicity, 64-bit map_val_to_y extremes, and coincident flat-trace dash mux */
        {
            /* P1.2: all-invalid, partial-fault, and 5-sample 1 Hz decimation */
            int16_t tall_bad[4] = {
                T3_HIST_TEMP_INVALID, T3_HIST_TEMP_INVALID,
                T3_HIST_TEMP_INVALID, T3_HIST_TEMP_INVALID
            };
            t3_stat_i32_t tst;
            uint8_t tv = 1U;
            t3_calc_temp_stat_i16(tall_bad, 4U, &tst, &tv);
            assert(tv == 0U && tst.min == 0 && tst.avg == 0 && tst.max == 0);

            int16_t tmix[5] = { 250, T3_HIST_TEMP_INVALID, 270, T3_HIST_TEMP_INVALID, 290 };
            t3_calc_temp_stat_i16(tmix, 5U, &tst, &tv);
            assert(tv == 1U && tst.min == 250 && tst.max == 290 && tst.avg == 270);

            int32_t acc_t = 0;
            uint8_t acc_vn = 0U;
            for (int i = 0; i < 5; i++) {
                t3_temp_decim_step(&acc_t, &acc_vn, tall_bad[i & 3]);
            }
            assert(t3_temp_decim_flush(&acc_t, &acc_vn) == T3_HIST_TEMP_INVALID);
            for (int i = 0; i < 5; i++) {
                t3_temp_decim_step(&acc_t, &acc_vn, tmix[i]);
            }
            assert(t3_temp_decim_flush(&acc_t, &acc_vn) == 270);
            assert(acc_t == 0 && acc_vn == 0U);
            g_pass++;

            /* P1.4: 500 Hz (2000 us / 1997 us jittered sub-tick) session_time_ms >= active_time_ms */
            t3_acc_integ_t a_int;
            t3_sess_timer_t s_tmr;
            t3_acc_integ_reset(&a_int);
            t3_sess_timer_reset(&s_tmr);
            uint64_t chg = 0ULL, eng = 0ULL, act_ms = 0ULL;
            for (uint32_t step = 0U; step < 2500U; step++) {
                uint32_t dt_us = 1993U + (step % 17U);
                uint8_t in_zero = ((step % 11U) == 0U) ? 1U : 0U;
                uint64_t sess_ms = t3_sess_timer_step(&s_tmr, dt_us);
                t3_acc_integ_step(&a_int, in_zero, 500000, 2500000LL, dt_us, &chg, &eng, &act_ms);
                assert(sess_ms >= act_ms);
            }
            assert(s_tmr.ms > act_ms);
            t3_acc_integ_reset(&a_int);
            t3_sess_timer_reset(&s_tmr);
            assert(s_tmr.ms == 0ULL && s_tmr.rem_us == 0U);
            g_pass++;

            /* P1.5 / R3: 64-bit map_val_to_y across [INT32_MIN, INT32_MAX] & coincident dash mux */
            int y_lo  = t3_graph_map_val_to_y((-0x7FFFFFFF - 1), (-0x7FFFFFFF - 1), 0x7FFFFFFF, 22, 160);
            int y_mid = t3_graph_map_val_to_y(0,                 (-0x7FFFFFFF - 1), 0x7FFFFFFF, 22, 160);
            int y_hi  = t3_graph_map_val_to_y(0x7FFFFFFF,        (-0x7FFFFFFF - 1), 0x7FFFFFFF, 22, 160);
            assert(y_hi >= 23 && y_hi < y_mid && y_mid < y_lo && y_lo <= 180);
            assert(t3_graph_map_val_to_y(5000, 5000, 5000, 22, 160) == 102);

            /* 2 coincident flat traces @ y=102 + 1 invalid NTC trace (0xFF) -> 50/50 4 px dashes */
            uint8_t c_two[3] = { 102U, 102U, T3_GRAPH_YCOL_INVALID };
            int vis0 = 0, vis1 = 0;
            for (int x = 2; x < 34; x++) {
                int v0 = t3_graph_dash_visible(c_two, 3, 0, x);
                int v1 = t3_graph_dash_visible(c_two, 3, 1, x);
                int v2 = t3_graph_dash_visible(c_two, 3, 2, x);
                assert(v2 == 0);
                assert((v0 + v1) == 1);
                vis0 += v0;
                vis1 += v1;
            }
            assert(vis0 == 16 && vis1 == 16);
            /* Non-overlapping traces stay solid (100% visible) */
            uint8_t c_sep[2] = { 50U, 140U };
            for (int x = 2; x < 18; x++) {
                assert(t3_graph_dash_visible(c_sep, 2, 0, x) == 1);
                assert(t3_graph_dash_visible(c_sep, 2, 1, x) == 1);
            }
            g_pass++;
        }

        /* 50 (v0.5.3 P1.6 & P1.7 / R2 / R3): 5-strip min/med/max sorter, worst-case
         * DIAG:LCD:BENCh? buffer margin, and midpoint-hysteretic microsecond ripple gate */
        {
            /* P1.6 / R3: t3_stats5_u32 & worst-case 7-digit s_lcd_probe_buf[160] fit */
            uint32_t s5[5] = { 1962U, 1945U, 2011U, 1950U, 1948U };
            uint32_t smin = 0U, smed = 0U, smax = 0U;
            t3_stats5_u32(s5, &smin, &smed, &smax);
            assert(smin == 1945U && smed == 1950U && smax == 2011U);

            char pbuf[160];
            int plen = snprintf(
                pbuf, sizeof(pbuf),
                "DPI=0x%08x,AREA=%u,KICK=%u,DMA=%u,SEM=%u,OLD=%u,RE=%u,FB=%u,DMIN=%u,DMAX=%u,SMIN=%u,SMAX=%u",
                0x00000644U, 9999999U, 9999999U, 9999999U, 9999999U, 9999999U,
                9999999U, 9999999U, 9999999U, 9999999U, 9999999U, 9999999U
            );
            assert(plen == 150 && (size_t)plen < sizeof(pbuf));
            g_pass++;

            /* P1.7 / R2: 29 mVpp DC broadband noise -> 0 Hz */
            uint16_t rbuf[256];
            for (uint16_t i = 0U; i < 256U; i++) {
                rbuf[i] = (uint16_t)(1600U + ((i * 17U) % 30U)); /* 1600..1629 -> 29 mVpp */
            }
            uint32_t vpp = 999U, fhz = 999U;
            t3_ripple_analyze_mv(rbuf, 256U, 11200U, &vpp, &fhz);
            assert(vpp == 29U && fhz == 0U);

            /* P1.7 / R2: 80 mV monotonic DC load-step ramp (single transition) -> 0 Hz */
            for (uint16_t i = 0U; i < 256U; i++) {
                rbuf[i] = (uint16_t)(1500U + (i * 80U) / 255U);
            }
            t3_ripple_analyze_mv(rbuf, 256U, 11200U, &vpp, &fhz);
            assert(vpp == 80U && fhz == 0U);

            /* P1.7 / R2: 15%-duty 50 mVpp asymmetric buck switching spike @ 2000 Hz
             * (period = 500 us; 256 samples over 12,750 us = 50 us/sample -> 10 samples/period,
             * 25.5 cycles -> 51 half-cycles -> 51 * 500000 / 12750 = 2000 Hz!) */
            for (uint16_t i = 0U; i < 256U; i++) {
                uint16_t ph = (uint16_t)(i % 10U);
                rbuf[i] = (ph == 0U) ? 1650U : ((ph == 1U) ? 1625U : 1600U);
            }
            t3_ripple_analyze_mv(rbuf, 256U, 12750U, &vpp, &fhz);
            assert(vpp == 50U && fhz >= 1980U && fhz <= 2020U);

            /* P1.7: 100 Hz, 733 Hz (non-integer 8.8 cycles), 1000 Hz, and 5000 Hz sines (< 1% error) */
            const struct { uint32_t target_hz; uint32_t win_us; } scases[4] = {
                {  100U, 100000U }, /* 10.0 cycles over 100 ms */
                {  733U,  12000U }, /* 8.796 non-integer cycles over 12 ms */
                { 1000U,  12000U }, /* 12.0 cycles over 12 ms */
                { 5000U,  12000U }, /* 60.0 cycles over 12 ms (~4.27 samples/cycle) */
            };
            for (int c = 0; c < 4; c++) {
                double fs_per_i = ((double)scases[c].win_us * 1e-6) / 255.0;
                for (uint16_t i = 0U; i < 256U; i++) {
                    double t = (double)i * fs_per_i;
                    double s = sin(2.0 * 3.14159265358979323846 * (double)scases[c].target_hz * t);
                    rbuf[i] = (uint16_t)(1600.0 + 50.0 * s + 0.5);
                }
                t3_ripple_analyze_mv(rbuf, 256U, scases[c].win_us, &vpp, &fhz);
                assert(vpp >= 96U && vpp <= 101U);
                uint32_t tol = (scases[c].target_hz / 100U) + 1U; /* <= 1% error */
                assert(fhz + tol >= scases[c].target_hz && fhz <= scases[c].target_hz + tol);
            }

            /* D14: t3_fmt_val6 6-char extra-decimal formatter across all positive/negative decades */
            {
                struct { int64_t u; const char *exp; } v6_cases[] = {
                    {             0LL, "0.0000" },
                    {           100LL, "0.0001" },
                    {       5003200LL, "5.0032" },
                    {       9999900LL, "9.9999" },
                    {       9999950LL, "10.000" }, /* rounding promotion */
                    {      20014000LL, "20.014" },
                    {      99999000LL, "99.999" },
                    {      99999500LL, "100.00" }, /* rounding promotion */
                    {     140250000LL, "140.25" },
                    {     999990000LL, "999.99" },
                    {     999995000LL, "1000.0" }, /* rounding promotion */
                    {    1000000000LL, "1000.0" },
                    {    9999900000LL, "9999.9" },
                    {    9999950000LL, " 10000" }, /* rounding promotion */
                    {  999999000000LL, "999999" },
                    { 5000000000000LL, "999999" }, /* clamp */
                    {            -1LL, "0.0000" }, /* signed-zero suppressed */
                    {          -499LL, "0.0000" }, /* signed-zero suppressed */
                    {          -500LL, "-0.001" },
                    {       -512000LL, "-0.512" },
                    {      -9999000LL, "-9.999" },
                    {      -9999500LL, "-10.00" }, /* rounding promotion */
                    {     -12340000LL, "-12.34" },
                    {     -99990000LL, "-99.99" },
                    {     -99995000LL, "-100.0" }, /* rounding promotion */
                    {    -123400000LL, "-123.4" },
                    {    -999900000LL, "-999.9" },
                    {    -999950000LL, " -1000" }, /* rounding promotion */
                    {  -99999000000LL, "-99999" },
                    { (-9223372036854775807LL - 1LL), "-99999" }, /* INT64_MIN safe */
                };
                char v6[8];
                assert(t3_fmt_val6(0LL, NULL, 7U) == -1);
                assert(t3_fmt_val6(0LL, v6, 6U) == -1);
                for (size_t i = 0; i < sizeof(v6_cases) / sizeof(v6_cases[0]); i++) {
                    int w = t3_fmt_val6(v6_cases[i].u, v6, sizeof(v6));
                    assert(w == 6 && strlen(v6) == 6U);
                    assert(strcmp(v6, v6_cases[i].exp) == 0);
                }
                g_pass++;
            }

            /* D14: DISPlay:HOME[:LAYout] SCPI command/query, CFG_HOME event, *RST preservation & UI state cap */
            {
                init_mock_defaults(&mock);
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "HERO\n");
                send_and_expect(&ch, &cap, "DISPlay:HOME:LAYout?\n", "HERO\n");

                /* Idempotent set emits no duplicate CFG_HOME */
                send_and_expect(&ch, &cap, "DISP:HOME HERO\n", "");
                send_and_expect(&ch, &cap, "SYST:LOG:COUN?\n", "0,0\n");

                /* Switch to MINMAX via short form MINM -> logs CFG_HOME v1=0, v2=0 */
                send_and_expect(&ch, &cap, "DISP:HOME MINM\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "MINMAX\n");
                send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "123456,0,6,SYS,CFG_HOME,0,0\n");
                send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=HOME,ROT=0,LOCK=0,HOME=0\n");

                /* Preserved across *RST (just like DISPlay:ROTation) */
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "MINMAX\n");

                /* Switch back via numeric 1 & full path DISPlay:HOME:LAYout 0 / MINMAX */
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "DISPlay:HOME:LAYout 1\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "HERO\n");
                send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "123456,0,6,SYS,CFG_HOME,1,0\n");
                send_and_expect(&ch, &cap, "DISP:HOME 0\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "MINMAX\n");
                send_and_expect(&ch, &cap, "DISP:HOME:LAY hero\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "HERO\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");

                /* Third layout by name and number */
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "DISP:HOME big\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "BIG\n");
                send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "123456,0,6,SYS,CFG_HOME,2,0\n");
                send_and_expect(&ch, &cap, "DIAG:UI:STAT?\n", "PAGE=HOME,ROT=0,LOCK=0,HOME=2\n");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "BIG\n");
                send_and_expect(&ch, &cap, "DISP:HOME 1\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME 2\n", "");
                send_and_expect(&ch, &cap, "DISP:HOME?\n", "BIG\n");

                /* Unit letters on HOME */
                send_and_expect(&ch, &cap, "DISP:UNIT?\n", "1\n");
                send_and_expect(&ch, &cap, "DISPlay:UNITs OFF\n", "");
                send_and_expect(&ch, &cap, "DISP:UNIT?\n", "0\n");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "DISP:UNIT?\n", "0\n");
                send_and_expect(&ch, &cap, "DISP:UNIT 1\n", "");
                send_and_expect(&ch, &cap, "DISP:UNIT?\n", "1\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                send_and_expect(&ch, &cap, "DISP:UNIT 2\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");

                /* Invalid tokens rejected with -224 */
                send_and_expect(&ch, &cap, "DISP:HOME MINMA\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
                send_and_expect(&ch, &cap, "DISP:HOME 3\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
                send_and_expect(&ch, &cap, "DISP:HOME FOO\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");

                /* Verify worst-case DIAG:UI:STATe? formatted byte length <= 192 B */
                char uibuf[224];
                int uw = snprintf(uibuf, sizeof(uibuf),
                    "PAGE=%s,ROT=%u,TWIN=%u,DRAW=%lu,UP=%lu,LMAX=%u,SPEC=%u/%lu,"
                    "FRM=%lu/%lu,TAP=%lu/%lu,ARM=%u,LOCK=%u,FMIN=%lu,TMIN=%lu,HOME=%u",
                    "GRAPH_RIPP", 270U, 300U, 4294967295UL, 4294967295UL, 65535U, 1U, 4294967295UL,
                    9999999UL, 9999999UL, 9999999UL, 9999999UL, 1U, 1U, 9999999UL, 9999999UL, 1U);
                assert(uw > 0 && uw < 192);
                g_pass++;
            }

            /* DISPlay:THEMe (incl. BLACK), colour mapping, nibble-RLE smooth glyphs & saved record */
            {
                init_mock_defaults(&mock);
                send_and_expect(&ch, &cap, "DISP:THEM?\n", "CLASSIC\n");
                send_and_expect(&ch, &cap, "DISPlay:THEMe:CATalog?\n", "CLASSIC,BLACK,DARK,LIGHT,AMBER,GREEN,VIOLET\n");
                send_and_expect(&ch, &cap, "DISP:THEM black\n", "");
                send_and_expect(&ch, &cap, "DISP:THEM?\n", "BLACK\n");
                send_and_expect(&ch, &cap, "DISP:THEM 1\n", "");
                send_and_expect(&ch, &cap, "DISP:THEM?\n", "BLACK\n");
                send_and_expect(&ch, &cap, "DISP:THEM light\n", "");
                send_and_expect(&ch, &cap, "DISP:THEM?\n", "LIGHT\n");
                send_and_expect(&ch, &cap, "DISP:THEM 6\n", "");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "DISP:THEM?\n", "VIOLET\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                /* Removed DISPlay:FONT returns -113 Undefined header */
                send_and_expect(&ch, &cap, "DISP:FONT?\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-113,\"Undefined header\"\n");
                static const char *const bad[] = { "DISP:THEM 7\n", "DISP:THEM DAR\n", "DISP:THEM DARKER\n",
                                                   "DISP:THEM BLA\n", "DISP:THEM 11\n" };
                for (size_t i = 0U; i < sizeof(bad) / sizeof(bad[0]); i++) {
                    send_and_expect(&ch, &cap, bad[i], "");
                    send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
                }
                g_pass++;

                /* CLASSIC leaves every colour alone; BLACK maps page/card/graph backgrounds to pure #000000.
                 * In all themes, main text keeps >= 4.5:1 contrast and V / A / W keep >= 4:1 on their card. */
                for (uint32_t c = 0U; c <= 0xFFFFU; c++) {
                    assert(t3_theme_map(T3_THEME_CLASSIC, (uint16_t)c) == (uint16_t)c);
                }
                assert(t3_theme_map(T3_THEME_BLACK, 0x0000U) == 0x0000U); /* page bg */
                assert(t3_theme_map(T3_THEME_BLACK, 0x0883U) == 0x0000U); /* card bg rgb565(10,18,30) */
                assert(t3_theme_map(T3_THEME_BLACK, 0x0041U) == 0x0000U); /* graph bg rgb565(4,8,14) */
                static const uint16_t fg[] = { 0xFDE6, 0x2F5F, 0x3F8F, /* V, A, W */
                                               0xE75E, 0x9579, 0xFA49 /* text, dim text, alert */ };
                for (uint8_t t = 0U; t < T3_THEME_COUNT; t++) {
                    double lum[2];
                    for (size_t i = 0U; i < sizeof(fg) / sizeof(fg[0]); i++) {
                        uint16_t two[2] = { t3_theme_map(t, 0x0883U), t3_theme_map(t, fg[i]) };
                        for (int k = 0; k < 2; k++) {
                            double ch3[3] = { ((two[k] >> 11) & 31) / 31.0, ((two[k] >> 5) & 63) / 63.0, (two[k] & 31) / 31.0 };
                            for (int q = 0; q < 3; q++) ch3[q] = pow(ch3[q], 2.2);
                            lum[k] = 0.2126 * ch3[0] + 0.7152 * ch3[1] + 0.0722 * ch3[2] + 0.05;
                        }
                        double cr = (lum[0] > lum[1]) ? lum[0] / lum[1] : lum[1] / lum[0];
                        assert(cr >= ((i == 3U || i == 4U) ? 4.5 : 4.0));
                    }
                    assert(t3_theme_map(t, fg[0]) != t3_theme_map(t, fg[1]));
                    assert(t3_theme_map(t, fg[1]) != t3_theme_map(t, fg[2]));
                    assert(t3_theme_map(t, fg[0]) != t3_theme_map(t, fg[2]));
                }
                g_pass++;

                /* Every size has the exact call-site characters (322 glyphs total);
                 * 2-bit variable-nibble RLE decoder matches pixel-by-pixel reference across all clip edges. */
                for (int id = 0; id < T3_SMOOTH_COUNT; id++) {
                    for (const char *p = "0123456789+-. "; *p; p++) {
                        const t3_glyph_t *g = t3_smooth_glyph(id, (uint8_t)*p);
                        assert(g && g->ch == (uint8_t)*p);
                    }
                }
                for (const char *p = "VIB SET LEVEL ATTITUDE VAW"; *p; p++) {
                    assert(t3_smooth_glyph(T3_SMOOTH_2X3, (uint8_t)*p) != NULL);
                }
                for (const char *p = "NO BARO HPA M"; *p; p++) {
                    assert(t3_smooth_glyph(T3_SMOOTH_3X3, (uint8_t)*p) != NULL);
                }
                for (const char *p = "GO VAW"; *p; p++) {
                    assert(t3_smooth_glyph(T3_SMOOTH_4X4, (uint8_t)*p) != NULL);
                }
                assert(t3_smooth_glyph(T3_SMOOTH_2X2, 'h') && t3_smooth_glyph(T3_SMOOTH_MED, 'Z'));
                assert(!t3_smooth_glyph(T3_SMOOTH_2X2, 'z') && !t3_smooth_glyph(T3_SMOOTH_4X4, 'B') && !t3_smooth_glyph(-1, '0'));
                assert(t3_smooth_for_scale(2, 3) == T3_SMOOTH_2X3 && t3_smooth_for_scale(5, 8) == T3_SMOOTH_5X8 &&
                       t3_smooth_for_scale(6, 8) == T3_SMOOTH_6X8 && t3_smooth_for_scale(5, 5) == -1);
                {
                    /* Deterministic 2-bit (4-level AA) variable-nibble RLE reference-equivalence & clip test */
                    enum { GW = 9, GH = 7, SW = 16, SH = 12 };
                    uint8_t raw[GW * GH];
                    uint8_t nibs[GW * GH * 2];
                    uint8_t rle[GW * GH];
                    for (int i = 0; i < GW * GH; i++) {
                        if (i < 20)      raw[i] = 0U; /* 20-px transparent run (>19, splits 19+1 across rows) */
                        else if (i < 41) raw[i] = 3U; /* 21-px solid run (>19, splits 19+2 across rows) */
                        else if (i < 44) raw[i] = 1U; /* 3-px short run (1 nibble, len_code=2) */
                        else if (i < 50) raw[i] = 2U; /* 6-px long run (2 nibbles, spans row) */
                        else             raw[i] = (uint8_t)(i & 3); /* single-pixel runs (1 nibble, len_code=0) */
                    }
                    int nnib = 0;
                    for (int i = 0; i < GW * GH; ) {
                        int run = 1;
                        while (i + run < GW * GH && raw[i + run] == raw[i] && run < 19) run++;
                        if (run <= 3) {
                            nibs[nnib++] = (uint8_t)(((run - 1) << 2) | (raw[i] & 3U));
                        } else {
                            nibs[nnib++] = (uint8_t)(0x0CU | (raw[i] & 3U));
                            nibs[nnib++] = (uint8_t)(run - 4);
                        }
                        i += run;
                    }
                    if (nnib & 1) nibs[nnib++] = 0U;
                    for (int j = 0; j < nnib; j += 2) {
                        rle[j / 2] = (uint8_t)((nibs[j] << 4) | nibs[j + 1]);
                    }
                    const uint16_t bg_c = 0x18E4U, fg_c = 0xFDE6U;
                    uint32_t f32 = ((uint32_t)fg_c | ((uint32_t)fg_c << 16)) & 0x07E0F81FU;
                    uint16_t got[SW * SH + 2], ref[SW * SH];
                    for (int gy = -GH - 2; gy <= SH + 2; gy += 2) {
                        for (int gx = -GW - 2; gx <= SW + 2; gx += 3) {
                            for (int i = 0; i < SW * SH; i++) {
                                ref[i] = (uint16_t)(bg_c ^ (uint16_t)(i * 37));
                                got[i + 1] = ref[i];
                            }
                            got[0] = got[SW * SH + 1] = 0xA55AU;
                            t3_smooth_draw_rle(&got[1], SW, SH, gx, gy, rle, GW, GH, fg_c);
                            assert(got[0] == 0xA55AU && got[SW * SH + 1] == 0xA55AU);
                            for (int r = 0; r < GH; r++) {
                                int py = gy + r;
                                if (py < 0 || py >= SH) continue;
                                for (int c0 = 0; c0 < GW; c0++) {
                                    int px = gx + c0;
                                    if (px < 0 || px >= SW) continue;
                                    uint32_t q = raw[r * GW + c0];
                                    if (q == 0U) continue;
                                    if (q == 3U) {
                                        ref[py * SW + px] = fg_c;
                                    } else {
                                        uint32_t wt = (q == 1U) ? 11U : 21U;
                                        uint32_t d = ((uint32_t)ref[py * SW + px] | ((uint32_t)ref[py * SW + px] << 16)) & 0x07E0F81FU;
                                        d = ((d * (32U - wt) + f32 * wt) >> 5) & 0x07E0F81FU;
                                        ref[py * SW + px] = (uint16_t)(d | (d >> 16));
                                    }
                                }
                            }
                            assert(memcmp(&got[1], ref, sizeof(ref)) == 0);
                        }
                    }
                    uint16_t px[16 * 16 + 2];
                    const t3_glyph_t *g8 = t3_smooth_glyph(T3_SMOOTH_4X4, '8');
                    for (int y = -40; y <= 20; y += 3) {
                        for (int x = -40; x <= 20; x += 3) {
                            memset(px, 0, sizeof(px));
                            px[0] = px[257] = 0x1234U;
                            t3_smooth_draw(&px[1], 16, 16, x, y, g8, 0xFFFFU);
                            assert(px[0] == 0x1234U && px[257] == 0x1234U);
                        }
                    }
                }
                g_pass++;

                uint8_t rec[T3_UI_CFG_REC_BYTES];
                t3_ui_cfg_t c, want;
                for (uint8_t i = 0U; i < T3_HOME_COUNT * 2U; i++) {
                    want = (t3_ui_cfg_t){ T3_THEME_BLACK, (uint8_t)(i % T3_HOME_COUNT),
                                          (uint8_t)(i / T3_HOME_COUNT) };
                    memset(&c, 9, sizeof(c));
                    t3_ui_cfg_encode(&want, rec);
                    assert((rec[6] & 1U) == 0U); /* bit 0 always written as 0 */
                    assert(t3_ui_cfg_decode(rec, &c) == 0 && memcmp(&c, &want, sizeof(c)) == 0);
                    /* Backward compatibility: legacy /cfg/ui.bin with bit 0 = 1 (SMOOTH) still decodes */
                    rec[6] |= 1U;
                    rec[7] = t3_log_crc8(rec, 7U);
                    memset(&c, 9, sizeof(c));
                    assert(t3_ui_cfg_decode(rec, &c) == 0 && memcmp(&c, &want, sizeof(c)) == 0);
                }
                rec[5] ^= 1U;
                assert(t3_ui_cfg_decode(rec, &c) == -1 && c.theme == T3_THEME_BLACK);
                want.theme = T3_THEME_COUNT;
                t3_ui_cfg_encode(&want, rec);
                assert(t3_ui_cfg_decode(rec, &c) == -1);
                want.theme = T3_THEME_DARK;
                want.home  = T3_HOME_COUNT;
                t3_ui_cfg_encode(&want, rec);
                assert(t3_ui_cfg_decode(rec, &c) == -1);

                /* Unknown record version and unused bits */
                want.home = T3_HOME_BIG;
                t3_ui_cfg_encode(&want, rec);
                assert(t3_ui_cfg_decode(rec, &c) == 0);
                rec[4]++;
                rec[7] = t3_log_crc8(rec, 7U);
                assert(t3_ui_cfg_decode(rec, &c) == -1);
                rec[4]--;
                rec[6] |= 0x10U;
                rec[7] = t3_log_crc8(rec, 7U);
                assert(t3_ui_cfg_decode(rec, &c) == -1);
                g_pass++;

                /* When to save; the second start time makes the ms counter wrap on the way */
                static const uint32_t start[3] = { 0U, 0xFFFFFFFFU - 500U, 0xFFFFFFFFU - 40000U };
                static const uint32_t retry[4] = { 5000U, 30000U, 120000U, 600000U };
                for (int k = 0; k < 3; k++) {
                    t3_ui_save_t s = { 0 };
                    uint32_t t = start[k];
                    assert(!t3_ui_save_due(&s, t));

                    /* 1 s after the last change, once */
                    t3_ui_save_changed(&s);
                    assert(!t3_ui_save_due(&s, t) && !t3_ui_save_due(&s, t += 999U));
                    t3_ui_save_changed(&s);
                    assert(!t3_ui_save_due(&s, t) && !t3_ui_save_due(&s, t + 999U));
                    assert(t3_ui_save_due(&s, t += 1000U));
                    assert(!t3_ui_save_done(&s, 1, t) && !t3_ui_save_due(&s, t + 1000000U));

                    /* One failure, then success */
                    t3_ui_save_changed(&s);
                    assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                    assert(t3_ui_save_done(&s, 0, t) == 1);
                    assert(!t3_ui_save_due(&s, t + 4999U) && t3_ui_save_due(&s, t += 5000U));
                    assert(!t3_ui_save_done(&s, 1, t) && !t3_ui_save_due(&s, t + 1000000U));

                    /* Every try fails: four retries, the first and last failure logged, then quiet */
                    for (int round = 0; round < 2; round++) { /* a change after giving up starts over */
                        t3_ui_save_changed(&s);
                        assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                        assert(t3_ui_save_done(&s, 0, t) == 1 && s.fails == 1U);
                        for (int i = 0; i < 4; i++) {
                            assert(!t3_ui_save_due(&s, t + retry[i] - 1U));
                            assert(t3_ui_save_due(&s, t += retry[i]));
                            assert(t3_ui_save_done(&s, 0, t) == (i == 3));
                        }
                        assert(s.fails == T3_UI_SAVE_TRIES);
                        assert(!t3_ui_save_due(&s, t + 600000U) && !t3_ui_save_due(&s, t + 0x7FFFFFFFU));
                    }

                    /* A change while a save runs is saved 1 s later, whether that save works or not */
                    for (int ok = 0; ok < 2; ok++) {
                        t3_ui_save_changed(&s);
                        assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                        t3_ui_save_changed(&s);
                        assert(t3_ui_save_done(&s, ok, t) == !ok);
                        assert(!t3_ui_save_due(&s, t) && !t3_ui_save_due(&s, t + 999U));
                        assert(t3_ui_save_due(&s, t += 1000U));
                        assert(!t3_ui_save_done(&s, 1, t) && !t3_ui_save_due(&s, t + 1000000U));
                    }

                    /* The same while the last try fails, and a change during a long wait */
                    t3_ui_save_changed(&s);
                    assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                    (void)t3_ui_save_done(&s, 0, t);
                    for (int i = 0; i < 4; i++) {
                        assert(t3_ui_save_due(&s, t += retry[i]));
                        if (i == 3) t3_ui_save_changed(&s);
                        (void)t3_ui_save_done(&s, 0, t);
                    }
                    assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                    assert(t3_ui_save_done(&s, 0, t) == 1 && t3_ui_save_due(&s, t += 5000U));
                    assert(t3_ui_save_done(&s, 0, t) == 0);
                    t3_ui_save_changed(&s);
                    assert(!t3_ui_save_due(&s, t) && t3_ui_save_due(&s, t += 1000U));
                    assert(!t3_ui_save_done(&s, 1, t) && !t3_ui_save_due(&s, t + 1000000U));
                }
                g_pass++;
            }

            /* 51 (v0.6.0 Phase 2): Pure-C99 T3C1 (128 B) on-device NOR flash calibration engine,
             * 1->0 NOR simulator, 32-slot append / A-B ping-pong / torn-write / VAULT survival,
             * SENSe:RIPPle:CALibration, and CALibration:STORe / LOAD / STATus? / OEM? */
            {
                assert(sizeof(t3_nvcal_rec_t) == 128U);
                g_pass++;

                /* 1. Hard address-bounds guard: reject < 0x1F0000, 0x1F2000..0x1FDFFF, >= 0x1FF000 */
                nor_sim_t sim;
                nor_sim_init(&sim);
                uint8_t dummy[16] = { 0 };
                assert(!t3_nvcal_range_valid(0x000000U, 16U));
                assert(!t3_nvcal_range_valid(0x005000U, 128U));
                assert(!t3_nvcal_range_valid(0x138000U, 128U));
                assert(!t3_nvcal_range_valid(0x1EFF80U, 128U));
                assert(!t3_nvcal_range_valid(0x1F1F81U, 128U)); /* crosses 0x1F2000 */
                assert(!t3_nvcal_range_valid(0x1F2000U, 16U));  /* BTIF */
                assert(!t3_nvcal_range_valid(0x1F4000U, 16U));  /* OEM DATA KV00 */
                assert(!t3_nvcal_range_valid(0x1FEFF8U, 16U));  /* crosses 0x1FF000 */
                assert(!t3_nvcal_range_valid(0x1FF000U, 16U));  /* key_mac */
                assert(t3_nvcal_range_valid(0x1F0000U, 4096U));
                assert(t3_nvcal_range_valid(0x1F1000U, 4096U));
                assert(t3_nvcal_range_valid(0x1FE000U, 4096U));
                assert(!t3_nvcal_erase_addr_valid(0x138000U));
                assert(!t3_nvcal_erase_addr_valid(0x1F0080U));
                assert(!t3_nvcal_erase_addr_valid(0x1F4000U));
                assert(!t3_nvcal_erase_addr_valid(0x1FF000U));
                assert(nor_sim_read_cb(&sim, 0x1F4000U, dummy, 16U) == -1);
                assert(nor_sim_write_cb(&sim, 0x1FF000U, dummy, 16U) == -1);
                assert(nor_sim_erase_4k_cb(&sim, 0x1F4000U) == -1);
                assert(sim.oob_rejects == 3U);
                g_pass++;

                /* Verify strict 1->0 NOR bit-AND behavior in simulator */
                uint8_t pat_a = 0xAAU, pat_5 = 0x55U, rb1 = 0U;
                assert(nor_sim_write_cb(&sim, 0x1F0000U, &pat_a, 1U) == 0);
                assert(nor_sim_read_cb(&sim, 0x1F0000U, &rb1, 1U) == 0 && rb1 == 0xAAU);
                assert(nor_sim_write_cb(&sim, 0x1F0000U, &pat_5, 1U) == 0);
                assert(nor_sim_read_cb(&sim, 0x1F0000U, &rb1, 1U) == 0 && rb1 == 0x00U);
                assert(nor_sim_erase_4k_cb(&sim, 0x1F0000U) == 0);
                assert(nor_sim_read_cb(&sim, 0x1F0000U, &rb1, 1U) == 0 && rb1 == 0xFFU);
                g_pass++;

                /* 2. Blank 0xFF boot -> VALID=0,SEQ=0,MASK=0x00,SRC=NONE */
                nor_sim_init(&sim);
                t3_nvcal_engine_t eng;
                t3_nvcal_init(&eng, &k_nor_sim_ops, &sim);
                t3_att_cal_t    limu;
                t3_ripple_cal_t lripp;
                t3_trim_cal_t   ltrim;
                assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                assert(eng.persisted.valid == 0U && eng.persisted.seq == 0U);
                char stbuf[128];
                assert(t3_nvcal_format_status(&eng.persisted, stbuf, sizeof(stbuf)) == 0);
                assert(strcmp(stbuf, "VALID=0,SEQ=0,MASK=0x00,SRC=NONE,IMU_TS=0,RIPP_TS=0,TRIM_TS=0") == 0);
                assert(limu.ox == 0.0f && limu.gx == 1.0f);
                assert(lripp.vpp_gain == 1.0f && lripp.vpp_off_mv == 0.0f);
                assert(ltrim.v_gain_mul == 1.0f && ltrim.v_off_mv == 0.0f);
                g_pass++;

                /* 3. 32 sequential append saves in Sector A (0 erases!), 33rd ping-pongs to B,
                 *    65th erases Sector A and ping-pongs back while preserving monotonic seq */
                for (uint32_t s = 1U; s <= 32U; s++) {
                    t3_att_cal_t c_imu = { (float)s, -2.0f, 50.0f, 1.001f, 0.999f, 1.002f };
                    t3_ripple_cal_t c_rip = { 1.10f + 0.01f * (float)s, -3.5f, 50.0f, 200000.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)(T3_NVCAL_MASK_IMU | T3_NVCAL_MASK_RIPPLE),
                                         &c_imu, 1700000000U + s,
                                         &c_rip, 1700001000U + s,
                                         NULL, 0U) == 0);
                    assert(eng.persisted.valid == 1U);
                    assert(eng.persisted.seq == s);
                    assert(eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                    assert(sim.erase_calls == 0U);
                }
                assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                assert(eng.persisted.seq == 32U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                assert(fabsf(limu.ox - 32.0f) < 1e-4f);
                g_pass++;

                /* 33rd save: Sector A full -> ping-pongs to virgin Sector B (0 A/B erases, 1 Vault erase) */
                {
                    t3_att_cal_t c_imu = { 33.0f, -2.0f, 50.0f, 1.001f, 0.999f, 1.002f };
                    t3_ripple_cal_t c_rip = { 1.50f, -4.0f, 60.0f, 250000.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)(T3_NVCAL_MASK_IMU | T3_NVCAL_MASK_RIPPLE),
                                         &c_imu, 1700000033U, &c_rip, 1700001033U, NULL, 0U) == 0);
                    assert(eng.persisted.seq == 33U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_B);
                    assert(sim.erase_a_calls == 0U && sim.erase_b_calls == 0U && sim.erase_v_calls == 1U);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                    assert(eng.persisted.seq == 33U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_B);
                    assert(fabsf(limu.ox - 33.0f) < 1e-4f);
                }
                g_pass++;

                /* Saves 34..64 fill Sector B (0 additional erases); 65th save erases Sector A & ping-pongs back */
                for (uint32_t s = 34U; s <= 64U; s++) {
                    t3_att_cal_t c_imu = { (float)s, -2.0f, 50.0f, 1.001f, 0.999f, 1.002f };
                    assert(t3_nvcal_save(&eng, (uint8_t)T3_NVCAL_MASK_IMU,
                                         &c_imu, 1700000000U + s, NULL, 0U, NULL, 0U) == 0);
                    assert(eng.persisted.seq == s && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_B);
                    assert(sim.erase_a_calls == 0U && sim.erase_b_calls == 0U && sim.erase_v_calls == 1U);
                }
                {
                    t3_att_cal_t c_imu = { 65.0f, 1.25f, -12.5f, 1.003f, 0.997f, 1.004f };
                    assert(t3_nvcal_save(&eng, (uint8_t)T3_NVCAL_MASK_IMU,
                                         &c_imu, 1700000065U, NULL, 0U, NULL, 0U) == 0);
                    assert(sim.erase_a_calls == 1U && sim.erase_b_calls == 0U && sim.erase_v_calls == 2U);
                    assert(eng.persisted.seq == 65U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                    assert(eng.persisted.seq == 65U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                    assert(fabsf(limu.ox - 65.0f) < 1e-4f);
                }
                g_pass++;

                /* 4. Simulated mid-write power loss: write 124 B payload, fail before 4 B trailing CRC-32 */
                sim.fail_write_after = (int)sim.write_calls + 1;
                {
                    t3_att_cal_t c_torn = { 99.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)T3_NVCAL_MASK_IMU,
                                         &c_torn, 1700000099U, NULL, 0U, NULL, 0U) < 0);
                }
                sim.fail_write_after = -1;
                /* Trailing CRC-32 bytes in slot A[1] must still be 0xFF and load falls back to seq=65 */
                assert(sim.sec_a[128 + 124] == 0xFFU && sim.sec_a[128 + 127] == 0xFFU);
                assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                assert(eng.persisted.seq == 65U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                assert(fabsf(limu.ox - 65.0f) < 1e-4f);
                /* Next save skips torn slot A[1] and appends cleanly to A[2] with seq=66 (0 erases) */
                {
                    t3_att_cal_t c66 = { 66.0f, -5.0f, 40.0f, 1.005f, 0.995f, 1.001f };
                    t3_ripple_cal_t r66 = { 1.35f, -2.25f, 120.0f, 300000.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)(T3_NVCAL_MASK_IMU | T3_NVCAL_MASK_RIPPLE),
                                         &c66, 1700000066U, &r66, 1700001066U, NULL, 0U) == 0);
                    assert(eng.persisted.seq == 66U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_A);
                    assert(sim.erase_a_calls == 1U);
                }
                g_pass++;

                /* 5. Corrupt BOTH Sector A and Sector B -> automatic recovery from Survival Vault (0x1FE000) */
                memset(sim.sec_a, 0x00, sizeof(sim.sec_a));
                memset(sim.sec_b, 0x00, sizeof(sim.sec_b));
                assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                assert(eng.persisted.valid == 1U && eng.persisted.seq == 66U);
                assert(eng.persisted.src == (uint8_t)T3_NVCAL_SRC_VAULT);
                assert(fabsf(limu.ox - 66.0f) < 1e-4f && fabsf(lripp.vpp_gain - 1.35f) < 1e-4f);
                /* Subsequent save heals primary A/B cleanly with seq=67 */
                {
                    t3_att_cal_t c67 = { 67.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)T3_NVCAL_MASK_IMU,
                                         &c67, 1700000067U, NULL, 0U, NULL, 0U) == 0);
                    assert(eng.persisted.seq == 67U && eng.persisted.src == (uint8_t)T3_NVCAL_SRC_B);
                }
                g_pass++;

                /* 5b. Current-direction flag: persisted alone, other blocks carried over, and
                 *     records written before the flag existed decode as AUTO */
                {
                    nor_sim_init(&sim);
                    t3_nvcal_init(&eng, &k_nor_sim_ops, &sim);
                    /* Blank flash: load gives AUTO, mode-only save creates a TRIM record */
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_AUTO);
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_ON, 1700000100U) == 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                    assert(ltrim.i_rev_mode == T3_I_REV_ON && ltrim.i_gain_mul == 1.0f);
                    assert(eng.persisted.valid_mask == T3_NVCAL_MASK_TRIM);
                    assert(sim.sec_a[92] == T3_NVCAL_FLAG_I_REVERSE && sim.sec_a[93] == 0U);

                    /* Existing IMU record without the flag: AUTO, then set without losing IMU */
                    t3_att_cal_t c_imu = { 12.0f, 1.0f, 2.0f, 1.0f, 1.0f, 1.0f };
                    assert(t3_nvcal_save(&eng, (uint8_t)T3_NVCAL_MASK_IMU, &c_imu, 1700000101U,
                                         NULL, 0U, NULL, 0U) == 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_AUTO);
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_ON, 1700000102U) == 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0);
                    assert(ltrim.i_rev_mode == T3_I_REV_ON && fabsf(limu.ox - 12.0f) < 1e-4f);
                    assert(eng.persisted.valid_mask == (T3_NVCAL_MASK_IMU | T3_NVCAL_MASK_TRIM));
                    assert(eng.persisted.imu_epoch_s == 1700000101U);
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_OFF, 1700000103U) == 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_OFF);

                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_AUTO, 1700000103U) == 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_AUTO);
                    assert(t3_nvcal_save_i_rev_mode(&eng, 3U, 1700000103U) < 0);
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_OFF, 1700000103U) == 0);

                    /* Failed save: error, and a reload still gives the old direction */
                    sim.fail_write_after = (int)sim.write_calls;
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_ON, 1700000104U) < 0);
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_OFF);
                    /* Primary record written, vault mirror failed: the new direction is persisted */
                    sim.fail_write_after = -1;
                    uint32_t wc = sim.write_calls;
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_OFF, 1700000105U) == 0);
                    uint32_t per_slot = (sim.write_calls - wc) / 2U;
                    sim.fail_write_after = (int)(sim.write_calls + per_slot);
                    assert(t3_nvcal_save_i_rev_mode(&eng, T3_I_REV_ON, 1700000106U) == 0);
                    sim.fail_write_after = -1;
                    assert(t3_nvcal_load(&eng, &limu, &lripp, &ltrim) == 0 && ltrim.i_rev_mode == T3_I_REV_ON);

                    /* A numeric trim update must not clear the direction */
                    ltrim.i_rev_mode = T3_I_REV_ON;
                    assert(t3_trim_cal_set(&ltrim, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f) == 0);
                    assert(ltrim.i_rev_mode == T3_I_REV_ON);

                    /* Board default (BMP280 = mirrored shunt) and manual override */
                    assert(t3_meas_i_reverse_auto(T3_BOARD_BMP280) == 1U);
                    assert(t3_meas_i_reverse_auto(T3_BOARD_ENS220) == 0U);
                    assert(t3_meas_i_reverse_auto(T3_BOARD_UNKNOWN) == 0U);
                    assert(t3_meas_i_reverse_eff(T3_I_REV_AUTO, 1U) == 1U);
                    assert(t3_meas_i_reverse_eff(T3_I_REV_AUTO, 0U) == 0U);
                    assert(t3_meas_i_reverse_eff(T3_I_REV_ON, 1U) == 1U); /* fixed ON is not flipped twice */
                    assert(t3_meas_i_reverse_eff(T3_I_REV_ON, 0U) == 1U);
                    assert(t3_meas_i_reverse_eff(T3_I_REV_OFF, 1U) == 0U);

                    /* Sign, zero offset, arrow and signed session min/max */
                    assert(t3_meas_apply_ibus_ua(-1091000, 0, 0U) == -1091000);
                    assert(t3_meas_apply_ibus_ua(-1091000, 0, 1U) == 1091000);
                    assert(t3_meas_apply_ibus_ua(-1091000, -50000, 0U) == -1041000);
                    assert(t3_meas_apply_ibus_ua(-1091000, -50000, 1U) == 1041000);
                    int8_t fwd = 0;
                    assert(t3_meas_curr_arrow_deg(1U, t3_meas_apply_ibus_ua(-1091000, 0, 1U),
                                                  0U, &fwd) == 0 && fwd == 1);
                    t3_meas_snapshot_t fs;
                    memset(&fs, 0, sizeof(fs));
                    fs.ibus_ua = -1091000; fs.ibus_min_ua = -1097000; fs.ibus_smax_ua = -11000;
                    t3_meas_flip_current(&fs);
                    assert(fs.ibus_ua == 1091000 && fs.ibus_min_ua == 11000 && fs.ibus_smax_ua == 1097000);

                    /* Sample taken before a direction change, published after it */
                    int32_t late = t3_meas_apply_ibus_ua(-1091000, 0, 0U);
                    fs.minmax_valid = 1U;
                    t3_meas_minmax_sample(&fs, 5000000, t3_meas_resign_ibus_ua(late, 0U, 1U), 5455000);
                    assert(fs.ibus_min_ua == 11000 && fs.ibus_smax_ua == 1097000);
                    assert(t3_meas_resign_ibus_ua(late, 1U, 1U) == late);
                    assert(t3_meas_resign_ibus_ua(late, 0U, 0U) == late);
                }
                g_pass++;

                /* 6. Full SCPI round-trip: CAL:STAT?, CAL:OEM?, SENS:RIPP:CAL, MEAS:VOLT:RIPP?,
                 *    *RST survival, CAL:STOR, RAM mutation, CAL:LOAD restore, and error codes */
                nor_sim_init(&mock.nor_sim);
                t3_nvcal_init(&mock.nvcal, &k_nor_sim_ops, &mock.nor_sim);
                t3_att_cal_init(&mock.acc_cal);
                t3_ripple_cal_init(&mock.ripp_cal);
                t3_trim_cal_init(&mock.trim_cal);
                mock.cal_ram_mask = 0U;
                mock.cal_imu_ts = mock.cal_ripp_ts = mock.cal_trim_ts = 0U;
                t3_evlog_clear(&mock.evlog);

                send_and_expect(&ch, &cap, "CAL:STAT?\n",
                                "VALID=0,SEQ=0,MASK=0x00,SRC=NONE,IMU_TS=0,RIPP_TS=0,TRIM_TS=0\n");
                send_and_expect(&ch, &cap, "CAL:OEM?\n",
                                "VALID=1,VGAIN=0.999085,IGAIN=0.996016,VOFF_V=0.009665,IZERO_A=0.000500\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL?\n", "1.0000,0.00,0.0,0.0\n");

                /* SENS:CURR:REV: default OFF, flips the reading, survives *RST and CAL:STOR/LOAD */
                mock.snap.ina_valid = 1U;
                mock.snap.ibus_ua   = -1091000;
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "0\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV ON\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "1.091000\n");
                send_and_expect(&ch, &cap, "CAL:STOR\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV OFF\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "0\n");
                send_and_expect(&ch, &cap, "CAL:LOAD\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");

                /* REV:AUTO on a BMP280 board: board default, override, and AUTO OFF keeping the direction */
                mock.i_rev_auto = 1U;
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO?\n", "0\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "1.091000\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO ON\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO?\n", "1\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "1.091000\n");
                send_and_expect(&ch, &cap, "CAL:STOR\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV OFF\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO?\n", "0\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "-1.091000\n");
                send_and_expect(&ch, &cap, "CAL:LOAD\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO?\n", "1\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO OFF\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:AUTO?\n", "0\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "SENS:CURR:REV?\n", "1\n");
                send_and_expect(&ch, &cap, "SENS:CURR:REV:BOARD?\n", "BMP280,OK\n");
                mock.i_rev_auto = 0U;

                /* Signed current is not reported while the direction may still flip */
                mock.snap.i_dir = T3_I_DIR_PENDING;
                send_and_expect(&ch, &cap, "SENS:CURR:REV:BOARD?\n", "UNKNOWN,PENDING\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
                send_and_expect(&ch, &cap, "FETCh?\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
                mock.snap.i_dir = T3_I_DIR_FALLBACK;
                send_and_expect(&ch, &cap, "SENS:CURR:REV:BOARD?\n", "UNKNOWN,FALLBACK\n");
                send_and_expect(&ch, &cap, "MEAS:CURR?\n", "1.091000\n");
                mock.snap.i_dir = T3_I_DIR_OK;
                nor_sim_init(&mock.nor_sim);
                t3_nvcal_init(&mock.nvcal, &k_nor_sim_ops, &mock.nor_sim);
                t3_trim_cal_init(&mock.trim_cal);
                mock.cal_ram_mask = 0U;
                mock.cal_trim_ts  = 0U;

                /* Raw ripple = 40.0 mV (40000 uV); apply 2-arg & 4-arg SENS:RIPP:CAL */
                mock.snap.ripple_valid  = 1U;
                mock.snap.ripple_vpp_uv = 40000U;
                send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.040000\n");
                send_and_expect(&ch, &cap, "SYST:TIME:EPOCH 1700000500.000\n", "");
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL 1.25,-5.0\n", "");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL?\n", "1.2500,-5.00,0.0,0.0\n");
                /* 40.0 * 1.25 - 5.0 = 45.0 mV -> 0.045000 V */
                send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.045000\n");
                /* Clamp non-negative when offset exceeds scaled raw Vpp, and keep 0 raw -> 0 */
                mock.snap.ripple_vpp_uv = 2000U; /* 2.0 * 1.25 - 5.0 = -2.5 -> 0.000000 */
                send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.000000\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL 1.5000,10.00,100.0,250000.0\n", "");
                mock.snap.ripple_vpp_uv = 0U; /* raw 0 stays 0 even with +10 mV offset */
                send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.000000\n");
                mock.snap.ripple_vpp_uv = 40000U; /* 40 * 1.5 + 10 = 70 mV */
                send_and_expect(&ch, &cap, "MEAS:VOLT:RIPP?\n", "0.070000\n");

                /* Set 6-pose IMU cal and verify both survive *RST */
                send_and_expect(&ch, &cap, "SENS:ACC:CAL 23.08,-2.17,81.08,1.0008,1.0022,1.0018\n", "");
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL?\n", "1.5000,10.00,100.0,250000.0\n");
                send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "23.08,-2.17,81.08,1.0008,1.0022,1.0018\n");

                /* Persist to on-device flash via CAL:STOR */
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "CAL:STOR\n", "");
                send_and_expect(&ch, &cap, "CAL:STAT?\n",
                                "VALID=1,SEQ=1,MASK=0x03,SRC=A,IMU_TS=1700000500,RIPP_TS=1700000500,TRIM_TS=0\n");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",SYS,NVCAL_SAVE,1,3\n") != NULL);

                /* Mutate RAM to identity, then CAL:LOAD restores saved flash values */
                send_and_expect(&ch, &cap, "SENS:ACC:CAL:CLE\n", "");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL:CLE\n", "");
                send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "0.00,0.00,0.00,1.0000,1.0000,1.0000\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL?\n", "1.0000,0.00,0.0,0.0\n");
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "CAL:LOAD\n", "");
                send_and_expect(&ch, &cap, "SENS:ACC:CAL?\n", "23.08,-2.17,81.08,1.0008,1.0022,1.0018\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL?\n", "1.5000,10.00,100.0,250000.0\n");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",SYS,NVCAL_LOAD,1,3\n") != NULL);

                /* Out-of-range (-222), 3-arg missing param (-109), non-numeric (-104), flash write error (-200) */
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL 0.05,0\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL 1.0,150.0\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL 1.0,0.0,100.0\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-109,\"Missing parameter\"\n");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL BAD,0\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-104,\"Data type error\"\n");

                mock.nor_sim.fail_write_after = 0;
                send_and_expect(&ch, &cap, "CAL:STOR\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
                mock.nor_sim.fail_write_after = -1;

                send_and_expect(&ch, &cap, "SENS:ACC:CAL:CLE\n", "");
                send_and_expect(&ch, &cap, "SENS:RIPP:CAL:CLE\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                g_pass++;
            }

            /* 52 (v0.6.0 Phase 3): 704 KiB LittleFS (0x140000..0x1EFFFF) & standalone logger
             * (MMEMory:* & DATA:LOG:* SCPI, 1->0 NOR physics, blank auto-format vs corrupt
             * superblock protection, power-cycle remount, STOP ceiling, CIRC rotation,
             * non-stealing event mirroring, and DIAG_LOCKED,24 gate on MMEMory:FORMat). */
            {
                assert(sizeof(t3_log_rec_t) == 24U);
                g_pass++;

                /* 1. Hard address-bounds guard across 0x140000..0x1EFFFF (rel 0..0x000B0000) */
                nor_sim_init(&mock.nor_sim);
                uint8_t b16[16] = { 0 };
                assert(!t3_fs_rel_range_valid(0U, 0U));
                assert(!t3_fs_rel_range_valid(T3_FS_SIZE_BYTES, 1U));
                assert(!t3_fs_rel_range_valid(T3_FS_SIZE_BYTES - 8U, 16U));
                assert(!t3_fs_rel_erase_valid(0x100U));
                assert(!t3_fs_rel_erase_valid(T3_FS_SIZE_BYTES));
                assert(t3_fs_rel_range_valid(0U, T3_FS_SIZE_BYTES));
                assert(t3_fs_rel_erase_valid(0U));
                assert(t3_fs_rel_erase_valid(T3_FS_SIZE_BYTES - 4096U));
                assert(lfs_nor_sim_read_cb(&mock.nor_sim, T3_FS_SIZE_BYTES, b16, 16U) == -1);
                assert(lfs_nor_sim_prog_cb(&mock.nor_sim, T3_FS_SIZE_BYTES - 8U, b16, 16U) == -1);
                assert(lfs_nor_sim_erase_4k_cb(&mock.nor_sim, T3_FS_SIZE_BYTES) == -1);
                assert(lfs_nor_sim_erase_4k_cb(&mock.nor_sim, 0x0800U) == -1);
                assert(mock.nor_sim.oob_rejects == 4U);
                g_pass++;

                /* 2. Corrupted non-0xFF superblocks -> t3_fs_boot_mount MUST NOT wipe flash!
                 *    Leaves MOUNTED=0, logs FS_ERR, refuses MMEM:CAT? / DATA:LOG:STAR with -200,
                 *    and blocks MMEM:FORM (-221 + DIAG_LOCKED,24) until SYST:DIAG ON. */
                nor_sim_init(&mock.nor_sim);
                mock.nor_sim.lfs_mem[0]    = 0xdeadbeefU & 0xFFU;
                mock.nor_sim.lfs_mem[4096] = 0x55U;
                t3_fs_init(&mock.fs, &k_mock_fs_ops, &mock);
                t3_evlog_clear(&mock.evlog);
                assert(t3_fs_boot_mount(&mock.fs) < 0);
                assert(mock.fs.mounted == 0U);
                assert(mock.nor_sim.lfs_erase_calls == 0U);
                assert(mock.nor_sim.lfs_mem[4096] == 0x55U); /* untouched! */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",3,SYS,FS_ERR,") != NULL);

                send_and_expect(&ch, &cap, "MMEM:STAT?\n",
                                "MOUNTED=0,USED_BLK=0,TOTAL_BLK=176,FREE_B=0,TOTAL_B=720896\n");
                send_and_expect(&ch, &cap, "MMEM:CAT?\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-200,\"Execution error\"\n");

                /* MMEM:FORM blocked when SYST:DIAG OFF (cmd_id = 24) */
                send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
                mock.diag_locked_calls = 0;
                mock.diag_last_locked_cmd = 0;
                send_and_expect(&ch, &cap, "MMEM:FORM\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
                assert(mock.diag_locked_calls == 1 && mock.diag_last_locked_cmd == 24);
                assert(mock.fs.mounted == 0U);

                /* Unlock diagnostics -> MMEM:FORM recovers partition and creates /log */
                send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "MMEM:FORM\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                assert(mock.fs.mounted == 1U);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",5,SYS,FS_FORMAT,1,0\n") != NULL);
                send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
                g_pass++;

                /* 3. Blank 0xFF boot -> auto-formats 0x140000..0x1EFFFF, creates /log,
                 *    emits FS_FORMAT(0,0) + FS_MOUNT(used,176) */
                nor_sim_init(&mock.nor_sim);
                t3_fs_init(&mock.fs, &k_mock_fs_ops, &mock);
                t3_evlog_clear(&mock.evlog);
                assert(t3_fs_boot_mount(&mock.fs) == 0);
                assert(mock.fs.mounted == 1U);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",5,SYS,FS_FORMAT,0,0\n") != NULL);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",6,SYS,FS_MOUNT,") != NULL && strstr(cap.buf, ",176\n") != NULL);

                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:STAT?\n", 11);
                assert(strncmp(cap.buf, "MOUNTED=1,USED_BLK=", 19) == 0);
                assert(strstr(cap.buf, ",TOTAL_BLK=176,FREE_B=") != NULL);
                assert(strstr(cap.buf, ",TOTAL_B=720896\n") != NULL);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:CAT? \"/\"\n", 14);
                assert(strstr(cap.buf, ",\"log,D,0\"\n") != NULL);
                send_and_expect(&ch, &cap, "MMEM:CAT? \"/no_such_dir\"\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-256,\"File name not found\"\n");
                send_and_expect(&ch, &cap, "MMEM:DATA:HEX? \"/log/missing.bin\",0,16\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-256,\"File name not found\"\n");
                send_and_expect(&ch, &cap, "MMEM:DATA:HEX? \"/log/meas.bin\",0,97\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
                send_and_expect(&ch, &cap, "MMEM:DATA:HEX? \"../bad\",0,16\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
                g_pass++;

                /* 4. Standalone logger round-trip: config -> DATA:LOG:STARt -> zero-flash staging
                 *    -> async flush -> simulated power-cycle remount -> STAT?, READ?, HEX? */
                send_and_expect(&ch, &cap, "DATA:LOG:INT?\n", "1000\n");
                send_and_expect(&ch, &cap, "DATA:LOG:MODE?\n", "CIRC\n");
                send_and_expect(&ch, &cap, "DATA:LOG:MAXS?\n", "524288\n");
                send_and_expect(&ch, &cap, "DATA:LOG:EVEN?\n", "0\n");
                send_and_expect(&ch, &cap, "DATA:LOG:READ? 0,3\n", "0,0\n");

                send_and_expect(&ch, &cap, "DATA:LOG:INT MIN\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:INT?\n", "100\n");
                send_and_expect(&ch, &cap, "DATA:LOG:INT 500\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:INT?\n", "500\n");
                send_and_expect(&ch, &cap, "SYST:TIME:EPOCH 1700002000.000\n", "");
                t3_evlog_clear(&mock.evlog);

                mock.now_raw_ms = 200000U;
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                /* Second STARt while active -> -221; MMEM:FORM while active -> -221 */
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
                send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
                send_and_expect(&ch, &cap, "MMEM:FORM\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
                send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
                /* Deleting active /log/meas.bin or DATA:LOG:CLEar while active -> -221 */
                send_and_expect(&ch, &cap, "MMEM:DEL \"/log/meas.bin\"\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
                send_and_expect(&ch, &cap, "DATA:LOG:CLE\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

                /* Stage 10 samples at 500 ms interval: verify ZERO flash progs during sampler_tick! */
                uint32_t progs_before = mock.nor_sim.lfs_prog_calls;
                for (uint32_t i = 0U; i < 10U; i++) {
                    uint32_t t_raw = 200000U + i * 500U;
                    mock.now_raw_ms = t_raw;
                    uint64_t ts_ms = 0ULL; uint8_t syn = 0U;
                    t3_time_now(&mock.time_st, t_raw, &ts_ms, &syn);
                    t3_fs_sampler_tick(&mock.fs, t_raw, ts_ms, syn,
                                       1U,
                                       5000000 + (int32_t)(i * 10000U), /* 5.00..5.09 V */
                                       1200000 + (int32_t)(i * 5000U),  /* 1.200..1.245 A */
                                       6000000LL + (int64_t)(i * 50000ULL),
                                       (i == 2U) ? 0U : 1U,             /* sample 2 tests NTC fault */
                                       (int16_t)(250 + (int16_t)i), 0U);    /* 25.0..25.9 C */
                }
                assert(mock.nor_sim.lfs_prog_calls == progs_before); /* 0 flash I/O in sampler! */
                assert(mock.fs_wake_calls >= 1U);                    /* woke scpi_task at >= 8 */

                /* Background Priority-4 flush on scpi_task commits all 10 records (240 B) */
                assert(t3_fs_flush(&mock.fs, mock.now_raw_ms, 0U) == 0);
                assert(mock.nor_sim.lfs_prog_calls > progs_before);
                send_and_expect(&ch, &cap, "DATA:LOG:STOP\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:STAT?\n",
                                "ACTIVE=0,INT_MS=500,MODE=CIRC,RECS=10,BYTES=240,DROPS=0,EVENTS=0\n");

                /* Simulated power-cycle: wipe RAM engine & remount from 704 KiB NOR flash */
                t3_fs_init(&mock.fs, &k_mock_fs_ops, &mock);
                assert(t3_fs_boot_mount(&mock.fs) == 0);
                send_and_expect(&ch, &cap, "DATA:LOG:STAT?\n",
                                "ACTIVE=0,INT_MS=1000,MODE=CIRC,RECS=10,BYTES=240,DROPS=0,EVENTS=0\n");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:CAT?\n", 10);
                assert(strstr(cap.buf, ",\"meas.bin,F,240\"\n") != NULL);

                /* Verify DATA:LOG:READ? values, NTC-fault 9.91E37, and < 245 char line limit */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"DATA:LOG:READ? 0,3\n", 19);
                assert(strlen(cap.buf) < 245U);
                assert(strncmp(cap.buf, "3,10;0,", 7) == 0);
                assert(strstr(cap.buf, ",1,5.0000,1.2000,6.0000,25.0;") != NULL);
                assert(strstr(cap.buf, ",1,5.0100,1.2050,6.0500,25.1;") != NULL);
                assert(strstr(cap.buf, ",1,5.0200,1.2100,6.1000,9.91E37\n") != NULL);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"DATA:LOG:READ? 9,3\n", 19);
                assert(strncmp(cap.buf, "1,10;9,", 7) == 0);
                assert(strstr(cap.buf, ",1,5.0900,1.2450,6.4500,25.9\n") != NULL);
                send_and_expect(&ch, &cap, "DATA:LOG:READ? 10,3\n", "0,10\n");

                /* Verify MMEM:DATA:HEX? bit-exact 24 B record + CRC-8 + EOF flags */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:DATA:HEX? \"/log/meas.bin\",0,24\n", 36);
                assert(strncmp(cap.buf, "24,0,", 5) == 0 && strlen(cap.buf) == 5U + 48U + 1U);
                {
                    uint8_t raw0[24];
                    const char *hx = cap.buf + 5;
                    for (size_t bi = 0U; bi < 24U; bi++) {
                        unsigned byte_v = 0U;
                        int nscan = sscanf(hx + bi * 2U, "%2X", &byte_v);
                        assert(nscan == 1);
                        raw0[bi] = (uint8_t)byte_v;
                    }
                    t3_log_rec_t dec0;
                    assert(t3_log_rec_deserialize(raw0, &dec0) == 0);
                    assert(dec0.vbus_uv == 5000000 && dec0.ibus_ua == 1200000);
                    assert(dec0.power_uw == 6000000U && dec0.temp_deci_c == 250);
                }
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:DATA:HEX? \"log/meas.bin\",216,24\n", 37);
                assert(strncmp(cap.buf, "24,1,", 5) == 0); /* exact EOF at byte 240 */
                send_and_expect(&ch, &cap, "MMEM:DATA:HEX? \"/log/meas.bin\",240,24\n", "0,1,\n");
                g_pass++;

                /* 5. STOP mode ceiling vs CIRC mode /log/meas.bin -> /log/meas.old rotation
                 *    at MAXSize = 16384 B (682 x 24 B = 16,368 B) */
                send_and_expect(&ch, &cap, "DATA:LOG:CLE\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:MAXS 16384\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:MODE STOP\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:MODE?\n", "STOP\n");
                send_and_expect(&ch, &cap, "DATA:LOG:INT 100\n", "");
                t3_evlog_clear(&mock.evlog);
                mock.now_raw_ms = 300000U;
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                for (uint32_t i = 0U; i < 690U; i++) {
                    uint32_t t_raw = 300000U + i * 100U;
                    mock.now_raw_ms = t_raw;
                    t3_fs_sampler_tick(&mock.fs, t_raw, (uint64_t)t_raw, 0U,
                                       1U, 5000000, 500000, 2500000LL, 1U, 250, 0U);
                    if ((i & 7U) == 7U) {
                        assert(t3_fs_flush(&mock.fs, t_raw, 0U) == 0);
                    }
                }
                assert(t3_fs_flush(&mock.fs, mock.now_raw_ms, 1U) == 0);
                /* STOP mode MUST stop cleanly at 682 records (16,368 B <= 16,384 B) */
                send_and_expect(&ch, &cap, "DATA:LOG:STAT?\n",
                                "ACTIVE=0,INT_MS=100,MODE=STOP,RECS=682,BYTES=16368,DROPS=0,EVENTS=0\n");
                /* Re-starting in STOP mode when already at MAXSize -> -221 */
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

                /* Switch to CIRCular mode -> rotates 16,368 B /log/meas.bin -> /log/meas.old
                 * and continues writing seamlessly across TWO rotations! */
                send_and_expect(&ch, &cap, "DATA:LOG:MODE CIRCular\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:MODE?\n", "CIRC\n");
                mock.now_raw_ms = 400000U;
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                for (uint32_t i = 0U; i < 690U; i++) {
                    uint32_t t_raw = 400000U + i * 100U;
                    mock.now_raw_ms = t_raw;
                    t3_fs_sampler_tick(&mock.fs, t_raw, (uint64_t)t_raw, 0U,
                                       1U, 9000000, 1000000, 9000000LL, 1U, 300, 0U);
                    if ((i & 7U) == 7U) {
                        assert(t3_fs_flush(&mock.fs, t_raw, 0U) == 0);
                    }
                }
                send_and_expect(&ch, &cap, "DATA:LOG:STOP\n", "");
                /* 1st sample triggered rotation #1 (0->1 rec), 682 filled meas.bin, 683rd triggered
                 * rotation #2 (replacing meas.old!), leaving 8 records (192 B) in active meas.bin */
                assert(mock.fs.rotations == 2U);
                send_and_expect(&ch, &cap, "DATA:LOG:STAT?\n",
                                "ACTIVE=0,INT_MS=100,MODE=CIRC,RECS=8,BYTES=192,DROPS=0,EVENTS=0\n");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:CAT? \"/log\"\n", 17);
                assert(strstr(cap.buf, "\"meas.old,F,16368\"") != NULL);
                assert(strstr(cap.buf, "\"meas.bin,F,192\"") != NULL);
                send_and_expect(&ch, &cap, "MMEM:DEL \"/log/meas.old\"\n", "");
                send_and_expect(&ch, &cap, "MMEM:DEL \"/log/meas.old\"\n", "");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-256,\"File name not found\"\n");
                g_pass++;

                /* 6. DATA:LOG:EVENts ON mirrors events to /log/events.csv WITHOUT stealing from
                 *    SYST:LOG:POP?, and *RST stops active DATA:LOG + resets EVENts OFF while
                 *    keeping saved /log/ files intact on flash! */
                send_and_expect(&ch, &cap, "DATA:LOG:CLE\n", "");
                t3_evlog_clear(&mock.evlog);
                send_and_expect(&ch, &cap, "DATA:LOG:EVEN ON\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:EVEN?\n", "1\n");
                send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
                send_and_expect(&ch, &cap, "DIAG:LOG:BURS 3\n", "");
                send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
                assert(t3_fs_flush(&mock.fs, mock.now_raw_ms + 2500U, 0U) == 0);

                /* SYST:LOG:POP? MUST still receive every single event (CFG_LOG_EVT + 3x DIAG_BURST)! */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                assert(strstr(cap.buf, ",SYS,CFG_LOG_EVT,1,0\n") != NULL);
                for (int bi = 1; bi <= 3; bi++) {
                    char exp_tag[32];
                    snprintf(exp_tag, sizeof(exp_tag), ",7,SYS,DIAG_BURST,%d,3\n", bi);
                    cap_clear(&cap);
                    t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:LOG:POP?\n", 14);
                    assert(strstr(cap.buf, exp_tag) != NULL);
                }
                send_and_expect(&ch, &cap, "SYST:LOG:POP?\n", "EMPTY\n");

                /* And /log/events.csv on flash holds the mirrored CSV lines! */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:CAT?\n", 10);
                assert(strstr(cap.buf, "\"events.csv,F,") != NULL);
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"MMEM:DATA:HEX? \"/log/events.csv\",0,96\n", 38);
                assert(strncmp(cap.buf, "96,", 3) == 0 || strstr(cap.buf, ",1,") != NULL);

                /* Start DATA:LOG, stage 2 samples, then issue *RST:
                 * MUST flush & stop DATA:LOG (LOG_STOP v2=2), reset EVENts=0, and keep files! */
                mock.now_raw_ms = 500000U;
                send_and_expect(&ch, &cap, "DATA:LOG:STAR\n", "");
                t3_fs_sampler_tick(&mock.fs, 500000U, 500000ULL, 0U,
                                   1U, 5100000, 250000, 1275000LL, 1U, 260, 0U);
                t3_fs_sampler_tick(&mock.fs, 500200U, 500200ULL, 0U,
                                   1U, 5110000, 260000, 1328600LL, 1U, 261, 0U);
                mock.now_raw_ms = 500250U;
                send_and_expect(&ch, &cap, "*RST\n", "");
                send_and_expect(&ch, &cap, "DATA:LOG:EVEN?\n", "0\n");
                send_and_expect(&ch, &cap, "DATA:LOG:STAT?\n",
                                "ACTIVE=0,INT_MS=100,MODE=CIRC,RECS=2,BYTES=48,DROPS=0,EVENTS=0\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                g_pass++;
            }

            /* 53 (v0.6.0 Phase 4): Condensed 3x3 on-device SCPI HELP (ksstech/help),
             * 37-col ASCII word-wrap, dynamic data-sec="diag" switching, and SYST:HELP? */
            {
                assert(t3_help_topic_count() == 9);
                char hlines[T3_HELP_MAX_LINES][T3_HELP_LINE_STRIDE];
                uint8_t hsty[T3_HELP_MAX_LINES];
                for (int ti = 0; ti < 9; ti++) {
                    char tid[16], ttit[24];
                    assert(t3_help_topic_info(ti, tid, sizeof(tid), ttit, sizeof(ttit)) == 0);
                    int nl = t3_help_render_topic(ti, hlines, hsty, T3_HELP_MAX_LINES, T3_HELP_COLS);
                    assert(nl > 0 && nl <= (int)T3_HELP_MAX_LINES);
                    for (int li = 0; li < nl; li++) {
                        size_t ll = strlen(hlines[li]);
                        assert(ll <= T3_HELP_COLS);
                        for (size_t ci = 0; ci < ll; ci++) {
                            unsigned char chb = (unsigned char)hlines[li][ci];
                            assert(chb >= 0x20U && chb <= 0x7EU);
                        }
                    }
                }
                g_pass++;

                /* SYST:HELP? and SYST:HELP:TOPics? return identical 9-topic index <= 250 chars */
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:HELP:TOP?\n", 15);
                assert(strlen(cap.buf) < 250U);
                assert(strncmp(cap.buf, "9,\"ieee:IEEE / *\",", 18) == 0);
                assert(strstr(cap.buf, "\"syn:SYNTAX\"\n") != NULL);
                send_and_expect(&ch, &cap, "SYST:HELP?\n", cap.buf);

                /* Multi-page SYST:HELP? "<id>",<start> walk across all 9 topics */
                for (int ti = 0; ti < 9; ti++) {
                    char tid[16];
                    assert(t3_help_topic_info(ti, tid, sizeof(tid), NULL, 0U) == 0);
                    int32_t start = 0;
                    int32_t total = -1;
                    while (1) {
                        char qcmd[64];
                        snprintf(qcmd, sizeof(qcmd), "SYST:HELP? \"%s\",%ld\n", tid, (long)start);
                        cap_clear(&cap);
                        t3_scpi_chan_feed(&ch, (const uint8_t *)qcmd, strlen(qcmd));
                        assert(strlen(cap.buf) > 0U && strlen(cap.buf) < 250U);
                        char rid[16] = { 0 };
                        long gs = -1, gr = -1, gt = -1;
                        assert(sscanf(cap.buf, "%15[^,],%ld,%ld,%ld", rid, &gs, &gr, &gt) == 4);
                        assert(strcmp(rid, tid) == 0 && gs == (long)start);
                        if (total < 0) total = (int32_t)gt;
                        assert(gt == (long)total && total > 0);
                        if (gr == 0) {
                            assert(start >= total);
                            break;
                        }
                        assert(gr >= 1);
                        start += (int32_t)gr;
                    }
                    assert(start == total);
                }
                g_pass++;

                /* Dynamic data-sec="diag" switches on SYST:DIAG ON / OFF / *RST */
                send_and_expect(&ch, &cap, "SYST:DIAG OFF\n", "");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:HELP? \"syn\",6\n", 19);
                assert(strstr(cap.buf, "DIAG LOCKED (OFF)") != NULL);
                assert(strstr(cap.buf, "DIAG UNLOCKED") == NULL);

                send_and_expect(&ch, &cap, "SYST:DIAG ON\n", "");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:HELP? \"syn\",6\n", 19);
                assert(strstr(cap.buf, "DIAG UNLOCKED (ON)") != NULL);
                assert(strstr(cap.buf, "DIAG LOCKED") == NULL);

                send_and_expect(&ch, &cap, "*RST\n", "");
                cap_clear(&cap);
                t3_scpi_chan_feed(&ch, (const uint8_t *)"SYST:HELP? \"syn\",6\n", 19);
                assert(strstr(cap.buf, "DIAG LOCKED (OFF)") != NULL);

                /* Error cases: unknown topic (-224), negative start_line (-222) */
                send_and_expect(&ch, &cap, "SYST:HELP? \"nope\"\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-224,\"Illegal parameter value\"\n");
                send_and_expect(&ch, &cap, "SYST:HELP? \"meas\",-1\n", "\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
                send_and_expect(&ch, &cap, "SYST:ERR?\n", "0,\"No error\"\n");
                g_pass++;
            }
        }
    }

    /* ======================================================================
     * v0.6.0 Phase 5: T3O1 OTA Engine & Full 2 MiB 1->0 NOR Round-Trip Tests
     * ====================================================================== */
    {
        memset(&s_osim, 0, sizeof(s_osim));
        s_osim.mem = s_nor2m;
        memset(s_osim.mem, 0xFF, 0x200000U);

        static const t3_fs_ops_t k_ota_fs_ops = {
            .read = ota_sim_fs_read, .prog = ota_sim_fs_prog, .erase_4k = ota_sim_fs_erase,
            .lock = ota_sim_fs_lock, .unlock = ota_sim_fs_unlock,
        };
        static const t3_ota_ops_t k_ota_ops = {
            .raw_read = ota_sim_raw_read,
            .res_backup_erase_4k = ota_sim_res_erase,
            .res_backup_prog = ota_sim_res_prog,
            .enter_ram_commit = ota_sim_enter_commit,
            .stop_peripherals = ota_sim_stop_periph,
            .paint_committing = ota_sim_paint_comm,
            .delay_ms = ota_sim_delay_ms,
        };
        t3_fs_init(&s_osim.fs, &k_ota_fs_ops, &s_osim);
        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
        t3_ota_init(&s_osim.ota, &s_osim.fs, &k_ota_ops, &s_osim);

        /* Seed initial 48 KiB old_app + 52,288 B (0xCC40) OEM res with mid-sector raw 0xFF tail */
        const uint32_t old_app_len = 49152U;
        const uint32_t res_len = 52288U;
        uint8_t *old_app = (uint8_t *)malloc(old_app_len);
        uint8_t *oem_res = (uint8_t *)malloc(res_len);
        assert(old_app && oem_res);
        for (uint32_t i = 0U; i < old_app_len; i++) old_app[i] = (uint8_t)(i ^ 0xA5U);
        for (uint32_t i = 0U; i < res_len; i++) oem_res[i] = (uint8_t)((i * 7U + 13U) & 0xFFU);
        oem_res[res_len - 1U] = 0x5AU; /* ensure last byte non-0xFF */
        uint32_t old_slot_len = 0U;
        ota_test_build_slot(s_osim.mem + T3_OTA_SLOT_BASE, &old_slot_len,
                            old_app, old_app_len, oem_res, res_len, 0x000BA000U);
        /* Overwrite mid-sector tail after 0x100 + old_app_len + res_len with RAW 0xFF (retail flash parity) */
        memset(s_osim.mem + T3_OTA_SLOT_BASE + 0x100U + old_app_len + res_len, 0xFF,
               old_slot_len - (0x100U + old_app_len + res_len));

        t3_meas_ops_t ota_scpi_ops = s_mock_ops;
        ota_scpi_ops.diag_set_unlocked = ota_scpi_diag_set;
        ota_scpi_ops.diag_get_unlocked = ota_scpi_diag_get;
        ota_scpi_ops.diag_log_locked = ota_scpi_diag_log_locked;
        ota_scpi_ops.ota_begin = ota_scpi_begin;
        ota_scpi_ops.ota_data = ota_scpi_data;
        ota_scpi_ops.ota_pos = ota_scpi_pos;
        ota_scpi_ops.ota_verify = ota_scpi_verify;
        ota_scpi_ops.ota_commit = ota_scpi_commit;
        ota_scpi_ops.ota_abort = ota_scpi_abort;
        ota_scpi_ops.ota_status = ota_scpi_status;

        t3_scpi_config_t ocfg = {
            .serial = "000001", .fw_version = "0.6.0-ota",
            .num_chans = 1, .meas_ops = &ota_scpi_ops, .meas_ctx = &s_osim,
        };
        assert(t3_scpi_global_init(&ocfg) == 0);
        t3_scpi_chan_t och;
        tx_capture_t ocap;
        cap_clear(&ocap);
        t3_scpi_chan_init(&och, 0, cap_write, &ocap);

        /* 1. DIAG_LOCKED,25 when both DIAG OFF and ota_armed == 0 */
        send_and_expect(&och, &ocap, "SYST:OTA:BEG 1024,0x12345678\n", "");
        send_and_expect(&och, &ocap, "SYST:ERR?\n", "-200,\"Execution error\"\n");
        g_pass++;

        /* 2. Build 96 KiB (98,304 B != 49,152 B) new_app.bin: compressible + incompressible */
        const uint32_t new_app_len = 98304U;
        uint8_t *new_app = (uint8_t *)malloc(new_app_len);
        uint8_t *t3o1 = (uint8_t *)malloc(T3_OTA_HDR_SIZE + new_app_len * 2U + 64U);
        assert(new_app && t3o1);
        for (uint32_t i = 0U; i < 32768U; i++) new_app[i] = (uint8_t)(i & 0x0FU);
        uint32_t rng = 0x13579BDFU;
        for (uint32_t i = 32768U; i < new_app_len; i++) {
            rng = rng * 1664525U + 1013904223U;
            new_app[i] = (uint8_t)(rng >> 24);
        }
        size_t comp_len = ota_test_lzma1_encode(new_app, new_app_len,
                                                t3o1 + T3_OTA_HDR_SIZE, new_app_len * 2U + 32U);
        uint32_t comp_crc = ota_test_crc32(t3o1 + T3_OTA_HDR_SIZE, (uint32_t)comp_len);
        uint32_t app_crc = ota_test_crc32(new_app, new_app_len);
        uint16_t app_dcrc1 = ota_test_crc16(new_app, new_app_len);
        memset(t3o1, 0, T3_OTA_HDR_SIZE);
        memcpy(t3o1, "T3O1", 4);
        ota_test_wr16(&t3o1[4], T3_OTA_VERSION);
        ota_test_wr16(&t3o1[6], T3_OTA_CODEC_LZMA1);
        ota_test_wr32(&t3o1[12], (uint32_t)comp_len);
        ota_test_wr32(&t3o1[16], new_app_len);
        ota_test_wr32(&t3o1[20], comp_crc);
        ota_test_wr32(&t3o1[24], app_crc);
        ota_test_wr16(&t3o1[28], app_dcrc1);
        memcpy(&t3o1[32], "AC707N\0\0", 8);
        ota_test_wr32(&t3o1[60], ota_test_crc32(t3o1, 60U));
        uint32_t total_len = T3_OTA_HDR_SIZE + (uint32_t)comp_len;
        uint32_t file_crc = ota_test_crc32(t3o1, total_len);
        assert(total_len > 65536U); /* spans > 16 LittleFS 4 KiB CTZ blocks */

        /* 3. Corrupt CRC rejection + ABORt (0 slot bytes modified) */
        s_osim.ota_armed = 1U;
        char cmd[300], b64[256];
        snprintf(cmd, sizeof(cmd), "SYST:OTA:BEG %lu,0x%08lX\n",
                 (unsigned long)total_len, (unsigned long)(file_crc ^ 1U));
        send_and_expect(&och, &ocap, cmd, "");
        send_and_expect(&och, &ocap, "SYST:ERR?\n", "0,\"No error\"\n");
        ota_test_b64_enc(t3o1, 162U, b64);
        snprintf(cmd, sizeof(cmd), "SYST:OTA:DATA 0,\"%s\"\n", b64);
        send_and_expect(&och, &ocap, cmd, "");
        cap_clear(&ocap);
        t3_scpi_chan_feed(&och, (const uint8_t *)"SYST:OTA:VER?\n", 14);
        assert(strncmp(ocap.buf, "0,", 2) == 0);
        assert(ota_sim_storage_is_protected());
        send_and_expect(&och, &ocap, "SYST:OTA:ABOR\n", "");
        assert(s_osim.ota.state == T3_OTA_IDLE && s_osim.ota_armed == 0U);
        g_pass++;

        /* 4. Full stream via SYST:DIAG ON + out-of-order DATA recovery + VERify? + COMMit */
        send_and_expect(&och, &ocap, "SYST:DIAG ON\n", "");
        snprintf(cmd, sizeof(cmd), "SYST:OTA:BEG %lu,0x%08lX,1\n",
                 (unsigned long)total_len, (unsigned long)file_crc);
        send_and_expect(&och, &ocap, cmd, "");
        send_and_expect(&och, &ocap, "SYST:ERR?\n", "0,\"No error\"\n");

        uint32_t off = 0U;
        int injected_drop = 0;
        while (off < total_len) {
            uint32_t ch_sz = (total_len - off > T3_OTA_MAX_CHUNK_B) ? T3_OTA_MAX_CHUNK_B : (total_len - off);
            ota_test_b64_enc(t3o1 + off, ch_sz, b64);
            if (!injected_drop && off >= 162U) {
                /* Send wrong offset -> seq_mismatches increments, written_bytes stays at off */
                snprintf(cmd, sizeof(cmd), "SYST:OTA:DATA %lu,\"%s\"\n",
                         (unsigned long)(off + 162U), b64);
                send_and_expect(&och, &ocap, cmd, "");
                cap_clear(&ocap);
                t3_scpi_chan_feed(&och, (const uint8_t *)"SYST:OTA:POS?\n", 14);
                unsigned st = 0U; unsigned long wr = 0UL, tot = 0UL, rcrc = 0UL, mm = 0UL;
                assert(sscanf(ocap.buf, "%u,%lu,%lu,0x%lX,%lu", &st, &wr, &tot, &rcrc, &mm) == 5);
                assert(wr == off && mm == 1UL);
                injected_drop = 1;
            }
            snprintf(cmd, sizeof(cmd), "SYST:OTA:DATA %lu,\"%s\"\n", (unsigned long)off, b64);
            assert(strlen(cmd) <= 240U);
            send_and_expect(&och, &ocap, cmd, "");
            off += ch_sz;
        }

        cap_clear(&ocap);
        t3_scpi_chan_feed(&och, (const uint8_t *)"SYST:OTA:VER?\n", 14);
        assert(strncmp(ocap.buf, "1,98304,", 8) == 0);
        assert(s_osim.ota.extent_cnt >= 16U);
        assert(s_osim.ota.dcrc0_valid == 1U);

        /* 4b. A package that fails a repeated verify cannot be committed; cancel works in raw + LZMA phases */
        char vdet[64];
        uint8_t *sick = &s_osim.mem[s_osim.ota.extents[0].flash_addr + 100U];
        *sick ^= 0x10U;
        assert(t3_ota_verify(&s_osim.ota, NULL, vdet, sizeof(vdet)) != 0);
        assert(s_osim.ota.state == T3_OTA_STAGING && s_osim.ota.dcrc0_valid == 0U);
        assert(strcmp(vdet, "comp_crc_mismatch") == 0);
        assert(t3_ota_commit(&s_osim.ota) == -200 && s_osim.paints == 0U && s_osim.reboots == 0U);
        *sick ^= 0x10U;
        assert(t3_ota_verify(&s_osim.ota, NULL, vdet, sizeof(vdet)) == 0);
        /* Cancelled during raw NOR check and during LZMA decompression, then verified again */
        s_ota_pauses = 0U;
        assert(t3_ota_verify(&s_osim.ota, NULL, NULL, 0U) == 0 && s_ota_pauses > 2U);
        const uint32_t cancel_at[2] = { 1U, s_ota_pauses };
        for (uint32_t i = 0U; i < 2U; i++) {
            s_ota_cancel_in = cancel_at[i];
            assert(t3_ota_verify(&s_osim.ota, NULL, vdet, sizeof(vdet)) != 0 && s_ota_cancel_in == 0U);
            assert(s_osim.ota.state == T3_OTA_STAGING && s_osim.ota.dcrc0_valid == 0U);
            assert(strcmp(vdet, "cancelled") == 0);
            s_osim.ota.cancel = 0U;
        }
        assert(t3_ota_verify(&s_osim.ota, NULL, NULL, 0U) == 0);
        /* A commit that cannot start leaves old firmware untouched */
        uint8_t head_byte = s_osim.mem[T3_OTA_SLOT_BASE];
        uint8_t head_copy[32];
        memcpy(head_copy, s_osim.mem + T3_OTA_SLOT_BASE, sizeof(head_copy));
        memset(s_osim.mem + T3_OTA_SLOT_BASE, 0, sizeof(head_copy));
        assert(t3_ota_commit(&s_osim.ota) != 0 && s_osim.paints == 0U);
        memcpy(s_osim.mem + T3_OTA_SLOT_BASE, head_copy, sizeof(head_copy));
        assert(s_osim.mem[T3_OTA_SLOT_BASE] == head_byte);
        g_pass++;

        /* 4c. Package changes after verify: pre-erase check aborts with 0 erases */
        const uint32_t slot_used = T3_OTA_RES_BACKUP_BASE - T3_OTA_SLOT_BASE; /* above: temporary space */
        uint8_t *slot_before = (uint8_t *)malloc(slot_used);
        assert(slot_before != NULL);
        memcpy(slot_before, s_osim.mem + T3_OTA_SLOT_BASE, slot_used);
        const uint32_t erases = s_osim.erase_calls;
        sick = &s_osim.mem[s_osim.ota.extents[s_osim.ota.extent_cnt - 1U].flash_addr];
        *sick ^= 0x01U;
        assert(ota_sim_storage_is_protected());
        assert(t3_ota_commit(&s_osim.ota) == -200 && s_osim.erase_calls == erases && s_osim.reboots == 0U);
        assert(memcmp(slot_before, s_osim.mem + T3_OTA_SLOT_BASE, slot_used) == 0);
        assert(strcmp(s_osim.ota.last_detail, "package_changed") == 0);
        assert(t3_ota_commit(&s_osim.ota) == -200 && s_osim.ota.state == T3_OTA_ERROR);
        free(slot_before);
        *sick ^= 0x01U;
        s_osim.ota.state = T3_OTA_STAGING; /* instead of another upload */
        assert(t3_ota_verify(&s_osim.ota, NULL, NULL, 0U) == 0);
        s_osim.paints = 0U;
        g_pass++;

        send_and_expect(&och, &ocap, "SYST:OTA:COMM\n", "");
        send_and_expect(&och, &ocap, "SYST:ERR?\n", "0,\"No error\"\n");
        assert(s_osim.paints == 1U && s_osim.reboots == 1U && s_osim.wdt_pets > 0U);

        /* 5. Verify 100% byte-for-byte equality against reference pack_t3_slot + patch_slot_header */
        uint32_t ref_slot_len = 0U;
        uint8_t *ref_slot = (uint8_t *)malloc(T3_OTA_SLOT_MAX_SIZE);
        assert(ref_slot != NULL);
        memset(ref_slot, 0xFF, T3_OTA_SLOT_MAX_SIZE);
        ota_test_build_slot(ref_slot, &ref_slot_len, new_app, new_app_len, oem_res, res_len, T3_OTA_VM_SIZE);
        assert(memcmp(s_osim.mem + T3_OTA_SLOT_BASE, ref_slot, T3_OTA_SLOT_MAX_SIZE) == 0);

        /* 6. The restart after the update frees the space of the installed package, once */
        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
        lfs_ssize_t used_before = lfs_fs_size(&s_osim.fs.lfs);
        struct lfs_info stage_info;
        assert(lfs_stat(&s_osim.fs.lfs, T3_OTA_STAGE_PATH, &stage_info) == 0);
        t3_ota_remove_leftover(&s_osim.fs);
        assert(lfs_stat(&s_osim.fs.lfs, T3_OTA_STAGE_PATH, &stage_info) == LFS_ERR_NOENT);
        lfs_ssize_t used_after = lfs_fs_size(&s_osim.fs.lfs);
        assert(used_before - used_after >= (lfs_ssize_t)(total_len / 4096U));
        t3_ota_remove_leftover(&s_osim.fs);
        assert(lfs_fs_size(&s_osim.fs.lfs) == used_after);
        g_pass++;

        free(ref_slot);
        free(t3o1);
        free(new_app);
        free(oem_res);

        /* 7. A new BEGin that does not fit must invalidate any previously verified package & unlock storage */
        s_osim.ota.state = T3_OTA_VERIFIED;
        assert(t3_ota_begin(&s_osim.ota, T3_FS_SIZE_BYTES - 16384U, 0U, 0U) == -257);
        assert(s_osim.ota.state == T3_OTA_IDLE && t3_ota_commit(&s_osim.ota) == -200 && s_osim.reboots == 1U);
        assert(t3_fs_format(&s_osim.fs) == 0); /* protection ended with the package */
        g_pass++;
        free(old_app);
        g_pass += 4;
    }

    /* ======================================================================
     * v0.6.0 Phase 6: BLE Central Peer-MAC Allowlist (Section 55)
     * ====================================================================== */
    {
        memset(&s_osim, 0, sizeof(s_osim));
        s_osim.mem = s_nor2m;
        memset(s_osim.mem, 0xFF, 0x200000U);
        static const t3_fs_ops_t k_acl_fs_ops = {
            .read = ota_sim_fs_read, .prog = ota_sim_fs_prog, .erase_4k = ota_sim_fs_erase,
            .lock = ota_sim_fs_lock, .unlock = ota_sim_fs_unlock,
        };
        t3_fs_init(&s_osim.fs, &k_acl_fs_ops, &s_osim);
        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
        {
            /* UI choices file: missing, written, rewritten, read back */
            const t3_ui_cfg_t c1 = { T3_THEME_LIGHT, T3_HOME_HERO, 1U };
            const t3_ui_cfg_t c2 = { T3_THEME_BLACK, T3_HOME_BIG, 0U };
            t3_ui_cfg_t c;
            assert(t3_ui_cfg_load(&s_osim.fs, &c) == -1);
            assert(t3_ui_cfg_save(&s_osim.fs, &c1) == 0);
            assert(t3_ui_cfg_save(&s_osim.fs, &c2) == 0);
            assert(t3_ui_cfg_load(&s_osim.fs, &c) == 0);
            assert(memcmp(&c, &c2, sizeof(c)) == 0);
            g_pass++;

            /* A save that breaks at any write or erase leaves the old or the new record, never none,
             * before and after a restart, and a retry works. 200 saves in a row so that some of them
             * also compact the directory. */
            static const t3_fs_ops_t k_cut_ops = {
                .read = ota_sim_fs_read, .prog = cut_fs_prog, .erase_4k = cut_fs_erase,
                .lock = ota_sim_fs_lock, .unlock = ota_sim_fs_unlock,
            };
            static uint8_t before[T3_FS_SIZE_BYTES];
            uint32_t failed = 0U, max_ops = 0U;
            for (uint32_t n = 0U; n < 200U; n++) {
                const t3_ui_cfg_t *was = (n & 1U) ? &c1 : &c2, *now = (n & 1U) ? &c2 : &c1;
                memcpy(before, s_osim.mem + T3_FS_BASE_ADDR, sizeof(before));
                for (int mode = 0; mode < 4; mode++) { /* power loss or one error, restart with or without a retry */
                    const int retry = mode >> 1;
                    s_cut_once = (uint8_t)(mode & 1);
                    for (uint32_t at = 1U;; at++) {
                        memcpy(s_osim.mem + T3_FS_BASE_ADDR, before, sizeof(before));
                        t3_fs_init(&s_osim.fs, &k_cut_ops, &s_osim);
                        s_cut_at = 0U;
                        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
                        s_cut_ops = 0U;
                        s_cut_at  = at;
                        int rc = t3_ui_cfg_save(&s_osim.fs, now);
                        uint32_t ops = s_cut_ops;
                        s_cut_at = 0U;
                        if (ops > max_ops) max_ops = ops;
                        if (ops < at) {
                            assert(rc == 0); /* nothing broke: all cut points done */
                            break;
                        }
                        if (rc != 0) failed++;
                        assert(t3_ui_cfg_load(&s_osim.fs, &c) == 0);
                        assert(memcmp(&c, now, sizeof(c)) == 0 || (rc != 0 && memcmp(&c, was, sizeof(c)) == 0));
                        if (retry) {
                            assert(t3_ui_cfg_save(&s_osim.fs, now) == 0);
                            assert(t3_ui_cfg_load(&s_osim.fs, &c) == 0 && memcmp(&c, now, sizeof(c)) == 0);
                        }
                        t3_fs_init(&s_osim.fs, &k_cut_ops, &s_osim);
                        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
                        assert(t3_ui_cfg_load(&s_osim.fs, &c) == 0);
                        assert(memcmp(&c, now, sizeof(c)) == 0 ||
                               (rc != 0 && !retry && memcmp(&c, was, sizeof(c)) == 0));
                        assert(t3_ui_cfg_save(&s_osim.fs, now) == 0);
                        assert(t3_ui_cfg_load(&s_osim.fs, &c) == 0 && memcmp(&c, now, sizeof(c)) == 0);
                    }
                }
            }
            assert(failed > 4U * 200U && max_ops >= 2U); /* >= 2: directory compacted */
            t3_fs_init(&s_osim.fs, &k_acl_fs_ops, &s_osim);
            assert(t3_fs_boot_mount(&s_osim.fs) == 0);
            g_pass++;
        }
        t3_ble_acl_init(&s_test_acl, &s_osim.fs, NULL, NULL);
        assert(t3_ble_acl_load(&s_test_acl) == 0);

        t3_meas_ops_t acl_ops = s_mock_ops;
        s_osim.diag_unlocked = 0U;
        acl_ops.diag_set_unlocked = ota_scpi_diag_set;
        acl_ops.diag_get_unlocked = ota_scpi_diag_get;
        acl_ops.diag_log_locked = acl_scpi_diag_log_locked;
        acl_ops.ble_peer_q = test_acl_peer_q;
        acl_ops.ble_acl_q = test_acl_q;
        acl_ops.ble_acl_add = test_acl_add;
        acl_ops.ble_acl_set_state = test_acl_set;
        acl_ops.ble_acl_clear = test_acl_clr;

        t3_scpi_config_t acfg = {
            .serial = "000001", .fw_version = T3_FW_VERSION,
            .num_chans = 1, .meas_ops = &acl_ops, .meas_ctx = &s_osim,
        };
        assert(t3_scpi_global_init(&acfg) == 0);
        t3_scpi_chan_t ach;
        tx_capture_t acap;
        cap_clear(&acap);
        t3_scpi_chan_init(&ach, 0, cap_write, &acap);

        /* 1. Default-open state & disconnected PEER? */
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:PEER?\n", "\"NONE\",-1\n");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL?\n",
                        "STATE=0,COUNT=0,DENIED=0,PEER=\"NONE\",LIST=\"\"\n");

        /* 2. Mutations locked when SYST:DIAG OFF */
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"11:22:33:44:55:66\"\n", "");
        send_and_expect(&ach, &acap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

        /* 3. Connect peer AA:BB:CC:DD:EE:FF (HCI LE = FF,EE,DD,CC,BB,AA), type=1 */
        const uint8_t peer1_le[6] = { 0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA };
        assert(t3_ble_acl_on_connect(&s_test_acl, 1U, peer1_le) == 0);
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:PEER?\n", "\"AA:BB:CC:DD:EE:FF\",1\n");

        /* 4. Unlock DIAG, test self-lockout refusal (STAT ON with COUNT=0 or peer not in list) */
        send_and_expect(&ach, &acap, "SYST:DIAG ON\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:STAT ON\n", "");
        send_and_expect(&ach, &acap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"11:22:33:44:55:66\"\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:STAT ON\n", "");
        send_and_expect(&ach, &acap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

        /* 5. Add "PEER" + idempotent duplicate + up to 4 MACs + reject 5th (-222) */
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"PEER\"\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"aa:bb:cc:dd:ee:ff\"\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:STAT ON\n", "");
        send_and_expect(&ach, &acap, "SYST:ERR?\n", "0,\"No error\"\n");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"22:33:44:55:66:77\"\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"33:44:55:66:77:88\"\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:ADD \"44:55:66:77:88:99\"\n", "");
        send_and_expect(&ach, &acap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");

        /* 6. Unauthorized peer rejected (DENIED=1), authorized peer allowed */
        t3_ble_acl_on_disconnect(&s_test_acl);
        const uint8_t bad_le[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 };
        assert(t3_ble_acl_on_connect(&s_test_acl, 0U, bad_le) == -1);
        t3_ble_acl_on_disconnect(&s_test_acl);
        assert(t3_ble_acl_on_connect(&s_test_acl, 1U, peer1_le) == 0);
        cap_clear(&acap);
        t3_scpi_chan_feed(&ach, (const uint8_t *)"SYST:COMM:BLE:ACL?\n", 19);
        assert(strstr(acap.buf, "STATE=1,COUNT=4,DENIED=1,PEER=\"AA:BB:CC:DD:EE:FF\"") != NULL);

        /* 7. Power-cycle persistence across LittleFS remount */
        t3_fs_init(&s_osim.fs, &k_acl_fs_ops, &s_osim);
        assert(t3_fs_boot_mount(&s_osim.fs) == 0);
        t3_ble_acl_init(&s_test_acl, &s_osim.fs, NULL, NULL);
        assert(t3_ble_acl_load(&s_test_acl) == 0);
        assert(t3_ble_acl_is_enabled(&s_test_acl) == 1U);
        assert(t3_ble_acl_on_connect(&s_test_acl, 0U, bad_le) == -1);
        assert(t3_ble_acl_on_connect(&s_test_acl, 1U, peer1_le) == 0);

        /* 8. Clear ACL */
        send_and_expect(&ach, &acap, "SYST:DIAG ON\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL:CLE\n", "");
        send_and_expect(&ach, &acap, "SYST:COMM:BLE:ACL?\n",
                        "STATE=0,COUNT=0,DENIED=0,PEER=\"AA:BB:CC:DD:EE:FF\",LIST=\"\"\n");
        g_pass += 4;
    }

    /* 46. Current-flow arrow direction (dead-band aligned, 4-way rotation) & PAGE_ATT 3D IN edge */
    {
        int8_t fwd = 99;
        /* Invalid INA or dead-band zero -> idle (-1), fwd=0 across all rotations */
        const uint16_t rots[4] = { 0U, 90U, 180U, 270U };
        for (int i = 0; i < 4; i++) {
            assert(t3_meas_curr_arrow_deg(0U, 500000, rots[i], &fwd) == -1 && fwd == 0);
            assert(t3_meas_curr_arrow_deg(1U, 0, rots[i], &fwd) == -1 && fwd == 0);
        }

        /* +A (Bottom/female IN -> Top/male OUT): UP(0)@0, LEFT(270)@90, DOWN(180)@180, RIGHT(90)@270 */
        const int exp_fwd_dir[4] = { 0, 270, 180, 90 };
        const int exp_rev_dir[4] = { 180, 90, 0, 270 };
        for (int i = 0; i < 4; i++) {
            assert(t3_meas_curr_arrow_deg(1U, 1, rots[i], &fwd) == exp_fwd_dir[i] && fwd == 1);
            assert(t3_meas_curr_arrow_deg(1U, 1250000, rots[i], &fwd) == exp_fwd_dir[i] && fwd == 1);
            assert(t3_meas_curr_arrow_deg(1U, -1, rots[i], &fwd) == exp_rev_dir[i] && fwd == -1);
            assert(t3_meas_curr_arrow_deg(1U, -500000, rots[i], &fwd) == exp_rev_dir[i] && fwd == -1);
        }

        /* PAGE_ATT 3D box IN edge (Bottom/female) across 0/90/180/270 deg */
        const uint8_t exp_ea[4] = { 2U, 1U, 0U, 3U };
        const uint8_t exp_eb[4] = { 3U, 2U, 1U, 0U };
        for (int i = 0; i < 4; i++) {
            t3_att_state_t st;
            t3_att_box3d_t box;
            t3_att_init(&st);
            t3_att_update(&st, 0, 0, 1000, rots[i], 40U, 1U);
            t3_att_project_box3d(&st, 120, 90, &box);
            assert(box.in_edge_a == exp_ea[i] && box.in_edge_b == exp_eb[i]);
            assert(box.in_lbl_x >= 0 && box.in_lbl_x <= 240);
            assert(box.in_lbl_y >= 25 && box.in_lbl_y <= 171);
        }
        g_pass += 2;
    }

    /* 47. v0.6.1 SYST:INF:BUILD?, SYST:REB gating, DIAG:OTA:LAST?, DIAG:CRAS?, DIAG:CRAS:CLE */
    {
        memset(&s_osim, 0, sizeof(s_osim));
        t3_meas_ops_t d_ops = s_mock_ops;
        d_ops.diag_set_unlocked = ota_scpi_diag_set;
        d_ops.diag_get_unlocked = ota_scpi_diag_get;
        d_ops.diag_log_locked = ota_scpi_diag_log_locked;
        d_ops.syst_reboot = ota_scpi_syst_reboot;
        d_ops.diag_ota_last = ota_scpi_diag_ota_last;
        d_ops.diag_crash_status = ota_scpi_diag_crash_status;
        d_ops.diag_crash_clear = ota_scpi_diag_crash_clear;
        s_osim.reboots = 3U;

        t3_scpi_config_t dcfg = {
            .serial = "000001", .fw_version = T3_FW_VERSION,
            .num_chans = 1, .meas_ops = &d_ops, .meas_ctx = &s_osim,
        };
        assert(t3_scpi_global_init(&dcfg) == 0);
        t3_scpi_chan_t dch;
        tx_capture_t dcap;
        cap_clear(&dcap);
        t3_scpi_chan_init(&dch, 0, cap_write, &dcap);

        send_and_expect(&dch, &dcap, "SYST:INF:BUILD?\n", "0.6.3-scpi+dev\n");
        send_and_expect(&dch, &dcap, "DIAG:OTA:LAST?\n", "MAGIC=0x4F54,STAGE=5,RC=0,DETAIL=0x01856015,BOOTS=3\n");
        send_and_expect(&dch, &dcap, "DIAG:CRAS?\n", "VALID=1,BOOTS=2,STAGE=0x00000000,FLAGS=0x0000,EXCPT_LEN=9,LOG_LEN=12,\"WDT reset\"\n");

        /* Locked: SYST:REB and DIAG:CRAS:CLE rejected */
        send_and_expect(&dch, &dcap, "SYST:REB\n", "");
        assert(s_osim.last_locked_cid == 28 && s_osim.syst_reboots == 0U);
        send_and_expect(&dch, &dcap, "SYST:ERR?\n", "-200,\"Execution error\"\n");

        send_and_expect(&dch, &dcap, "DIAG:CRAS:CLE\n", "");
        assert(s_osim.last_locked_cid == 29 && s_osim.crash_clears == 0U);
        send_and_expect(&dch, &dcap, "SYST:ERR?\n", "-221,\"Settings conflict\"\n");

        /* Armed (without DIAG ON): SYST:REB allowed */
        s_osim.ota_armed = 1U;
        send_and_expect(&dch, &dcap, "SYST:REB\n", "");
        send_and_expect(&dch, &dcap, "SYST:ERR?\n", "0,\"No error\"\n");
        assert(s_osim.syst_reboots == 1U);
        s_osim.ota_armed = 0U;

        /* DIAG ON: DIAG:CRAS:CLE allowed */
        send_and_expect(&dch, &dcap, "SYST:DIAG ON\n", "");
        send_and_expect(&dch, &dcap, "DIAG:CRAS:CLE\n", "");
        send_and_expect(&dch, &dcap, "SYST:ERR?\n", "0,\"No error\"\n");
        assert(s_osim.crash_clears == 1U);
        send_and_expect(&dch, &dcap, "DIAG:CRAS?\n", "VALID=0,BOOTS=1,STAGE=0x00000000,FLAGS=0x0000,EXCPT_LEN=0,LOG_LEN=0,\"none\"\n");
        g_pass += 4;
    }

    /* 48. Local ZERO CURRENT? dialog: opens and cancels on a press, confirms only by a 1 s hold */
    {
        const t3_zdlg_in_t OK = T3_ZDLG_IN_CONFIRM, NO = T3_ZDLG_IN_CANCEL, ELSE = T3_ZDLG_IN_OTHER;
        const t3_zdlg_hold_t TCH = T3_ZDLG_HOLD_TOUCH, KEY = T3_ZDLG_HOLD_KEY;
        const uint32_t bases[] = { 1000U, 0xFFFFFFFFU - 200U, 0xFFFFFFFFU - 800U, 0xFFFFFFFFU - 9000U,
                                   0x7FFFFFFFU - 200U };
        for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
            const uint32_t t = bases[i];
            const uint32_t s = t + 50U; /* first drawn */
            t3_zdlg_t d;
            memset(&d, 0, sizeof(d));
#define ZD_OPEN() do { t3_zdlg_cancel(&d); assert(t3_zdlg_open(&d, 0U, t) == 1); t3_zdlg_shown(&d, s); } while (0)

            /* 48a. Nothing happens while closed; a blocked dialog does not open */
            assert(t3_zdlg_hold_start(&d, TCH, 0U, t) == 0 && t3_zdlg_hold_step(&d, 1U, 0U, t + 9000U) == 0);
            assert(t3_zdlg_open(&d, 1U, t) == 0 && d.active == 0U);

            /* 48b. No hold before the dialog is drawn */
            assert(t3_zdlg_open(&d, 0U, t) == 1 && t3_zdlg_open(&d, 0U, t + 1U) == 0);
            assert(t3_zdlg_hold_start(&d, TCH, 0U, t + 10U) == 0);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, t + 5000U) == 0 && d.active == 1U);

            /* 48c. Fires once, exactly at 1000 ms, for touch and key */
            for (int k = 0; k < 2; k++) {
                ZD_OPEN();
                assert(t3_zdlg_hold_start(&d, k ? KEY : TCH, 0U, s + 300U) == 1);
                assert(t3_zdlg_hold_start(&d, k ? TCH : KEY, 0U, s + 600U) == 0); /* one hold at a time */
                assert(t3_zdlg_progress(&d, 94U, s + 300U) == 0U);
                assert(t3_zdlg_progress(&d, 94U, s + 800U) == 47U);
                assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 1299U) == 0 && d.active == 1U);
                assert(t3_zdlg_progress(&d, 94U, s + 1300U) == 94U);
                assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 1300U) == 1 && d.active == 0U);
                assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 1340U) == 0);
                assert(t3_zdlg_progress(&d, 94U, s + 1340U) == 0U);
            }

            /* 48d. Early release resets and keeps the dialog; holds do not add up. A release seen
             * only after 1 s (slow loop) does not zero either. */
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 0U, s + 100U) == 1);
            assert(t3_zdlg_hold_step(&d, 0U, 0U, s + 1099U) == 0 && d.active == 1U && d.hold == 0U);
            assert(t3_zdlg_progress(&d, 94U, s + 1099U) == 0U);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 1100U) == 0 && d.active == 1U);
            assert(t3_zdlg_hold_start(&d, TCH, 0U, s + 1200U) == 1);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 2199U) == 0);
            assert(t3_zdlg_hold_step(&d, 0U, 0U, s + 2300U) == 0 && d.active == 1U);

            /* 48e. The key press that opened the dialog never confirms, also when its contact
             * bounces; after 100 ms up it counts as a new press */
            ZD_OPEN();
            for (uint32_t k = 0U; k <= 3000U; k += 30U) t3_zdlg_key_down(&d, s + k);
            assert(t3_zdlg_hold_start(&d, KEY, 0U, s + 3060U) == 0);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 6000U) == 0 && d.active == 1U);
            t3_zdlg_key_down(&d, s + 6000U);
            assert(t3_zdlg_hold_start(&d, KEY, 0U, s + 6099U) == 0);
            assert(t3_zdlg_hold_start(&d, KEY, 0U, s + 6100U) == 1);

            /* 48f. Taps never confirm; CANCEL works at once, a tap elsewhere after the guard */
            ZD_OPEN();
            t3_zdlg_input(&d, OK, 0U, s + 1000U, s + 1000U);
            assert(d.active == 1U && d.hold == 0U);
            t3_zdlg_input(&d, NO, 0U, t - 500U, s + 1000U); /* finger down before the dialog */
            t3_zdlg_input(&d, ELSE, 0U, s + 399U, s + 1000U);
            assert(d.active == 1U);
            t3_zdlg_input(&d, ELSE, 0U, s + 400U, s + 1000U);
            assert(d.active == 0U);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, KEY, 0U, s + 500U) == 1);
            t3_zdlg_input(&d, NO, 0U, s + 600U, s + 600U);
            assert(d.active == 0U && t3_zdlg_hold_step(&d, 1U, 0U, s + 1500U) == 0);

            /* 48g. Popup, lockout, OTA commit, page change or L+R cancel, also mid-hold and at 1 s */
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 0U, s + 100U) == 1);
            assert(t3_zdlg_tick(&d, 1U, s + 600U) == 1 && d.active == 0U && d.hold == 0U);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 0U, s + 100U) == 1);
            assert(t3_zdlg_hold_step(&d, 1U, 1U, s + 1100U) == 0 && d.active == 0U);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, KEY, 0U, s + 100U) == 1);
            assert(t3_zdlg_cancel(&d) == 1 && t3_zdlg_cancel(&d) == 0);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, s + 1100U) == 0);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 1U, s + 100U) == 0 && d.active == 0U);

            /* 48h. 10 s auto-cancel from the last interaction; it does not cut off a hold */
            ZD_OPEN();
            assert(t3_zdlg_tick(&d, 0U, t + T3_ZDLG_TIMEOUT_MS - 1U) == 0);
            assert(t3_zdlg_tick(&d, 0U, t + T3_ZDLG_TIMEOUT_MS) == 1 && d.active == 0U);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 0U, t + 9900U) == 1);
            assert(t3_zdlg_tick(&d, 0U, t + 10899U) == 0);
            assert(t3_zdlg_hold_step(&d, 1U, 0U, t + 10900U) == 1);
            ZD_OPEN();
            assert(t3_zdlg_hold_start(&d, TCH, 0U, t + 9900U) == 1);
            assert(t3_zdlg_hold_step(&d, 0U, 0U, t + 11000U) == 0);
            assert(t3_zdlg_tick(&d, 0U, t + 20999U) == 0 && t3_zdlg_tick(&d, 0U, t + 21000U) == 1);
#undef ZD_OPEN
        }

        /* 48i. Buttons lie inside the dialog and off the controls that open it */
        int n_ok = 0, n_no = 0;
        for (int16_t y = 0; y < 240; y++) {
            for (int16_t x = 0; x < 240; x++) {
                t3_zdlg_in_t h = t3_zdlg_hit(x, y);
                if (h == ELSE) continue;
                if (h == OK) n_ok++; else n_no++;
                assert(x >= T3_ZDLG_X && x < T3_ZDLG_X + T3_ZDLG_W);
                assert(y >= T3_ZDLG_Y && y < T3_ZDLG_Y + T3_ZDLG_H);
                assert(!(y >= 214));                       /* HOME footer */
                assert(!(x < 120 && y >= 86 && y < 118));  /* SETTINGS ZERO I card */
            }
        }
        assert(n_ok == T3_ZDLG_BTN_W * T3_ZDLG_BTN_H && n_no == n_ok);
        assert(t3_zdlg_hit(60, 150) == NO && t3_zdlg_hit(180, 150) == OK);
        g_pass += 9;
    }

    /* 49. Phase G4: TRACe:STATus? / TRACe:DATA?, 500 Hz spike retention, REVERSE negation, HOLD */
    {
        static uint8_t  t1_buf[5000U * 4U];
        static uint8_t  e30_buf[240U * 12U];
        static uint8_t  e60_buf[240U * 12U];
        static uint8_t  e240_buf[240U * 12U];
        static uint16_t vc_min[3U * 240U];
        static uint16_t vc_max[3U * 240U];
        static uint8_t  vc_val[240U];

        /* Local derive callback matching t3_sampler.c */
        struct g4_trace_ctx {
            graph_cascade_t cas;
        };
        static struct g4_trace_ctx g4;

        /* Derive P_mW = round(V_mV * |I_mA| / 1000) */
        graph_cascade_cfg_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.u8RawCh          = 2U;
        cfg.u8DerCh          = 0U;
        cfg.u16ActiveRate_hz = 500U;
        cfg.u32T1Cap         = 5000U;
        cfg.pvT1Buf          = t1_buf;
        cfg.asCh[0]          = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U, false, 0 };
        cfg.asCh[1]          = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, false, 0 };
        cfg.u8NumTiers       = 3U;
        cfg.asTiers[0]       = (graph_tier_cfg_t){ 125U,  240U, graphENV_MINMAX, e30_buf };
        cfg.asTiers[1]       = (graph_tier_cfg_t){ 250U,  240U, graphENV_MINMAX, e60_buf };
        cfg.asTiers[2]       = (graph_tier_cfg_t){ 1000U, 240U, graphENV_MINMAX, e240_buf };
        vGraphCascadeInit(&g4.cas, &cfg);

        /* Push 6,000 samples @ 500 Hz (12 s total): 1-sample spike (+12500 mV, +4200 mA)
         * at sample 200 (11.6 s old -> in envelope only) AND at sample 5800 (0.4 s old -> in Raw T1) */
        for (uint32_t k = 0U; k < 6000U; k++) {
            int32_t s[2] = { 5000, 1000 };
            if (k == 200U || k == 5800U) {
                s[0] = 12500;
                s[1] = 4200;
            }
            vGraphCascadePush(&g4.cas, s);
        }
        assert(g4.cas.u32T1Count == 5000U);

        /* Query across all 6 Phase G4 windows: 1s, 6s, 12s, 30s, 60s, 240s */
        const uint32_t wins_ms[6] = { 1000U, 6000U, 12000U, 30000U, 60000U, 240000U };
        const uint8_t ch_vi[2] = { 0U, 1U };
        graph_val_cache_t cache;
        memset(&cache, 0, sizeof(cache));
        cache.u16Cols      = 240U;
        cache.pu16Min      = vc_min;
        cache.pu16Max      = vc_max;
        cache.pu8ValidMask = vc_val;
        for (int wi = 0; wi < 6; wi++) {
            vGraphCascadeQueryWindow(&g4.cas, wins_ms[wi], ch_vi, 2U, &cache);
            assert((cache.u8WinValidMask & 0x03U) == 0x03U);
            assert(cache.ai32WinMax[0] == 12500);
            assert(cache.ai32WinMax[1] == 4200);
        }

        /* Verify 12 s hybrid stitch captures BOTH spikes (one in envelope left, one in T1 right) */
        vGraphCascadeQueryWindow(&g4.cas, 12000U, ch_vi, 2U, &cache);
        int saw_left = 0, saw_right = 0;
        for (uint16_t col = 0U; col < 240U; col++) {
            int32_t mn = 0, mx = 0;
            if (bGraphValCacheGetCol(&cache, col, 0U, &mn, &mx) && mx == 12500) {
                if (col < 30U) saw_left = 1;
                if (col > 210U) saw_right = 1;
            }
        }
        assert(saw_left && saw_right);

        /* Zero-copy HOLD freezes cache against further queries */
        vGraphValCacheSetHold(&cache, true);
        int32_t held_max_v = cache.ai32WinMax[0];
        int32_t hi_s[2] = { 28000, 5000 };
        vGraphCascadePush(&g4.cas, hi_s);
        vGraphCascadeQueryWindow(&g4.cas, 1000U, ch_vi, 2U, &cache);
        assert(cache.ai32WinMax[0] == held_max_v);
        vGraphValCacheSetHold(&cache, false);

        /* REVERSE sign-flip: negate channel 1 (I) across Raw T1 + open acc + all envelope tiers */
        vGraphCascadeNegateCh(&g4.cas, 1U);
        vGraphCascadeQueryWindow(&g4.cas, 30000U, ch_vi, 2U, &cache);
        assert(cache.ai32WinMin[1] == -5000);
        assert(cache.ai32WinMax[1] == -1000);

        /* Verify SCPI TRACe:STATus? and TRACe:DATA? end-to-end */
        t3_meas_ops_t t_ops = s_mock_ops;
        t_ops.trace_get_status = g4_mock_trace_stat;
        t_ops.trace_read_raw   = g4_mock_trace_read;
        t3_scpi_config_t tcfg = {
            .serial = "000001", .fw_version = T3_FW_VERSION,
            .num_chans = 1, .meas_ops = &t_ops, .meas_ctx = &g4.cas,
        };
        assert(t3_scpi_global_init(&tcfg) == 0);
        t3_scpi_chan_t tch;
        tx_capture_t tcap;
        cap_clear(&tcap);
        t3_scpi_chan_init(&tch, 0, cap_write, &tcap);

        send_and_expect(&tch, &tcap, "TRAC:STAT?\n", "5000,5000,500,10000\n");
        /* Last sample (idx=4999) is our pushed hi_s {28000, -5000} after REVERSE negation */
        send_and_expect(&tch, &tcap, "TRAC:DATA? 4999,1\n", "1,5000;28000,-5000\n");
        /* Default args -> 12 samples starting at 0, reply < 240 B */
        cap_clear(&tcap);
        t3_scpi_chan_feed(&tch, (const uint8_t *)"TRAC:DATA?\n", 11);
        assert(strncmp(tcap.buf, "12,5000;5000,-1000;", 19) == 0);
        assert(tcap.len < 240U);
        /* Explicit count 10 -> valid and < 240 B */
        cap_clear(&tcap);
        t3_scpi_chan_feed(&tch, (const uint8_t *)"TRAC:DATA? 0,10\n", 16);
        assert(strncmp(tcap.buf, "10,5000;", 8) == 0);
        assert(tcap.len < 240U);
        /* EOF: start >= total -> 0,5000 */
        send_and_expect(&tch, &tcap, "TRAC:DATA? 5000,4\n", "0,5000\n");
        /* Out-of-range count (>12 or <1) and negative start -> -222 */
        send_and_expect(&tch, &tcap, "TRAC:DATA? 0,13\n", "\n");
        send_and_expect(&tch, &tcap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&tch, &tcap, "TRAC:DATA? 0,0\n", "\n");
        send_and_expect(&tch, &tcap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&tch, &tcap, "TRAC:DATA? -1,1\n", "\n");
        send_and_expect(&tch, &tcap, "SYST:ERR?\n", "-222,\"Data out of range\"\n");
        send_and_expect(&tch, &tcap, "SYST:ERR?\n", "0,\"No error\"\n");
        g_pass += 8;
    }

    printf("[test_scpi] PASS: %d assertions passed.\n", g_pass);
    return 0;
}
