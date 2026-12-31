/*
 * ATORCH T3 Open Firmware — 100 Hz (10 ms) Dedicated Sensor Sampler
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Exclusive owner of I2C1 (INA226, SC7A20, ENS220/BMP280) and GPADC channels.
 * Publishes an OS_MUTEX-protected t3_meas_snapshot_t, dual-tier history rings
 * (75-pt 5 Hz fast + 300-pt 1 Hz slow) with min/avg/max stats, and debounced
 * SC7A20 screen orientation for t3_scpi and t3_ui.
 */
#include "system/includes.h"
#include "system/malloc.h"
#include "system/spinlock.h"
#include "usb/otg.h"
#include "t3_sampler.h"
#include "t3_fs.h"
#include "t3_help.h"
#include "t3_ota.h"
#include "t3_ble_acl.h"
#include "t3_ui_style.h"
#include "t3_dbg.h"
#include "t3_time.h"
#include "t3_audio.h"
#include "t3_mem_diag.h"
#include "t3_board.h"
#include "t3_bsp.h"
#include "t3_ble_scpi.h"
#include "t3_ui.h"
#include "t3_scpi.h"
extern char report_bss_size[];
extern char report_data_size[];
extern char report_data_code_size[];
extern unsigned long jiffies_usec(void);
extern int jiffies_usec2offset(unsigned long begin, unsigned long end);

#ifndef T3_HAVE_XPORT_HEAP
#define T3_HAVE_XPORT_HEAP 1
#endif
#if T3_HAVE_XPORT_HEAP
/* Defined in SDK cpu/br35/liba/system.a (no SDK header); FreeRTOS signature verified by link + SAME check. */
extern size_t xPortGetFreeHeapSize(void);
extern size_t xPortGetMinimumEverFreeHeapSize(void);
#endif

extern unsigned long jiffies_msec(void);
static inline uint32_t t3_now_ms(void) { return (uint32_t)jiffies_msec(); }
extern int t3_bsp_ina226_set_config(u16 cfg_reg);

/* BR35 uCOS-II task_info bridge (verified in sdk.lst: task_info_add c06aab0,
 * task_info_update_runtime 11424c, task_info_reset c06a9bc, simple_task_info_list_get). */
extern void        *task_info_list_head_get(void);
extern void         task_info_enter_critical(void);
extern void         task_info_exit_critical(void);
extern void        *task_get_current_handle(void);
extern const char  *pcTaskName(void *tcb);
extern uint32_t     uxTaskStack(void *tcb);
extern uint32_t     uxTaskStackDepth(void *tcb);

typedef struct t3_os_ti_node {
    struct t3_os_ti_node *next;    /* +0x00 */
    struct t3_os_ti_node *prev;    /* +0x04 */
    void                 *tcb;     /* +0x08 */
    uint32_t              runtime; /* +0x0c */
    uint32_t              t_out;   /* +0x10 */
    uint32_t              max_wd;  /* +0x14: never reset by task_info_reset() */
    uint32_t              t_in;    /* +0x18 */
    uint32_t              t_last;  /* +0x1c */
} t3_os_ti_node_t;

static const char *const k_t3_task_names[T3_TASK_COUNT] = {
    "t3_sampler", "t3_audio", "t3_scpi", "t3_ui"
};

static const uint16_t k_t3_task_wds[T3_TASK_COUNT] = {
    T3_STACK_SAMPLER_WDS, T3_STACK_AUDIO_WDS, T3_STACK_SCPI_WDS, T3_STACK_UI_WDS
};

static int br35_stack_bind_self(t3_task_id_t id, uint16_t size_words,
                                uintptr_t *out_stk_top)
{
    (void)id;
    void *cur = task_get_current_handle();
    if (!cur) return -1;
    uint32_t depth = uxTaskStackDepth(cur);
    uint32_t lo    = uxTaskStack(cur);
    if (depth != (uint32_t)size_words || lo == 0U) return -1;
    if (out_stk_top) *out_stk_top = (uintptr_t)lo + (uintptr_t)depth * 4U;
    return 0;
}

static void br35_stack_sync_all(void)
{
    t3_os_ti_node_t *head = (t3_os_ti_node_t *)task_info_list_head_get();
    if (!head) return;
    uint32_t snap_used[T3_TASK_COUNT] = { 0U, 0U, 0U, 0U };
    uint8_t  snap_seen[T3_TASK_COUNT] = { 0U, 0U, 0U, 0U };

    task_info_enter_critical();
    for (t3_os_ti_node_t *p = head->next; p && p != head; p = p->next) {
        if (!p->tcb) continue;
        const char *nm = pcTaskName(p->tcb);
        if (!nm) continue;
        for (int i = 0; i < (int)T3_TASK_COUNT; i++) {
            if (strcmp(nm, k_t3_task_names[i]) == 0) {
                uint32_t depth = uxTaskStackDepth(p->tcb);
                uint32_t mw    = p->max_wd;
                if (depth == (uint32_t)k_t3_task_wds[i]) {
                    /* Fallback for tasks that blocked before task_info_add() ran (e.g. idle t3_audio):
                     * read current saved SP from TCB+0 (verified task_info_update_runtime 114282). */
                    uint32_t cur_sp = *(const volatile uint32_t *)p->tcb;
                    uint32_t lo     = uxTaskStack(p->tcb);
                    if (lo != 0U && cur_sp >= lo) {
                        uint32_t free_wd = (cur_sp - lo) >> 2;
                        if (free_wd <= depth) {
                            uint32_t cur_wd = depth - free_wd;
                            if (cur_wd > mw) mw = cur_wd;
                        }
                    }
                    if (mw <= depth) {
                        snap_used[i] = mw * 4U;
                        snap_seen[i] = 1U;
                    }
                }
                break;
            }
        }
    }
    task_info_exit_critical();

    for (int i = 0; i < (int)T3_TASK_COUNT; i++) {
        if (snap_seen[i]) {
            t3_stack_record_hwm((t3_task_id_t)i, snap_used[i], 0U, 0U);
        }
    }
}

static const t3_stack_os_ops_t s_br35_stack_ops = {
    .bind_self = br35_stack_bind_self,
    .sync_all  = br35_stack_sync_all,
};

/* INA226 CONFIG (reg 0x00) helper:
 *   bits 11:9 = AVG (000=1, 001=4, 010=16, 011=64, 100=128)
 *   bits 8:6  = VBUSCT (100 = 1.1 ms)
 *   bits 5:3  = VSHCT  (100 = 1.1 ms)
 *   bits 2:0  = MODE   (111 = Shunt + Bus continuous)
 * Default AVG=4 -> 0x4327 (4 * 2.2 ms = 8.8 ms/sample -> fresh every 10 ms)
 */
static OS_MUTEX           s_snap_mutex;
static OS_MUTEX           s_cfg_mutex; /* P6-01: serializes all UI & SCPI sensor config writes */
static OS_SEM             s_sampler_sem; /* P3 / C3: usr_timer ISR wake semaphore (> 100 Hz) */
static u16                s_usr_tmr_id = 0U;
static t3_meas_snapshot_t s_snap;
static spinlock_t         s_time_lock;
static t3_time_state_t    s_time;
static spinlock_t         s_mem_lock;
static uint32_t           s_heap_boot_floor = 0U; /* boot-lifetime floor; never reset by *RST */
static uint32_t           s_heap_probes     = 0U;
static uint32_t           s_heap_port_free  = 0U;
static uint32_t           s_heap_port_min   = 0U;
static spinlock_t         s_evlog_lock;
static t3_evlog_t         s_evlog;
static volatile uint8_t   s_evlog_ready = 0;
static t3_vib_state_t     s_vib;
static t3_vib_xyz_t       s_vib_last_mean;
static uint8_t            s_vib_has_mean = 0;
static t3_att_state_t     s_att;
static t3_popup_state_t   s_popup; /* 112 B static RAM, 0 B heap */
static uint32_t           s_popup_seq = 0U;
static uint16_t           s_popup_pending_vib_ms = 0U;
static t3_adv_state_t     s_adv;   /* 108 B static RAM, 0 B heap (C2-isolated advisory) */
static uint32_t           s_adv_seq = 0U;
static t3_hid_adv_t       s_hid_adv; /* P4 D9: 12 B USB [HID] boot + attach advisory state */
static volatile uint8_t   s_rem_locked = 0U; /* P4 D12: explicit remote lock (volatile, clears on *RST/BLE disc/3s hold) */
static t3_lock_ui_t       s_lock_ui;         /* P4 D12: 8 B blocked-tap cooldown state */
static volatile uint8_t   s_diag_unlocked = 0U; /* P2b / D10: boots locked, cleared on *RST */
/* G2: dirty flags for persistent DIAG side effects restored on lock and *RST */
static volatile uint8_t   s_diag_bl_dirty       = 0U;
static volatile uint8_t   s_diag_preg_dirty     = 0U;
static volatile uint8_t   s_diag_i2c_mode_dirty = 0U;
static volatile uint8_t   s_diag_rot_active     = 0U;
static int16_t            s_diag_rot_saved_deg  = -1;
/* Unified cross-task hardware config handoff slots (zero-initialized in .bss). */
typedef enum {
    HO_VIB_STATE = 0,
    HO_VIB_RANGE,
    HO_MIC_STATE,
    HO_MIC_GAIN,
    HO_MIC_SRATE,
    HO_MIC_DCC,
    HO_COUNT
} sampler_ho_id_t;

typedef t3_handoff_slot_t sampler_handoff_t;

#define T3_HANDOFF_BUSY_MAX_TICKS 50U /* 500 ms hard bound on busy drain */

static sampler_handoff_t  s_handoff[HO_COUNT];
static t3_mic_state_t     s_mic;

static void sampler_log_late_completion(int complete_act,
                                        uint8_t ev_src, const char *err_tag,
                                        const char *ok_tag, int32_t val, uint8_t src)
{
    if (complete_act > 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, ok_tag,
                             val, (int32_t)(src | T3_CFG_SRC_LATE_BIT));
    } else if (complete_act < 0) {
        t3_sampler_log_event(T3_EVSEV_ERR, ev_src, err_tag, val, -5);
    }
}
static volatile uint16_t  s_req_vib_hold_ms = 0;

static void evlog_lock_cb(void *ctx)   { (void)ctx; spin_lock(&s_evlog_lock); }
static void evlog_unlock_cb(void *ctx) { (void)ctx; spin_unlock(&s_evlog_lock); }

static inline void sampler_read_port_heap(uint32_t *out_free, uint32_t *out_min)
{
#if T3_HAVE_XPORT_HEAP
    if (out_free) *out_free = (uint32_t)xPortGetFreeHeapSize();
    if (out_min)  *out_min  = (uint32_t)xPortGetMinimumEverFreeHeapSize();
#else
    if (out_free) *out_free = 0U;
    if (out_min)  *out_min  = 0U;
#endif
}

static void sampler_mem_record(uint32_t cur_free, uint32_t port_free,
                               uint32_t port_min, uint8_t is_probe)
{
    spin_lock(&s_mem_lock);
    t3_mem_sample_update(cur_free, &s_heap_boot_floor);
    s_heap_port_free = port_free;
    s_heap_port_min  = port_min;
    if (is_probe) {
        s_heap_probes++;
    }
    spin_unlock(&s_mem_lock);
}

static void sampler_mem_probe_cb(void)
{
    uint32_t cur_free = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
    uint32_t pf = 0U, pm = 0U;
    sampler_read_port_heap(&pf, &pm);
    sampler_mem_record(cur_free, pf, pm, 1U);
    /* Also latch the caller's live SP inside deep allocation paths (OTA verify/commit, audio) */
    void *cur = task_get_current_handle();
    if (cur) {
        const char *nm = pcTaskName(cur);
        if (nm) {
            for (int i = 0; i < (int)T3_TASK_COUNT; i++) {
                if (strcmp(nm, k_t3_task_names[i]) == 0) {
                    t3_stack_mark_sp((t3_task_id_t)i);
                    break;
                }
            }
        }
    }
}

static inline void time_now_locked(uint64_t *ts_ms, uint8_t *synced)
{
    spin_lock(&s_time_lock);
    t3_time_now(&s_time, t3_now_ms(), ts_ms, synced);
    spin_unlock(&s_time_lock);
}

static inline uint64_t time_uptime_locked(void)
{
    spin_lock(&s_time_lock);
    uint64_t u = t3_time_uptime_ms(&s_time, t3_now_ms());
    spin_unlock(&s_time_lock);
    return u;
}

/* Dual-tier rolling history:
 *   - Fast ring: 5 Hz (200 ms) x 75 pts  = 15 s (serves 5s & 15s windows)
 *   - Slow ring: 1 Hz (1000 ms) x 300 pts = 300 s (serves 60s & 300s windows)
 */
/* Phase G4 multi-tier cascading history (z-comp/graphing graph_cascade):
 *   Group A (Power): 500 Hz 10 s Raw T1 (20,000 B) + 30/60/240 s min/max (8,640 B) = 28,640 B
 *   Group B1 (USB):  10 Hz 12 s Raw T1 (720 B) + 60/240 s min/max (2,880 B)        =  3,600 B
 *   Group B2 (VIB):  100 Hz pure envelope 12/60/240 s max-only (960+480+960 B)     =  2,400 B
 *   Group B3 (MIC):  20 Hz 12 s Raw T1 (240 B) + 60/240 s min/max (720 B)          =    960 B
 *   Total static cascade buffers = 35,600 B gross (reclaiming 12,592 B legacy rings/scratch). */
static OS_MUTEX        s_graph_mutex;
static graph_cascade_t s_cas_pwr;
static graph_cascade_t s_cas_usb;
static graph_cascade_t s_cas_vib;
static graph_cascade_t s_cas_mic;

static uint8_t s_pwr_t1[T3_PWR_T1_CAP * 4U];
static uint8_t s_pwr_e30[T3_GRAPH_COLS * 12U];
static uint8_t s_pwr_e60[T3_GRAPH_COLS * 12U];
static uint8_t s_pwr_e240[T3_GRAPH_COLS * 12U];

static uint8_t s_usb_t1[120U * 6U];
static uint8_t s_usb_e60[120U * 12U];
static uint8_t s_usb_e240[120U * 12U];

static uint8_t s_vib_e12[T3_GRAPH_COLS * 4U];
static uint8_t s_vib_e60[120U * 4U];
static uint8_t s_vib_e240[T3_GRAPH_COLS * 4U];

static uint8_t s_mic_t1[240U * 1U];
static uint8_t s_mic_e60[120U * 2U];
static uint8_t s_mic_e240[240U * 2U];

static int32_t t3_derive_power_mw(const int32_t *raw, uint8_t raw_mask,
                                  bool *out_valid, void *ctx)
{
    (void)ctx;
    if ((raw_mask & 0x03U) != 0x03U) {
        *out_valid = false;
        return 0;
    }
    uint32_t v = (raw[0] > 0) ? (uint32_t)raw[0] : 0U;
    uint32_t a = (raw[1] < 0) ? (uint32_t)(-raw[1]) : (uint32_t)raw[1];
    *out_valid = true;
    return (int32_t)((v * a + 500U) / 1000U);
}

static void sampler_graphs_init(void)
{
    graph_cascade_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh          = 2U;
    cfg.u8DerCh          = 1U;
    cfg.u16ActiveRate_hz = T3_SAMP_RATE_DEF_HZ;
    cfg.u32T1Cap         = T3_PWR_T1_CAP;
    cfg.pvT1Buf          = s_pwr_t1;
    cfg.asCh[0]          = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U,  false, 0 };
    cfg.asCh[1]          = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U,  false, 0 };
    cfg.asCh[2]          = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 10U, false, 0 };
    cfg.apfDerive[0]     = t3_derive_power_mw;
    cfg.u8NumTiers       = 3U;
    cfg.asTiers[0]       = (graph_tier_cfg_t){ 125U,  T3_GRAPH_COLS, graphENV_MINMAX, s_pwr_e30 };
    cfg.asTiers[1]       = (graph_tier_cfg_t){ 250U,  T3_GRAPH_COLS, graphENV_MINMAX, s_pwr_e60 };
    cfg.asTiers[2]       = (graph_tier_cfg_t){ 1000U, T3_GRAPH_COLS, graphENV_MINMAX, s_pwr_e240 };
    vGraphCascadeInit(&s_cas_pwr, &cfg);

    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh          = 3U;
    cfg.u8DerCh          = 0U;
    cfg.u16ActiveRate_hz = 10U;
    cfg.u32T1Cap         = 120U;
    cfg.pvT1Buf          = s_usb_t1;
    cfg.asCh[0]          = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, false, 0 };
    cfg.asCh[1]          = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, false, 0 };
    cfg.asCh[2]          = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, true,  T3_HIST_TEMP_INVALID };
    cfg.u8NumTiers       = 2U;
    cfg.asTiers[0]       = (graph_tier_cfg_t){ 500U,  120U, graphENV_MINMAX, s_usb_e60 };
    cfg.asTiers[1]       = (graph_tier_cfg_t){ 2000U, 120U, graphENV_MINMAX, s_usb_e240 };
    vGraphCascadeInit(&s_cas_usb, &cfg);

    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh          = 2U;
    cfg.u8DerCh          = 0U;
    cfg.u16ActiveRate_hz = 100U;
    cfg.u32T1Cap         = 0U;
    cfg.pvT1Buf          = NULL;
    cfg.asCh[0]          = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U, false, 0 };
    cfg.asCh[1]          = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U, false, 0 };
    cfg.u8NumTiers       = 3U;
    cfg.asTiers[0]       = (graph_tier_cfg_t){ 50U,   T3_GRAPH_COLS, graphENV_MAX_ONLY, s_vib_e12 };
    cfg.asTiers[1]       = (graph_tier_cfg_t){ 500U,  120U,          graphENV_MAX_ONLY, s_vib_e60 };
    cfg.asTiers[2]       = (graph_tier_cfg_t){ 1000U, T3_GRAPH_COLS, graphENV_MAX_ONLY, s_vib_e240 };
    vGraphCascadeInit(&s_cas_vib, &cfg);

    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh          = 1U;
    cfg.u8DerCh          = 0U;
    cfg.u16ActiveRate_hz = 20U;
    cfg.u32T1Cap         = 240U;
    cfg.pvT1Buf          = s_mic_t1;
    cfg.asCh[0]          = (graph_ch_desc_t){ graphCH_U8, graphCH_U8, 1U, false, 0 };
    cfg.u8NumTiers       = 2U;
    cfg.asTiers[0]       = (graph_tier_cfg_t){ 500U,  120U, graphENV_MINMAX, s_mic_e60 };
    cfg.asTiers[1]       = (graph_tier_cfg_t){ 1000U, 240U, graphENV_MINMAX, s_mic_e240 };
    vGraphCascadeInit(&s_cas_mic, &cfg);
}

/* Calibration (read-only OEM + RAM zero offset; precomputed float LSB scales) */
static float    s_v_uv_per_lsb  = T3_INA226_VBUS_LSB_V * 1e6f;
static float    s_i_ua_per_lsb  = T3_INA226_IBUS_LSB_A * 1e6f;
static int32_t  s_v_offset_uv   = 0;
static int32_t  s_i_zero_ua     = 0;
static t3_curr_db_t s_curr_db   = { T3_CURR_DEADBAND_DEF_UA, 1U };
static uint32_t s_sea_level_pa  = 101325U;

/* Atomic control flags handled inside t3_sampler task */
static volatile uint8_t  s_req_reset_acc    = 0;
static volatile uint8_t  s_req_zero_curr    = 0;
static volatile uint8_t  s_req_zero_alt     = 0;
static volatile uint8_t  s_req_ripple       = 0;
static volatile uint8_t  s_req_set_ina_cfg   = 0;
static volatile uint8_t  s_req_set_samp_rate = 0;
static volatile uint16_t s_pending_avg       = T3_INA_AVG_DEF;
static volatile uint16_t s_ina_vbus_ct_us    = T3_INA_CT_DEF_US;
static volatile uint16_t s_ina_vshunt_ct_us  = T3_INA_CT_DEF_US;
static volatile uint16_t s_samp_rate_hz      = T3_SAMP_RATE_DEF_HZ;
static t3_samp_pace_t    s_pace;

static uint16_t s_ripple_buf[256];
static uint32_t s_last_ripple_ms = 0;

/* SC7A20 orientation debounce state (5 Hz poll, 3 consecutive = 600 ms) */
static uint16_t          s_rot_cand_deg   = 0;
static uint8_t           s_rot_cand_ticks = 0;
static t3_att_cal_t      s_acc_cal        = { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f };
static t3_ripple_cal_t   s_ripp_cal       = { 1.0f, 0.0f, 0.0f, 0.0f };
static t3_trim_cal_t     s_trim_cal       = { 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, T3_I_REV_AUTO };
static uint8_t           s_i_rev_auto     = 0U; /* default direction of s_board */
static uint8_t           s_board          = T3_BOARD_UNKNOWN;
static t3_board_guard_t  s_board_guard; /* written by the sampler task only */
static t3_oem_cal_t      s_oem_cal        = { 1.0f, 1.0f, 0.0f, 0.0f };
static uint8_t           s_oem_cal_valid  = 0U;
static t3_nvcal_engine_t s_nvcal;
static uint8_t           s_cal_ram_mask   = 0U;
static uint32_t          s_cal_imu_ts     = 0U;
static uint32_t          s_cal_ripp_ts    = 0U;
static uint32_t          s_cal_trim_ts    = 0U;

static int bsp_nvcal_read_cb(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_nvcal_read((u32)addr, (u8 *)buf, (u32)len);
}
static int bsp_nvcal_write_cb(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_nvcal_write((u32)addr, (const u8 *)buf, (u32)len);
}
static int bsp_nvcal_erase_cb(void *ctx, uint32_t addr)
{
    (void)ctx;
    return t3_bsp_nvcal_erase_4k((u32)addr);
}
static const t3_nvcal_ops_t s_bsp_nvcal_ops = {
    .read     = bsp_nvcal_read_cb,
    .write    = bsp_nvcal_write_cb,
    .erase_4k = bsp_nvcal_erase_cb,
};

static OS_MUTEX          s_fs_mutex;
static OS_MUTEX          s_help_mutex;
static OS_MUTEX          s_ota_mutex;
static t3_ota_t          s_ota;
static spinlock_t        s_acl_lock;
static t3_ble_acl_t      s_ble_acl;
static uint8_t           s_acl_ready = 0U;
static void acl_lock_cb(void *ctx)      { (void)ctx; spin_lock(&s_acl_lock); }
static void acl_unlock_cb(void *ctx)    { (void)ctx; spin_unlock(&s_acl_lock); }
static void acl_fs_lock_cb(void *ctx)   { (void)ctx; os_mutex_pend(&s_fs_mutex, 0); }
static void acl_fs_unlock_cb(void *ctx) { (void)ctx; os_mutex_post(&s_fs_mutex); }
static const t3_ble_acl_ops_t s_acl_ops = {
    .lock      = acl_lock_cb,
    .unlock    = acl_unlock_cb,
    .fs_lock   = acl_fs_lock_cb,
    .fs_unlock = acl_fs_unlock_cb,
};
static spinlock_t        s_fs_lock;
static t3_fs_engine_t    s_fs;
static volatile uint8_t  s_fs_ready = 0U;

