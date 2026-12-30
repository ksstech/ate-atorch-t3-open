/*
 * SPDX-License-Identifier: GPL-3.0-only
 * From Open-Atorch-T3 (https://github.com/ThomasSebastianLE/Open-Atorch-T3, commit b60c326)
 * Modifications Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 * Modified 2026-12 by ate-atorch-t3-open (GPLv3 s.5a): added HW_IIC_0 bus control,
 * 400 Hz SC7A20 FIFO & full-scale range, BR35 mic ADC PGA/DCC/rate, motor blanking,
 * gated diagnostic API declarations, bounded T3C1 nvcal & 704 KiB LittleFS NOR flash
 * hooks, and removed legacy 0xFFE0 BLE prototypes.
 */
#ifndef T3_BSP_H
#define T3_BSP_H

#include "typedef.h"

typedef struct {
    u8  ina226_ok;
    u16 ina226_die_id;
    u8  sc7a20_ok;
    u8  bmp280_ok;
    u8  ens220_ok;
} t3_sensor_inventory_t;

typedef struct {
    u8  valid;
    u16 raw_bus;
    s16 raw_shunt;
} t3_meter_sample_t;

typedef struct {
    u8  valid;
    s16 ax;
    s16 ay;
    s16 az;
} t3_accel_sample_t;

typedef struct {
    u8  valid;
    u8  is_ens220;
    u32 pressure_pa;
    s16 temp_centi_c;
    s32 altitude_dm; /* 0.1 m resolution */
} t3_baro_sample_t;

typedef struct {
    u8  drv;          /* 0=SOFT, 1=HW0, 2=HWP11 */
    u16 khz;          /* 100 or 400 */
    u32 tx_ok;
    u32 nack;
    u32 timeout;
    u32 reslock_busy;
    u32 recovery;
    u32 clk_reinit;
    u32 busoff;
} t3_bsp_i2c_bus_stats_t;

void t3_bsp_init(void);
const t3_sensor_inventory_t *t3_bsp_get_inventory(void);
u8 t3_bsp_detect_board(void); /* one barometer probe; updates the inventory, returns T3_BOARD_* */

int  t3_bsp_i2c_set_mode(u8 bus, u8 drv, u16 khz);
int  t3_bsp_i2c_probe(u8 bus, u8 addr7);
int  t3_bsp_i2c_read_reg(u8 bus, u8 addr7, u8 reg, u8 *buf, u8 len);
int  t3_bsp_i2c_write_reg(u8 bus, u8 addr7, u8 reg, const u8 *buf, u8 len);
void t3_bsp_i2c_get_mode(u8 bus, u8 *drv, u16 *khz);
int  t3_bsp_i2c_scan(u8 bus, u8 *addrs_out, u8 max_addrs, u8 *count_out);
void t3_bsp_i2c_get_stats(u8 bus, t3_bsp_i2c_bus_stats_t *out);
void t3_bsp_i2c_reset_stats(u8 bus);
int  t3_bsp_tp_set_dis_autosleep(u8 enable);
u8   t3_bsp_tp_get_chip_id(void);