static int bsp_fs_read_cb(void *ctx, uint32_t rel_off, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_lfs_read((u32)rel_off, (u8 *)buf, (u32)len);
}
static int bsp_fs_prog_cb(void *ctx, uint32_t rel_off, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_lfs_prog((u32)rel_off, (const u8 *)buf, (u32)len);
}
static int bsp_fs_erase_cb(void *ctx, uint32_t rel_off)
{
    (void)ctx;
    return t3_bsp_lfs_erase_4k((u32)rel_off);
}
static void bsp_fs_lock_cb(void *ctx)   { (void)ctx; spin_lock(&s_fs_lock); }
static void bsp_fs_unlock_cb(void *ctx) { (void)ctx; spin_unlock(&s_fs_lock); }
static void bsp_fs_wake_cb(void *ctx)   { (void)ctx; t3_ble_scpi_wake_tx(); }
static void bsp_fs_event_cb(void *ctx, uint8_t sev, uint8_t src, const char *tag,
                            int32_t v1, int32_t v2)
{
    (void)ctx;
    t3_sampler_log_event(sev, src, tag, v1, v2);
}

static const t3_fs_ops_t s_bsp_fs_ops = {
    .read       = bsp_fs_read_cb,
    .prog       = bsp_fs_prog_cb,
    .erase_4k   = bsp_fs_erase_cb,
    .lock       = bsp_fs_lock_cb,
    .unlock     = bsp_fs_unlock_cb,
    .wake_flush = bsp_fs_wake_cb,
    .on_event   = bsp_fs_event_cb,
};

static uint32_t cal_now_epoch_s(void)
{
    uint64_t ts_ms  = 0ULL;
    uint8_t  synced = 0U;
    time_now_locked(&ts_ms, &synced);
    return synced ? (uint32_t)(ts_ms / 1000ULL) : 0U;
}

/* Effective current direction. Call with s_snap_mutex held. */
static uint8_t i_reverse_locked(void)
{
    return t3_meas_i_reverse_eff(s_trim_cal.i_rev_mode, s_i_rev_auto);
}

static uint8_t i_dir_locked(void)
{
    return t3_meas_i_dir_state(s_board, s_trim_cal.i_rev_mode, s_board_guard.tries);
}

/* Re-express everything in RAM that holds signed current, so the graphs never mix two directions.
 * Call with s_snap_mutex held whenever the effective direction changes. */
static void flip_current_locked(void)
{
    t3_meas_flip_current(&s_snap);
    os_mutex_pend(&s_graph_mutex, 0);
    vGraphCascadeNegateCh(&s_cas_pwr, 1U);
    os_mutex_post(&s_graph_mutex);
}

/* Bring s_snap in line with a new mode or detection state. Call in the same s_snap_mutex section
 * that changed it, with the effective direction from before the change. */
static void direction_sync_locked(uint8_t old_rev)
{
    if (i_reverse_locked() != old_rev) flip_current_locked();
    s_snap.i_dir = i_dir_locked();
}

static void sampler_set_board(uint8_t board, uint8_t is_retry)
{
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t old_rev = i_reverse_locked();
    if (is_retry) s_board_guard.tries++;
    s_board      = board;
    s_i_rev_auto = t3_meas_i_reverse_auto(board);
    direction_sync_locked(old_rev);
    os_mutex_post(&s_snap_mutex);
}

/* 2 Hz: retry an unknown board, then warn while AUTO relies on the fallback direction. */
static void sampler_board_guard(uint32_t now_ms)
{
    t3_board_act_t act = t3_board_guard_step(&s_board_guard, s_board, t3_sampler_get_curr_rev_mode());
    if (act == T3_BOARD_ACT_RETRY) {
        uint8_t board = t3_bsp_detect_board();
        sampler_set_board(board, 1U);
        if (board != T3_BOARD_UNKNOWN) {
            t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "BOARD_LATE", (int32_t)board,
                                 (int32_t)s_board_guard.tries);
        }
    } else if (act == T3_BOARD_ACT_WARN) {
        os_mutex_pend(&s_snap_mutex, 0);
        /* Wait for a visible advisory (e.g. USB HID) to finish instead of replacing it. */
        if (!s_adv.active && t3_adv_show(&s_adv, &s_popup, T3_BOARD_UNK_TEXT, T3_BOARD_UNK_MS, 1U, now_ms) == 0) {
            s_adv_seq++;
            s_board_guard.warned = 1U;
        }
        os_mutex_post(&s_snap_mutex);
        if (s_board_guard.warned) {
            t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "BOARD_UNK", 0, 0);
        }
    }
}

static int sampler_nvcal_load_apply(void)
{
    t3_att_cal_t    limu;
    t3_ripple_cal_t lripp;
    t3_trim_cal_t   ltrim;
    os_mutex_pend(&s_cfg_mutex, 0);
    int rc = t3_nvcal_load(&s_nvcal, &limu, &lripp, &ltrim);
    t3_nvcal_status_t pst = s_nvcal.persisted;
    if (rc != 0) {
        os_mutex_post(&s_cfg_mutex);
        t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "NVCAL_ERR", rc, 0);
        return -200;
    }
    /* Keep s_cfg_mutex until RAM matches the record, or a REVERSE tap in between would be undone. */
    os_mutex_pend(&s_snap_mutex, 0);
    s_acc_cal      = limu;
    s_ripp_cal     = lripp;
    uint8_t old_rev = i_reverse_locked();
    s_trim_cal     = ltrim;
    direction_sync_locked(old_rev);
    s_cal_ram_mask = pst.valid ? pst.valid_mask : 0U;
    s_cal_imu_ts   = pst.valid ? pst.imu_epoch_s : 0U;
    s_cal_ripp_ts  = pst.valid ? pst.ripp_epoch_s : 0U;
    s_cal_trim_ts  = pst.valid ? pst.trim_epoch_s : 0U;
    os_mutex_post(&s_snap_mutex);
    os_mutex_post(&s_cfg_mutex);
    if (pst.valid) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "NVCAL_LOAD",
                             (int32_t)pst.seq, (int32_t)pst.valid_mask);
    }
    return 0;
}

/* Legacy 5 Hz/1 Hz history helpers removed in Phase G4 (replaced by vendor/graphing/graph_cascade). */

/* Classify SC7A20 milli-g (~1000 = 1g, verified on hardware: Z=1097 flat) into 0/90/180/270.
 * Returns -1 if flat or ambiguous (keep previous orientation).
 */
static int classify_accel_deg(int16_t ax, int16_t ay)
{
    int32_t abs_x = (ax >= 0) ? ax : -ax;
    int32_t abs_y = (ay >= 0) ? ay : -ay;
    /* Require > 0.65 g on dominant axis and < 0.35 g on orthogonal axis */
    if (abs_y > 650 && abs_x < 350) {
        return (ay >= 0) ? 0 : 180;
    }
    if (abs_x > 650 && abs_y < 350) {
        return (ax >= 0) ? 90 : 270;
    }
    return -1;
}

static void sampler_apply_ina_cfg(uint16_t avg, uint16_t vbus_us, uint16_t vshunt_us)
{
    uint16_t reg = t3_ina_config_reg(avg, vbus_us, vshunt_us);
    if (t3_bsp_ina226_set_config(reg) == 0) {
        os_mutex_pend(&s_snap_mutex, 0);
        s_snap.ina_avg_count = avg;
        os_mutex_post(&s_snap_mutex);
    }
}

/* P0 I2C stress harness state (protected by s_snap_mutex) */
typedef struct {
    uint8_t  state;
    uint8_t  bus;
    uint8_t  abort_req;
    uint8_t  tp_autosleep_dis;
    uint32_t target_cnt;
    uint32_t done_cnt;
    uint32_t mismatch;
    uint32_t start_ms;
    uint32_t elapsed_ms;
    uint64_t iter_us_sum;
    uint32_t iter_max_us;
    uint64_t ina_us_sum;
    uint32_t ina_cnt;
} t3_i2c_stress_ctx_t;

static t3_i2c_stress_ctx_t s_i2c_stress;
static uint64_t            s_i2c_idle_ina_us_sum = 0;
static uint32_t            s_i2c_idle_ina_cnt    = 0;

static void sampler_i2c_stress_step(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state != T3_I2C_STRESS_RUNNING) {
        os_mutex_post(&s_snap_mutex);
        return;
    }
    uint8_t  bus      = s_i2c_stress.bus;
    uint8_t  abort_rq = s_i2c_stress.abort_req;
    uint32_t target   = s_i2c_stress.target_cnt;
    uint32_t done     = s_i2c_stress.done_cnt;
    os_mutex_post(&s_snap_mutex);

    if (abort_rq) {
        if (bus == 0U && s_i2c_stress.tp_autosleep_dis) {
            (void)t3_bsp_tp_set_dis_autosleep(0U);
        }
        os_mutex_pend(&s_snap_mutex, 0);
        s_i2c_stress.tp_autosleep_dis = 0;
        s_i2c_stress.abort_req        = 0;
        s_i2c_stress.elapsed_ms       = t3_now_ms() - s_i2c_stress.start_ms;
        s_i2c_stress.state            = T3_I2C_STRESS_ABORTED;
        os_mutex_post(&s_snap_mutex);
        return;
    }

    const t3_sensor_inventory_t *inv = t3_bsp_get_inventory();
    unsigned long batch_t0 = jiffies_usec();
    uint32_t batch_done = 0;
    uint32_t batch_mism = 0;
    uint64_t batch_iter_us = 0;
    uint32_t batch_max_us = 0;
    uint64_t batch_ina_us = 0;
    uint32_t batch_ina_n  = 0;

    /* V04-11: time-bounded batch <= 3000 us per 10 ms tick (note: SOFT BUS0 is ~10 ms/iter,
     * so at most 1 iteration runs per tick on SOFT BUS0). */
    while (done < target) {
        if (batch_done > 0U &&
            jiffies_usec2offset(batch_t0, jiffies_usec()) >= (int)T3_I2C_BATCH_BUDGET_US) {
            break;
        }
        unsigned long it0 = jiffies_usec();

        if (bus == 1U) {
            u8 b2[2] = {0, 0};
            if (inv && inv->ina226_ok) {
                if (t3_bsp_i2c_read_reg(1U, T3_INA226_ADDR, T3_INA226_REG_DIE_ID, b2, 2U) == 0) {
                    u16 did = (u16)(((u16)b2[0] << 8) | b2[1]);
                    if (did != T3_INA226_DIE_ID_VAL) batch_mism++;
                }
                /* Fixed 2x16-bit VBUS+SHUNT read timed for V04-01 EFF_KHZ */
                unsigned long in0 = jiffies_usec();
                u8 bv[2] = {0, 0}, bs[2] = {0, 0};
                int ok1 = t3_bsp_i2c_read_reg(1U, T3_INA226_ADDR, T3_INA226_REG_BUS, bv, 2U);
                int ok2 = t3_bsp_i2c_read_reg(1U, T3_INA226_ADDR, T3_INA226_REG_SHUNT, bs, 2U);
                int du = jiffies_usec2offset(in0, jiffies_usec());
                if (ok1 == 0 && ok2 == 0 && du > 0 && du < 50000) {
                    batch_ina_us += (uint64_t)du;
                    batch_ina_n++;
                }
            }
            if (inv && inv->sc7a20_ok) {
                u8 who = 0;
                if (t3_bsp_i2c_read_reg(1U, T3_SC7A20_ADDR, T3_SC7A20_REG_WHOAMI, &who, 1U) == 0) {
                    if (who != T3_SC7A20_WHOAMI_VAL) batch_mism++;
                }
                u8 xyz[6];
                (void)t3_bsp_i2c_read_reg(1U, T3_SC7A20_ADDR, 0xA8U, xyz, 6U);
            }
            if (inv && inv->ens220_ok) {
                u8 st = 0;
                (void)t3_bsp_i2c_read_reg(1U, T3_ENS220_ADDR, T3_ENS220_REG_STATUS, &st, 1U);
            } else if (inv && inv->bmp280_ok) {
                u8 bid = 0;
                if (t3_bsp_i2c_read_reg(1U, T3_BMP280_ADDR, T3_BMP280_REG_ID, &bid, 1U) == 0) {
                    if (bid != T3_BMP280_ID_VAL) batch_mism++;
                }
            }
        } else {
            u8 cid = 0;
            u8 expected_cid = t3_bsp_tp_get_chip_id();
            if (t3_bsp_i2c_read_reg(0U, T3_TP_I2C_ADDR, 0xA7U, &cid, 1U) == 0) {
                if (expected_cid != 0U && cid != expected_cid) batch_mism++;
            }
            u8 raw5[5];
            (void)t3_bsp_i2c_read_reg(0U, T3_TP_I2C_ADDR, 0x02U, raw5, 5U);
        }

        int it_du = jiffies_usec2offset(it0, jiffies_usec());
        if (it_du > 0 && it_du < 100000) {
            batch_iter_us += (uint64_t)it_du;
            if ((uint32_t)it_du > batch_max_us) batch_max_us = (uint32_t)it_du;
        }
        done++;
        batch_done++;
    }

    int finished = (done >= target);
    if (finished && bus == 0U && s_i2c_stress.tp_autosleep_dis) {
        (void)t3_bsp_tp_set_dis_autosleep(0U);
    }

    os_mutex_pend(&s_snap_mutex, 0);
    s_i2c_stress.done_cnt    += batch_done;
    s_i2c_stress.mismatch    += batch_mism;
    s_i2c_stress.iter_us_sum += batch_iter_us;
    if (batch_max_us > s_i2c_stress.iter_max_us) {
        s_i2c_stress.iter_max_us = batch_max_us;
    }
    s_i2c_stress.ina_us_sum  += batch_ina_us;
    s_i2c_stress.ina_cnt     += batch_ina_n;
    s_i2c_stress.elapsed_ms   = t3_now_ms() - s_i2c_stress.start_ms;
    if (finished) {
        s_i2c_stress.tp_autosleep_dis = 0;
        s_i2c_stress.state            = T3_I2C_STRESS_DONE;
    }
    os_mutex_post(&s_snap_mutex);
}

/* P3 / C3: usr_timer hardware-timer ISR callback (> 100 Hz pacing only).
 * Posts semaphore ONLY; zero I2C, prints, or mutexes in ISR context. */
static void sampler_usr_timer_cb(void *priv)
{
    (void)priv;
    os_sem_post(&s_sampler_sem);
}

static void sampler_update_pacing(uint16_t rate_hz, uint16_t *active_rate_hz, uint32_t now_ms)
{
    uint16_t period_ms = t3_ina_rate_period_ms(rate_hz);
    if (period_ms == 0U) {
        rate_hz   = T3_SAMP_RATE_DEF_HZ;
        period_ms = 10U;
    }
    if (rate_hz <= 100U) {
        if (s_usr_tmr_id != 0U) {
            usr_timer_del(s_usr_tmr_id);
            s_usr_tmr_id = 0U;
        }
        os_sem_set(&s_sampler_sem, 0);
    } else {
        if (s_usr_tmr_id == 0U) {
            os_sem_set(&s_sampler_sem, 0);
            s_usr_tmr_id = usr_timer_add(NULL, sampler_usr_timer_cb, (u32)period_ms, 1);
            if (s_usr_tmr_id == 0U) {
                /* P3-M1: never report a sampling rate that is not actually running */
                rate_hz = T3_SAMP_RATE_DEF_HZ;
                os_mutex_pend(&s_snap_mutex, 0);
                s_samp_rate_hz = T3_SAMP_RATE_DEF_HZ;
                os_mutex_post(&s_snap_mutex);
                t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "SAMP_TMR_ERR",
                                     (int32_t)period_ms, 0);
            }
        } else {
            (void)usr_timer_modify(s_usr_tmr_id, (u32)period_ms);
        }
    }
    os_mutex_pend(&s_snap_mutex, 0);
    t3_samp_pace_reset_stats(&s_pace, now_ms, rate_hz);
    os_mutex_pend(&s_graph_mutex, 0);
    vGraphCascadeSetRate(&s_cas_pwr, rate_hz);
    os_mutex_post(&s_graph_mutex);
    os_mutex_post(&s_snap_mutex);
    if (active_rate_hz) *active_rate_hz = rate_hz;
}

static __attribute__((noinline)) void sampler_task(void *priv)
{
    (void)priv;

    /* P3 / D8 / D11: Load read-only OEM KV00 calibration (+32 v_gain, +36 i_gain, +40 v_offset_v, +44 i_zero_a).
     * Interim D11 fix: keep s_v_offset_uv = 0 on VBUS (isolated EL15 5-20 V sweeps showed +9.665 mV degraded
     * VBUS accuracy on all 8 Top/Bottom rails) and start s_i_zero_ua = 0; log raw OEM v_offset & i_zero at boot. */
    t3_oem_cal_t oem_cal;
    if (t3_bsp_read_oem_cal(&oem_cal) == 0) {
        os_mutex_pend(&s_snap_mutex, 0);
        s_oem_cal       = oem_cal;
        s_oem_cal_valid = 1U;
        os_mutex_post(&s_snap_mutex);
        s_v_uv_per_lsb = (T3_INA226_VBUS_LSB_V * 1e6f) * oem_cal.v_gain;
        s_i_ua_per_lsb = (T3_INA226_IBUS_LSB_A * 1e6f) * oem_cal.i_gain;
        int32_t oem_voff_uv = (int32_t)(oem_cal.v_offset_v * 1e6f);
        int32_t oem_iz_ua   = (int32_t)(oem_cal.i_zero_a * 1e6f);
        s_v_offset_uv  = 0;
        s_i_zero_ua    = 0;
        T3_DBG_LOG(T3_DBG_INFO, "[t3-sampler] oem_cal v_off=%lduV (unused) i_zero=%lduA\n",
                   (long)oem_voff_uv, (long)oem_iz_ua);
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "OEM_CAL", oem_voff_uv, oem_iz_ua);
    }

    const t3_sensor_inventory_t *boot_inv = t3_bsp_get_inventory();
    sampler_set_board(boot_inv->bmp280_ok ? T3_BOARD_BMP280 :
                      boot_inv->ens220_ok ? T3_BOARD_ENS220 : T3_BOARD_UNKNOWN, 0U);

    t3_nvcal_init(&s_nvcal, &s_bsp_nvcal_ops, NULL);
    (void)sampler_nvcal_load_apply();

    sampler_apply_ina_cfg(T3_INA_AVG_DEF, T3_INA_CT_DEF_US, T3_INA_CT_DEF_US);

    uint32_t init_heap_tot  = (uint32_t)memory_get_size(P_MEMORY_TOTAL);
    uint32_t init_heap_free = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
    uint32_t init_pf = 0U, init_pm = 0U;
    sampler_read_port_heap(&init_pf, &init_pm);
    sampler_mem_record(init_heap_free, init_pf, init_pm, 0U);

    os_mutex_pend(&s_snap_mutex, 0);
    s_snap.vbus_min_uv           = 0x7FFFFFFF;
    s_snap.vbus_max_uv           = 0;
    t3_meas_minmax_reset(&s_snap);
    s_snap.session_time_ms       = 0ULL;
    s_snap.sea_level_pa          = s_sea_level_pa;
    s_snap.heap_total_b          = init_heap_tot;
    s_snap.heap_free_b           = init_heap_free;
    s_snap.heap_min_free_sampled = init_heap_free;
    os_mutex_post(&s_snap_mutex);

    uint32_t prev_ms          = t3_now_ms();
    unsigned long prev_ina_us = jiffies_usec();
    uint16_t active_rate_hz   = T3_SAMP_RATE_DEF_HZ;
    uint8_t  prev_nonblock    = 0U;
    os_mutex_pend(&s_snap_mutex, 0);
    t3_samp_pace_init(&s_pace, prev_ms, active_rate_hz);
    t3_hid_adv_init(&s_hid_adv, prev_ms);
    t3_lock_ui_init(&s_lock_ui);
    os_mutex_post(&s_snap_mutex);
    t3_minmax_settle_t minmax_settle;
    t3_minmax_settle_arm_ms(&minmax_settle, prev_ms,
                            t3_ina_settle_ms(T3_INA_AVG_DEF, T3_INA_CT_DEF_US, T3_INA_CT_DEF_US));
    uint32_t last_ina_ms    = prev_ms;
    uint32_t last_vib_ms    = prev_ms;
    uint32_t last_att_ms    = prev_ms;
    uint32_t last_aux_ms    = prev_ms;
    uint32_t last_mic_ms    = prev_ms;
    uint32_t last_hist_ms   = prev_ms;
    uint32_t last_baro_ms   = prev_ms;
    uint32_t last_mem_ms    = prev_ms;
    uint32_t last_stress_ms = prev_ms;
    t3_acc_integ_t acc_integ;
    t3_acc_integ_reset(&acc_integ);
    t3_sess_timer_t sess_tmr;
    t3_sess_timer_reset(&sess_tmr);
    t3_curr_zero_t curr_zero;
    t3_curr_zero_init(&curr_zero);

    for (;;) {
        uint32_t now_ms = t3_now_ms();
        unsigned long loop_start_us = jiffies_usec();

        /* Control requests on I2C1 owner thread */
        if (s_req_set_samp_rate) {
            os_mutex_pend(&s_snap_mutex, 0);
            uint16_t req_rate = s_samp_rate_hz;
            s_req_set_samp_rate = 0U;
            os_mutex_post(&s_snap_mutex);
            sampler_update_pacing(req_rate, &active_rate_hz, now_ms);
            last_ina_ms   = now_ms;
            prev_nonblock = 0U;
        }
        if (s_req_set_ina_cfg) {
            os_mutex_pend(&s_snap_mutex, 0);
            uint16_t avg   = s_pending_avg;
            uint16_t vb_us = s_ina_vbus_ct_us;
            uint16_t vs_us = s_ina_vshunt_ct_us;
            s_req_set_ina_cfg = 0U;
            os_mutex_post(&s_snap_mutex);
            sampler_apply_ina_cfg(avg, vb_us, vs_us);
            t3_minmax_settle_arm_ms(&minmax_settle, now_ms, t3_ina_settle_ms(avg, vb_us, vs_us));
        }
        /* P6-01: lock-free pre-check of 6 volatile config handoff slots; only take
         * s_snap_mutex when a request is actually pending (saves 100 lock pairs/s). */
        if (s_handoff[HO_VIB_STATE].pending || s_handoff[HO_VIB_RANGE].pending ||
            s_handoff[HO_MIC_STATE].pending || s_handoff[HO_MIC_GAIN].pending  ||
            s_handoff[HO_MIC_SRATE].pending || s_handoff[HO_MIC_DCC].pending) {
            uint8_t ho_mask = 0U;
            int32_t ho_val[HO_COUNT] = { 0 };
            uint8_t ho_src[HO_COUNT] = { 0 };
            os_mutex_pend(&s_snap_mutex, 0);
            for (int hi = 0; hi < (int)HO_COUNT; hi++) {
                if (t3_handoff_slot_pickup(&s_handoff[hi], &ho_val[hi], &ho_src[hi])) {
                    ho_mask |= (uint8_t)(1U << hi);
                }
            }
            os_mutex_post(&s_snap_mutex);

            if (ho_mask & (1U << HO_VIB_STATE)) {
                uint8_t en = (ho_val[HO_VIB_STATE] != 0) ? 1U : 0U;
                int vrc = t3_bsp_sc7a20_set_fifo_mode(en);
                uint64_t up_ms = time_uptime_locked();
                os_mutex_pend(&s_snap_mutex, 0);
                if (vrc == 0 || !en) {
                    t3_vib_set_enabled(&s_vib, en, up_ms);
                    s_vib_has_mean = 0;
                }
                int hw_ok = (s_vib.enabled == en) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_VIB_STATE], hw_ok);
                os_mutex_post(&s_snap_mutex);
                sampler_log_late_completion(cact, T3_EVSRC_VIB,
                                            "VIB_HW_ERR", "CFG_VIB_EN",
                                            (int32_t)en, ho_src[HO_VIB_STATE]);
            }
            if (ho_mask & (1U << HO_VIB_RANGE)) {
                uint8_t req_vr = (uint8_t)ho_val[HO_VIB_RANGE];
                int rrc = t3_bsp_sc7a20_set_range(req_vr);
                os_mutex_pend(&s_snap_mutex, 0);
                uint16_t thr_before = s_vib.threshold_mg;
                if (rrc == 0) {
                    (void)t3_vib_set_range(&s_vib, (int32_t)req_vr, NULL);
                    s_vib_has_mean = 0;
                }
                uint16_t thr_after = s_vib.threshold_mg;
                int hw_ok = (s_vib.range_g == req_vr && t3_bsp_sc7a20_get_range() == req_vr) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_VIB_RANGE], hw_ok);
                os_mutex_post(&s_snap_mutex);
                sampler_log_late_completion(cact, T3_EVSRC_VIB,
                                            "VIB_HW_ERR", "CFG_VIB_RNG",
                                            (int32_t)req_vr, ho_src[HO_VIB_RANGE]);
                if (cact > 0 && thr_after != thr_before) {
                    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_VIB_THR",
                                         (int32_t)thr_after,
                                         (int32_t)(ho_src[HO_VIB_RANGE] | T3_CFG_SRC_LATE_BIT));
                }
            }
            if (ho_mask & (1U << HO_MIC_STATE)) {
                uint8_t en = (ho_val[HO_MIC_STATE] != 0) ? 1U : 0U;
                int mic_rc = 0;
                if (en) {
                    mic_rc = t3_bsp_audio_start();
                } else {
                    t3_bsp_audio_stop();
                    t3_audio_invalidate_fft();
                }
                uint64_t up_ms = time_uptime_locked();
                uint32_t cur_free = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
                uint32_t pf = 0U, pm = 0U;
                sampler_read_port_heap(&pf, &pm);
                sampler_mem_record(cur_free, pf, pm, 0U);
                os_mutex_pend(&s_snap_mutex, 0);
                if (mic_rc == 0 || !en) {
                    t3_mic_set_enabled(&s_mic, en, up_ms);
                    s_snap.heap_free_b = cur_free;
                    t3_mem_sample_update(cur_free, &s_snap.heap_min_free_sampled);
                }
                int hw_ok = (s_mic.enabled == en) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_MIC_STATE], hw_ok);
                os_mutex_post(&s_snap_mutex);
                sampler_log_late_completion(cact, T3_EVSRC_MIC,
                                            "MIC_HW_ERR", "CFG_MIC_EN",
                                            (int32_t)en, ho_src[HO_MIC_STATE]);
            }
            if (ho_mask & (1U << HO_MIC_GAIN)) {
                int32_t req_mg = ho_val[HO_MIC_GAIN];
                int grc = t3_bsp_audio_set_gain((uint8_t)req_mg);
                uint64_t up_ms = time_uptime_locked();
                os_mutex_pend(&s_snap_mutex, 0);
                if (grc == 0) {
                    (void)t3_mic_set_gain(&s_mic, req_mg, up_ms);
                }
                int hw_ok = ((int32_t)s_mic.gain == req_mg &&
                             (int32_t)t3_bsp_audio_get_gain() == req_mg) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_MIC_GAIN], hw_ok);
                os_mutex_post(&s_snap_mutex);
                sampler_log_late_completion(cact, T3_EVSRC_MIC,
                                            "MIC_HW_ERR", "CFG_MIC_GN",
                                            req_mg, ho_src[HO_MIC_GAIN]);
            }
            if (ho_mask & (1U << HO_MIC_SRATE)) {
                int32_t req_sr = ho_val[HO_MIC_SRATE];
                int src_rc = t3_bsp_audio_set_srate((uint16_t)req_sr);
                t3_audio_invalidate_fft();
                uint64_t up_ms = time_uptime_locked();
                uint32_t cur_free = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
                uint32_t pf = 0U, pm = 0U;
                sampler_read_port_heap(&pf, &pm);
                sampler_mem_record(cur_free, pf, pm, 0U);
                os_mutex_pend(&s_snap_mutex, 0);
                if (src_rc == 0) {
                    (void)t3_mic_set_srate(&s_mic, req_sr, up_ms);
                    s_snap.heap_free_b = cur_free;
                    t3_mem_sample_update(cur_free, &s_snap.heap_min_free_sampled);
                } else if (src_rc == -2) {
                    /* Restart and fallback both failed: hardware mic is now stopped */
                    t3_mic_set_enabled(&s_mic, 0U, up_ms);
                    s_snap.heap_free_b = cur_free;
                    t3_mem_sample_update(cur_free, &s_snap.heap_min_free_sampled);
                }
                int hw_ok = ((int32_t)s_mic.sample_rate == req_sr &&
                             (int32_t)t3_bsp_audio_get_srate() == req_sr) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_MIC_SRATE], hw_ok);
                os_mutex_post(&s_snap_mutex);
                if (src_rc == -2) {
                    t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_MIC, "MIC_HW_ERR",
                                               req_sr, src_rc);
                } else {
                    sampler_log_late_completion(cact, T3_EVSRC_MIC,
                                                "MIC_HW_ERR", "CFG_MIC_SR",
                                                req_sr, ho_src[HO_MIC_SRATE]);
                }
            }
            if (ho_mask & (1U << HO_MIC_DCC)) {
                int32_t req_md = ho_val[HO_MIC_DCC];
                int drc = t3_bsp_audio_set_dcc((uint8_t)req_md);
                os_mutex_pend(&s_snap_mutex, 0);
                if (drc == 0) {
                    (void)t3_mic_set_dcc(&s_mic, req_md);
                }
                int hw_ok = ((int32_t)s_mic.dcc == req_md &&
                             (int32_t)t3_bsp_audio_get_dcc() == req_md) ? 1 : 0;
                int cact = t3_handoff_slot_complete(&s_handoff[HO_MIC_DCC], hw_ok);
                os_mutex_post(&s_snap_mutex);
                sampler_log_late_completion(cact, T3_EVSRC_MIC,
                                            "MIC_HW_ERR", "CFG_MIC_DC",
                                            req_md, ho_src[HO_MIC_DCC]);
            }
        }
        if (s_req_zero_curr) {
            s_req_zero_curr = 0;
            /* P3 / C5 / M4: conversion-period-scaled non-blocking zero average (exact 32 samples at defaults) */
            os_mutex_pend(&s_snap_mutex, 0);
            uint16_t z_avg = s_snap.ina_avg_count ? s_snap.ina_avg_count : T3_INA_AVG_DEF;
            uint16_t z_vb  = s_ina_vbus_ct_us;
            uint16_t z_vs  = s_ina_vshunt_ct_us;
            os_mutex_post(&s_snap_mutex);
            uint16_t z_step = t3_ina_rate_period_ms(active_rate_hz);
            t3_curr_zero_arm_ex(&curr_zero, now_ms, t3_ina_zero_ms(z_avg, z_vb, z_vs), z_step);
        }
        if (s_req_zero_alt) {
            s_req_zero_alt = 0;
            if (s_snap.baro_valid && s_snap.pressure_pa > 30000U) {
                s_sea_level_pa = s_snap.pressure_pa;
                os_mutex_pend(&s_snap_mutex, 0);
                s_snap.sea_level_pa = s_sea_level_pa;
                s_snap.altitude_dm  = 0;
                os_mutex_post(&s_snap_mutex);
            }
        }
        if (s_req_reset_acc) {
            s_req_reset_acc = 0;
            uint64_t rst_ts_ms = 0ULL;
            uint8_t  rst_synced = 0U;
            time_now_locked(&rst_ts_ms, &rst_synced);
            os_mutex_pend(&s_snap_mutex, 0);
            s_snap.charge_uas      = 0ULL;
            s_snap.energy_uws      = 0ULL;
            s_snap.active_time_ms  = 0ULL;
            s_snap.session_time_ms = 0ULL;
            t3_acc_integ_reset(&acc_integ);
            t3_sess_timer_reset(&sess_tmr);
            t3_curr_db_reenter_zero(&s_curr_db); /* P3-M3: clear sticky band on accumulator reset */
            t3_samp_pace_reset_stats(&s_pace, now_ms, active_rate_hz);
            s_snap.vbus_min_uv    = s_snap.ina_valid ? s_snap.vbus_uv : 0x7FFFFFFF;
            if (s_snap.ina_valid) {
                s_snap.vbus_max_uv     = s_snap.vbus_uv;
                s_snap.vbus_max_ts_ms  = rst_ts_ms;
                s_snap.vbus_max_synced = rst_synced;
            } else {
                s_snap.vbus_max_uv     = 0;
                s_snap.vbus_max_ts_ms  = 0ULL;
                s_snap.vbus_max_synced = 0U;
            }
            s_snap.ibus_max_ua           = 0;
            s_snap.ibus_max_ts_ms        = 0ULL;
            s_snap.ibus_max_synced       = 0U;
            s_snap.power_max_uw          = 0;
            t3_meas_minmax_reset(&s_snap);
            s_snap.max_loop_ms           = 0; /* R2-04: reset loop watermark on SENS:ACC:RES and *RST */
            s_snap.heap_min_free_sampled = s_snap.heap_free_b; /* P2: reset sampled heap floor */
            os_mutex_pend(&s_graph_mutex, 0);
            vGraphCascadeClear(&s_cas_pwr);
            vGraphCascadeClear(&s_cas_usb);
            vGraphCascadeClear(&s_cas_vib);
            vGraphCascadeClear(&s_cas_mic);
            os_mutex_post(&s_graph_mutex);
            os_mutex_post(&s_snap_mutex);
            t3_ui_reset_graph_hold();
            t3_ui_reset_timing_stats();
            t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_PWR, "ACC_RESET", 0, 0);
        }

        /* 1. INA226 read (P3-M2: at RATE < 100 Hz, loop still wakes at 10 ms for VIB/ATT/HIST
         * while INA226 is gated separately to period_ms = 20..100 ms). */
        uint16_t ina_per_ms = t3_ina_rate_period_ms(active_rate_hz);
        int do_ina = (active_rate_hz >= 100U) ? 1 : 0;
        if (!do_ina && (uint32_t)(now_ms - last_ina_ms) >= (uint32_t)ina_per_ms) {
            last_ina_ms += (uint32_t)ina_per_ms;
            if ((uint32_t)(now_ms - last_ina_ms) >= (uint32_t)ina_per_ms) {
                last_ina_ms = now_ms;
            }
            do_ina = 1;
        }
        if (do_ina) {
            int du = jiffies_usec2offset(prev_ina_us, loop_start_us);
            uint32_t dt_us = (du > 0 && du < 500000)
                                 ? (uint32_t)du
                                 : ((ina_per_ms > 0U) ? ((uint32_t)ina_per_ms * 1000U) : 10000U);
            prev_ina_us = loop_start_us;

            t3_meter_sample_t m;
            unsigned long ina_t0_us = jiffies_usec();
            int ina_rc = t3_bsp_read_ina226(&m);
            if (ina_rc == 0 && m.valid) {
                int ina_du = jiffies_usec2offset(ina_t0_us, jiffies_usec());
                if (ina_du > 0 && ina_du < 50000) {
                    os_mutex_pend(&s_snap_mutex, 0);
                    s_i2c_idle_ina_us_sum += (uint64_t)ina_du;
                    s_i2c_idle_ina_cnt++;
                    os_mutex_post(&s_snap_mutex);
                }
            }
            if (ina_rc == 0 && m.valid) {
                int32_t v_uv = t3_meas_apply_vbus_uv(m.raw_bus, s_v_uv_per_lsb, s_v_offset_uv);
                /* Bottom USB-C (female, IN) -> Top USB-C (male, OUT) is +A. Native INA226 polarity on
                 * ENS220 boards; BMP280 boards have the shunt side mirrored (SENSe:CURRent:REVerse:AUTO). */
                int32_t raw_i_ua = (int32_t)((float)m.raw_shunt * s_i_ua_per_lsb);

                if (t3_curr_zero_step(&curr_zero, raw_i_ua, now_ms, &s_i_zero_ua)) {
                    uint64_t z_ts_ms = 0ULL;
                    uint8_t  z_synced = 0U;
                    time_now_locked(&z_ts_ms, &z_synced);
                    os_mutex_pend(&s_snap_mutex, 0);
                    s_snap.last_zero_ts_ms  = z_ts_ms;
                    s_snap.last_zero_synced = z_synced;
                    t3_curr_db_reenter_zero(&s_curr_db); /* P3-M3: start in zero after CURR:ZERO */
                    os_mutex_post(&s_snap_mutex);
                    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_PWR, "CURR_ZERO", s_i_zero_ua, 0);
                }

                os_mutex_pend(&s_snap_mutex, 0);
                uint8_t i_rev = i_reverse_locked();
                int32_t i_ua = t3_curr_db_apply(&s_curr_db,
                                                t3_meas_apply_ibus_ua(raw_i_ua, s_i_zero_ua, i_rev));
                uint8_t db_in_zero = s_curr_db.in_zero;
                t3_samp_pace_record_sample(&s_pace, now_ms);
                os_mutex_post(&s_snap_mutex);
                int32_t abs_i_ua = (i_ua >= 0) ? i_ua : -i_ua;
                int64_t p_uw = ((int64_t)v_uv * (int64_t)abs_i_ua) / 1000000LL;

                int settled  = t3_minmax_settle_step(&minmax_settle, now_ms);
                int new_vmax = settled && (!s_snap.minmax_valid || v_uv > s_snap.vbus_max_uv);
                int new_imax = settled && (abs_i_ua > s_snap.ibus_max_ua);
                uint64_t cur_ts_ms = 0ULL;
                uint8_t  cur_synced = 0U;
                if (new_vmax || new_imax) {
                    time_now_locked(&cur_ts_ms, &cur_synced);
                }
                uint64_t sess_ms = t3_sess_timer_step(&sess_tmr, dt_us);
                os_mutex_pend(&s_snap_mutex, 0);
                /* The direction may have changed while the mutex was released above. */
                i_ua = t3_meas_resign_ibus_ua(i_ua, i_rev, i_reverse_locked());
                s_snap.seq++;
                s_snap.timestamp_ms    = now_ms;
                s_snap.session_time_ms = sess_ms;
                s_snap.ina_valid       = 1;
                s_snap.vbus_uv      = v_uv;
                s_snap.ibus_ua      = i_ua;
                s_snap.power_uw     = p_uw;

                if (settled) {
                    t3_meas_minmax_sample(&s_snap, v_uv, i_ua, p_uw);
                    if (new_vmax) {
                        s_snap.vbus_max_ts_ms  = cur_ts_ms;
                        s_snap.vbus_max_synced = cur_synced;
                    }
                    if (new_imax) {
                        s_snap.ibus_max_ua     = abs_i_ua;
                        s_snap.ibus_max_ts_ms  = cur_ts_ms;
                        s_snap.ibus_max_synced = cur_synced;
                    }
                }

                /* P3 / D7: gated-absolute Ah/Wh/active_time_ms integrated with measured dt_us */
                t3_acc_integ_step(&acc_integ, db_in_zero, abs_i_ua, p_uw, dt_us,
                                  &s_snap.charge_uas, &s_snap.energy_uws, &s_snap.active_time_ms);

                /* Phase G4: feed Group A cascade on EVERY valid INA226 sample (10..500 Hz) */
                int32_t pwr_raw[2] = { v_uv / 1000, i_ua / 1000 };
                os_mutex_pend(&s_graph_mutex, 0);
                vGraphCascadePush(&s_cas_pwr, pwr_raw);
                os_mutex_post(&s_graph_mutex);
                os_mutex_post(&s_snap_mutex);
            } else {
                uint64_t sess_ms = t3_sess_timer_step(&sess_tmr, dt_us);
                os_mutex_pend(&s_snap_mutex, 0);
                s_snap.timestamp_ms    = now_ms;
                s_snap.session_time_ms = sess_ms;
                s_snap.ina_valid       = 0;
                os_mutex_post(&s_snap_mutex);
            }
        }

        /* 1b. P4: 100 Hz (10 ms) drain of 400 Hz SC7A20 hardware FIFO (~4 samples/batch).
         * Time-gated so SC7A20 I2C cadence stays invariant when INA226 runs at 200..500 Hz. */
        if (s_req_vib_hold_ms > 0U) {
            uint16_t hms = s_req_vib_hold_ms;
            s_req_vib_hold_ms = 0U;
            os_time_dly((hms + 9U) / 10U);
        }
        if (s_vib.enabled && (uint32_t)(now_ms - last_vib_ms) >= 10U) {
            last_vib_ms += 10U;
            if ((uint32_t)(now_ms - last_vib_ms) >= 10U) {
                last_vib_ms = now_ms;
            }
            t3_accel_sample_t raw_fifo[32];
            u8 fss = 0, ovrn = 0;
            if (t3_bsp_sc7a20_drain_fifo(raw_fifo, 32U, &fss, &ovrn) == 0) {
                t3_vib_xyz_t batch[32];
                for (u8 k = 0; k < fss; k++) {
                    batch[k].ax = raw_fifo[k].ax;
                    batch[k].ay = raw_fifo[k].ay;
                    batch[k].az = raw_fifo[k].az;
                }
                uint8_t blanked = (uint8_t)(t3_bsp_motor_is_blanked() ? 1U : 0U);
                uint64_t up_ms = time_uptime_locked();
                t3_vib_xyz_t bmean;
                t3_vib_events_t vev;
                os_mutex_pend(&s_snap_mutex, 0);
                int has_m = t3_vib_process_batch(&s_vib, batch, fss, ovrn, blanked,
                                                 up_ms, &bmean, &vev);
                if (has_m) {
                    s_vib_last_mean = bmean;
                    s_vib_has_mean  = 1U;
                }
                int32_t vib_raw[2] = { (int32_t)s_vib.last_rms_mg, (int32_t)s_vib.last_peak_mg };
                os_mutex_pend(&s_graph_mutex, 0);
                vGraphCascadePush(&s_cas_vib, vib_raw);
                os_mutex_post(&s_graph_mutex);
                os_mutex_post(&s_snap_mutex);

                if (vev.flags & T3_VIB_EV_START) {
                    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_VIB, "VIB_START",
                                               (int32_t)vev.start_rms_mg, (int32_t)vev.start_peak_mg);
                }
                if (vev.flags & T3_VIB_EV_SHOCK) {
                    t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_VIB, "VIB_SHOCK",
                                               (int32_t)vev.shock_peak_mg, (int32_t)vev.shock_rms_mg);
                }
                if (vev.flags & T3_VIB_EV_STOP) {
                    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_VIB, "VIB_STOP",
                                               (int32_t)vev.stop_max_rms_mg, (int32_t)vev.stop_dur_ms);
                }
                if (vev.flags & T3_VIB_EV_OVRN) {
                    t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_VIB, "VIB_OVRN",
                                               (int32_t)vev.ovrn_cnt, (int32_t)vev.ovrn_fss);
                }
            }
        }

        /* 1c. P5: 20 Hz (50 ms) microphone 3-zone acoustic sentinel (opt-in, default OFF) */
        if (s_mic.enabled && (uint32_t)(now_ms - last_mic_ms) >= 50U) {
            last_mic_ms += 50U;
            if ((uint32_t)(now_ms - last_mic_ms) >= 50U) {
                last_mic_ms = now_ms;
            }
            u8 db_rel = 0;
            if (t3_bsp_audio_get_levels(&db_rel) == 0) {
                uint64_t up_ms = time_uptime_locked();
                t3_mic_event_t mev;
                os_mutex_pend(&s_snap_mutex, 0);
                int changed = t3_mic_update(&s_mic, db_rel, up_ms, &mev);
                int32_t mic_raw[1] = { (int32_t)s_mic.last_dbrel };
                os_mutex_pend(&s_graph_mutex, 0);
                vGraphCascadePush(&s_cas_mic, mic_raw);
                os_mutex_post(&s_graph_mutex);
                os_mutex_post(&s_snap_mutex);
                if (changed) {
                    const char *tag = "MIC_MID";
                    uint8_t sev = T3_EVSEV_NOTICE;
                    if (mev.new_zone == (uint8_t)T3_MIC_ZONE_LOW) {
                        tag = "MIC_LOW";
                        sev = T3_EVSEV_INFO;
                    } else if (mev.new_zone == (uint8_t)T3_MIC_ZONE_HIGH) {
                        tag = "MIC_HIGH";
                        sev = T3_EVSEV_WARN;
                    }
                    t3_sampler_log_event(sev, T3_EVSRC_MIC, tag,
                                               (int32_t)mev.level_dbrel, mev.bound_dbrel);
                }
            }
        }

        /* 1d. v0.5.1: 25 Hz (40 ms drift-free) SC7A20 attitude update ONLY while PAGE_ATT visible */
        uint8_t att_view_on = (s_att.flags & T3_ATT_F_VIEW_ACTIVE) ? 1U : 0U;
        if (att_view_on && (uint32_t)(now_ms - last_att_ms) >= 40U) {
            last_att_ms += 40U;
            if ((uint32_t)(now_ms - last_att_ms) >= 40U) {
                last_att_ms = now_ms;
            }
            t3_accel_sample_t acc;
            int acc_ok = 0;
            if (s_vib.enabled) {
                os_mutex_pend(&s_snap_mutex, 0);
                if (s_vib_has_mean) {
                    acc.valid = 1;
                    acc.ax = s_vib_last_mean.ax;
                    acc.ay = s_vib_last_mean.ay;
                    acc.az = s_vib_last_mean.az;
                    acc_ok = 1;
                }
                os_mutex_post(&s_snap_mutex);
            } else {
                acc_ok = (t3_bsp_read_sc7a20(&acc) == 0 && acc.valid);
            }
            os_mutex_pend(&s_snap_mutex, 0);
            if (acc_ok) {
                int16_t cx = acc.ax, cy = acc.ay, cz = acc.az;
                t3_att_apply_cal(&s_acc_cal, acc.ax, acc.ay, acc.az, &cx, &cy, &cz);
                s_snap.accel_valid = 1;
                s_snap.accel_x     = cx;
                s_snap.accel_y     = cy;
                s_snap.accel_z     = cz;
                t3_att_update(&s_att, cx, cy, cz, s_att.rot_deg, 40U, 1U);
            } else {
                t3_att_set_invalid(&s_att);
            }
            os_mutex_post(&s_snap_mutex);
        }

        /* 2. 10 Hz (100 ms drift-free cadence) USB D+/D-, NTC, and D9 [HID] attach check */
        if ((uint32_t)(now_ms - last_aux_ms) >= 100U) {
            last_aux_ms += 100U;
            if ((uint32_t)(now_ms - last_aux_ms) >= 100U) {
                last_aux_ms = now_ms;
            }
            s32 dp_mv = 0, dm_mv = 0;
            s16 ntc_dc = 0;
            t3_bsp_read_usb_dp_dm(&dp_mv, &dm_mv);
            int ntc_rc = t3_bsp_read_ntc_deci_c(&ntc_dc);
            /* D9: usb_otg_online(0) == SLAVE_MODE detects an enumerated USB data host on [HID]
             * (charger-only power without a USB data host stays DISCONN/IDLE under TCFG_OTG_MODE=OTG_SLAVE_MODE). */
            uint8_t hid_att = (usb_otg_online(0) == SLAVE_MODE) ? 1U : 0U;
            uint8_t hid_live = 0U;
            os_mutex_pend(&s_snap_mutex, 0);
            s_snap.dp_uv       = dp_mv * 1000;
            s_snap.dm_uv       = dm_mv * 1000;
            s_snap.temp_valid  = (ntc_rc == 0) ? 1U : 0U;
            s_snap.temp_deci_c = (ntc_rc == 0) ? ntc_dc : 0;
            int32_t usb_raw[3] = {
                dp_mv,
                dm_mv,
                (ntc_rc == 0) ? (int32_t)ntc_dc : (int32_t)T3_HIST_TEMP_INVALID
            };
            os_mutex_pend(&s_graph_mutex, 0);
            vGraphCascadePush(&s_cas_usb, usb_raw);
            os_mutex_post(&s_graph_mutex);
            int hid_fired = t3_hid_adv_step(&s_hid_adv, &s_adv, &s_popup,
                                            hid_att, now_ms, &hid_live);
            if (hid_fired) {
                s_adv_seq++;
            }
            os_mutex_post(&s_snap_mutex);
            if (hid_fired) {
                t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "USB_HID_ADV",
                                     (int32_t)hid_live, 0);
            }
        }

        /* 2b. Zero-jitter standalone logger staging (32-slot RAM ring only; zero flash I/O) */
        if (s_fs_ready && s_fs.log_active) {
            uint64_t l_ts  = 0ULL;
            uint8_t  l_syn = 0U;
            time_now_locked(&l_ts, &l_syn);
            os_mutex_pend(&s_snap_mutex, 0);
            uint8_t l_ina_ok = s_snap.ina_valid;
            int32_t l_v_uv   = s_snap.vbus_uv;
            int32_t l_i_ua   = s_snap.ibus_ua;
            int64_t l_p_uw   = s_snap.power_uw;
            uint8_t l_tmp_ok = s_snap.temp_valid;
            int16_t l_tmp_dc = s_snap.temp_deci_c;
            uint8_t l_i_dir  = i_dir_locked();
            os_mutex_post(&s_snap_mutex);
            /* Records on flash cannot be corrected later: wait until the direction is settled. */
            if (l_i_dir != T3_I_DIR_PENDING) {
                t3_fs_sampler_tick(&s_fs, now_ms, l_ts, l_syn,
                                   l_ina_ok, l_v_uv, l_i_ua, l_p_uw,
                                   l_tmp_ok, l_tmp_dc, (l_i_dir == T3_I_DIR_FALLBACK) ? 1U : 0U);
            }
        }

        /* 3. 5 Hz (200 ms drift-free cadence) history ring buffer + SC7A20 (R1-15, R2-03) */
        if ((uint32_t)(now_ms - last_hist_ms) >= 200U) {
            last_hist_ms += 200U;
            if ((uint32_t)(now_ms - last_hist_ms) >= 200U) {
                last_hist_ms = now_ms;
            }
            t3_accel_sample_t acc;
            int acc_ok = 0;
            if (att_view_on) {
                /* Already refreshed at 25 Hz in step 1d; skip duplicate I2C read */
                os_mutex_pend(&s_snap_mutex, 0);
                if (s_snap.accel_valid) {
                    acc.valid = 1;
                    acc.ax = s_snap.accel_x;
                    acc.ay = s_snap.accel_y;
                    acc.az = s_snap.accel_z;
                    acc_ok = 1;
                }
                os_mutex_post(&s_snap_mutex);
            } else if (s_vib.enabled) {
                /* V04-03: feed auto-rotation from drained FIFO batch mean; skip separate read */
                os_mutex_pend(&s_snap_mutex, 0);
                if (s_vib_has_mean) {
                    acc.valid = 1;
                    acc.ax = s_vib_last_mean.ax;
                    acc.ay = s_vib_last_mean.ay;
                    acc.az = s_vib_last_mean.az;
                    acc_ok = 1;
                }
                os_mutex_post(&s_snap_mutex);
            } else {
                acc_ok = (t3_bsp_read_sc7a20(&acc) == 0 && acc.valid);
            }

            uint16_t ui_rot = 0U;
            (void)t3_ui_get_rotation(NULL, &ui_rot);

            os_mutex_pend(&s_snap_mutex, 0);
            if (acc_ok) {
                int16_t cx = acc.ax, cy = acc.ay, cz = acc.az;
                if (!att_view_on) {
                    /* Step 1d already calibrated s_snap.accel_* when att_view_on == 1 */
                    t3_att_apply_cal(&s_acc_cal, acc.ax, acc.ay, acc.az, &cx, &cy, &cz);
                }
                s_snap.accel_valid = 1;
                s_snap.accel_x     = cx;
                s_snap.accel_y     = cy;
                s_snap.accel_z     = cz;
                if (!att_view_on) {
                    t3_att_update(&s_att, cx, cy, cz, ui_rot, 200U, 0U);
                }
                int cand = classify_accel_deg(cx, cy);
                if (cand >= 0) {
                    if ((uint16_t)cand == s_rot_cand_deg) {
                        if (s_rot_cand_ticks < 10) s_rot_cand_ticks++;
                    } else {
                        s_rot_cand_deg   = (uint16_t)cand;
                        s_rot_cand_ticks = 1;
                    }
                    if (s_rot_cand_ticks >= 3) { /* 600 ms stable */
                        s_snap.auto_rot_deg = s_rot_cand_deg;
                    }
                }
            } else if (!att_view_on) {
                t3_att_set_invalid(&s_att);
            }
            os_mutex_post(&s_snap_mutex);
        }

        /* 4. 2 Hz (500 ms drift-free cadence) Barometer / Altimeter (R1-15, R2-03) */
        if ((uint32_t)(now_ms - last_baro_ms) >= 500U) {
            last_baro_ms += 500U;
            if ((uint32_t)(now_ms - last_baro_ms) >= 500U) {
                last_baro_ms = now_ms;
            }
            sampler_board_guard(now_ms);
            t3_baro_sample_t baro;
            if (t3_bsp_read_baro(&baro, s_sea_level_pa) == 0 && baro.valid && baro.pressure_pa > 0U) {
                os_mutex_pend(&s_snap_mutex, 0);
                s_snap.baro_valid     = 1;
                s_snap.baro_is_ens220 = baro.is_ens220;
                s_snap.pressure_pa    = baro.pressure_pa;
                s_snap.baro_temp_cc   = baro.temp_centi_c;
                s_snap.altitude_dm    = baro.altitude_dm;
                s_snap.sea_level_pa   = s_sea_level_pa;
                os_mutex_post(&s_snap_mutex);
            }
        }

        /* 4b. 1 Hz (1000 ms drift-free cadence) P2 free-heap & floor sampling */
        if ((uint32_t)(now_ms - last_mem_ms) >= 1000U) {
            last_mem_ms += 1000U;
            if ((uint32_t)(now_ms - last_mem_ms) >= 1000U) {
                last_mem_ms = now_ms;
            }
            uint32_t hf = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
            uint32_t pf = 0U, pm = 0U;
            sampler_read_port_heap(&pf, &pm);
            uint32_t ht = (uint32_t)memory_get_size(P_MEMORY_TOTAL);
            sampler_mem_record(hf, pf, pm, 0U);
            os_mutex_pend(&s_snap_mutex, 0);
            s_snap.heap_total_b = ht;
            s_snap.heap_free_b  = hf;
            t3_mem_sample_update(hf, &s_snap.heap_min_free_sampled);
            os_mutex_post(&s_snap_mutex);
        }

        /* 5. On-demand ripple capture (cached for 200 ms) */
        if (s_req_ripple) {
            s_req_ripple = 0;
            if ((now_ms - s_last_ripple_ms) > 200U || !s_snap.ripple_valid) {
                u32 vpp_mv = 0, freq_hz = 0;
                if (t3_bsp_capture_ripple(s_ripple_buf, 256, &vpp_mv, &freq_hz) == 0) {
                    s_last_ripple_ms = now_ms;
                    os_mutex_pend(&s_snap_mutex, 0);
                    s_snap.ripple_valid   = 1;
                    s_snap.ripple_vpp_uv  = vpp_mv * 1000U;
                    s_snap.ripple_freq_hz = freq_hz;
                    os_mutex_post(&s_snap_mutex);
                }
            }
        }

        /* 6. P0 time-bounded I2C stress batch (<= 3000 us per 10 ms tick, V04-11) */
        if ((uint32_t)(now_ms - last_stress_ms) >= 10U) {
            last_stress_ms += 10U;
            if ((uint32_t)(now_ms - last_stress_ms) >= 10U) {
                last_stress_ms = now_ms;
            }
            sampler_i2c_stress_step();
        }

        /* R1-12 / P3-B1: track worst-case loop duration in ms & us */
        int loop_du = jiffies_usec2offset(loop_start_us, jiffies_usec());
        t3_stack_mark_sp(T3_TASK_SAMPLER);
        uint32_t loop_us = (loop_du > 0 && loop_du < 60000000) ? (uint32_t)loop_du : 0U;
        uint32_t loop_ms = (loop_us + 500U) / 1000U;
        if (loop_ms > s_snap.max_loop_ms && loop_ms < 60000U) {
            os_mutex_pend(&s_snap_mutex, 0);
            if (loop_ms > s_snap.max_loop_ms) {
                s_snap.max_loop_ms = (uint16_t)loop_ms;
            }
            os_mutex_post(&s_snap_mutex);
        }

        /* P3 / C3 / B1 / M2:
         * - <= 100 Hz: always sleep 1 OS tick (10 ms) so VIB FIFO, ATT & HIST stay full-rate;
         *   slow INA rates (10..50 Hz) are gated separately in step 1 above.
         * - > 100 Hz: wait on usr_timer ISR sem, forcing os_time_dly(1) whenever loop_us >= period/2
         *   or after T3_SAMP_MAX_NB_STREAK consecutive non-blocking pends so UI/BLE/SCPI/WDT never starve. */
        if (active_rate_hz > 100U && s_usr_tmr_id != 0U) {
            uint32_t per_us = (uint32_t)ina_per_ms * 1000U;
            os_mutex_pend(&s_snap_mutex, 0);
            int must_yield = t3_samp_pace_should_yield(&s_pace, loop_us, per_us, prev_nonblock);
            os_mutex_post(&s_snap_mutex);
            if (must_yield) {
                os_time_dly(1);
                os_sem_set(&s_sampler_sem, 0);
                prev_nonblock = 0U;
            } else {
                unsigned long pend_t0 = jiffies_usec();
                (void)os_sem_pend(&s_sampler_sem, 10);
                int pend_du = jiffies_usec2offset(pend_t0, jiffies_usec());
                os_sem_set(&s_sampler_sem, 0);
                prev_nonblock = (pend_du >= 0 && pend_du < 50) ? 1U : 0U;
            }
        } else {
            if (loop_us > s_pace.max_loop_us) {
                os_mutex_pend(&s_snap_mutex, 0);
                if (loop_us > s_pace.max_loop_us) {
                    s_pace.max_loop_us = loop_us;
                }
                os_mutex_post(&s_snap_mutex);
            }
            prev_nonblock = 0U;
            os_time_dly(1);
        }
    }
}