int  t3_bsp_read_ina226(t3_meter_sample_t *out);
int  t3_bsp_read_sc7a20(t3_accel_sample_t *out);
int  t3_bsp_sc7a20_set_range(u8 range_g);
u8   t3_bsp_sc7a20_get_range(void);
int  t3_bsp_sc7a20_set_fifo_mode(u8 enable);
int  t3_bsp_sc7a20_drain_fifo(t3_accel_sample_t *out, u8 max_samples, u8 *out_count, u8 *out_ovrn);
int  t3_bsp_read_baro(t3_baro_sample_t *out, u32 sea_level_pa);
void t3_bsp_read_usb_dp_dm(s32 *dp_mv, s32 *dm_mv);
int  t3_bsp_read_ntc_deci_c(s16 *temp_deci_c);
int  t3_bsp_capture_ripple(u16 *samples_mv, u16 count, u32 *vpp_mv, u32 *freq_hz);
#include "t3_meas.h"
int  t3_bsp_read_oem_cal(t3_oem_cal_t *out);
int  t3_bsp_nvcal_read(u32 addr, u8 *buf, u32 len);
int  t3_bsp_nvcal_write(u32 addr, const u8 *buf, u32 len);
int  t3_bsp_nvcal_erase_4k(u32 addr);
int  t3_bsp_lfs_read(u32 rel_off, u8 *buf, u32 len);
int  t3_bsp_lfs_prog(u32 rel_off, const u8 *buf, u32 len);
int  t3_bsp_lfs_erase_4k(u32 rel_off);
int  t3_bsp_ota_raw_read(u32 abs_addr, u8 *buf, u32 len);
int  t3_bsp_ota_res_backup_erase(u32 abs_addr);
int  t3_bsp_ota_res_backup_prog(u32 abs_addr, const u8 *buf, u32 len);
int  t3_bsp_ota_commit_enter(const void *plan);
void t3_bsp_ota_set_precommit_heap(u32 floor_b, u32 port_min_b);
int  t3_bsp_ota_spiprobe(char *buf, u32 cap);
void t3_bsp_soft_reboot(void);
int  t3_bsp_ota_last_status(char *buf, u32 cap);
int  t3_bsp_diag_crash_status(char *buf, u32 cap);
int  t3_bsp_audio_start(void);
void t3_bsp_audio_stop(void);
int  t3_bsp_audio_is_running(void);
int  t3_bsp_audio_set_gain(u8 gain);
u8   t3_bsp_audio_get_gain(void);
int  t3_bsp_audio_set_srate(u16 srate);
u16  t3_bsp_audio_get_srate(void);
int  t3_bsp_audio_set_dcc(u8 dcc);
u8   t3_bsp_audio_get_dcc(void);
int  t3_bsp_audio_get_levels(u8 *out_db);
int  t3_bsp_audio_get_snapshot(s16 *out_buf, u16 n, u32 *out_seq);
void t3_bsp_audio_set_irq_hook(void (*hook)(unsigned long irq_us, const s16 *pcm, u16 count, u32 seq));
const volatile u32 *t3_bsp_audio_pp_wr_ptr(void);
void t3_bsp_audio_get_dcache_pool(void **out_ptr, u32 *out_len);
void t3_bsp_audio_set_0db_en(u8 en);
void t3_bsp_audio_get_regs_ex(u32 *ada_con0, u32 *ada_con1, u32 *adc_con1);
void t3_bsp_audio_get_diag_stats(u32 *isr_cnt, u32 *isr_last_us, u32 *isr_max_us,
                                 u32 *srate_last_us, u32 *srate_max_us,
                                 u32 *sys_hz);
void t3_bsp_audio_reset_diag_stats(void);
void t3_bsp_get_touch(s16 *x, s16 *y, u8 *pressed);
/* T3_DIAG_CANDIDATE: USB vendor diag (wValue 0xFD), kept for lab diagnostics, planned for future gating */
void t3_bsp_get_usb_diag(u8 out16[16]);
u32  t3_bsp_scan_keys(void);
void t3_bsp_motor_buzz_ex(u16 duration_ms, u8 duty_pct, u8 blank_vib);
int  t3_bsp_motor_is_blanked(void);
void t3_bsp_backlight_set(u8 percent);
u8   t3_bsp_backlight_get(void);
void t3_bsp_enter_uboot(void);

/* T3_DIAG_CANDIDATE: USB crash/log ring buffer (reserves 2 KiB RAM0 @ 0x136600 via upstream sdk_ld.c, planned for future gating) */
#define T3_DBG_ADDR         0x00136600UL
#define T3_DBG_SIZE         0x00000800UL
#define T3_DBG_MAGIC        0x54334442UL /* "T3DB" */
#define T3_DBG_CRASH_MAGIC  0x43525348UL /* "CRSH" */
#define T3_DBG_OTA_MAGIC    0x4F540000UL /* "OT" in upper 16 bits */
#define T3_DBG_LOG_CAP      984U
#define T3_DBG_EXCPT_CAP    1024U

/* T3_DIAG_CANDIDATE: USB crash/log RAM layout served by upstream user_setup.c (0xC0-0xDF/0xF9) and debug_uart_config.c */
typedef struct __attribute__((packed)) {
    u32 magic;
    u32 crash_magic;
    u32 boot_count;
    u16 log_head;
    u16 log_len;
    u16 excpt_len;
    u16 flags;       /* bit0=in_safe_mode, bit1=excpt_truncated */
    u32 stage;       /* (stage<<24)|(sub<<16)|progress */
    u32 ota_status;  /* T3_DBG_OTA_MAGIC | (stage<<8) | (rc & 0xFF) */
    u32 ota_detail;  /* pre-erase JEDEC | (probe_ok<<24) or error detail */
    u32 ota_heap_floor; /* pre-commit boot-lifetime heap floor (bytes) */
    u32 ota_port_min;   /* pre-commit xPortGetMinimumEverFreeHeapSize() (bytes) */
    char log[T3_DBG_LOG_CAP];
    char excpt[T3_DBG_EXCPT_CAP];
} t3_usb_dbg_t;

/* T3_DIAG_CANDIDATE: USB crash/log ring hooks called by upstream debug_uart_config.c and user_setup.c */
void t3_usb_dbg_put_log(char a);
void t3_usb_dbg_put_excpt(char a);
u8  *t3_usb_dbg_chunk_ptr(u8 chunk);
void t3_usb_dbg_clear(void);

#endif /* T3_BSP_H */