static void sampler_task_entry(void *priv)
{
    volatile uint32_t anchor = 0U;
    t3_stack_task_register(T3_TASK_SAMPLER, (uintptr_t)&anchor);
    __asm__ volatile("" ::: "memory");
    sampler_task(priv);
}

static uint8_t help_diag_cb(void *ctx)   { (void)ctx; return t3_sampler_diag_is_unlocked(); }
static void    help_lock_cb(void *ctx)   { os_mutex_pend((OS_MUTEX *)ctx, 0); }
static void    help_unlock_cb(void *ctx) { os_mutex_post((OS_MUTEX *)ctx); }

int t3_sampler_start(void)
{
    memset(&s_snap, 0, sizeof(s_snap));
    sampler_graphs_init();
    spin_lock_init(&s_time_lock);
    spin_lock_init(&s_mem_lock);
    spin_lock_init(&s_evlog_lock);
    t3_mem_probe_register(sampler_mem_probe_cb);
    t3_stack_set_os_ops(&s_br35_stack_ops);
    t3_time_init(&s_time, t3_now_ms());
    t3_evlog_init(&s_evlog, evlog_lock_cb, evlog_unlock_cb, NULL);
    t3_vib_init(&s_vib);
    t3_mic_init(&s_mic);
    t3_att_init(&s_att);
    s_evlog_ready = 1U;
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "BOOT", 0, 0);
    os_mutex_create(&s_snap_mutex);
    os_mutex_create(&s_graph_mutex);
    os_mutex_create(&s_cfg_mutex);
    os_mutex_create(&s_fs_mutex);
    os_mutex_create(&s_help_mutex);
    os_mutex_create(&s_ota_mutex);
    spin_lock_init(&s_fs_lock);
    spin_lock_init(&s_acl_lock);
    t3_fs_init(&s_fs, &s_bsp_fs_ops, NULL);
    s_fs_ready = 1U;
    t3_ble_acl_init(&s_ble_acl, &s_fs, &s_acl_ops, NULL);
    s_acl_ready = 1U;
    (void)t3_help_init(help_diag_cb, help_lock_cb, help_unlock_cb, &s_help_mutex);
    os_sem_create(&s_sampler_sem, 0);
    return task_create(sampler_task_entry, NULL, "t3_sampler");
}

void t3_sampler_fs_boot_init(void)
{
    if (!s_fs_ready) return;
    os_mutex_pend(&s_fs_mutex, 0);
    (void)t3_fs_boot_mount(&s_fs);
    t3_ota_remove_leftover(&s_fs);
    os_mutex_post(&s_fs_mutex);
    if (s_acl_ready && s_fs.mounted) {
        (void)t3_ble_acl_load(&s_ble_acl);
    }
    if (s_fs.mounted) {
        t3_ui_cfg_t cfg;
        os_mutex_pend(&s_fs_mutex, 0);
        int rc = t3_ui_cfg_load(&s_fs, &cfg);
        os_mutex_post(&s_fs_mutex);
        if (rc == 0) {
            (void)t3_ui_set_theme(cfg.theme, T3_UI_SRC_BOOT);
            (void)t3_ui_set_home_layout(cfg.home, T3_UI_SRC_BOOT);
            (void)t3_ui_set_units(cfg.units, T3_UI_SRC_BOOT);
        }
    }
}

static t3_ui_save_t s_ui_save;

void t3_sampler_ui_cfg_changed(void)
{
    t3_ui_save_changed(&s_ui_save);
}

static void ui_cfg_save_tick(uint32_t now_ms)
{
    if (!t3_ui_save_due(&s_ui_save, now_ms)) return;
    t3_ui_cfg_t cfg = { t3_ui_get_theme(), T3_HOME_DEFAULT, t3_ui_get_units() };
    (void)t3_ui_get_home_layout(&cfg.home);
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_ui_cfg_save(&s_fs, &cfg);
    os_mutex_post(&s_fs_mutex);
    if (t3_ui_save_done(&s_ui_save, rc == 0, t3_now_ms())) {
        t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "CFG_UI_ERR", rc, (int32_t)s_ui_save.fails);
    }
}

int t3_sampler_ble_acl_on_connect(uint8_t addr_type, const uint8_t peer_le6[6])
{
    if (!s_acl_ready) return 0;
    return t3_ble_acl_on_connect(&s_ble_acl, addr_type, peer_le6);
}

void t3_sampler_ble_acl_on_disconnect(void)
{
    if (!s_acl_ready) return;
    t3_ble_acl_on_disconnect(&s_ble_acl);
}

uint8_t t3_sampler_ble_acl_is_enabled(void)
{
    if (!s_acl_ready) return 0U;
    return t3_ble_acl_is_enabled(&s_ble_acl);
}

void t3_sampler_ble_acl_clear_local(void)
{
    if (!s_acl_ready) return;
    (void)t3_ble_acl_clear(&s_ble_acl);
    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "BLE_ACL_CLR", 0, 1);
}

void t3_sampler_fs_flush_tick(uint32_t now_ms)
{
    if (!s_fs_ready || !s_fs.mounted) return;
    ui_cfg_save_tick(now_ms);
    if (s_fs.meas_head == s_fs.meas_tail && s_fs.ev_head == s_fs.ev_tail) {
        return;
    }
    os_mutex_pend(&s_fs_mutex, 0);
    (void)t3_fs_flush(&s_fs, now_ms, 0U);
    os_mutex_post(&s_fs_mutex);
}

void t3_sampler_log_event(uint8_t sev, uint8_t src, const char *tag, int32_t v1, int32_t v2)
{
    if (!s_evlog_ready) return;
    uint64_t ts_ms = 0ULL;
    uint8_t  synced = 0U;
    time_now_locked(&ts_ms, &synced);
    (void)t3_evlog_push(&s_evlog, ts_ms, synced, sev, src, tag, v1, v2);
    if (s_fs_ready && s_fs.events_enabled) {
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
        t3_fs_stage_event(&s_fs, &mev);
    }
}

int t3_sampler_evlog_peek(t3_evlog_entry_t *out, t3_evlog_peek_tok_t *tok)
{
    if (!s_evlog_ready) return 0;
    return t3_evlog_peek(&s_evlog, out, tok);
}

void t3_sampler_evlog_consume(const t3_evlog_peek_tok_t *tok, uint8_t delivered)
{
    if (!s_evlog_ready) return;
    t3_evlog_consume(&s_evlog, tok, delivered);
}

int t3_sampler_get_snapshot(t3_meas_snapshot_t *out)
{
    if (!out) return -1;
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_snap;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

const t3_meas_snapshot_t *t3_sampler_snap_acquire(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    return &s_snap;
}

void t3_sampler_snap_release(void)
{
    os_mutex_post(&s_snap_mutex);
}

uint16_t t3_sampler_get_avg_count(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t avg = s_snap.ina_avg_count;
    os_mutex_post(&s_snap_mutex);
    return avg;
}

void t3_sampler_get_ui_diag(uint32_t *out_ts_ms, uint16_t *out_max_loop_ms)
{
    os_mutex_pend(&s_snap_mutex, 0);
    if (out_ts_ms)       *out_ts_ms       = s_snap.timestamp_ms;
    if (out_max_loop_ms) *out_max_loop_ms = s_snap.max_loop_ms;
    os_mutex_post(&s_snap_mutex);
}

uint8_t t3_sampler_is_time_synced(void)
{
    spin_lock(&s_time_lock);
    uint8_t synced = s_time.synced;
    spin_unlock(&s_time_lock);
    return synced;
}

void t3_sampler_query_graph(t3_graph_grp_t grp, uint32_t win_ms,
                            const uint8_t *ch_list, uint8_t num_ch,
                            graph_val_cache_t *cache)
{
    if (!cache || cache->u8Held != 0U) return;
    const graph_cascade_t *cas = &s_cas_pwr;
    if (grp == T3_GRAPH_GRP_USB)      cas = &s_cas_usb;
    else if (grp == T3_GRAPH_GRP_VIB) cas = &s_cas_vib;
    else if (grp == T3_GRAPH_GRP_MIC) cas = &s_cas_mic;

    /* Slice into 16-column chunks so s_graph_mutex hold stays <= 2 ms even at 500 Hz 12 s. */
    uint16_t cols = cache->u16Cols;
    for (uint16_t c0 = 0U; c0 < cols; c0 = (uint16_t)(c0 + 16U)) {
        uint16_t cn = (uint16_t)((cols - c0 < 16U) ? (cols - c0) : 16U);
        os_mutex_pend(&s_graph_mutex, 0);
        vGraphCascadeQuerySlice(cas, win_ms, ch_list, num_ch, c0, cn, cache);
        os_mutex_post(&s_graph_mutex);
    }
}

static int ops_trace_get_status(void *ctx, uint32_t *out_count, uint32_t *out_cap,
                                uint16_t *out_rate_hz, uint32_t *out_span_ms)
{
    (void)ctx;
    os_mutex_pend(&s_graph_mutex, 0);
    uint32_t cnt  = s_cas_pwr.u32T1Count;
    uint32_t cap  = s_cas_pwr.sCfg.u32T1Cap;
    uint16_t rate = s_cas_pwr.u16ActiveRate_hz;
    os_mutex_post(&s_graph_mutex);
    if (out_count)   *out_count   = cnt;
    if (out_cap)     *out_cap     = cap;
    if (out_rate_hz) *out_rate_hz = rate;
    if (out_span_ms) *out_span_ms = (rate > 0U) ? ((cnt * 1000U) / (uint32_t)rate) : 0U;
    return 0;
}

static int ops_trace_read_raw(void *ctx, uint32_t oldest_idx,
                              int32_t *out_v_mv, int32_t *out_i_ma)
{
    (void)ctx;
    int32_t vals[graphCASCADE_MAX_CH];
    uint8_t mask = 0U;
    os_mutex_pend(&s_graph_mutex, 0);
    bool ok = bGraphCascadeReadRaw(&s_cas_pwr, oldest_idx, vals, &mask);
    os_mutex_post(&s_graph_mutex);
    if (!ok) return -1;
    if (out_v_mv) *out_v_mv = vals[0];
    if (out_i_ma) *out_i_ma = vals[1];
    return 0;
}

int t3_sampler_get_ripple_wave(uint16_t out256[256], uint32_t *vpp_uv, uint32_t *freq_hz)
{
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t ok = s_snap.ripple_valid;
    if (ok && out256) {
        memcpy(out256, s_ripple_buf, sizeof(s_ripple_buf));
    }
    if (vpp_uv)  *vpp_uv  = t3_ripple_cal_apply_uv(s_snap.ripple_vpp_uv, &s_ripp_cal);
    if (freq_hz) *freq_hz = s_snap.ripple_freq_hz;
    os_mutex_post(&s_snap_mutex);
    return ok ? 0 : -1;
}

void t3_sampler_reset_accumulators(void) { s_req_reset_acc = 1; }
void t3_sampler_zero_current(void)       { s_req_zero_curr = 1; }
void t3_sampler_zero_altitude(void)      { s_req_zero_alt  = 1; }
int t3_sampler_set_avg_count(uint16_t avg_count, uint8_t src)
{
    if (t3_ina_avg_code(avg_count) < 0) return -222;
    uint8_t changed = 0U;
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_ina_check_rate_compat(s_samp_rate_hz, avg_count,
                                      s_ina_vbus_ct_us, s_ina_vshunt_ct_us);
    if (rc == 0) {
        uint16_t prev_avg = s_req_set_ina_cfg
                                ? s_pending_avg
                                : (s_snap.ina_avg_count ? s_snap.ina_avg_count : T3_INA_AVG_DEF);
        if (prev_avg != avg_count) changed = 1U;
        s_pending_avg     = avg_count;
        s_req_set_ina_cfg = 1U;
    }
    os_mutex_post(&s_snap_mutex);
    if (rc == 0 && changed) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_AVG",
                             (int32_t)avg_count, (int32_t)src);
    }
    return rc;
}

int t3_sampler_set_rotation(int16_t deg)
{
    s_diag_rot_active    = 0U;
    s_diag_rot_saved_deg = deg;
    return t3_ui_set_rotation(deg);
}
void t3_sampler_trigger_ripple(void)
{
    s_req_ripple = 1;
    for (int i = 0; i < 4 && s_req_ripple; i++) {
        os_time_dly(1);
    }
}
/* G2: Abort active DIAG jobs and restore persistent DIAG side effects on lock and *RST. */
static void sampler_diag_restore_side_effects(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) {
        s_i2c_stress.abort_req = 1U;
    }
    os_mutex_post(&s_snap_mutex);
    t3_ble_scpi_diag_aud_bench_abort();
    t3_audio_diag_set_wake_probe(0U);
    if (s_diag_bl_dirty) {
        s_diag_bl_dirty = 0U;
        t3_bsp_backlight_set(100U);
    }
    if (s_diag_preg_dirty) {
        s_diag_preg_dirty = 0U;
        t3_bsp_audio_set_0db_en(0U);
    }
    if (s_diag_i2c_mode_dirty) {
        s_diag_i2c_mode_dirty = 0U;
        (void)t3_bsp_i2c_set_mode(0U, 0U /* SOFT */, 100U);
        if (t3_bsp_i2c_set_mode(1U, 1U /* HW0 */, 400U) != 0 ||
            t3_bsp_i2c_probe(1U, T3_INA226_ADDR) != 0) {
            (void)t3_bsp_i2c_set_mode(1U, 0U /* SOFT */, 100U);
        }
        os_mutex_pend(&s_snap_mutex, 0);
        s_i2c_idle_ina_us_sum = 0;
        s_i2c_idle_ina_cnt    = 0;
        os_mutex_post(&s_snap_mutex);
    }
    if (s_diag_rot_active) {
        s_diag_rot_active = 0U;
        (void)t3_ui_set_rotation(s_diag_rot_saved_deg);
    }
}

static volatile uint8_t s_ota_vfy_run = 0U;
static void ota_verify_task_kill(void);

void t3_sampler_reset_defaults(void)
{
    s_req_reset_acc = 1;
    /* P3-02: synchronous hard-abort owned by higher-priority t3_audio (does not depend on
     * t3_scpi's 6E400005 pump, which is blocked in *RST) + disarm REC ARM with reason=RST. */
    t3_audio_cap_hard_abort();
    t3_ui_disarm_rec_reason((uint8_t)T3_REC_ARM_REASON_RST);
    t3_ui_disarm_ota();
    s_ota.cancel = 1U;
    while (s_ota_vfy_run) os_time_dly(1);
    ota_verify_task_kill();
    os_mutex_pend(&s_ota_mutex, 0);
    (void)t3_ota_abort(&s_ota);
    os_mutex_post(&s_ota_mutex);
    for (int i = 0; i < 30 && t3_audio_cap_is_active(); i++) {
        os_time_dly(1);
    }
    if (t3_audio_cap_is_active()) {
        t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_CAP_ERR", 1, 0);
    }

    /* P1-06 / P3-02: serialize volatile MIC reset through s_cfg_mutex-guarded setters and
     * log any unexpected failure so a broken lock can never silently leave MIC ON. */
    t3_mic_state_t cur;
    t3_sampler_mic_get_info(&cur);
    int rc;
    if (cur.enabled) {
        rc = t3_sampler_mic_set_state(0U, T3_CFG_SRC_SCPI);
        if (rc != 0) t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_MIC_ERR", rc, 1);
    }
    if (cur.sample_rate != T3_MIC_DEFAULT_SRATE) {
        rc = t3_sampler_mic_set_srate((int32_t)T3_MIC_DEFAULT_SRATE, T3_CFG_SRC_SCPI);
        if (rc != 0) t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_MIC_ERR", rc, 2);
    }
    if (cur.dcc != T3_MIC_DEFAULT_DCC) {
        rc = t3_sampler_mic_set_dcc((int32_t)T3_MIC_DEFAULT_DCC, T3_CFG_SRC_SCPI);
        if (rc != 0) t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_MIC_ERR", rc, 3);
    }
    if (cur.fft_size != T3_MIC_DEFAULT_FFT_SIZE) {
        rc = t3_sampler_mic_set_fft_size((int32_t)T3_MIC_DEFAULT_FFT_SIZE, T3_CFG_SRC_SCPI);
        if (rc != 0) t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_MIC_ERR", rc, 4);
    }
    if (cur.fft_window != T3_MIC_DEFAULT_FFT_WIN) {
        rc = t3_sampler_mic_set_fft_window(T3_MIC_DEFAULT_FFT_WIN, T3_CFG_SRC_SCPI);
        if (rc != 0) t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "RST_MIC_ERR", rc, 5);
    }
    t3_audio_invalidate_fft();
    /* P3 / C3, C4 & C5: *RST restores RATE=100 Hz, AVG=4, CTIMe=1100/1100, dead-band=1.00 mA */
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t rt_changed = (s_samp_rate_hz != T3_SAMP_RATE_DEF_HZ) ? 1U : 0U;
    s_samp_rate_hz      = T3_SAMP_RATE_DEF_HZ;
    if (rt_changed) s_req_set_samp_rate = 1U;
    uint16_t prev_avg = s_req_set_ina_cfg
                            ? s_pending_avg
                            : (s_snap.ina_avg_count ? s_snap.ina_avg_count : T3_INA_AVG_DEF);
    uint8_t avg_changed = (prev_avg != T3_INA_AVG_DEF) ? 1U : 0U;
    uint8_t ct_changed = (s_ina_vbus_ct_us != T3_INA_CT_DEF_US ||
                          s_ina_vshunt_ct_us != T3_INA_CT_DEF_US) ? 1U : 0U;
    s_ina_vbus_ct_us   = T3_INA_CT_DEF_US;
    s_ina_vshunt_ct_us = T3_INA_CT_DEF_US;
    s_pending_avg      = T3_INA_AVG_DEF;
    s_req_set_ina_cfg  = 1U;
    uint16_t prev_db   = s_curr_db.deadband_ua;
    t3_curr_db_init(&s_curr_db);
    os_mutex_post(&s_snap_mutex);
    if (rt_changed) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_SAMP_RT",
                             (int32_t)T3_SAMP_RATE_DEF_HZ, 0);
    }
    if (avg_changed) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_AVG",
                             (int32_t)T3_INA_AVG_DEF, 0);
    }
    if (ct_changed) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_AVG_CT",
                             (int32_t)T3_INA_CT_DEF_US, (int32_t)T3_INA_CT_DEF_US);
    }
    if (prev_db != T3_CURR_DEADBAND_DEF_UA) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_I_DB",
                             (int32_t)T3_CURR_DEADBAND_DEF_UA, 0);
    }
    t3_sampler_att_zero_clear();
    t3_sampler_popup_clear(1U);
    /* P2b / D10 / G2: *RST clears runtime diagnostic unlock, aborts active stress/bench/probe,
     * restores persistent DIAG side effects, clears advisory popup, and resets debug level to 0. */
    sampler_diag_restore_side_effects();
    if (s_diag_unlocked) {
        s_diag_unlocked = 0U;
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "DIAG_MODE", 0, 1);
    }
    /* P4 / D12: *RST clears explicit remote touch lock (auto-locks already aborted above) */
    if (s_rem_locked) {
        s_rem_locked = 0U;
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK", 0, (int32_t)T3_LOCK_SRC_RST);
    }
    os_mutex_pend(&s_snap_mutex, 0);
    t3_adv_clear(&s_adv);
    s_adv_seq++;
    os_mutex_post(&s_snap_mutex);
    if (g_t3_dbg_level != (uint8_t)T3_DBG_OFF) {
        g_t3_dbg_level = (uint8_t)T3_DBG_OFF;
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_DBG_LVL", 0, 1);
    }
    if (s_fs_ready && (s_fs.log_active || s_fs.events_enabled)) {
        os_mutex_pend(&s_fs_mutex, 0);
        t3_fs_log_on_rst(&s_fs, t3_now_ms());
        os_mutex_post(&s_fs_mutex);
    }
}

void t3_sampler_att_set_view(uint8_t active, uint16_t rot_deg)
{
    os_mutex_pend(&s_snap_mutex, 0);
    if (active) {
        s_att.flags |= T3_ATT_F_VIEW_ACTIVE;
    } else {
        s_att.flags &= (uint8_t)~T3_ATT_F_VIEW_ACTIVE;
    }
    if (s_att.rot_deg != rot_deg) {
        s_att.rot_deg = rot_deg;
        s_att.flags &= (uint8_t)~(T3_ATT_F_SEEDED | T3_ATT_F_TARE_ACTIVE);
        s_att.g0_x = s_att.g0_y = s_att.g0_z = 0;
        s_att.tare_pitch_cdeg = s_att.tare_roll_cdeg = 0;
    }
    os_mutex_post(&s_snap_mutex);
}

int t3_sampler_att_get(t3_att_state_t *out)
{
    if (!out) return -1;
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_att;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

int t3_sampler_att_zero(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_att_zero(&s_att);
    os_mutex_post(&s_snap_mutex);
    return rc;
}

void t3_sampler_att_zero_clear(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    t3_att_zero_clear(&s_att);
    os_mutex_post(&s_snap_mutex);
}

int t3_sampler_popup_show(const char *text, int32_t seconds, int32_t vib_ms)
{
    uint32_t now_ms = t3_now_ms();
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_popup_show(&s_popup, text, seconds, vib_ms, now_ms);
    if (rc == 0) {
        /* C2: active DISPlay:TEXT operator popup immediately pre-empts any advisory */
        t3_adv_clear(&s_adv);
        s_adv_seq++;
        s_popup_seq++;
        if (vib_ms > 0) {
            s_popup_pending_vib_ms = (uint16_t)vib_ms;
        }
    }
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "POPUP_SHOW", seconds, vib_ms);
    }
    return rc;
}

int t3_sampler_popup_get_status(uint8_t *active, uint16_t *rem_s, uint8_t *ack)
{
    uint32_t now_ms = t3_now_ms();
    uint16_t go_vib = 0U;
    int fired_go = 0;
    os_mutex_pend(&s_snap_mutex, 0);
    fired_go = t3_popup_tick(&s_popup, now_ms, &go_vib);
    if (fired_go) {
        s_popup_seq++;
        if (go_vib > 0U) s_popup_pending_vib_ms = go_vib;
    }
    if (active) *active = s_popup.active;
    if (rem_s)  *rem_s  = t3_popup_rem_s(&s_popup, now_ms);
    if (ack)    *ack    = s_popup.ack;
    os_mutex_post(&s_snap_mutex);
    if (fired_go) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "POPUP_GO", (int32_t)go_vib, 0);
    }
    return 0;
}

int t3_sampler_popup_get_ui(t3_popup_state_t *out, uint32_t *out_seq, uint16_t *out_rem_s,
                            uint16_t *out_pending_vib_ms)
{
    uint32_t now_ms = t3_now_ms();
    uint16_t go_vib = 0U;
    int fired_go = 0;
    os_mutex_pend(&s_snap_mutex, 0);
    fired_go = t3_popup_tick(&s_popup, now_ms, &go_vib);
    if (fired_go) {
        s_popup_seq++;
        if (go_vib > 0U) s_popup_pending_vib_ms = go_vib;
    }
    if (out) *out = s_popup;
    if (out_seq) *out_seq = s_popup_seq;
    if (out_rem_s) *out_rem_s = t3_popup_rem_s(&s_popup, now_ms);
    if (out_pending_vib_ms) {
        *out_pending_vib_ms = s_popup_pending_vib_ms;
        s_popup_pending_vib_ms = 0U;
    }
    os_mutex_post(&s_snap_mutex);
    if (fired_go) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "POPUP_GO", (int32_t)go_vib, 0);
    }
    return 0;
}

int t3_sampler_popup_ack(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    int consumed = t3_popup_ack(&s_popup);
    if (consumed) {
        s_popup_seq++;
        s_popup_pending_vib_ms = 0U;
    }
    os_mutex_post(&s_snap_mutex);
    if (consumed) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "POPUP_ACK", 0, 0);
    }
    return consumed;
}

void t3_sampler_popup_clear(uint8_t reset_ack)
{
    os_mutex_pend(&s_snap_mutex, 0);
    int was = t3_popup_clear(&s_popup, reset_ack);
    if (was) {
        s_popup_seq++;
        s_popup_pending_vib_ms = 0U;
    }
    os_mutex_post(&s_snap_mutex);
    if (was) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "POPUP_CLR", (int32_t)reset_ack, 0);
    }
}

uint8_t t3_sampler_diag_is_unlocked(void)
{
    return s_diag_unlocked ? 1U : 0U;
}

uint8_t t3_sampler_get_lock_mask(void)
{
    uint8_t i2c_run = (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) ? 1U : 0U;
    uint8_t aud_cap = t3_audio_cap_is_active() ? 1U : 0U;
    uint8_t aud_bn  = t3_ble_scpi_diag_aud_bench_is_active() ? 1U : 0U;
    return t3_lock_eval(s_rem_locked ? 1U : 0U, i2c_run, aud_cap, aud_bn);
}

int t3_sampler_set_remote_lock(uint8_t locked, uint8_t src)
{
    uint8_t want = locked ? 1U : 0U;
    uint8_t prev = s_rem_locked;
    s_rem_locked = want;
    if (want != prev) {
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK",
                             (int32_t)want, (int32_t)src);
    }
    return 0;
}

void t3_sampler_on_ble_disconnect(void)
{
    /* Fast, non-blocking path called from btstack disconnect callback (no mutex) */
    s_ota.cancel = 1U; /* unblock any running SYST:OTA:VERify? within <= 20 ms */
    if (s_rem_locked) {
        s_rem_locked = 0U;
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK",
                             0, (int32_t)T3_LOCK_SRC_BLE_DISC);
    }
}

void t3_sampler_lock_on_blocked_input(void)
{
    uint8_t mask = t3_sampler_get_lock_mask();
    if (mask == T3_LOCK_NONE) return;
    uint32_t now_ms = t3_now_ms();
    os_mutex_pend(&s_snap_mutex, 0);
    if (t3_lock_ui_on_blocked(&s_lock_ui, mask, &s_adv, &s_popup, now_ms)) {
        s_adv_seq++;
    }
    os_mutex_post(&s_snap_mutex);
}

int t3_sampler_lock_on_hold_3s(void)
{
    uint8_t mask = t3_sampler_get_lock_mask();
    if (mask == T3_LOCK_NONE) return 0;
    uint32_t now_ms = t3_now_ms();
    uint8_t rem = s_rem_locked ? 1U : 0U;
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_lock_ui_on_hold_3s(mask, &rem, &s_adv, &s_popup, now_ms);
    if (rc > 0) {
        s_adv_seq++;
    }
    os_mutex_post(&s_snap_mutex);
    if (rc == 2) {
        s_rem_locked = 0U;
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "REM_LOCK",
                             0, (int32_t)T3_LOCK_SRC_LOCAL_3S);
    }
    return rc;
}

static int ops_lock_set_remote(void *ctx, uint8_t locked, uint8_t src)
{
    (void)ctx;
    return t3_sampler_set_remote_lock(locked, src);
}

static int ops_lock_get_mask(void *ctx, uint8_t *mask)
{
    (void)ctx;
    if (!mask) return -200;
    *mask = t3_sampler_get_lock_mask();
    return 0;
}

int t3_sampler_adv_show(const char *text, uint32_t dur_ms, uint8_t accent)
{
    uint32_t now_ms = t3_now_ms();
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_adv_show(&s_adv, &s_popup, text, dur_ms, accent, now_ms);
    if (rc == 0) {
        s_adv_seq++;
    }
    os_mutex_post(&s_snap_mutex);
    return rc;
}

int t3_sampler_adv_get_ui(t3_adv_state_t *out, uint32_t *out_seq)
{
    uint32_t now_ms = t3_now_ms();
    os_mutex_pend(&s_snap_mutex, 0);
    if (t3_adv_tick(&s_adv, now_ms)) {
        s_adv_seq++;
    }
    if (out) *out = s_adv;
    if (out_seq) *out_seq = s_adv_seq;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

int t3_sampler_adv_dismiss(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    int consumed = t3_adv_dismiss(&s_adv);
    if (consumed) {
        s_adv_seq++;
    }
    os_mutex_post(&s_snap_mutex);
    return consumed;
}

static int ops_att_get(void *ctx, t3_att_state_t *out) { (void)ctx; return t3_sampler_att_get(out); }
static int ops_att_zero(void *ctx)                     { (void)ctx; return t3_sampler_att_zero(); }
static int ops_att_zero_clear(void *ctx)               { (void)ctx; t3_sampler_att_zero_clear(); return 0; }

static int ops_acc_cal_set(void *ctx, const t3_att_cal_t *cal)
{
    (void)ctx;
    if (!cal) return -200;
    t3_att_cal_t tmp;
    int rc = t3_att_cal_set(&tmp, cal->ox, cal->oy, cal->oz, cal->gx, cal->gy, cal->gz);
    if (rc != 0) return rc;
    uint32_t now_ep = cal_now_epoch_s();
    os_mutex_pend(&s_snap_mutex, 0);
    s_acc_cal       = tmp;
    s_cal_ram_mask |= (uint8_t)T3_NVCAL_MASK_IMU;
    s_cal_imu_ts    = now_ep;
    os_mutex_post(&s_snap_mutex);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_IMU_CAL", 1, 0);
    return 0;
}

static int ops_acc_cal_get(void *ctx, t3_att_cal_t *out)
{
    (void)ctx;
    if (!out) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_acc_cal;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_acc_cal_clear(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    t3_att_cal_init(&s_acc_cal);
    s_cal_ram_mask &= (uint8_t)~T3_NVCAL_MASK_IMU;
    s_cal_imu_ts    = 0U;
    os_mutex_post(&s_snap_mutex);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_IMU_CAL", 0, 0);
    return 0;
}

static int ops_ripp_cal_set(void *ctx, const t3_ripple_cal_t *cal)
{
    (void)ctx;
    if (!cal) return -200;
    t3_ripple_cal_t tmp;
    int rc = t3_ripple_cal_set(&tmp, cal->vpp_gain, cal->vpp_off_mv,
                               cal->f_hp_hz, cal->f_lp_hz);
    if (rc != 0) return rc;
    uint32_t now_ep = cal_now_epoch_s();
    os_mutex_pend(&s_snap_mutex, 0);
    s_ripp_cal      = tmp;
    s_cal_ram_mask |= (uint8_t)T3_NVCAL_MASK_RIPPLE;
    s_cal_ripp_ts   = now_ep;
    os_mutex_post(&s_snap_mutex);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_RIP_CAL", 1, 0);
    return 0;
}

static int ops_ripp_cal_get(void *ctx, t3_ripple_cal_t *out)
{
    (void)ctx;
    if (!out) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_ripp_cal;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_ripp_cal_clear(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    t3_ripple_cal_init(&s_ripp_cal);
    s_cal_ram_mask &= (uint8_t)~T3_NVCAL_MASK_RIPPLE;
    s_cal_ripp_ts   = 0U;
    os_mutex_post(&s_snap_mutex);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_RIP_CAL", 0, 0);
    return 0;
}

static int ops_curr_rev_set(void *ctx, uint8_t mode)
{
    (void)ctx;
    if (mode > T3_I_REV_OFF) return -224;
    uint32_t now_ep = cal_now_epoch_s();
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t old_rev = i_reverse_locked();
    s_trim_cal.i_rev_mode = mode;
    uint8_t rev = i_reverse_locked();
    direction_sync_locked(old_rev);
    s_cal_ram_mask      |= (uint8_t)T3_NVCAL_MASK_TRIM;
    s_cal_trim_ts        = now_ep;
    os_mutex_post(&s_snap_mutex);
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_I_REV", (int32_t)rev, (int32_t)mode);
    return 0;
}

static int ops_curr_rev_get(void *ctx, uint8_t *reverse)
{
    (void)ctx;
    if (!reverse) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *reverse = i_reverse_locked();
    os_mutex_post(&s_snap_mutex);
    return 0;
}

uint8_t t3_sampler_get_curr_rev_mode(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t mode = s_trim_cal.i_rev_mode;
    os_mutex_post(&s_snap_mutex);
    return mode;
}

uint8_t t3_sampler_get_board(void)
{
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t board = s_board;
    os_mutex_post(&s_snap_mutex);
    return board;
}

static int ops_curr_rev_board_get(void *ctx, uint8_t *board, uint8_t *i_dir)
{
    (void)ctx;
    if (!board || !i_dir) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *board = s_board;
    *i_dir = i_dir_locked();
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_curr_rev_auto_get(void *ctx, uint8_t *is_auto)
{
    (void)ctx;
    if (!is_auto) return -200;
    *is_auto = (t3_sampler_get_curr_rev_mode() == T3_I_REV_AUTO) ? 1U : 0U;
    return 0;
}

uint8_t t3_sampler_get_curr_reverse(void)
{
    uint8_t rev = 0U;
    (void)ops_curr_rev_get(NULL, &rev);
    return rev;
}

void t3_sampler_cycle_curr_reverse_local(void)
{
    uint8_t cur  = t3_sampler_get_curr_rev_mode();
    uint8_t mode = (cur == T3_I_REV_AUTO) ? T3_I_REV_ON :
                   (cur == T3_I_REV_ON)   ? T3_I_REV_OFF : T3_I_REV_AUTO;
    uint32_t now_ep = cal_now_epoch_s();
    os_mutex_pend(&s_cfg_mutex, 0);
    int rc = t3_nvcal_save_i_rev_mode(&s_nvcal, mode, now_ep);
    t3_nvcal_status_t pst = s_nvcal.persisted;
    if (rc == 0) (void)ops_curr_rev_set(NULL, mode); /* under s_cfg_mutex, so CAL:STOR cannot save the old direction */
    os_mutex_post(&s_cfg_mutex);
    if (rc != 0) {
        /* Not on flash: keep the old direction so the screen matches what a reboot restores. */
        t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "NVCAL_ERR", rc, 1);
        (void)t3_sampler_adv_show("REVERSE|NOT SAVED", T3_DIAG_ADV_AUTO_MS, 1U);
        return;
    }
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "NVCAL_SAVE",
                         (int32_t)pst.seq, (int32_t)pst.valid_mask);
}

static int ops_cal_store(void *ctx)
{
    (void)ctx;
    t3_att_cal_t    c_imu;
    t3_ripple_cal_t c_ripp;
    t3_trim_cal_t   c_trim;
    uint8_t         mask;
    uint32_t        imu_ts, ripp_ts, trim_ts;

    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    c_imu   = s_acc_cal;
    c_ripp  = s_ripp_cal;
    c_trim  = s_trim_cal;
    mask    = s_cal_ram_mask;
    imu_ts  = s_cal_imu_ts;
    ripp_ts = s_cal_ripp_ts;
    trim_ts = s_cal_trim_ts;
    os_mutex_post(&s_snap_mutex);

    int rc = t3_nvcal_save(&s_nvcal, mask,
                           &c_imu, imu_ts,
                           &c_ripp, ripp_ts,
                           &c_trim, trim_ts);
    t3_nvcal_status_t pst = s_nvcal.persisted;
    os_mutex_post(&s_cfg_mutex);
    if (rc != 0) {
        t3_sampler_log_event(T3_EVSEV_ERR, T3_EVSRC_SYS, "NVCAL_ERR", rc, 1);
        return -200;
    }
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "NVCAL_SAVE",
                         (int32_t)pst.seq, (int32_t)pst.valid_mask);
    return 0;
}

static int ops_cal_load(void *ctx)
{
    (void)ctx;
    return sampler_nvcal_load_apply();
}

static int ops_cal_get_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    t3_nvcal_status_t pst;
    os_mutex_pend(&s_cfg_mutex, 0);
    pst = s_nvcal.persisted;
    os_mutex_post(&s_cfg_mutex);
    return t3_nvcal_format_status(&pst, buf, cap);
}

static int ops_cal_get_oem(void *ctx, uint8_t *out_valid, t3_oem_cal_t *out_cal)
{
    (void)ctx;
    if (!out_valid || !out_cal) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *out_valid = s_oem_cal_valid;
    *out_cal   = s_oem_cal;
    os_mutex_post(&s_snap_mutex);
    return 0;
}
static int ops_popup_show(void *ctx, const char *text, int32_t sec, int32_t vib)
{
    (void)ctx;
    return t3_sampler_popup_show(text, sec, vib);
}
static int ops_popup_get(void *ctx, uint8_t *active, uint16_t *rem_s, uint8_t *ack)
{
    (void)ctx;
    return t3_sampler_popup_get_status(active, rem_s, ack);
}
static int ops_popup_clear(void *ctx)
{
    (void)ctx;
    t3_sampler_popup_clear(0U);
    return 0;
}

/* t3_meas_ops_t vtable for t3_scpi */
static int ops_get_snap(void *ctx, t3_meas_snapshot_t *out) { (void)ctx; return t3_sampler_get_snapshot(out); }
static int ops_reset_acc(void *ctx)                         { (void)ctx; t3_sampler_reset_accumulators(); return 0; }
static int ops_zero_curr(void *ctx)                         { (void)ctx; t3_sampler_zero_current(); return 0; }
static int ops_set_curr_db(void *ctx, uint16_t deadband_ua)
{
    (void)ctx;
    if (deadband_ua > T3_CURR_DEADBAND_MAX_UA) return -222;
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t prev_db = s_curr_db.deadband_ua;
    t3_curr_db_set(&s_curr_db, deadband_ua);
    os_mutex_post(&s_snap_mutex);
    if (prev_db != deadband_ua) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_I_DB", (int32_t)deadband_ua, 0);
    }
    return 0;
}
static int ops_get_curr_db(void *ctx, uint16_t *deadband_ua)
{
    (void)ctx;
    if (!deadband_ua) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *deadband_ua = s_curr_db.deadband_ua;
    os_mutex_post(&s_snap_mutex);
    return 0;
}
static int ops_zero_alt(void *ctx)                          { (void)ctx; t3_sampler_zero_altitude(); return 0; }
static int ops_set_avg(void *ctx, uint16_t avg) { (void)ctx; return t3_sampler_set_avg_count(avg, T3_CFG_SRC_SCPI); }
static int ops_set_ina_ctime(void *ctx, uint16_t vbus_us, uint16_t vshunt_us)
{
    (void)ctx;
    if (t3_ina_ct_code(vbus_us) < 0 || t3_ina_ct_code(vshunt_us) < 0) return -222;
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t eff_avg = s_req_set_ina_cfg
                           ? s_pending_avg
                           : (s_snap.ina_avg_count ? s_snap.ina_avg_count : T3_INA_AVG_DEF);
    int rc = t3_ina_check_rate_compat(s_samp_rate_hz, eff_avg, vbus_us, vshunt_us);
    if (rc == 0) {
        s_ina_vbus_ct_us   = vbus_us;
        s_ina_vshunt_ct_us = vshunt_us;
        s_req_set_ina_cfg  = 1U;
    }
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_AVG_CT",
                             (int32_t)vbus_us, (int32_t)vshunt_us);
    }
    return rc;
}
static int ops_get_ina_ctime(void *ctx, uint16_t *vbus_us, uint16_t *vshunt_us)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (vbus_us)   *vbus_us   = s_ina_vbus_ct_us;
    if (vshunt_us) *vshunt_us = s_ina_vshunt_ct_us;
    os_mutex_post(&s_snap_mutex);
    return 0;
}
static int ops_set_samp_rate(void *ctx, uint16_t rate_hz)
{
    (void)ctx;
    if (t3_ina_rate_period_ms(rate_hz) == 0U) return -222;
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t eff_avg = s_req_set_ina_cfg
                           ? s_pending_avg
                           : (s_snap.ina_avg_count ? s_snap.ina_avg_count : T3_INA_AVG_DEF);
    int rc = t3_ina_check_rate_compat(rate_hz, eff_avg,
                                      s_ina_vbus_ct_us, s_ina_vshunt_ct_us);
    if (rc == 0) {
        s_samp_rate_hz      = rate_hz;
        s_req_set_samp_rate = 1U;
    }
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_SAMP_RT",
                             (int32_t)rate_hz, 0);
    }
    return rc;
}
static int ops_get_samp_rate(void *ctx, uint16_t *rate_hz)
{
    (void)ctx;
    if (!rate_hz) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *rate_hz = s_samp_rate_hz;
    os_mutex_post(&s_snap_mutex);
    return 0;
}
static int ops_get_samp_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!buf || cap == 0U) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t cfg_hz  = s_samp_rate_hz;
    uint16_t real_hz = s_pace.realised_hz;
    uint32_t max_us  = s_pace.max_loop_us;
    uint32_t yields  = s_pace.forced_yields;
    os_mutex_post(&s_snap_mutex);
    uint32_t per_us = (uint32_t)t3_ina_rate_period_ms(cfg_hz) * 1000U;
    int w = snprintf(buf, cap, "CFG=%u,REAL=%u,PER_US=%u,LOOP_MAX_US=%u,YIELD=%u",
                     (unsigned)cfg_hz, (unsigned)real_hz,
                     (unsigned)per_us, (unsigned)max_us, (unsigned)yields);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int ops_trig_ripp(void *ctx)                         { (void)ctx; t3_sampler_trigger_ripple(); return 0; }
static int ops_get_ble(void *ctx, t3_ble_link_info_t *out)  { (void)ctx; return t3_ble_scpi_get_link_info(out); }
static int ops_reset_def(void *ctx)                         { (void)ctx; t3_sampler_reset_defaults(); return 0; }
static int ops_self_test(void *ctx)
{
    (void)ctx;
    const t3_meas_snapshot_t *snap = t3_sampler_snap_acquire();
    uint8_t ok = snap->ina_valid;
    t3_sampler_snap_release();
    return ok ? 0 : 1;
}
static int ops_set_rot(void *ctx, int16_t deg)
{
    (void)ctx;
    return t3_sampler_set_rotation(deg);
}
static int ops_diag_set_rot(void *ctx, int16_t deg)
{
    (void)ctx;
    if (!s_diag_rot_active) {
        int16_t cur_cfg = -1;
        (void)t3_ui_get_rotation(&cur_cfg, NULL);
        s_diag_rot_saved_deg = cur_cfg;
        s_diag_rot_active    = 1U;
    }
    return t3_ui_set_rotation(deg);
}
static int ops_get_rot(void *ctx, int16_t *cfg_deg, uint16_t *active_deg)
{
    (void)ctx;
    return t3_ui_get_rotation(cfg_deg, active_deg);
}
static int ops_set_home_layout(void *ctx, uint8_t layout, uint8_t src)
{
    (void)ctx;
    return t3_ui_set_home_layout(layout, src);
}
static int ops_get_home_layout(void *ctx, uint8_t *layout)
{
    (void)ctx;
    return t3_ui_get_home_layout(layout);
}

static int ops_set_theme(void *ctx, uint8_t theme)
{
    (void)ctx;
    return t3_ui_set_theme(theme, 0U);
}
static int ops_get_theme(void *ctx, uint8_t *theme)
{
    (void)ctx;
    *theme = t3_ui_get_theme();
    return 0;
}
static int ops_set_units(void *ctx, uint8_t on)
{
    (void)ctx;
    return t3_ui_set_units(on, 0U);
}
static int ops_get_units(void *ctx, uint8_t *on)
{
    (void)ctx;
    *on = t3_ui_get_units();
    return 0;
}

static int ops_time_set_date(void *ctx, int32_t y, int32_t mo, int32_t d)
{
    (void)ctx;
    spin_lock(&s_time_lock);
    int rc = t3_time_set_date(&s_time, t3_now_ms(), y, mo, d);
    uint8_t synced = s_time.synced;
    spin_unlock(&s_time_lock);
    if (rc == 0 && synced) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "TIME_SYNC", 0, 0);
    }
    return rc;
}

static int ops_time_get_date(void *ctx, int32_t *y, int32_t *mo, int32_t *d)
{
    (void)ctx;
    spin_lock(&s_time_lock);
    t3_time_get_date(&s_time, t3_now_ms(), y, mo, d);
    spin_unlock(&s_time_lock);
    return 0;
}

static int ops_time_set_hms(void *ctx, int32_t h, int32_t mi, int32_t s)
{
    (void)ctx;
    spin_lock(&s_time_lock);
    int rc = t3_time_set_hms(&s_time, t3_now_ms(), h, mi, s);
    uint8_t synced = s_time.synced;
    spin_unlock(&s_time_lock);
    if (rc == 0 && synced) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "TIME_SYNC", 0, 0);
    }
    return rc;
}

static int ops_time_get_hms(void *ctx, int32_t *h, int32_t *mi, int32_t *s)
{
    (void)ctx;
    spin_lock(&s_time_lock);
    t3_time_get_hms(&s_time, t3_now_ms(), h, mi, s);
    spin_unlock(&s_time_lock);
    return 0;
}

static int ops_time_set_epoch_ms(void *ctx, uint64_t epoch_ms)
{
    (void)ctx;
    spin_lock(&s_time_lock);
    int rc = t3_time_set_epoch_ms(&s_time, t3_now_ms(), epoch_ms);
    spin_unlock(&s_time_lock);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "TIME_SYNC", 0, 0);
    }
    return rc;
}

static int ops_time_get_epoch_ms(void *ctx, uint64_t *epoch_ms, uint8_t *synced)
{
    (void)ctx;
    time_now_locked(epoch_ms, synced);
    return 0;
}

static int ops_time_get_uptime_ms(void *ctx, uint64_t *uptime_ms)
{
    (void)ctx;
    if (!uptime_ms) return -200;
    *uptime_ms = time_uptime_locked();
    return 0;
}

static int ops_log_pop(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!s_evlog_ready) return 0;
    t3_evlog_entry_t ev;
    if (!t3_evlog_pop(&s_evlog, &ev)) {
        return 0;
    }
    return (t3_evlog_format_line(&ev, buf, cap) >= 0) ? 1 : -200;
}

static int ops_log_stats(void *ctx, uint32_t *queued, uint32_t *total_drops)
{
    (void)ctx;
    if (!s_evlog_ready) {
        if (queued) *queued = 0;
        if (total_drops) *total_drops = 0;
        return 0;
    }
    t3_evlog_stats(&s_evlog, queued, total_drops);
    return 0;
}

static int ops_log_clear(void *ctx)
{
    (void)ctx;
    if (s_evlog_ready) {
        t3_evlog_clear(&s_evlog);
    }
    return 0;
}

/* Shared config mutex lock/unlock for cross-module lock-ordering.
 * Lock order: s_cfg_mutex -> s_cap_mutex (and s_cfg_mutex -> s_snap_mutex). */
void t3_sampler_cfg_lock(void)
{
    os_mutex_pend(&s_cfg_mutex, 0);
}

void t3_sampler_cfg_unlock(void)
{
    os_mutex_post(&s_cfg_mutex);
}

/* Unified bounded handoff executor & audit-log helper for all 6 VIB/MIC setters. */
static int ho_is_done(void *ctx)
{
    sampler_handoff_t *h = (sampler_handoff_t *)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    int done = t3_handoff_slot_is_done(h);
    os_mutex_post(&s_snap_mutex);
    return done;
}

static int ho_cancel_if_pending(void *ctx)
{
    sampler_handoff_t *h = (sampler_handoff_t *)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_handoff_slot_cancel_if_pending(h);
    os_mutex_post(&s_snap_mutex);
    return rc;
}

static int ho_is_busy(void *ctx)
{
    sampler_handoff_t *h = (sampler_handoff_t *)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    int b = (h->busy != 0U) ? 1 : 0;
    os_mutex_post(&s_snap_mutex);
    return b;
}

static void ho_delay_tick(void *ctx)
{
    (void)ctx;
    os_time_dly(1);
}

static const t3_handoff_ops_t s_ho_ops = {
    ho_is_done, ho_cancel_if_pending, ho_is_busy, ho_delay_tick
};

static t3_handoff_status_t sampler_handoff_exec(sampler_ho_id_t id, int32_t val,
                                                uint8_t src, uint16_t req_ticks)
{
    sampler_handoff_t *h = &s_handoff[id];
    os_mutex_pend(&s_snap_mutex, 0);
    t3_handoff_slot_submit(h, val, src);
    os_mutex_post(&s_snap_mutex);
    t3_handoff_status_t st = t3_handoff_wait(&s_ho_ops, h, req_ticks, T3_HANDOFF_BUSY_MAX_TICKS);
    if (st == T3_HANDOFF_BUSY_TIMEOUT) {
        os_mutex_pend(&s_snap_mutex, 0);
        st = t3_handoff_slot_finalize_timeout(h, st); /* M-1: promote to DRAINED if !busy */
        os_mutex_post(&s_snap_mutex);
    }
    return st;
}

static int sampler_handoff_finish(uint8_t ev_src, const char *err_tag, const char *ok_tag,
                                  int32_t want, int32_t actual_sw, int32_t actual_hw,
                                  t3_handoff_status_t st, uint8_t src)
{
    int32_t err_v2 = 0;
    int rc = t3_handoff_eval_finish(st, want, actual_sw, actual_hw, &err_v2);
    if (rc != 0) {
        t3_sampler_log_event(T3_EVSEV_ERR, ev_src, err_tag, want, err_v2);
        return rc;
    }
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, ok_tag, actual_sw, (int32_t)src);
    return 0;
}

static inline int ho_should_readback(t3_handoff_status_t st)
{
    /* M-2: readback on OK, DRAINED, and CANCELLED (if HW already holds want -> 0 + CFG_*) */
    return (st == T3_HANDOFF_OK || st == T3_HANDOFF_DRAINED || st == T3_HANDOFF_CANCELLED) ? 1 : 0;
}

/* P6/P6-01 unified sensor config write/read path (shared by SCPI src=0 and UI src=1).
 * s_cfg_mutex serializes request + bounded wait + actual state readback + CFG_* audit log. */
int t3_sampler_vib_set_state(uint8_t enable, uint8_t src)
{
    const t3_sensor_inventory_t *inv = t3_bsp_get_inventory();
    if (enable && (!inv || !inv->sc7a20_ok)) return -241;
    int32_t want = enable ? 1 : 0;

    os_mutex_pend(&s_cfg_mutex, 0);
    t3_handoff_status_t st = sampler_handoff_exec(HO_VIB_STATE, want, src, 25U);
    int32_t actual = 0;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual = (int32_t)s_vib.enabled;
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_VIB, "VIB_HW_ERR", "CFG_VIB_EN",
                                    want, actual, actual, st, src);
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_vib_set_range(int32_t range_g, uint8_t src)
{
    if (range_g != 2 && range_g != 4 && range_g != 8 && range_g != 16) {
        return -222;
    }
    const t3_sensor_inventory_t *inv = t3_bsp_get_inventory();
    if (!inv || !inv->sc7a20_ok) return -241;

    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    uint16_t thr_before = s_vib.threshold_mg;
    os_mutex_post(&s_snap_mutex);

    t3_handoff_status_t st = sampler_handoff_exec(HO_VIB_RANGE, range_g, src, 25U);
    int32_t actual_sw = 0, actual_hw = 0;
    uint16_t thr_after = thr_before;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual_sw = (int32_t)s_vib.range_g;
        actual_hw = (int32_t)t3_bsp_sc7a20_get_range();
        thr_after = s_vib.threshold_mg;
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_VIB, "VIB_HW_ERR", "CFG_VIB_RNG",
                                    range_g, actual_sw, actual_hw, st, src);
    if (rc == 0 && thr_after != thr_before) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_VIB_THR",
                                   (int32_t)thr_after, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_vib_set_threshold(int32_t thresh_mg, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_vib_set_threshold(&s_vib, thresh_mg);
    uint16_t actual = s_vib.threshold_mg;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_VIB_THR",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

void t3_sampler_vib_get_info(t3_vib_state_t *out, uint64_t *out_uptime_ms)
{
    if (out_uptime_ms) *out_uptime_ms = time_uptime_locked();
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_vib;
    os_mutex_post(&s_snap_mutex);
}

int t3_sampler_mic_set_state(uint8_t enable, uint8_t src)
{
    int32_t want = enable ? 1 : 0;

    os_mutex_pend(&s_cfg_mutex, 0);
    if (!want && t3_audio_cap_is_active()) {
        os_mutex_post(&s_cfg_mutex);
        return -221; /* C2 / N6: cannot turn MIC off while capture active */
    }
    t3_handoff_status_t st = sampler_handoff_exec(HO_MIC_STATE, want, src, 25U);
    int32_t actual = 0;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual = (int32_t)s_mic.enabled;
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_MIC, "MIC_HW_ERR", "CFG_MIC_EN",
                                    want, actual, actual, st, src);
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_gain(int32_t gain, uint8_t src)
{
    if (gain < T3_MIC_MIN_GAIN || gain > T3_MIC_MAX_GAIN) {
        return -222;
    }

    os_mutex_pend(&s_cfg_mutex, 0);
    if (t3_audio_cap_is_active()) {
        os_mutex_post(&s_cfg_mutex);
        return -221; /* C2 / N6: capture-active config lock */
    }
    t3_handoff_status_t st = sampler_handoff_exec(HO_MIC_GAIN, gain, src, 25U);
    int32_t actual_sw = 0, actual_hw = 0;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual_sw = (int32_t)s_mic.gain;
        actual_hw = (int32_t)t3_bsp_audio_get_gain();
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_MIC, "MIC_HW_ERR", "CFG_MIC_GN",
                                    gain, actual_sw, actual_hw, st, src);
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_srate(int32_t srate, uint8_t src)
{
    if (!t3_mic_is_valid_srate(srate)) {
        return -222;
    }

    os_mutex_pend(&s_cfg_mutex, 0);
    if (t3_audio_cap_is_active()) {
        os_mutex_post(&s_cfg_mutex);
        return -221; /* C2 / N6: capture-active config lock */
    }
    t3_handoff_status_t st = sampler_handoff_exec(HO_MIC_SRATE, srate, src, 40U);
    int32_t actual_sw = 0, actual_hw = 0;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual_sw = (int32_t)s_mic.sample_rate;
        actual_hw = (int32_t)t3_bsp_audio_get_srate();
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_MIC, "MIC_HW_ERR", "CFG_MIC_SR",
                                    srate, actual_sw, actual_hw, st, src);
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_dcc(int32_t dcc, uint8_t src)
{
    if (dcc < T3_MIC_MIN_DCC || dcc > T3_MIC_MAX_DCC) {
        return -222;
    }

    os_mutex_pend(&s_cfg_mutex, 0);
    t3_handoff_status_t st = sampler_handoff_exec(HO_MIC_DCC, dcc, src, 25U);
    int32_t actual_sw = 0, actual_hw = 0;
    if (ho_should_readback(st)) {
        os_mutex_pend(&s_snap_mutex, 0);
        actual_sw = (int32_t)s_mic.dcc;
        actual_hw = (int32_t)t3_bsp_audio_get_dcc();
        os_mutex_post(&s_snap_mutex);
    }
    int rc = sampler_handoff_finish(T3_EVSRC_MIC, "MIC_HW_ERR", "CFG_MIC_DC",
                                    dcc, actual_sw, actual_hw, st, src);
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_fft_size(int32_t fft_size, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    if (t3_audio_cap_is_active()) {
        os_mutex_post(&s_cfg_mutex);
        return -221; /* C2 / N6: capture-active config lock */
    }
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_fft_size(&s_mic, fft_size);
    uint16_t actual = s_mic.fft_size;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_audio_invalidate_fft();
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_FS",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_fft_window(uint8_t win, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_fft_window(&s_mic, win);
    uint8_t actual = s_mic.fft_window;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_audio_invalidate_fft();
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_FW",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_low(int32_t low_dbrel, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_low(&s_mic, low_dbrel);
    int16_t actual = s_mic.low_dbrel;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_LO",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_high(int32_t high_dbrel, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_high(&s_mic, high_dbrel);
    int16_t actual = s_mic.high_dbrel;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_HI",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_hyst(int32_t hyst_dbrel, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_hyst(&s_mic, hyst_dbrel);
    int16_t actual = s_mic.hyst_dbrel;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_HY",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

int t3_sampler_mic_set_dwell(int32_t dwell_ms, uint8_t src)
{
    os_mutex_pend(&s_cfg_mutex, 0);
    os_mutex_pend(&s_snap_mutex, 0);
    int rc = t3_mic_set_dwell(&s_mic, dwell_ms);
    uint32_t actual = s_mic.dwell_ms;
    os_mutex_post(&s_snap_mutex);
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_MIC_DW",
                                   (int32_t)actual, (int32_t)src);
    }
    os_mutex_post(&s_cfg_mutex);
    return rc;
}

void t3_sampler_mic_get_info(t3_mic_state_t *out)
{
    os_mutex_pend(&s_snap_mutex, 0);
    *out = s_mic;
    os_mutex_post(&s_snap_mutex);
}

static int ops_vib_set_state(void *ctx, uint8_t enable)
{
    (void)ctx;
    return t3_sampler_vib_set_state(enable, T3_CFG_SRC_SCPI);
}

static int ops_vib_get_state(void *ctx, uint8_t *enabled)
{
    (void)ctx;
    if (!enabled) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *enabled = s_vib.enabled;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_vib_set_range(void *ctx, int32_t range_g)
{
    (void)ctx;
    return t3_sampler_vib_set_range(range_g, T3_CFG_SRC_SCPI);
}

static int ops_vib_get_range(void *ctx, uint8_t *range_g)
{
    (void)ctx;
    if (!range_g) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *range_g = s_vib.range_g ? s_vib.range_g : T3_VIB_DEFAULT_RANGE_G;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_vib_set_threshold(void *ctx, int32_t thresh_mg)
{
    (void)ctx;
    return t3_sampler_vib_set_threshold(thresh_mg, T3_CFG_SRC_SCPI);
}

static int ops_vib_get_threshold(void *ctx, uint16_t *thresh_mg)
{
    (void)ctx;
    if (!thresh_mg) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *thresh_mg = s_vib.threshold_mg;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_vib_get_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    uint64_t up_ms = 0ULL;
    t3_vib_state_t copy;
    t3_sampler_vib_get_info(&copy, &up_ms);
    return (t3_vib_format_status(&copy, up_ms, buf, cap) >= 0) ? 0 : -200;
}

static int ops_vib_get_meas(void *ctx, uint8_t *enabled, uint16_t *rms_mg, uint16_t *peak_mg)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (enabled) *enabled = s_vib.enabled;
    if (rms_mg)  *rms_mg  = s_vib.last_rms_mg;
    if (peak_mg) *peak_mg = s_vib.last_peak_mg;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_state(void *ctx, uint8_t enable)
{
    (void)ctx;
    return t3_sampler_mic_set_state(enable, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_state(void *ctx, uint8_t *enabled)
{
    (void)ctx;
    if (!enabled) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *enabled = s_mic.enabled;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_gain(void *ctx, int32_t gain)
{
    (void)ctx;
    return t3_sampler_mic_set_gain(gain, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_gain(void *ctx, uint8_t *gain)
{
    (void)ctx;
    if (!gain) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *gain = s_mic.gain;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_low(void *ctx, int32_t low_dbrel)
{
    (void)ctx;
    return t3_sampler_mic_set_low(low_dbrel, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_low(void *ctx, int16_t *low_dbrel)
{
    (void)ctx;
    if (!low_dbrel) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *low_dbrel = s_mic.low_dbrel;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_high(void *ctx, int32_t high_dbrel)
{
    (void)ctx;
    return t3_sampler_mic_set_high(high_dbrel, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_high(void *ctx, int16_t *high_dbrel)
{
    (void)ctx;
    if (!high_dbrel) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *high_dbrel = s_mic.high_dbrel;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_hyst(void *ctx, int32_t hyst_dbrel)
{
    (void)ctx;
    return t3_sampler_mic_set_hyst(hyst_dbrel, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_hyst(void *ctx, int16_t *hyst_dbrel)
{
    (void)ctx;
    if (!hyst_dbrel) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *hyst_dbrel = s_mic.hyst_dbrel;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_dwell(void *ctx, int32_t dwell_ms)
{
    (void)ctx;
    return t3_sampler_mic_set_dwell(dwell_ms, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_dwell(void *ctx, uint32_t *dwell_ms)
{
    (void)ctx;
    if (!dwell_ms) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *dwell_ms = s_mic.dwell_ms;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_get_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    t3_mic_state_t copy = s_mic;
    os_mutex_post(&s_snap_mutex);
    return (t3_mic_format_status(&copy, buf, cap) >= 0) ? 0 : -200;
}

static int ops_mic_get_meas(void *ctx, uint8_t *enabled, uint8_t *level_dbrel, uint8_t *zone)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (enabled)     *enabled     = s_mic.enabled;
    if (level_dbrel) *level_dbrel = s_mic.last_dbrel;
    if (zone)        *zone        = s_mic.enabled ? s_mic.zone : (uint8_t)T3_MIC_ZONE_OFF;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_srate(void *ctx, int32_t srate)
{
    (void)ctx;
    return t3_sampler_mic_set_srate(srate, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_srate(void *ctx, uint16_t *srate)
{
    (void)ctx;
    if (!srate) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *srate = s_mic.sample_rate;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_dcc(void *ctx, int32_t dcc)
{
    (void)ctx;
    return t3_sampler_mic_set_dcc(dcc, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_dcc(void *ctx, uint8_t *dcc)
{
    (void)ctx;
    if (!dcc) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *dcc = s_mic.dcc;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_fft_size(void *ctx, int32_t fft_size)
{
    (void)ctx;
    return t3_sampler_mic_set_fft_size(fft_size, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_fft_size(void *ctx, uint16_t *fft_size)
{
    (void)ctx;
    if (!fft_size) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *fft_size = s_mic.fft_size;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_set_fft_window(void *ctx, uint8_t win)
{
    (void)ctx;
    return t3_sampler_mic_set_fft_window(win, T3_CFG_SRC_SCPI);
}

static int ops_mic_get_fft_window(void *ctx, uint8_t *win)
{
    (void)ctx;
    if (!win) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    *win = s_mic.fft_window;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_mic_get_fft_freq(void *ctx, uint32_t *peak_hz_deci)
{
    (void)ctx;
    if (!peak_hz_deci) return -200;
    t3_fft_result_t res;
    int rc = t3_audio_query_fft(&res);
    if (rc != 0) return rc;
    *peak_hz_deci = res.peak_hz_deci;
    return 0;
}

static int ops_mic_get_fft_spec(void *ctx, uint8_t bins32[32])
{
    (void)ctx;
    if (!bins32) return -200;
    t3_fft_result_t res;
    int rc = t3_audio_query_fft(&res);
    if (rc != 0) return rc;
    t3_fft_bins64_to_32(res.bins64, bins32);
    return 0;
}

static int ops_aud_cap_set_mode(void *ctx, uint8_t mode) { (void)ctx; return t3_audio_cap_set_mode(mode); }
static int ops_aud_cap_get_mode(void *ctx, uint8_t *mode)
{
    (void)ctx;
    if (!mode) return -200;
    *mode = t3_audio_cap_get_mode();
    return 0;
}
static int ops_aud_cap_set_codec(void *ctx, uint8_t codec) { (void)ctx; return t3_audio_cap_set_codec(codec); }
static int ops_aud_cap_get_codec(void *ctx, uint8_t *codec)
{
    (void)ctx;
    if (!codec) return -200;
    *codec = t3_audio_cap_get_codec();
    return 0;
}
static int ops_aud_cap_set_dur(void *ctx, int32_t dur_ms)
{
    (void)ctx;
    if (dur_ms < (int32_t)T3_AUD_CAP_MIN_DUR_MS || dur_ms > (int32_t)T3_AUD_CAP_MAX_DUR_MS) return -222;
    return t3_audio_cap_set_duration((uint16_t)dur_ms);
}
static int ops_aud_cap_get_dur(void *ctx, uint16_t *dur_ms)
{
    (void)ctx;
    if (!dur_ms) return -200;
    *dur_ms = t3_audio_cap_get_duration();
    return 0;
}
static int ops_aud_cap_start(void *ctx) { (void)ctx; return t3_audio_cap_start(); }
static int ops_aud_cap_stop(void *ctx)  { (void)ctx; t3_audio_cap_stop(); return 0; }
static int ops_aud_cap_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    t3_aud_cap_status_t st;
    t3_audio_cap_get_status(&st);
    return (t3_aud_format_status(&st, buf, cap) >= 0) ? 0 : -200;
}

static int ops_diag_tap(void *ctx, int16_t x, int16_t y)
{
    (void)ctx;
    return t3_ui_diag_tap(x, y);
}
static int ops_diag_swipe(void *ctx, int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    (void)ctx;
    return t3_ui_diag_swipe(x1, y1, x2, y2);
}
static int ops_diag_key(void *ctx, uint8_t key_mask)
{
    (void)ctx;
    return t3_ui_diag_key(key_mask);
}
static int ops_diag_page(void *ctx, const char *page_name)
{
    (void)ctx;
    return t3_ui_diag_set_page(page_name);
}
static int ops_diag_state(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_ui_diag_get_state(buf, cap);
}

static int ops_diag_i2c_scan(void *ctx, uint8_t bus, char *buf, size_t cap)
{
    (void)ctx;
    u8 drv = 0, addrs[16], n = 0;
    u16 khz = 0;
    t3_bsp_i2c_get_mode(bus, &drv, &khz);
    if (t3_bsp_i2c_scan(bus, addrs, (u8)sizeof(addrs), &n) != 0) {
        return -200;
    }
    return (t3_i2c_format_scan(drv, khz, addrs, n, buf, cap) >= 0) ? 0 : -200;
}

static int ops_diag_i2c_set_mode(void *ctx, uint8_t bus, uint8_t drv, uint16_t khz)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    int running = (s_i2c_stress.state == T3_I2C_STRESS_RUNNING);
    os_mutex_post(&s_snap_mutex);
    if (running) {
        return -221;
    }
    if (t3_bsp_i2c_set_mode(bus, drv, khz) != 0) {
        return -200;
    }
    s_diag_i2c_mode_dirty = 1U;
    if (bus == 1U) {
        os_mutex_pend(&s_snap_mutex, 0);
        s_i2c_idle_ina_us_sum = 0;
        s_i2c_idle_ina_cnt    = 0;
        os_mutex_post(&s_snap_mutex);
    }
    return 0;
}

static int ops_diag_i2c_get_mode(void *ctx, uint8_t bus, uint8_t *drv, uint16_t *khz)
{
    (void)ctx;
    u8 d = 0;
    u16 k = 0;
    t3_bsp_i2c_get_mode(bus, &d, &k);
    if (drv) *drv = d;
    if (khz) *khz = k;
    return 0;
}

static int ops_diag_i2c_stress_start(void *ctx, uint8_t bus, uint32_t count)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) {
        os_mutex_post(&s_snap_mutex);
        return -221;
    }
    os_mutex_post(&s_snap_mutex);

    /* P0-06: wake CST816D & disable auto-sleep in SCPI task before setting RUNNING
     * so sampler_task never stalls ~100 ms on os_time_dly(). */
    uint8_t tp_dis = 0;
    if (bus == 0U) {
        tp_dis = (t3_bsp_tp_set_dis_autosleep(1U) == 0) ? 1U : 0U;
    }
    t3_bsp_i2c_reset_stats(bus);

    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) {
        os_mutex_post(&s_snap_mutex);
        return -221;
    }
    memset(&s_i2c_stress, 0, sizeof(s_i2c_stress));
    s_i2c_stress.state            = T3_I2C_STRESS_RUNNING;
    s_i2c_stress.bus              = bus;
    s_i2c_stress.target_cnt       = count;
    s_i2c_stress.start_ms         = t3_now_ms();
    s_i2c_stress.tp_autosleep_dis = tp_dis;
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_diag_i2c_stress_abort(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) {
        s_i2c_stress.abort_req = 1U;
    }
    os_mutex_post(&s_snap_mutex);
    return 0;
}

static int ops_diag_i2c_get_stats(void *ctx, uint8_t bus, t3_i2c_stats_t *out)
{
    (void)ctx;
    if (!out) return -200;
    memset(out, 0, sizeof(*out));
    t3_bsp_i2c_bus_stats_t bs;
    t3_bsp_i2c_get_stats(bus, &bs);
    out->drv          = bs.drv;
    out->khz          = bs.khz;
    out->tx_ok        = bs.tx_ok;
    out->nack         = bs.nack;
    out->timeout      = bs.timeout;
    out->reslock_busy = bs.reslock_busy;
    out->recovery     = bs.recovery;
    out->clk_reinit   = bs.clk_reinit;
    out->busoff       = bs.busoff;

    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.bus == bus && s_i2c_stress.state != T3_I2C_STRESS_IDLE) {
        out->state      = s_i2c_stress.state;
        out->done_cnt   = s_i2c_stress.done_cnt;
        out->target_cnt = s_i2c_stress.target_cnt;
        out->mismatch   = s_i2c_stress.mismatch;
        out->elapsed_ms = (s_i2c_stress.state == T3_I2C_STRESS_RUNNING)
                              ? (t3_now_ms() - s_i2c_stress.start_ms)
                              : s_i2c_stress.elapsed_ms;
        if (s_i2c_stress.done_cnt > 0U) {
            out->avg_us = (uint32_t)(s_i2c_stress.iter_us_sum / s_i2c_stress.done_cnt);
        }
        out->max_us = s_i2c_stress.iter_max_us;
        if (bus == 1U && s_i2c_stress.ina_cnt > 0U) {
            out->ina_avg_us = (uint32_t)(s_i2c_stress.ina_us_sum / s_i2c_stress.ina_cnt);
        }
    } else {
        out->state = T3_I2C_STRESS_IDLE;
    }
    if (bus == 1U && out->ina_avg_us == 0U && s_i2c_idle_ina_cnt > 0U) {
        out->ina_avg_us = (uint32_t)(s_i2c_idle_ina_us_sum / s_i2c_idle_ina_cnt);
    }
    os_mutex_post(&s_snap_mutex);

    out->thru_khz = t3_i2c_calc_thru_khz(out->ina_avg_us);
    return 0;
}

static int ops_diag_i2c_reset_stats(void *ctx, int8_t bus)
{
    (void)ctx;
    os_mutex_pend(&s_snap_mutex, 0);
    if (s_i2c_stress.state == T3_I2C_STRESS_RUNNING) {
        os_mutex_post(&s_snap_mutex);
        return -221;
    }
    if (bus < 0 || s_i2c_stress.bus == (uint8_t)bus) {
        memset(&s_i2c_stress, 0, sizeof(s_i2c_stress));
    }
    if (bus < 0 || bus == 1) {
        s_i2c_idle_ina_us_sum = 0;
        s_i2c_idle_ina_cnt    = 0;
    }
    os_mutex_post(&s_snap_mutex);

    if (bus < 0) {
        t3_bsp_i2c_reset_stats(0U);
        t3_bsp_i2c_reset_stats(1U);
    } else {
        t3_bsp_i2c_reset_stats((u8)bus);
    }
    return 0;
}

static int ops_diag_get_mem(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    t3_mem_comp_t mc;
    memset(&mc, 0, sizeof(mc));
    mc.bss_b        = (uint32_t)(uintptr_t)report_bss_size;
    mc.data_b       = (uint32_t)(uintptr_t)report_data_size;
    mc.dcode_b      = (uint32_t)(uintptr_t)report_data_code_size;
    mc.heap_total_b = (uint32_t)memory_get_size(P_MEMORY_TOTAL);
    mc.heap_used_b  = (uint32_t)memory_get_size(P_MEMORY_USED);
    mc.heap_free_b  = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
    uint32_t pf = 0U, pm = 0U;
    sampler_read_port_heap(&pf, &pm);
    sampler_mem_record(mc.heap_free_b, pf, pm, 0U);

    os_mutex_pend(&s_snap_mutex, 0);
    s_snap.heap_total_b = mc.heap_total_b;
    s_snap.heap_free_b  = mc.heap_free_b;
    t3_mem_sample_update(mc.heap_free_b, &s_snap.heap_min_free_sampled);
    mc.min_free_sampled = s_snap.heap_min_free_sampled;
    os_mutex_post(&s_snap_mutex);

    mc.sampler_b = (uint32_t)(sizeof(s_snap_mutex) + sizeof(s_graph_mutex) + sizeof(s_snap) +
                              sizeof(s_time) + sizeof(s_vib) + sizeof(s_mic) +
                              sizeof(s_cas_pwr) + sizeof(s_cas_usb) + sizeof(s_cas_vib) + sizeof(s_cas_mic) +
                              sizeof(s_pwr_t1) + sizeof(s_pwr_e30) + sizeof(s_pwr_e60) + sizeof(s_pwr_e240) +
                              sizeof(s_usb_t1) + sizeof(s_usb_e60) + sizeof(s_usb_e240) +
                              sizeof(s_vib_e12) + sizeof(s_vib_e60) + sizeof(s_vib_e240) +
                              sizeof(s_mic_t1) + sizeof(s_mic_e60) + sizeof(s_mic_e240) +
                              sizeof(s_ripple_buf) +
                              sizeof(s_i2c_stress) + sizeof(s_acc_cal) + sizeof(s_ripp_cal) +
                              sizeof(s_trim_cal) + sizeof(s_oem_cal) + sizeof(s_nvcal) +
                              sizeof(s_fs_mutex) + sizeof(s_fs)) +
                   t3_audio_static_ram_bytes();
    mc.ui_b      = t3_ui_static_ram_bytes();
    mc.ble_b     = t3_ble_scpi_static_ram_bytes();
    mc.scpi_b    = t3_scpi_static_ram_bytes();
    mc.evlog_b   = (uint32_t)sizeof(s_evlog);
    /* F1 task stacks in task_info[] (apply_f1_overlay.py): (1024 + 512 + 1536 + 1024) * 4 B */
    mc.stacks_b  = 16384U;

    return (t3_mem_format_diag(&mc, buf, cap) >= 0) ? 0 : -200;
}

static int ops_diag_get_mem_peak(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    uint32_t hf = (uint32_t)memory_get_size(P_MEMORY_UNUSED);
    uint32_t pf = 0U, pm = 0U;
    sampler_read_port_heap(&pf, &pm);
    uint32_t ht = (uint32_t)memory_get_size(P_MEMORY_TOTAL);
    sampler_mem_record(hf, pf, pm, 0U);

    t3_mem_peak_t pk;
    memset(&pk, 0, sizeof(pk));
    pk.free_b      = hf;
    pk.total_b     = ht;
    pk.port_free_b = pf;
    pk.port_min_b  = pm;
    spin_lock(&s_mem_lock);
    pk.floor_b = s_heap_boot_floor;
    pk.probes  = s_heap_probes;
    spin_unlock(&s_mem_lock);

    return (t3_mem_format_peak(&pk, buf, cap) >= 0) ? 0 : -200;
}

static int ops_diag_get_stack(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    t3_stack_stat_t stats[T3_TASK_COUNT];
    t3_stack_scan_all(stats);
    return (t3_stack_format_all(stats, buf, cap) >= 0) ? 0 : -200;
}

static int ops_diag_log_burst(void *ctx, uint32_t count)
{
    (void)ctx;
    if (count < 1U || count > 128U) return -222;
    for (uint32_t i = 1U; i <= count; i++) {
        t3_sampler_log_event(T3_EVSEV_DEBUG, T3_EVSRC_SYS, "DIAG_BURST",
                                   (int32_t)i, (int32_t)count);
    }
    return 0;
}

static int ops_diag_vib_hold(void *ctx, uint16_t hold_ms)
{
    (void)ctx;
    if (hold_ms < 10U || hold_ms > 500U) return -222;
    s_req_vib_hold_ms = hold_ms;
    return 0;
}

static int ops_diag_vib_motor(void *ctx, uint16_t duration_ms, uint8_t blank_vib)
{
    (void)ctx;
    if (duration_ms < 20U || duration_ms > 500U) return -222;
    t3_bsp_motor_buzz_ex(duration_ms, 90U, blank_vib ? 1U : 0U);
    return 0;
}

extern void t3_app_get_task_rcs(int out4[4]);

static int ops_diag_mic_regs(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!buf || cap == 0U) return -200;
    u32 c0 = 0, c1 = 0, ac1 = 0;
    t3_bsp_audio_get_regs_ex(&c0, &c1, &ac1);
    unsigned pga = (unsigned)((c1 >> 24) & 0x7U);
    unsigned b24 = (unsigned)((c0 >> 24) & 0x1U);
    /* Verified sdk.lst (adc_core_digital_open:129928, audio_adc_mic_start:248473):
     * BR35 mic_dcc is ADC_CON1[19:16] (not [3:0]). */
    unsigned dcc = (unsigned)((ac1 >> 16) & 0xFU);
    int w = snprintf(buf, cap,
                     "ADA_CON0=0x%08X,ADA_CON1=0x%08X,ADC_CON1=0x%08X,PGA=%u,BIT24=%u,DCC=%u",
                     (unsigned)c0, (unsigned)c1, (unsigned)ac1, pga, b24, dcc);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int ops_diag_mic_set_preg(void *ctx, uint8_t en)
{
    (void)ctx;
    t3_bsp_audio_set_0db_en(en ? 1U : 0U);
    s_diag_preg_dirty = 1U;
    return 0;
}

static int ops_diag_mic_wake_probe(void *ctx, uint8_t en)
{
    (void)ctx;
    t3_audio_diag_set_wake_probe(en ? 1U : 0U);
    return 0;
}

static int ops_diag_mic_bench(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!buf || cap == 0U) return -200;
    t3_audio_diag_t d;
    int rc = t3_audio_diag_run_bench(&d);
    if (rc != 0) return rc;
    int trc[4] = { -1, -1, -1, -1 };
    t3_app_get_task_rcs(trc);
    int w = snprintf(
        buf, cap,
        "SYS=%u,FFT_US=%u/%u/%u/%u,ISR=%u/%u/%u,SR_US=%u/%u,WAKE=%u/%u/%u/%u,STK=%u,HWM=%u/%u,TRC=%d/%d/%d/%d",
        (unsigned)d.sys_hz,
        (unsigned)d.fft_us[0], (unsigned)d.fft_us[1], (unsigned)d.fft_us[2], (unsigned)d.fft_us[3],
        (unsigned)d.isr_cnt, (unsigned)d.isr_last_us, (unsigned)d.isr_max_us,
        (unsigned)d.srate_last_us, (unsigned)d.srate_max_us,
        (unsigned)d.wake_cnt, (unsigned)d.wake_p99_us, (unsigned)d.wake_max_us, (unsigned)d.wake_coalesced,
        (unsigned)d.stack_bytes_max, (unsigned)d.cap_ring_hwm, (unsigned)d.cap_overruns,
        trc[0], trc[1], trc[2], trc[3]
    );
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int ops_diag_dcache_fill(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!buf || cap == 0U) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t mic_on = s_mic.enabled;
    os_mutex_post(&s_snap_mutex);
    if (mic_on) return -221;
    uintptr_t addr = 0U;
    uint32_t len = 0U;
    int rc = t3_audio_diag_dcache_fill(&addr, &len);
    if (rc != 0) return rc;
    int w = snprintf(buf, cap, "ADDR=0x%08x,LEN=%u",
                     (unsigned)addr, (unsigned)len);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

static int ops_diag_dcache_check(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (!buf || cap == 0U) return -200;
    os_mutex_pend(&s_snap_mutex, 0);
    uint8_t mic_on = s_mic.enabled;
    os_mutex_post(&s_snap_mutex);
    if (mic_on) return -221;
    uintptr_t addr = 0U;
    uint32_t len = 0U, bad = 0U, first = 0U;
    int rc = t3_audio_diag_dcache_check(&addr, &len, &bad, &first);
    if (rc != 0) return rc;
    int w;
    if (bad == 0U) {
        w = snprintf(buf, cap, "OK,ADDR=0x%08x,LEN=%u,BAD=0",
                     (unsigned)addr, (unsigned)len);
    } else {
        w = snprintf(buf, cap, "FAIL,ADDR=0x%08x,LEN=%u,BAD=%u,FIRST=%u",
                     (unsigned)addr, (unsigned)len,
                     (unsigned)bad, (unsigned)first);
    }
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
static int ops_diag_mic_set_bl(void *ctx, uint8_t pct)
{
    (void)ctx;
    t3_bsp_backlight_set(pct);
    s_diag_bl_dirty = 1U;
    return 0;
}

static int ops_diag_aud_bench_start(void *ctx, uint16_t pkt_len, uint16_t dur_ms)
{
    (void)ctx;
    return t3_ble_scpi_diag_aud_bench_start(pkt_len, dur_ms);
}

static int ops_diag_aud_bench_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_ble_scpi_diag_aud_bench_status(buf, cap);
}

static int ops_diag_aud_force_drop(void *ctx)
{
    (void)ctx;
    t3_audio_diag_force_drop();
    return 0;
}

static int ops_diag_aud_force_expire(void *ctx)
{
    (void)ctx;
    t3_ui_disarm_rec_reason((uint8_t)T3_REC_ARM_REASON_EXPIRY);
    return 0;
}

static int ops_diag_set_unlocked(void *ctx, uint8_t unlock, uint8_t src)
{
    (void)ctx;
    uint8_t want = unlock ? 1U : 0U;
    uint8_t prev = s_diag_unlocked;
    if (!want) {
        /* G2: Locking aborts running jobs and restores persistent DIAG side effects */
        sampler_diag_restore_side_effects();
    }
    s_diag_unlocked = want;
    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "DIAG_MODE", (int32_t)want, (int32_t)src);
    /* Show C2-safe 3 s advisory popup on explicit unlock/lock state change */
    if (want != prev) {
        if (want) {
            (void)t3_sampler_adv_show("DIAGNOSTICS UNLOCKED|DISRUPTIVE CMDS ON|CLEARS ON *RST / BOOT",
                                      T3_DIAG_ADV_AUTO_MS, 1U);
        } else {
            (void)t3_sampler_adv_show("DIAGNOSTICS LOCKED|READ-ONLY QUERIES ONLY",
                                      T3_DIAG_ADV_AUTO_MS, 0U);
        }
    }
    return 0;
}

static int ops_diag_get_unlocked(void *ctx, uint8_t *unlocked)
{
    (void)ctx;
    if (!unlocked) return -200;
    *unlocked = s_diag_unlocked ? 1U : 0U;
    return 0;
}

static void ops_diag_log_locked(void *ctx, int32_t cmd_id)
{
    (void)ctx;
    t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "DIAG_LOCKED", cmd_id, 0);
}

static int ops_dbg_set_level(void *ctx, uint8_t level, uint8_t src)
{
    (void)ctx;
    if (level > T3_DBG_LEVEL_MAX) return -222;
    g_t3_dbg_level = level;
    t3_sampler_log_event(T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_DBG_LVL", (int32_t)level, (int32_t)src);
    return 0;
}

static int ops_dbg_get_level(void *ctx, uint8_t *level)
{
    (void)ctx;
    if (!level) return -200;
    *level = g_t3_dbg_level;
    return 0;
}

static int ops_diag_lcd_info(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_ui_diag_lcd_info(buf, cap);
}

static int ops_diag_lcd_probe(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_ui_diag_lcd_probe(buf, cap);
}

static int ops_fs_get_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_format_status(&s_fs, buf, cap);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_fs_catalog(void *ctx, const char *dir, char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_catalog(&s_fs, dir, buf, cap);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_fs_read_hex(void *ctx, const char *path, int32_t offset, int32_t len,
                           char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_read_hex(&s_fs, path, offset, len, buf, cap);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_fs_delete(void *ctx, const char *path)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_delete(&s_fs, path);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_fs_format(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_format(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_set_interval(void *ctx, int32_t interval_ms)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_set_interval(&s_fs, interval_ms, T3_CFG_SRC_SCPI);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_get_interval(void *ctx, uint32_t *interval_ms)
{
    (void)ctx;
    if (!interval_ms) return -200;
    os_mutex_pend(&s_fs_mutex, 0);
    *interval_ms = t3_fs_log_get_interval(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return 0;
}

static int ops_dlog_set_mode(void *ctx, uint8_t mode)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_set_mode(&s_fs, mode, T3_CFG_SRC_SCPI);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_get_mode(void *ctx, uint8_t *mode)
{
    (void)ctx;
    if (!mode) return -200;
    os_mutex_pend(&s_fs_mutex, 0);
    *mode = t3_fs_log_get_mode(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return 0;
}

static int ops_dlog_set_maxsize(void *ctx, int32_t max_size_b)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_set_maxsize(&s_fs, max_size_b, T3_CFG_SRC_SCPI);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_get_maxsize(void *ctx, uint32_t *max_size_b)
{
    (void)ctx;
    if (!max_size_b) return -200;
    os_mutex_pend(&s_fs_mutex, 0);
    *max_size_b = t3_fs_log_get_maxsize(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return 0;
}

static int ops_dlog_set_events(void *ctx, uint8_t enable)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_set_events(&s_fs, enable, T3_CFG_SRC_SCPI);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_get_events(void *ctx, uint8_t *enabled)
{
    (void)ctx;
    if (!enabled) return -200;
    os_mutex_pend(&s_fs_mutex, 0);
    *enabled = t3_fs_log_get_events(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return 0;
}

static int ops_dlog_start(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_start(&s_fs, t3_now_ms());
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_stop(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_stop(&s_fs, t3_now_ms(), 0);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_clear(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_clear(&s_fs);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_get_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_status(&s_fs, t3_now_ms(), buf, cap);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_dlog_read(void *ctx, int32_t start_idx, int32_t count, char *buf, size_t cap)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    int rc = t3_fs_log_read(&s_fs, t3_now_ms(), start_idx, count, buf, cap);
    os_mutex_post(&s_fs_mutex);
    return rc;
}

static int ops_help_topics(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_help_format_topics(buf, cap);
}

static int ops_help_query(void *ctx, const char *topic, int32_t start_line, char *buf, size_t cap)
{
    (void)ctx;
    return t3_help_query_topic(topic, start_line, buf, cap);
}

/* --- v0.6.0 Phase 5: SCPI OTA BSP Adapter & Sampler Ops --- */

static int ota_bsp_raw_read(void *ctx, uint32_t abs_addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_ota_raw_read(abs_addr, buf, len);
}

static int ota_bsp_res_erase(void *ctx, uint32_t abs_addr)
{
    (void)ctx;
    return t3_bsp_ota_res_backup_erase(abs_addr);
}

static int ota_bsp_res_prog(void *ctx, uint32_t abs_addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    return t3_bsp_ota_res_backup_prog(abs_addr, buf, len);
}

static int ota_bsp_enter_commit(void *ctx, const t3_ota_commit_plan_t *plan)
{
    (void)ctx;
    t3_mem_probe();
    spin_lock(&s_mem_lock);
    uint32_t fl = s_heap_boot_floor;
    uint32_t pm = s_heap_port_min;
    spin_unlock(&s_mem_lock);
    t3_bsp_ota_set_precommit_heap(fl, pm);
    return t3_bsp_ota_commit_enter(plan);
}

static void ota_bsp_stop_peripherals(void *ctx)
{
    (void)ctx;
    os_mutex_pend(&s_fs_mutex, 0);
    (void)t3_fs_log_stop(&s_fs, t3_now_ms(), 0);
    os_mutex_post(&s_fs_mutex);
    t3_audio_cap_hard_abort();
    (void)t3_sampler_mic_set_state(0U, T3_CFG_SRC_SCPI);
}

static void ota_bsp_paint_committing(void *ctx)
{
    (void)ctx;
    t3_ui_show_ota_committing();
}

static void ota_bsp_hide_committing(void *ctx)
{
    (void)ctx;
    t3_ui_hide_ota_committing();
}

static void ota_bsp_delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    os_time_dly((int)((ms + 9U) / 10U));
}

static const t3_ota_ops_t s_bsp_ota_ops = {
    .raw_read            = ota_bsp_raw_read,
    .res_backup_erase_4k = ota_bsp_res_erase,
    .res_backup_prog     = ota_bsp_res_prog,
    .enter_ram_commit    = ota_bsp_enter_commit,
    .stop_peripherals    = ota_bsp_stop_peripherals,
    .paint_committing    = ota_bsp_paint_committing,
    .hide_committing     = ota_bsp_hide_committing,
    .delay_ms            = ota_bsp_delay_ms,
    .fs_lock             = acl_fs_lock_cb,
    .fs_unlock           = acl_fs_unlock_cb,
};

static uint8_t s_ota_inited = 0U;

static void ota_ensure_init(void)
{
    if (!s_ota_inited) {
        t3_ota_init(&s_ota, &s_fs, &s_bsp_ota_ops, NULL);
        s_ota_inited = 1U;
    }
}

/* Verify takes seconds of computing, so it runs in its own low-priority task ("t3_ota") below
 * t3_ui so the screen, touch, and Bluetooth stay responsive. Only t3_scpi starts/kills it; killed
 * before COMMit and on ABORt/*RST so 0 B of t3_ota stack/TCB remains during RAM0-tight commit. */
static volatile uint8_t     s_ota_task_idle = 1U;
static uint8_t              s_ota_sem_ok    = 0U;
static uint8_t              s_ota_task_ok   = 0U;
static OS_SEM               s_ota_vfy_sem;
static int                  s_ota_vfy_rc;
static t3_ota_verify_info_t s_ota_vfy_info;
static char                 s_ota_vfy_detail[64];

static void ota_verify_job(void)
{
    os_mutex_pend(&s_ota_mutex, 0);
    memset(&s_ota_vfy_info, 0, sizeof(s_ota_vfy_info));
    s_ota_vfy_detail[0] = '\0';
    uint8_t was_cancel = s_ota.cancel;
    if (was_cancel) {
        snprintf(s_ota_vfy_detail, sizeof(s_ota_vfy_detail), "cancelled");
        s_ota_vfy_rc = -1;
    } else {
        s_ota_vfy_rc = t3_ota_verify(&s_ota, &s_ota_vfy_info, s_ota_vfy_detail, sizeof(s_ota_vfy_detail));
        was_cancel = s_ota.cancel;
    }
    int rc = s_ota_vfy_rc;
    s_ota_vfy_run = 0U; /* MUST clear inside s_ota_mutex before preempting to t3_scpi! */
    os_mutex_post(&s_ota_mutex);
    if (rc != 0 && !was_cancel) {
        t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "OTA_ERR", 1, (int32_t)rc);
    }
}

static void ota_verify_task(void *priv)
{
    (void)priv;
    for (;;) {
        s_ota_task_idle = 1U;
        os_sem_pend(&s_ota_vfy_sem, 0);
        ota_verify_job();
    }
}

static void ota_verify_task_kill(void)
{
    if (!s_ota_task_ok) return;
    while (s_ota_vfy_run || !s_ota_task_idle) {
        os_time_dly(1);
    }
    os_time_dly(1); /* let t3_ota park cleanly on os_sem_pend() with zero locks held */
    if (task_kill("t3_ota") == 0) {
        s_ota_task_ok = 0U;
    }
}

static void ota_verify_start(void)
{
    if (s_ota_vfy_run) return; /* caller gets the result of the running one */
    ota_ensure_init();
    s_ota.cancel  = 0U;
    s_ota_vfy_run = 1U;
    if (!s_ota_sem_ok) {
        os_sem_create(&s_ota_vfy_sem, 0);
        s_ota_sem_ok = 1U;
    }
    if (!s_ota_task_ok) {
        os_sem_set(&s_ota_vfy_sem, 0);
        s_ota_task_idle = 1U;
        s_ota_task_ok = (task_create(ota_verify_task, NULL, "t3_ota") == 0) ? 1U : 0U;
    }
    if (s_ota_task_ok) {
        s_ota_task_idle = 0U;
        os_sem_post(&s_ota_vfy_sem);
    } else {
        ota_verify_job(); /* fallback when RAM0 is too low for task stack */
    }
}

static int ops_ota_begin(void *ctx, uint32_t total_len, uint32_t file_crc32, uint8_t clear_logs)
{
    (void)ctx;
    if (!t3_sampler_diag_is_unlocked() && !t3_ui_is_ota_armed(NULL)) {
        return -221;
    }
    if (s_ota_vfy_run) return -200;
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int rc = t3_ota_begin(&s_ota, total_len, file_crc32, clear_logs);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_ota_data(void *ctx, uint32_t offset, const char *b64_str, size_t b64_len)
{
    (void)ctx;
    if (s_ota_vfy_run) return -200;
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int seq_mm = 0;
    int rc = t3_ota_data(&s_ota, offset, b64_str, b64_len, &seq_mm);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_ota_pos(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (s_ota_vfy_run) return t3_ota_pos(&s_ota, buf, cap);
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int rc = t3_ota_pos(&s_ota, buf, cap);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_ota_verify(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    ota_verify_start();
    while (s_ota_vfy_run) os_time_dly(2);
    const t3_ota_verify_info_t info = s_ota_vfy_info;
    const char *detail = s_ota_vfy_detail;
    int rc = s_ota_vfy_rc;
    if (rc == 0) {
        snprintf(buf, cap, "1,%lu,0x%08X,0x%04X,%lu,\"%s\"",
                 (unsigned long)info.app_len,
                 (unsigned)info.app_crc32,
                 (unsigned)info.app_dcrc1,
                 (unsigned long)info.extent_cnt,
                 detail);
    } else {
        snprintf(buf, cap, "0,0,0x00000000,0x0000,0,\"%s\"", detail);
    }
    return 0;
}

static int ops_ota_commit(void *ctx)
{
    (void)ctx;
    if (s_ota_vfy_run) return -200;
    ota_verify_task_kill();
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int rc = t3_ota_commit(&s_ota);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_ota_abort(void *ctx)
{
    (void)ctx;
    t3_ui_disarm_ota();
    s_ota.cancel = 1U;
    while (s_ota_vfy_run) os_time_dly(1);
    ota_verify_task_kill();
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int rc = t3_ota_abort(&s_ota);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_ota_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    uint8_t armed = (t3_sampler_diag_is_unlocked() || t3_ui_is_ota_armed(NULL)) ? 1U : 0U;
    if (s_ota_vfy_run) return t3_ota_status(&s_ota, armed, buf, cap);
    os_mutex_pend(&s_ota_mutex, 0);
    ota_ensure_init();
    int rc = t3_ota_status(&s_ota, armed, buf, cap);
    os_mutex_post(&s_ota_mutex);
    return rc;
}

static int ops_diag_ota_spiprobe(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_bsp_ota_spiprobe(buf, (u32)cap);
}

static int ops_syst_reboot(void *ctx)
{
    (void)ctx;
    if (!t3_sampler_diag_is_unlocked() && !t3_ui_is_ota_armed(NULL)) {
        return -221;
    }
    os_mutex_pend(&s_fs_mutex, 0);
    (void)t3_fs_log_stop(&s_fs, t3_now_ms(), 0);
    os_mutex_post(&s_fs_mutex);
    t3_audio_cap_hard_abort();
    (void)t3_sampler_mic_set_state(0U, T3_CFG_SRC_SCPI);
    t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "SYST_REBOOT", 0, 0);
    os_time_dly(5);
    t3_bsp_soft_reboot();
    return 0;
}

static int ops_diag_ota_last(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_bsp_ota_last_status(buf, (u32)cap);
}

static int ops_diag_crash_status(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return t3_bsp_diag_crash_status(buf, (u32)cap);
}

static int ops_diag_crash_clear(void *ctx)
{
    (void)ctx;
    t3_usb_dbg_clear();
    return 0;
}

static int ops_ble_peer_q(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return s_acl_ready ? t3_ble_acl_get_peer(&s_ble_acl, buf, cap) : -200;
}

static int ops_ble_acl_q(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    return s_acl_ready ? t3_ble_acl_get_status(&s_ble_acl, buf, cap) : -200;
}

static int ops_ble_acl_add(void *ctx, const char *arg)
{
    (void)ctx;
    return s_acl_ready ? t3_ble_acl_add(&s_ble_acl, arg) : -200;
}

static int ops_ble_acl_set_state(void *ctx, uint8_t enable)
{
    (void)ctx;
    return s_acl_ready ? t3_ble_acl_set_state(&s_ble_acl, enable) : -200;
}

static int ops_ble_acl_clear(void *ctx)
{
    (void)ctx;
    int rc = s_acl_ready ? t3_ble_acl_clear(&s_ble_acl) : -200;
    if (rc == 0) {
        t3_sampler_log_event(T3_EVSEV_NOTICE, T3_EVSRC_SYS, "BLE_ACL_CLR", 0, 0);
    }
    return rc;
}

static const t3_meas_ops_t s_sampler_ops = {
    .get_snapshot       = ops_get_snap,
    .reset_accumulators = ops_reset_acc,
    .zero_current       = ops_zero_curr,
    .set_curr_deadband  = ops_set_curr_db,
    .get_curr_deadband  = ops_get_curr_db,
    .set_avg_count      = ops_set_avg,
    .set_ina_ctime      = ops_set_ina_ctime,
    .get_ina_ctime      = ops_get_ina_ctime,
    .set_samp_rate      = ops_set_samp_rate,
    .get_samp_rate      = ops_get_samp_rate,
    .get_samp_status    = ops_get_samp_status,
    .trigger_ripple     = ops_trig_ripp,
    .get_ble_info       = ops_get_ble,
    .reset_defaults     = ops_reset_def,
    .self_test          = ops_self_test,
    .set_rotation       = ops_set_rot,
    .get_rotation       = ops_get_rot,
    .zero_altitude      = ops_zero_alt,
    .time_set_date      = ops_time_set_date,
    .time_get_date      = ops_time_get_date,
    .time_set_hms       = ops_time_set_hms,
    .time_get_hms       = ops_time_get_hms,
    .time_set_epoch_ms  = ops_time_set_epoch_ms,
    .time_get_epoch_ms  = ops_time_get_epoch_ms,
    .time_get_uptime_ms = ops_time_get_uptime_ms,
    .log_pop            = ops_log_pop,
    .log_stats          = ops_log_stats,
    .log_clear          = ops_log_clear,
    .vib_set_state      = ops_vib_set_state,
    .vib_get_state      = ops_vib_get_state,
    .vib_set_range      = ops_vib_set_range,
    .vib_get_range      = ops_vib_get_range,
    .vib_set_threshold  = ops_vib_set_threshold,
    .vib_get_threshold  = ops_vib_get_threshold,
    .vib_get_status     = ops_vib_get_status,
    .vib_get_meas       = ops_vib_get_meas,
    .mic_set_state      = ops_mic_set_state,
    .mic_get_state      = ops_mic_get_state,
    .mic_set_gain       = ops_mic_set_gain,
    .mic_get_gain       = ops_mic_get_gain,
    .mic_set_low        = ops_mic_set_low,
    .mic_get_low        = ops_mic_get_low,
    .mic_set_high       = ops_mic_set_high,
    .mic_get_high       = ops_mic_get_high,
    .mic_set_hyst       = ops_mic_set_hyst,
    .mic_get_hyst       = ops_mic_get_hyst,
    .mic_set_dwell      = ops_mic_set_dwell,
    .mic_get_dwell      = ops_mic_get_dwell,
    .mic_get_status     = ops_mic_get_status,
    .mic_get_meas       = ops_mic_get_meas,
    .mic_set_srate      = ops_mic_set_srate,
    .mic_get_srate      = ops_mic_get_srate,
    .mic_set_dcc        = ops_mic_set_dcc,
    .mic_get_dcc        = ops_mic_get_dcc,
    .mic_set_fft_size   = ops_mic_set_fft_size,
    .mic_get_fft_size   = ops_mic_get_fft_size,
    .mic_set_fft_window = ops_mic_set_fft_window,
    .mic_get_fft_window = ops_mic_get_fft_window,
    .mic_get_fft_freq   = ops_mic_get_fft_freq,
    .mic_get_fft_spec   = ops_mic_get_fft_spec,
    .aud_cap_set_mode   = ops_aud_cap_set_mode,
    .aud_cap_get_mode   = ops_aud_cap_get_mode,
    .aud_cap_set_codec  = ops_aud_cap_set_codec,
    .aud_cap_get_codec  = ops_aud_cap_get_codec,
    .aud_cap_set_dur    = ops_aud_cap_set_dur,
    .aud_cap_get_dur    = ops_aud_cap_get_dur,
    .aud_cap_start      = ops_aud_cap_start,
    .aud_cap_stop       = ops_aud_cap_stop,
    .aud_cap_status     = ops_aud_cap_status,
    .att_get            = ops_att_get,
    .att_zero           = ops_att_zero,
    .att_zero_clear     = ops_att_zero_clear,
    .acc_cal_set        = ops_acc_cal_set,
    .acc_cal_get        = ops_acc_cal_get,
    .acc_cal_clear      = ops_acc_cal_clear,
    .ripp_cal_set       = ops_ripp_cal_set,
    .ripp_cal_get       = ops_ripp_cal_get,
    .ripp_cal_clear     = ops_ripp_cal_clear,
    .curr_rev_set       = ops_curr_rev_set,
    .curr_rev_get       = ops_curr_rev_get,
    .curr_rev_auto_get  = ops_curr_rev_auto_get,
    .curr_rev_board_get = ops_curr_rev_board_get,
    .cal_store          = ops_cal_store,
    .cal_load           = ops_cal_load,
    .cal_get_status     = ops_cal_get_status,
    .cal_get_oem        = ops_cal_get_oem,
    .popup_show         = ops_popup_show,
    .popup_get          = ops_popup_get,
    .popup_clear        = ops_popup_clear,
    .diag_set_unlocked  = ops_diag_set_unlocked,
    .diag_get_unlocked  = ops_diag_get_unlocked,
    .diag_log_locked    = ops_diag_log_locked,
    .dbg_set_level      = ops_dbg_set_level,
    .dbg_get_level      = ops_dbg_get_level,
    .lock_set_remote    = ops_lock_set_remote,
    .lock_get_mask      = ops_lock_get_mask,
    .diag_touch_tap     = ops_diag_tap,
    .diag_touch_swipe   = ops_diag_swipe,
    .diag_key           = ops_diag_key,
    .diag_set_page      = ops_diag_page,
    .diag_set_rotation  = ops_diag_set_rot,
    .diag_get_ui_state  = ops_diag_state,
    .diag_i2c_scan        = ops_diag_i2c_scan,
    .diag_i2c_set_mode    = ops_diag_i2c_set_mode,
    .diag_i2c_get_mode    = ops_diag_i2c_get_mode,
    .diag_i2c_stress_start = ops_diag_i2c_stress_start,
    .diag_i2c_stress_abort = ops_diag_i2c_stress_abort,
    .diag_i2c_get_stats   = ops_diag_i2c_get_stats,
    .diag_i2c_reset_stats = ops_diag_i2c_reset_stats,
    .diag_get_mem         = ops_diag_get_mem,
    .diag_get_mem_peak    = ops_diag_get_mem_peak,
    .diag_get_stack       = ops_diag_get_stack,
    .diag_log_burst       = ops_diag_log_burst,
    .diag_vib_hold        = ops_diag_vib_hold,
    .diag_vib_motor       = ops_diag_vib_motor,
    .diag_mic_regs        = ops_diag_mic_regs,
    .diag_mic_set_preg    = ops_diag_mic_set_preg,
    .diag_mic_wake_probe  = ops_diag_mic_wake_probe,
    .diag_mic_bench       = ops_diag_mic_bench,
    .diag_dcache_fill     = ops_diag_dcache_fill,
    .diag_dcache_check    = ops_diag_dcache_check,
    .diag_mic_set_bl      = ops_diag_mic_set_bl,
    .diag_aud_bench_start = ops_diag_aud_bench_start,
    .diag_aud_bench_status = ops_diag_aud_bench_status,
    .diag_aud_force_drop  = ops_diag_aud_force_drop,
    .diag_aud_force_expire = ops_diag_aud_force_expire,
    .diag_lcd_info        = ops_diag_lcd_info,
    .diag_lcd_probe       = ops_diag_lcd_probe,
    .set_home_layout      = ops_set_home_layout,
    .get_home_layout      = ops_get_home_layout,
    .set_theme            = ops_set_theme,
    .get_theme            = ops_get_theme,
    .set_units            = ops_set_units,
    .get_units            = ops_get_units,
    .fs_get_status        = ops_fs_get_status,
    .fs_catalog           = ops_fs_catalog,
    .fs_read_hex          = ops_fs_read_hex,
    .fs_delete            = ops_fs_delete,
    .fs_format            = ops_fs_format,
    .dlog_set_interval    = ops_dlog_set_interval,
    .dlog_get_interval    = ops_dlog_get_interval,
    .dlog_set_mode        = ops_dlog_set_mode,
    .dlog_get_mode        = ops_dlog_get_mode,
    .dlog_set_maxsize     = ops_dlog_set_maxsize,
    .dlog_get_maxsize     = ops_dlog_get_maxsize,
    .dlog_set_events      = ops_dlog_set_events,
    .dlog_get_events      = ops_dlog_get_events,
    .dlog_start           = ops_dlog_start,
    .dlog_stop            = ops_dlog_stop,
    .dlog_clear           = ops_dlog_clear,
    .dlog_get_status      = ops_dlog_get_status,
    .dlog_read            = ops_dlog_read,
    .help_topics          = ops_help_topics,
    .help_query           = ops_help_query,
    .ota_begin            = ops_ota_begin,
    .ota_data             = ops_ota_data,
    .ota_pos              = ops_ota_pos,
    .ota_verify           = ops_ota_verify,
    .ota_commit           = ops_ota_commit,
    .ota_abort            = ops_ota_abort,
    .ota_status           = ops_ota_status,
    .diag_ota_spiprobe    = ops_diag_ota_spiprobe,
    .syst_reboot          = ops_syst_reboot,
    .diag_ota_last        = ops_diag_ota_last,
    .diag_crash_status    = ops_diag_crash_status,
    .diag_crash_clear     = ops_diag_crash_clear,
    .ble_peer_q           = ops_ble_peer_q,
    .ble_acl_q            = ops_ble_acl_q,
    .ble_acl_add          = ops_ble_acl_add,
    .ble_acl_set_state    = ops_ble_acl_set_state,
    .ble_acl_clear        = ops_ble_acl_clear,
    .trace_get_status     = ops_trace_get_status,
    .trace_read_raw       = ops_trace_read_raw,
};

const t3_meas_ops_t *t3_sampler_get_meas_ops(void)
{
    return &s_sampler_ops;
}
