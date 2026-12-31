/*
 * SPDX-License-Identifier: GPL-3.0-only
 * ATORCH T3 Low-Level BSP
 * From Open-Atorch-T3 (https://github.com/ThomasSebastianLE/Open-Atorch-T3, commit b60c326)
 * Modifications Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 * Modified 2026-12-16 by ate-atorch-t3-open (GPLv3 s.5a):
 *   - R1-11: validate tzflash_read return, FlashDB FDB_KV_WRITE status byte,
 *            and IEEE 802.3 CRC32 in t3_bsp_read_oem_cal().
 *   - R3-04: use clock-scaling-invariant jiffies_msec() instead of perf_counter
 *            timer_get_ms() (which drifts 6x slow under AC707N dynamic clock scaling).
 *   - v0.4 P0: add per-bus OS_MUTEX serialization, HW_IIC_0 / HW_P11_IIC_0
 *              hardware I2C backend with LSB_CRITICAL_HANDLE_REG baud refresh,
 *              exclusive HW0 crossbar pin release, SDA-low 9-clock recovery,
 *              bus stats/scan APIs, and CST816D DisAutoSleep control.
 *   - v0.4 P1-04: add 3-consecutive-failure -> 1000 ms stuck-bus backoff with
 *                 busoff counter so a stuck sensor bus never stalls BLE/UI/WDT.
 *   - v0.4 P4: add SC7A20 400 Hz hardware FIFO stream mode + FSS/OVRN drain
 *              and motor-buzz blanking window (V04-03, V04-09, V04-10).
 *   - v0.4 P5: harden t3_bsp_audio_start/get_levels (check set_buffs rc,
 *              seqlock snapshot copy, skip 16-bin DFT when bands16==NULL,
 *              clean 0..105 dBrel range).
 *   - v0.4 P6: add SC7A20 +/-2/4/8/16 g full-scale CTRL_REG4 control + binary mg scaling
 *              and runtime BR35 mic analog PGA gain (0..5, ADA_CON1[26:24]) + reg readback.
 *   - v0.6 P2: add task-context and address-bounded T3C1 NOR flash read/write/erase hooks
 *              (0x1F0000..0x1F1FFF & 0x1FE000..0x1FEFFF, ble_busy_wait_idle + tzflash_origin_read).
 *   - v0.6 P3: add task-context and address-bounded 704 KiB LittleFS NOR flash hooks
 *              (0x140000..0x1EFFFF, 176 x 4 KiB sectors, ble_busy_wait_idle + tzflash_origin_read).
 */
#include "app_config.h"
#include "system/includes.h"
#include "gpio.h"
#include "clock.h"
#include "iic_api.h"
#include "gpadc.h"
#include "asm/power/power_gate.h"
#include "tzflash_api.h"
#include "t3_meas.h"
#include "t3_audio_cap.h"
#include "t3_fft.h"
#include "audio_config.h"
#include "asm/audio_adc.h"
#include <math.h>

#include "t3_board.h"
#include "t3_bsp.h"
#include "t3_ble_scpi.h"

extern void go_mask_usb_updata(void);
extern int lcd_drv_backlight_ctrl(u8 percent);
extern unsigned long jiffies_msec(void);
extern unsigned long jiffies_usec(void);
extern int jiffies_usec2offset(unsigned long begin, unsigned long end);
static inline u32 t3_bsp_now_ms(void) { return (u32)jiffies_msec(); }

static t3_sensor_inventory_t g_inventory;
static u8 g_bsp_initialized = 0;
static u8 g_motor_pwm_ok = 0;
static u8 g_keys_initialized = 0;
static s16 g_tp_last_x = 0;
static s16 g_tp_last_y = 0;
static u8  g_tp_probe_addr = 0;
static u8  g_tp_chip_id = 0;
static u16 g_tp_ack_cnt = 0;
static u8  g_tp_raw5[5] = {0};
static volatile u8 g_tp_irq_pending = 0;
static u8  g_tp_pressed = 0;
static u32 g_tp_last_irq_ms = 0;

/* --- Unified HW (HW_IIC_0 / HW_P11_IIC_0) + Bit-banged Soft-I2C layer --- */

typedef struct {
    u32 scl_io;
    u32 sda_io;
    u8  drv;          /* 0=SOFT, 1=HW0, 2=HWP11 */
    u16 khz;          /* 100 or 400 */
    u8  hw_inited;
    volatile u8 baud_dirty;
    u32 last_lsb_hz;
    u32 last_sys_hz;
    u32 tx_ok;
    u32 nack;
    u32 timeout;
    u32 reslock_busy;
    u32 recovery;
    u32 clk_reinit;
    u32 busoff;
    u8  consec_err;
    u32 busoff_until_ms;
} t3_i2c_bus_t;

static t3_i2c_bus_t s_i2c[2] = {
    { .scl_io = T3_TP_SCL_IO,   .sda_io = T3_TP_SDA_IO,   .drv = 0, .khz = 100 },
    { .scl_io = T3_I2C1_SCL_IO, .sda_io = T3_I2C1_SDA_IO, .drv = 0, .khz = 100 },
};

static OS_MUTEX s_i2c_mutex[2];
static u8 s_i2c_mutex_ready = 0;

/* V04-01: iic_hw_v2.c has no clock-change callback; flag baud refresh on every LSB/sys clock change */
static void t3_i2c_clk_enter(void) {}
static void t3_i2c_clk_exit(void)
{
    s_i2c[0].baud_dirty = 1;
    s_i2c[1].baud_dirty = 1;
}
LSB_CRITICAL_HANDLE_REG(t3_i2c_clk, t3_i2c_clk_enter, t3_i2c_clk_exit)

static inline void t3_i2c_lock(u8 bus)
{
    if (s_i2c_mutex_ready && bus < 2U) {
        os_mutex_pend(&s_i2c_mutex[bus], 0);
    }
}

static inline void t3_i2c_unlock(u8 bus)
{
    if (s_i2c_mutex_ready && bus < 2U) {
        os_mutex_post(&s_i2c_mutex[bus]);
    }
}

static inline void soft_i2c_delay(const t3_i2c_bus_t *bus)
{
    udelay((bus->khz >= 400U) ? 1U : 5U);
}

static inline void soft_i2c_scl_high(const t3_i2c_bus_t *bus)
{
    gpio_set_mode(IO_PORT_SPILT(bus->scl_io), PORT_INPUT_PULLUP_10K);
}

static inline void soft_i2c_scl_low(const t3_i2c_bus_t *bus)
{
    gpio_set_mode(IO_PORT_SPILT(bus->scl_io), PORT_OUTPUT_LOW);
}

static inline void soft_i2c_sda_high(const t3_i2c_bus_t *bus)
{
    gpio_set_mode(IO_PORT_SPILT(bus->sda_io), PORT_INPUT_PULLUP_10K);
}

static inline void soft_i2c_sda_low(const t3_i2c_bus_t *bus)
{
    gpio_set_mode(IO_PORT_SPILT(bus->sda_io), PORT_OUTPUT_LOW);
}

static inline int soft_i2c_sda_read(const t3_i2c_bus_t *bus)
{
    return gpio_read(bus->sda_io) ? 1 : 0;
}

static void soft_i2c_bus_init(const t3_i2c_bus_t *bus)
{
    soft_i2c_sda_high(bus);
    soft_i2c_scl_high(bus);
    soft_i2c_delay(bus);
}

static void soft_i2c_start(const t3_i2c_bus_t *bus)
{
    soft_i2c_sda_high(bus);
    soft_i2c_scl_high(bus);
    soft_i2c_delay(bus);
    soft_i2c_sda_low(bus);
    soft_i2c_delay(bus);
    soft_i2c_scl_low(bus);
    soft_i2c_delay(bus);
}

static void soft_i2c_stop(const t3_i2c_bus_t *bus)
{
    soft_i2c_sda_low(bus);
    soft_i2c_delay(bus);
    soft_i2c_scl_high(bus);
    soft_i2c_delay(bus);
    soft_i2c_sda_high(bus);
    soft_i2c_delay(bus);
}

static int soft_i2c_write_byte(const t3_i2c_bus_t *bus, u8 byte)
{
    for (int i = 7; i >= 0; i--) {
        if ((byte >> i) & 1U) {
            soft_i2c_sda_high(bus);
        } else {
            soft_i2c_sda_low(bus);
        }
        soft_i2c_delay(bus);
        soft_i2c_scl_high(bus);
        soft_i2c_delay(bus);
        soft_i2c_scl_low(bus);
    }
    soft_i2c_sda_high(bus);
    soft_i2c_delay(bus);
    soft_i2c_scl_high(bus);
    soft_i2c_delay(bus);
    int nack = soft_i2c_sda_read(bus);
    soft_i2c_scl_low(bus);
    soft_i2c_delay(bus);
    return (nack == 0) ? 0 : -1;
}

static u8 soft_i2c_read_byte(const t3_i2c_bus_t *bus, int send_ack)
{
    u8 val = 0;
    soft_i2c_sda_high(bus);
    for (int i = 7; i >= 0; i--) {
        soft_i2c_delay(bus);
        soft_i2c_scl_high(bus);
        soft_i2c_delay(bus);
        if (soft_i2c_sda_read(bus)) {
            val |= (u8)(1U << i);
        }
        soft_i2c_scl_low(bus);
    }
    if (send_ack) {
        soft_i2c_sda_low(bus);
    } else {
        soft_i2c_sda_high(bus);
    }
    soft_i2c_delay(bus);
    soft_i2c_scl_high(bus);
    soft_i2c_delay(bus);
    soft_i2c_scl_low(bus);
    soft_i2c_sda_high(bus);
    soft_i2c_delay(bus);
    return val;
}

static int soft_i2c_read_reg_raw(const t3_i2c_bus_t *bus, u8 addr7, u8 reg, u8 *buf, u8 len)
{
    soft_i2c_start(bus);
    if (soft_i2c_write_byte(bus, (u8)(addr7 << 1)) != 0) {
        soft_i2c_stop(bus);
        return IIC_ERROR_DEV_ADDR_ACK_ERROR;
    }
    if (soft_i2c_write_byte(bus, reg) != 0) {
        soft_i2c_stop(bus);
        return IIC_ERROR_REG_ADDR_ACK_ERROR;
    }
    soft_i2c_start(bus);
    if (soft_i2c_write_byte(bus, (u8)((addr7 << 1) | 1U)) != 0) {
        soft_i2c_stop(bus);
        return IIC_ERROR_DEV_ADDR_ACK_ERROR;
    }
    for (u8 i = 0; i < len; i++) {
        buf[i] = soft_i2c_read_byte(bus, i + 1U < len);
    }
    soft_i2c_stop(bus);
    return (int)len;
}

static int soft_i2c_write_reg_raw(const t3_i2c_bus_t *bus, u8 addr7, u8 reg, const u8 *buf, u8 len)
{
    soft_i2c_start(bus);
    if (soft_i2c_write_byte(bus, (u8)(addr7 << 1)) != 0) {
        soft_i2c_stop(bus);
        return IIC_ERROR_DEV_ADDR_ACK_ERROR;
    }
    if (soft_i2c_write_byte(bus, reg) != 0) {
        soft_i2c_stop(bus);
        return IIC_ERROR_REG_ADDR_ACK_ERROR;
    }
    for (u8 i = 0; i < len; i++) {
        if (soft_i2c_write_byte(bus, buf[i]) != 0) {
            soft_i2c_stop(bus);
            return IIC_ERROR_REG_ADDR_ACK_ERROR;
        }
    }
    soft_i2c_stop(bus);
    return (int)len;
}

static int t3_i2c_hw_dev(u8 drv)
{
    return (drv == 1U) ? HW_IIC_0 : HW_P11_IIC_0;
}

static void t3_i2c_hw_deinit_locked(t3_i2c_bus_t *b)
{
    if (!b->hw_inited) {
        return;
    }
    hw_iic_deinit(t3_i2c_hw_dev(b->drv));
    /* V04-13: release crossbar function so HW_IIC_0 never drives two pin pairs */
    if (b->drv == 1U) {
        gpio_disable_function(IO_PORT_SPILT(b->scl_io), PORT_FUNC_IIC_SCL);
        gpio_disable_function(IO_PORT_SPILT(b->sda_io), PORT_FUNC_IIC_SDA);
    }
    gpio_set_mode(IO_PORT_SPILT(b->scl_io), PORT_INPUT_PULLUP_10K);
    gpio_set_mode(IO_PORT_SPILT(b->sda_io), PORT_INPUT_PULLUP_10K);
    b->hw_inited = 0;
}

static inline void t3_i2c_record_clk_locked(t3_i2c_bus_t *b, u32 lsb_hz, u32 sys_hz)
{
    b->baud_dirty  = 0;
    b->last_lsb_hz = lsb_hz;
    b->last_sys_hz = sys_hz;
}

static int t3_i2c_hw_init_locked(t3_i2c_bus_t *b, u8 drv, u16 khz)
{
    struct iic_master_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.role             = IIC_MASTER;
    cfg.scl_io           = (int)b->scl_io;
    cfg.sda_io           = (int)b->sda_io;
    cfg.io_mode          = PORT_INPUT_PULLUP_10K;
    cfg.hdrive           = PORT_DRIVE_STRENGT_8p0mA;
    cfg.master_frequency = (u32)khz * 1000U;
    /* Use polling primitives (hw_iic_start/tx/read_buf/stop) to avoid 368 us os_sem ISR overhead */
    cfg.ie_en            = 0U;
    cfg.irq_priority     = 3U;
    cfg.io_filter        = 1U;

    enum iic_state_enum st = hw_iic_init(t3_i2c_hw_dev(drv), &cfg);
    if (st != IIC_OK) {
        gpio_set_mode(IO_PORT_SPILT(b->scl_io), PORT_INPUT_PULLUP_10K);
        gpio_set_mode(IO_PORT_SPILT(b->sda_io), PORT_INPUT_PULLUP_10K);
        b->hw_inited = 0;
        return -1;
    }
    b->drv = drv;
    b->khz = khz;
    b->hw_inited = 1;
    t3_i2c_record_clk_locked(b, clk_get("lsb"), clk_get("sys"));
    return 0;
}

/* Refresh HW_IIC baud divisor whenever LSB/sys clocks scale, and return the active hw_iic_dev. */
static hw_iic_dev t3_i2c_prepare_hw_locked(t3_i2c_bus_t *b)
{
    hw_iic_dev dev = t3_i2c_hw_dev(b->drv);
    if (b->drv == 0U || !b->hw_inited) {
        return dev;
    }
    u32 cur_lsb = clk_get("lsb");
    u32 cur_sys = clk_get("sys");
    if (b->baud_dirty || cur_lsb != b->last_lsb_hz || cur_sys != b->last_sys_hz) {
        t3_i2c_record_clk_locked(b, cur_lsb, cur_sys);
        hw_iic_set_baud(dev, (u32)b->khz * 1000U);
        b->clk_reinit++;
    }
    return dev;
}

/* V04-13: 9-clock bus recovery ONLY when SDA is held low after a failed xfer */
static void t3_i2c_maybe_recover_locked(t3_i2c_bus_t *b)
{
    if (gpio_read(b->sda_io) != 0) {
        return;
    }
    u8  prev_drv = b->drv;
    u16 prev_khz = b->khz;
    if (prev_drv != 0U && b->hw_inited) {
        t3_i2c_hw_deinit_locked(b);
    }
    soft_i2c_sda_high(b);
    for (int i = 0; i < 9; i++) {
        soft_i2c_scl_low(b);
        udelay(5);
        soft_i2c_scl_high(b);
        udelay(5);
        if (gpio_read(b->sda_io) != 0) {
            break;
        }
    }
    soft_i2c_stop(b);
    b->recovery++;

    if (prev_drv != 0U) {
        if (t3_i2c_hw_init_locked(b, prev_drv, prev_khz) != 0) {
            b->drv = 0;
            soft_i2c_bus_init(b);
        }
    }
}

static void t3_i2c_account_err_locked(t3_i2c_bus_t *b, int rc, int is_probe)
{
    if (rc == IIC_ERROR_RESLOCK_BUSY) {
        b->reslock_busy++;
    } else if (rc == IIC_ERROR_DEV_ADDR_ACK_ERROR || rc == IIC_ERROR_REG_ADDR_ACK_ERROR) {
        if (!is_probe) {
            b->nack++;
        }
    } else {
        b->timeout++;
    }
    if (!is_probe) {
        t3_i2c_maybe_recover_locked(b);
        b->consec_err++;
        if (b->consec_err >= 3U) {
            b->consec_err = 0U;
            b->busoff_until_ms = t3_bsp_now_ms() + 1000U;
            b->busoff++;
        }
    }
}

static int t3_i2c_is_busoff_locked(t3_i2c_bus_t *b)
{
    if (b->busoff_until_ms == 0U) {
        return 0;
    }
    if ((s32)(t3_bsp_now_ms() - b->busoff_until_ms) < 0) {
        return 1;
    }
    b->busoff_until_ms = 0U;
    b->consec_err = 0U;
    return 0;
}

int t3_bsp_i2c_set_mode(u8 bus, u8 drv, u16 khz)
{
    if (bus > 1U || drv > 2U || (bus == 0U && drv == 2U) || (khz != 100U && khz != 400U)) {
        return -1;
    }

    int lock_both = (drv == 1U);
    if (lock_both) {
        t3_i2c_lock(0);
        t3_i2c_lock(1);
    } else {
        t3_i2c_lock(bus);
    }

    int rc = 0;
    /* V04-13: HW_IIC_0 is single crossbar; release from the other bus if held */
    if (drv == 1U) {
        u8 other = (u8)(1U - bus);
        if (s_i2c[other].drv == 1U) {
            t3_i2c_hw_deinit_locked(&s_i2c[other]);
            s_i2c[other].drv = 0;
            s_i2c[other].khz = 100U; /* P0-06: reset displaced bus to SOFT,100 */
            soft_i2c_bus_init(&s_i2c[other]);
        }
    }

    t3_i2c_bus_t *b = &s_i2c[bus];
    t3_i2c_hw_deinit_locked(b);
    b->consec_err = 0;
    b->busoff_until_ms = 0;

    if (drv == 0U) {
        b->drv = 0;
        b->khz = khz;
        soft_i2c_bus_init(b);
    } else {
        if (t3_i2c_hw_init_locked(b, drv, khz) != 0) {
            b->drv = 0;
            b->khz = 100U;
            soft_i2c_bus_init(b);
            rc = -1;
        }
    }

    if (lock_both) {
        t3_i2c_unlock(1);
        t3_i2c_unlock(0);
    } else {
        t3_i2c_unlock(bus);
    }
    return rc;
}

void t3_bsp_i2c_get_mode(u8 bus, u8 *drv, u16 *khz)
{
    if (bus > 1U) return;
    t3_i2c_lock(bus);
    if (drv) *drv = s_i2c[bus].drv;
    if (khz) *khz = s_i2c[bus].khz;
    t3_i2c_unlock(bus);
}

void t3_bsp_i2c_get_stats(u8 bus, t3_bsp_i2c_bus_stats_t *out)
{
    if (bus > 1U || !out) return;
    t3_i2c_lock(bus);
    out->drv          = s_i2c[bus].drv;
    out->khz          = s_i2c[bus].khz;
    out->tx_ok        = s_i2c[bus].tx_ok;
    out->nack         = s_i2c[bus].nack;
    out->timeout      = s_i2c[bus].timeout;
    out->reslock_busy = s_i2c[bus].reslock_busy;
    out->recovery     = s_i2c[bus].recovery;
    out->clk_reinit   = s_i2c[bus].clk_reinit;
    out->busoff       = s_i2c[bus].busoff;
    t3_i2c_unlock(bus);
}

void t3_bsp_i2c_reset_stats(u8 bus)
{
    if (bus > 1U) return;
    t3_i2c_lock(bus);
    s_i2c[bus].tx_ok           = 0;
    s_i2c[bus].nack            = 0;
    s_i2c[bus].timeout         = 0;
    s_i2c[bus].reslock_busy    = 0;
    s_i2c[bus].recovery        = 0;
    s_i2c[bus].clk_reinit      = 0;
    s_i2c[bus].busoff          = 0;
    s_i2c[bus].consec_err      = 0;
    s_i2c[bus].busoff_until_ms = 0;
    t3_i2c_unlock(bus);
}

/* Polling HW I2C helpers (mirrors SDK/cpu/components/iic_api.c:268-396 without os_sem ISR overhead) */
static int hw_i2c_poll_probe(hw_iic_dev dev, u8 addr7)
{
    int ret = hw_iic_check_busy(dev);
    if (ret != IIC_OK) return IIC_ERROR_BUSY;
    ret = hw_iic_start(dev);
    if (ret < 0) return ret;
    u8 ack = hw_iic_tx_byte(dev, (u8)(addr7 << 1));
    hw_iic_stop(dev);
    if (ack == 0U) {
        hw_iic_err_reset(dev);
        hw_iic_reset(dev);
        return IIC_ERROR_DEV_ADDR_ACK_ERROR;
    }
    return 0;
}

static int hw_i2c_poll_read_reg(hw_iic_dev dev, u8 addr7, u8 reg, u8 *buf, int len)
{
    if (hw_iic_check_busy(dev) != IIC_OK) return IIC_ERROR_BUSY;
    int ret = hw_iic_start(dev);
    if (ret < 0) return ret;

    if (hw_iic_tx_byte(dev, (u8)(addr7 << 1)) == 0U) {
        ret = IIC_ERROR_DEV_ADDR_ACK_ERROR;
        goto exit_stop;
    }
    if (hw_iic_tx_byte(dev, reg) == 0U) {
        ret = IIC_ERROR_REG_ADDR_ACK_ERROR;
        goto exit_stop;
    }
    ret = hw_iic_start(dev);
    if (ret < 0) goto exit_stop;
    if (hw_iic_tx_byte(dev, (u8)((addr7 << 1) | 1U)) == 0U) {
        ret = IIC_ERROR_DEV_ADDR_ACK_ERROR;
        goto exit_stop;
    }
    ret = hw_iic_read_buf(dev, buf, len);
exit_stop:
    hw_iic_stop(dev);
    if (ret != len) {
        hw_iic_err_reset(dev);
        hw_iic_reset(dev);
    }
    return ret;
}

static int hw_i2c_poll_write_reg(hw_iic_dev dev, u8 addr7, u8 reg, const u8 *buf, int len)
{
    if (hw_iic_check_busy(dev) != IIC_OK) return IIC_ERROR_BUSY;
    int ret = hw_iic_start(dev);
    if (ret < 0) return ret;

    if (hw_iic_tx_byte(dev, (u8)(addr7 << 1)) == 0U) {
        ret = IIC_ERROR_DEV_ADDR_ACK_ERROR;
        goto exit_stop;
    }
    if (hw_iic_tx_byte(dev, reg) == 0U) {
        ret = IIC_ERROR_REG_ADDR_ACK_ERROR;
        goto exit_stop;
    }
    ret = (len > 0) ? hw_iic_write_buf(dev, buf, len) : 0;
exit_stop:
    hw_iic_stop(dev);
    if (ret != len) {
        hw_iic_err_reset(dev);
        hw_iic_reset(dev);
    }
    return ret;
}

int t3_bsp_i2c_probe(u8 bus, u8 addr7)
{
    if (bus > 1U) return -1;
    t3_i2c_lock(bus);
    t3_i2c_bus_t *b = &s_i2c[bus];
    int ok = -1;

    if (b->drv == 0U) {
        soft_i2c_start(b);
        ok = soft_i2c_write_byte(b, (u8)(addr7 << 1));
        soft_i2c_stop(b);
    } else {
        int rc = hw_i2c_poll_probe(t3_i2c_prepare_hw_locked(b), addr7);
        if (rc == 0) {
            ok = 0;
        } else {
            t3_i2c_account_err_locked(b, rc, 1);
            ok = -1;
        }
    }

    t3_i2c_unlock(bus);
    return ok;
}

int t3_bsp_i2c_scan(u8 bus, u8 *addrs_out, u8 max_addrs, u8 *count_out)
{
    if (bus > 1U || !count_out) return -1;
    u8 found = 0;
    for (u8 addr = 0x08U; addr <= 0x77U; addr++) {
        if (t3_bsp_i2c_probe(bus, addr) == 0) {
            if (addrs_out && found < max_addrs) {
                addrs_out[found] = addr;
            }
            found++;
        }
    }
    *count_out = (addrs_out && found > max_addrs) ? max_addrs : found;
    return 0;
}

static int t3_i2c_xfer_reg(u8 bus, u8 addr7, u8 reg, u8 *rd_buf, const u8 *wr_buf, u8 len)
{
    if (bus > 1U) return -1;
    t3_i2c_lock(bus);
    t3_i2c_bus_t *b = &s_i2c[bus];
    if (t3_i2c_is_busoff_locked(b)) {
        t3_i2c_unlock(bus);
        return -1;
    }
    int rc;

    if (b->drv == 0U) {
        rc = rd_buf ? soft_i2c_read_reg_raw(b, addr7, reg, rd_buf, len)
                    : soft_i2c_write_reg_raw(b, addr7, reg, wr_buf, len);
    } else {
        hw_iic_dev dev = t3_i2c_prepare_hw_locked(b);
        rc = rd_buf ? hw_i2c_poll_read_reg(dev, addr7, reg, rd_buf, (int)len)
                    : hw_i2c_poll_write_reg(dev, addr7, reg, wr_buf, (int)len);
    }

    if (rc == (int)len) {
        b->tx_ok++;
        b->consec_err = 0;
        t3_i2c_unlock(bus);
        return 0;
    }
    t3_i2c_account_err_locked(b, rc, 0);
    t3_i2c_unlock(bus);
    return -1;
}

int t3_bsp_i2c_read_reg(u8 bus, u8 addr7, u8 reg, u8 *buf, u8 len)
{
    if (!buf || len == 0U) return -1;
    return t3_i2c_xfer_reg(bus, addr7, reg, buf, NULL, len);
}

int t3_bsp_i2c_write_reg(u8 bus, u8 addr7, u8 reg, const u8 *buf, u8 len)
{
    if (!buf && len > 0U) return -1;
    return t3_i2c_xfer_reg(bus, addr7, reg, NULL, buf, len);
}

static int t3_i2c1_probe(u8 addr7)
{
    return t3_bsp_i2c_probe(1U, addr7);
}

static int t3_i2c1_write_reg(u8 addr7, u8 reg, const u8 *buf, u8 len)
{
    return t3_bsp_i2c_write_reg(1U, addr7, reg, buf, len);
}

static int t3_i2c1_read_reg(u8 addr7, u8 reg, u8 *buf, u8 len)
{
    return t3_bsp_i2c_read_reg(1U, addr7, reg, buf, len);
}

/* V04-12: Wake CST816D if asleep and toggle DisAutoSleep (reg 0xFE) */
int t3_bsp_tp_set_dis_autosleep(u8 enable)
{
    u8 addr = g_tp_probe_addr ? g_tp_probe_addr : T3_TP_I2C_ADDR;
    u8 id = 0;
    if (t3_bsp_i2c_read_reg(0U, addr, 0xA7U, &id, 1U) != 0) {
        /* Wake touch controller via hardware reset pulse */
        gpio_set_mode(IO_PORT_SPILT(T3_TP_RST_IO), PORT_OUTPUT_LOW);
        os_time_dly(2);
        gpio_set_mode(IO_PORT_SPILT(T3_TP_RST_IO), PORT_OUTPUT_HIGH);
        os_time_dly(8);
    }
    u8 val = enable ? 0x01U : 0x00U;
    return t3_bsp_i2c_write_reg(0U, addr, 0xFEU, &val, 1U);
}

u8 t3_bsp_tp_get_chip_id(void)
{
    return g_tp_chip_id;
}

static void t3_tp_irq_cb(enum gpio_port port, u32 pin, enum gpio_irq_edge edge)
{
    (void)port;
    (void)pin;
    (void)edge;
    g_tp_irq_pending = 1;
}

static struct gpio_irq_config_st s_tp_irq_cfg = {
    .pin = NO_CONFIG_PORT,
    .irq_edge = PORT_IRQ_EDGE_FALL,
    .callback = t3_tp_irq_cb,
    .irq_priority = 3,
};

void t3_bsp_get_touch(s16 *x, s16 *y, u8 *pressed)
{
    u8 do_read = g_tp_irq_pending || (gpio_read(T3_TP_INT_IO) == 0);
    u32 now_ms = t3_bsp_now_ms();
    if (!do_read && g_tp_pressed && (now_ms - g_tp_last_irq_ms > 60U)) {
        do_read = 1;
    }

    if (do_read) {
        u8 buf[5] = {0};
        u8 addr = g_tp_probe_addr ? g_tp_probe_addr : T3_TP_I2C_ADDR;
        g_tp_irq_pending = 0;
        if (t3_bsp_i2c_read_reg(0U, addr, 0x02, buf, sizeof(buf)) == 0) {
            g_tp_ack_cnt++;
            memcpy(g_tp_raw5, buf, 5);
            g_tp_last_irq_ms = now_ms;
            u8 fingers = buf[0] & 0x0FU;
            s16 rx = (s16)(((u16)(buf[1] & 0x0FU) << 8) | buf[2]);
            s16 ry = (s16)(((u16)(buf[3] & 0x0FU) << 8) | buf[4]);
            if (fingers != 0U) {
                if (rx < 0) rx = 0;
                if (rx >= T3_LCD_WIDTH) rx = T3_LCD_WIDTH - 1;
                if (ry < 0) ry = 0;
                if (ry >= T3_LCD_HEIGHT) ry = T3_LCD_HEIGHT - 1;
                g_tp_last_x = rx;
                g_tp_last_y = ry;
                g_tp_pressed = 1U;
            } else {
                g_tp_pressed = 0U;
            }
        } else if (g_tp_pressed && (now_ms - g_tp_last_irq_ms > 60U)) {
            g_tp_pressed = 0U;
        }
    }

    if (x) *x = g_tp_last_x;
    if (y) *y = g_tp_last_y;
    if (pressed) *pressed = g_tp_pressed;
}

/* T3_DIAG_CANDIDATE: USB vendor diag (wValue 0xFD via upstream user_setup.c), diagnostic, planned for future gating */
void t3_bsp_get_usb_diag(u8 out16[16])
{
    if (!out16) {
        return;
    }
    memcpy(&out16[0], g_tp_raw5, 5);
    out16[5] = g_tp_probe_addr;
    out16[6] = gpio_read(T3_TP_INT_IO) ? 1U : 0U;
    out16[7] = g_tp_chip_id;
    out16[8] = (u8)(g_tp_ack_cnt & 0xFFU);
    out16[9] = (u8)((g_tp_ack_cnt >> 8) & 0xFFU);
    out16[10] = (u8)(g_tp_last_x & 0xFF);
    out16[11] = (u8)((g_tp_last_x >> 8) & 0xFF);
    out16[12] = (u8)(g_tp_last_y & 0xFF);
    out16[13] = (u8)((g_tp_last_y >> 8) & 0xFF);
    out16[14] = (u8)(t3_bsp_scan_keys() & 0xFFU);
    out16[15] = 0xA5U;
}

void get_touch_x_y_status(u16 *x, u16 *y, u8 *status)
{
    s16 tx = 0, ty = 0;
    u8 st = 0;
    t3_bsp_get_touch(&tx, &ty, &st);
    if (x) *x = (u16)tx;
    if (y) *y = (u16)ty;
    if (status) *status = st;
}

static int t3_i2c1_read_u16_be(u8 addr7, u8 reg, u16 *out)
{
    u8 buf[2] = {0, 0};
    if (t3_i2c1_read_reg(addr7, reg, buf, 2) != 0) {
        return -1;
    }
    *out = (u16)(((u16)buf[0] << 8) | (u16)buf[1]);
    return 0;
}

static int t3_i2c1_write_u16_be(u8 addr7, u8 reg, u16 val)
{
    u8 buf[2] = {(u8)(val >> 8), (u8)(val & 0xFFU)};
    return t3_i2c1_write_reg(addr7, reg, buf, 2);
}

int t3_bsp_ina226_set_config(u16 cfg_reg)
{
    if (!g_inventory.ina226_ok) {
        return -1;
    }
    return t3_i2c1_write_u16_be(T3_INA226_ADDR, T3_INA226_REG_CONFIG, cfg_reg);
}

/* --- Public T3 BSP API --- */

static void t3_bsp_probe_sensors(t3_sensor_inventory_t *out)
{
    memset(out, 0, sizeof(*out));

    u16 die_id = 0;
    if (t3_i2c1_read_u16_be(T3_INA226_ADDR, T3_INA226_REG_DIE_ID, &die_id) == 0) {
        out->ina226_die_id = die_id;
        out->ina226_ok = (die_id == T3_INA226_DIE_ID_VAL) ? 1 : 0;
        if (out->ina226_ok) {
            t3_i2c1_write_u16_be(T3_INA226_ADDR, T3_INA226_REG_CONFIG, T3_INA226_CFG_DEFAULT);
        }
    }

    u8 whoami = 0;
    if (t3_i2c1_read_reg(T3_SC7A20_ADDR, T3_SC7A20_REG_WHOAMI, &whoami, 1) == 0) {
        out->sc7a20_ok = (whoami == T3_SC7A20_WHOAMI_VAL) ? 1 : 0;
    }
}

static int bsp_bmp280_id_ok(void *ctx)
{
    (void)ctx;
    u8 id = 0;
    return (t3_i2c1_read_reg(T3_BMP280_ADDR, T3_BMP280_REG_ID, &id, 1) == 0 &&
            id == T3_BMP280_ID_VAL) ? 1 : 0;
}

static int bsp_bmp280_answers(void *ctx)
{
    (void)ctx;
    return (t3_i2c1_probe(T3_BMP280_ADDR) == 0) ? 1 : 0;
}

static int bsp_ens220_answers(void *ctx)
{
    (void)ctx;
    return (t3_i2c1_probe(T3_ENS220_ADDR) == 0) ? 1 : 0;
}

u8 t3_bsp_detect_board(void)
{
    u8 board = t3_board_identify(NULL, bsp_bmp280_id_ok, bsp_bmp280_answers, bsp_ens220_answers);
    g_inventory.bmp280_ok = (board == T3_BOARD_BMP280) ? 1 : 0;
    g_inventory.ens220_ok = (board == T3_BOARD_ENS220) ? 1 : 0;
    return board;
}

static int bsp_i2c1_write_step(void *ctx, uint8_t reg, uint8_t val)
{
    u8 addr7 = *(const u8 *)ctx;
    return t3_i2c1_write_reg(addr7, reg, &val, 1U);
}

static void bsp_delay_ms_step(uint8_t ms)
{
    mdelay((u32)ms);
}

static u8 s_sc7_inited  = 0U;
static u8 s_sc7_range_g = 2U;
static u8 s_sc7_fifo_on = 0U;

static int sc7a20_ensure_init(void)
{
    if (!g_inventory.sc7a20_ok) {
        return -1;
    }
    if (s_sc7_inited) {
        return 0;
    }
    /* 100 Hz normal mode, X/Y/Z enabled (0x20 = 0x57); BDU + HR (0x23 = 0x88) */
    static const t3_reg_init_step_t k_sc7_init[] = {
        { 0x20U, 0x57U, 0U },
        { 0x23U, 0x88U, 0U },
    };
    u8 addr = T3_SC7A20_ADDR;
    return t3_sensor_run_init_seq(k_sc7_init, sizeof(k_sc7_init) / sizeof(k_sc7_init[0]),
                                  bsp_i2c1_write_step, bsp_delay_ms_step, &addr, &s_sc7_inited);
}

void t3_bsp_init(void)
{
    if (g_bsp_initialized) {
        return;
    }
    g_bsp_initialized = 1;

    /* Ensure LCD panel power / CS-control line PA07 is driven high */
    gpio_set_mode(IO_PORT_SPILT(T3_LCD_PWR_IO), PORT_OUTPUT_HIGH);

    /* Haptic motor on IO_MT_PG @ 10 kHz, off initially */
    g_motor_pwm_ok = (power_gate_pwm_init(T3_MOTOR_PWM_IO, T3_MOTOR_PWM_FREQ, 0) == 0) ? 1 : 0;

    os_mutex_create(&s_i2c_mutex[0]);
    os_mutex_create(&s_i2c_mutex[1]);
    s_i2c_mutex_ready = 1;

    /* Reset CST816D capacitive touch (PA02) & init BUS0 (event-driven SOFT @ 100 kHz; HW_IIC_0 dedicated to high-rate BUS1) */
    gpio_set_mode(IO_PORT_SPILT(T3_TP_INT_IO), PORT_INPUT_PULLUP_10K);
    gpio_set_mode(IO_PORT_SPILT(T3_TP_RST_IO), PORT_OUTPUT_HIGH);
    mdelay(5);
    gpio_set_mode(IO_PORT_SPILT(T3_TP_RST_IO), PORT_OUTPUT_LOW);
    mdelay(10);
    gpio_set_mode(IO_PORT_SPILT(T3_TP_RST_IO), PORT_OUTPUT_HIGH);
    mdelay(150);
    t3_bsp_i2c_set_mode(0U, 0U /* SOFT */, 100U);
    {
        static const u8 tp_addrs[] = { 0x15, 0x38, 0x5D, 0x14 };
        for (u32 i = 0; i < sizeof(tp_addrs); i++) {
            if (t3_bsp_i2c_probe(0U, tp_addrs[i]) == 0) {
                g_tp_probe_addr = tp_addrs[i];
                break;
            }
        }
        if (g_tp_probe_addr == 0x15) {
            t3_bsp_i2c_read_reg(0U, 0x15, 0xA7, &g_tp_chip_id, 1);
        }
    }
    {
        u8 port_x = T3_TP_INT_IO / IO_GROUP_NUM;
        u16 port_pin_x = BIT(T3_TP_INT_IO % IO_GROUP_NUM);
        s_tp_irq_cfg.pin = port_pin_x;
        gpio_set_mode(IO_PORT_SPILT(T3_TP_INT_IO), PORT_INPUT_PULLUP_10K);
        gpio_irq_config(port_x, &s_tp_irq_cfg);
    }

    /* Init BUS1 (HW_IIC_0 crossbar @ 400 kHz polling, verify INA226 reachable, fallback SOFT).
     * Note: HW_P11_IIC_0 requires P11 co-processor init (iic_hw_v2.c:148 checks P11_IIC->CON & 3 == 3). */
    if (t3_bsp_i2c_set_mode(1U, 1U /* HW0 */, 400U) != 0 ||
        t3_bsp_i2c_probe(1U, T3_INA226_ADDR) != 0) {
        t3_bsp_i2c_set_mode(1U, 0U /* SOFT */, 100U);
    }
    t3_bsp_probe_sensors(&g_inventory);
    /* Two attempts only: a third failed read in a row would put the bus into its 1 s backoff.
     * The sampler keeps retrying an unknown board. */
    if (t3_bsp_detect_board() == T3_BOARD_UNKNOWN) {
        mdelay(10);
        (void)t3_bsp_detect_board();
    }

    if (g_inventory.sc7a20_ok) {
        (void)sc7a20_ensure_init();
    }
}

const t3_sensor_inventory_t *t3_bsp_get_inventory(void)
{
    return &g_inventory;
}

int t3_bsp_read_ina226(t3_meter_sample_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!g_inventory.ina226_ok) {
        return -1;
    }

    u16 raw_bus = 0;
    u16 raw_shunt_u = 0;
    if (t3_i2c1_read_u16_be(T3_INA226_ADDR, T3_INA226_REG_BUS, &raw_bus) != 0) {
        return -1;
    }
    if (t3_i2c1_read_u16_be(T3_INA226_ADDR, T3_INA226_REG_SHUNT, &raw_shunt_u) != 0) {
        return -1;
    }

    out->valid = 1;
    out->raw_bus = raw_bus;
    out->raw_shunt = (s16)raw_shunt_u;
    return 0;
}

static s16 sc7_raw_to_mg(u8 lo, u8 hi)
{
    /* SC7A20 12-bit left-justified HR mode uses binary full-scale steps across all
     * 4 ranges (+/-2/4/8/16 g = 1024/512/256/128 LSB/g -> 2048 counts = range_g * 1000 mg).
     * Verified on live silicon (1108/560/275/138 raw12 -> ~1080 mg across 2/4/8/16 g). */
    int32_t raw12 = (int32_t)(s16)(((u16)hi << 8) | lo) / 16;
    int32_t mg    = (raw12 * (int32_t)s_sc7_range_g * 1000) / 2048;
    if (mg > 32767) mg = 32767;
    if (mg < -32768) mg = -32768;
    return (s16)mg;
}

/* Store one raw frame in the screen axes of t3_att.h (+X right, +Y top, +Z out of the LCD) */
static void sc7_store_sample(t3_accel_sample_t *out, const u8 raw[6])
{
    out->valid = 1U;
    out->ax = (s16)(T3_MODEL_ACC_XZ_SIGN * sc7_raw_to_mg(raw[0], raw[1]));
    out->ay = sc7_raw_to_mg(raw[2], raw[3]);
    out->az = (s16)(T3_MODEL_ACC_XZ_SIGN * sc7_raw_to_mg(raw[4], raw[5]));
}

int t3_bsp_read_sc7a20(t3_accel_sample_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (sc7a20_ensure_init() != 0) {
        return -1;
    }
    u8 raw[6] = {0};
    if (t3_i2c1_read_reg(T3_SC7A20_ADDR, 0xA8, raw, sizeof(raw)) != 0) {
        return -1;
    }
    sc7_store_sample(out, raw);
    return 0;
}

int t3_bsp_sc7a20_set_range(u8 range_g)
{
    if (sc7a20_ensure_init() != 0) {
        return -1;
    }
    u8 fs_bits = 0U;
    switch (range_g) {
    case 2U:  fs_bits = 0x00U; break;
    case 4U:  fs_bits = 0x10U; break;
    case 8U:  fs_bits = 0x20U; break;
    case 16U: fs_bits = 0x30U; break;
    default:  return -1;
    }
    u8 ctrl4 = (u8)(0x88U | fs_bits); /* BDU=1, FS[1:0], HR=1 */
    if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x23, &ctrl4, 1) != 0) {
        return -1;
    }
    /* Hardware CTRL4 range has now changed: update software state and return 0
     * so caller state matches hardware even if the best-effort FIFO flush fails. */
    s_sc7_range_g = range_g;
    if (s_sc7_fifo_on) {
        /* P6 cond 1: flush FIFO via Bypass -> Stream so no mixed-scale samples remain */
        u8 f_byp = 0x00;
        u8 f_str = 0x8F;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x2E, &f_byp, 1) == 0) {
            (void)t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x2E, &f_str, 1);
        }
    }
    return 0;
}

u8 t3_bsp_sc7a20_get_range(void)
{
    return s_sc7_range_g;
}

/* P4: SC7A20 400 Hz hardware FIFO (Stream mode) & FSS burst drain (V04-03, V04-10) */
int t3_bsp_sc7a20_set_fifo_mode(u8 enable)
{
    if (sc7a20_ensure_init() != 0) {
        return -1;
    }
    if (enable) {
        u8 ctrl1 = 0x77; /* 400 Hz ODR, X/Y/Z enabled */
        u8 ctrl5 = 0x40; /* FIFO_EN = 1 */
        u8 f_byp = 0x00; /* Flush FIFO via Bypass first */
        u8 f_str = 0x8F; /* Stream mode (FM=10), FTH=15 */
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x20, &ctrl1, 1) != 0) return -1;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x24, &ctrl5, 1) != 0) return -1;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x2E, &f_byp, 1) != 0) return -1;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x2E, &f_str, 1) != 0) return -1;
        s_sc7_fifo_on = 1U;
    } else {
        u8 f_byp = 0x00;
        u8 ctrl5 = 0x00;
        u8 ctrl1 = 0x57; /* Restore 100 Hz ODR */
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x2E, &f_byp, 1) != 0) return -1;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x24, &ctrl5, 1) != 0) return -1;
        if (t3_i2c1_write_reg(T3_SC7A20_ADDR, 0x20, &ctrl1, 1) != 0) return -1;
        s_sc7_fifo_on = 0U;
    }
    return 0;
}

int t3_bsp_sc7a20_drain_fifo(t3_accel_sample_t *out, u8 max_samples, u8 *out_count, u8 *out_ovrn)
{
    if (out_count) *out_count = 0U;
    if (out_ovrn)  *out_ovrn  = 0U;
    if (sc7a20_ensure_init() != 0 || !out || max_samples == 0U) {
        return -1;
    }
    /* P2 Item 10: Batched single-lock SC7A20 FIFO drain (0x2F + fss x 6 B @ 0xA8).
     * Silicon erratum verified on ATORCH T3 Silan SC7A20 (WHOAMI=0x11, matching JieLi SDK
     * sc7a20.c:128-129): unlike ST LIS3DH, SC7A20 does NOT wrap 0x2D -> 0x28 on reads > 6 B
     * from 0x28|0x80; reading > 6 B increments into 0x2E/0x2F/0x30+ and corrupts samples 2..N.
     * Holding the Bus 1 mutex and running t3_i2c_prepare_hw_locked() ONCE across 0x2F + all
     * 6-byte 0xA8 frames eliminates ~80% of mutex and clk_get() overhead while keeping every
     * popped FIFO sample bit-exact. */
    t3_i2c_lock(1U);
    t3_i2c_bus_t *b = &s_i2c[1U];
    if (t3_i2c_is_busoff_locked(b)) {
        t3_i2c_unlock(1U);
        return -1;
    }
    int dev = (b->drv != 0U) ? (int)t3_i2c_prepare_hw_locked(b) : (int)HW_IIC_0;

    u8 src = 0U;
    int rc = (b->drv == 0U)
        ? soft_i2c_read_reg_raw(b, T3_SC7A20_ADDR, 0x2FU, &src, 1U)
        : hw_i2c_poll_read_reg((hw_iic_dev)dev, T3_SC7A20_ADDR, 0x2FU, &src, 1);
    if (rc != 1) {
        t3_i2c_account_err_locked(b, rc, 0);
        t3_i2c_unlock(1U);
        return -1;
    }
    b->tx_ok++;
    b->consec_err = 0;

    u8 ovrn = (src & 0x40U) ? 1U : 0U;
    u8 fss  = (u8)(src & 0x1FU);
    if (ovrn && fss == 31U && max_samples >= 32U) {
        fss = 32U;
    }
    if (fss > max_samples) {
        fss = max_samples;
    }

    u8 got = 0U;
    for (u8 i = 0U; i < fss; i++) {
        /* M-6 / G6: release and re-acquire Bus 1 mutex every 8 frames to bound worst-case
         * lock hold on a full 32-frame drain (~1.8 ms on HW0 @ 400 kHz; 1 lock for typical 4 frames).
         * Single-owner invariant: t3_sampler is the sole caller of t3_bsp_sc7a20_drain_fifo() and
         * t3_bsp_sc7a20_set_fifo_mode(), so unlocking between 8-frame chunks allows other Bus 1
         * transactions without another consumer popping or resetting the SC7A20 FIFO mid-drain. */
        if (i > 0U && (i & 7U) == 0U) {
            t3_i2c_unlock(1U);
            t3_i2c_lock(1U);
            if (t3_i2c_is_busoff_locked(b)) {
                break;
            }
            dev = (b->drv != 0U) ? (int)t3_i2c_prepare_hw_locked(b) : (int)HW_IIC_0;
        }
        u8 raw[6] = {0};
        rc = (b->drv == 0U)
            ? soft_i2c_read_reg_raw(b, T3_SC7A20_ADDR, 0xA8U, raw, 6U)
            : hw_i2c_poll_read_reg((hw_iic_dev)dev, T3_SC7A20_ADDR, 0xA8U, raw, 6);
        if (rc != 6) {
            t3_i2c_account_err_locked(b, rc, 0);
            break;
        }
        b->tx_ok++;
        b->consec_err = 0;
        sc7_store_sample(&out[got], raw);
        got++;
    }
    t3_i2c_unlock(1U);
    if (out_count) *out_count = got;
    if (out_ovrn)  *out_ovrn  = ovrn;
    return 0;
}

u32 t3_bsp_scan_keys(void)
{
    /* OEM-verified buttons from T3 V2.0.4 (key_init @ 0x0c0b7388..0x0c0b73ba):
       Bit 0: IO_PORTB_07 (23, PB07, key_value=0x51, ONE_PORT_TO_LOW, 10k pull-up)
       Bit 1: IO_PORTA_11 (11, PA11, key_value=0x53, ONE_PORT_TO_LOW, 10k pull-up) */
    if (!g_keys_initialized) {
        gpio_set_mode(IO_PORT_SPILT(IO_PORTB_07), PORT_INPUT_PULLUP_10K);
        gpio_set_mode(IO_PORT_SPILT(IO_PORTA_11), PORT_INPUT_PULLUP_10K);
        udelay(50);
        g_keys_initialized = 1;
    }

    u32 mask = 0;
    if (gpio_read(IO_PORTB_07) == 0) {
        mask |= (1U << 0);
    }
    if (gpio_read(IO_PORTA_11) == 0) {
        mask |= (1U << 1);
    }
    return mask;
}

/* P4 (V04-09): Haptic motor blanking window so own buzz never triggers VIB_START */
static volatile u32 s_motor_blank_until_ms = 0;
static volatile u8  s_motor_blank_active   = 0;

int t3_bsp_motor_is_blanked(void)
{
    if (!s_motor_blank_active) return 0;
    s32 rem = (s32)(s_motor_blank_until_ms - (u32)jiffies_msec());
    if (rem > 0) return 1;
    s_motor_blank_active = 0;
    return 0;
}

void t3_bsp_motor_buzz_ex(u16 duration_ms, u8 duty_pct, u8 blank_vib)
{
    if (duty_pct > 100U) {
        duty_pct = 100U;
    }
    if (blank_vib) {
        /* V04-09: ERM coin motor takes ~150-200 ms to spin down mechanically after PWM off */
        s_motor_blank_until_ms = (u32)jiffies_msec() + (u32)duration_ms + 250U;
        s_motor_blank_active   = 1U;
    }
    int use_od = (!g_motor_pwm_ok || duty_pct >= 95U) ? 1 : 0;
    if (use_od) {
        power_gate_open_drain_output(T3_MOTOR_PWM_IO, 0U);
    } else {
        power_gate_pwm_set_duty(T3_MOTOR_PWM_IO, (u32)duty_pct * 100U);
    }
    if (duration_ms >= 20U) {
        os_time_dly((duration_ms + 9U) / 10U);
    } else if (duration_ms > 0U) {
        mdelay(duration_ms);
    }
    if (use_od) {
        power_gate_open_drain_output(T3_MOTOR_PWM_IO, 1U);
    } else {
        power_gate_pwm_set_duty(T3_MOTOR_PWM_IO, 0U);
    }
    if (blank_vib) {
        s_motor_blank_until_ms = (u32)jiffies_msec() + 250U;
    }
}

static u8 s_backlight_pct = 100U;

void t3_bsp_backlight_set(u8 percent)
{
    if (percent > 100U) {
        percent = 100U;
    }
    s_backlight_pct = percent;
    lcd_drv_backlight_ctrl(percent);
}

u8 t3_bsp_backlight_get(void)
{
    return s_backlight_pct;
}

void t3_bsp_enter_uboot(void)
{
    go_mask_usb_updata();
}

/* --- Barometer (BMP280 / ENS220) + GPADC (D+/D-, NTC, AC Ripple) --- */

typedef struct {
    u16 dig_T1;
    s16 dig_T2, dig_T3;
    u16 dig_P1;
    s16 dig_P2, dig_P3, dig_P4, dig_P5, dig_P6, dig_P7, dig_P8, dig_P9;
} bmp280_calib_t;

/* E4: single 4 B union for whichever barometer chip is populated (0 B extra static RAM;
 * BMP280 24 B calibration struct is heap-allocated only when BMP280 is probed). */
static union {
    bmp280_calib_t *bmp;
    u32             ens_inited;
} s_baro;

static s32 baro_calc_altitude_dm(u32 pressure_pa, u32 sea_level_pa)
{
    if (pressure_pa == 0U || sea_level_pa == 0U) {
        return 0;
    }
    float ratio = (float)sea_level_pa / (float)pressure_pa;
    float alt_m = (298.15f / 0.0065f) * (powf(ratio, 0.190263f) - 1.0f);
    return (s32)(alt_m * 10.0f);
}

int t3_bsp_read_baro(t3_baro_sample_t *out, u32 sea_level_pa)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (sea_level_pa == 0U) {
        sea_level_pa = 101325U;
    }

    if (g_inventory.bmp280_ok) {
        if (!s_baro.bmp) {
            u8 c[24] = {0};
            if (t3_i2c1_read_reg(T3_BMP280_ADDR, 0x88, c, sizeof(c)) != 0) {
                return -1;
            }
            bmp280_calib_t *cal = (bmp280_calib_t *)malloc(sizeof(*cal));
            if (!cal) {
                return -1;
            }
            cal->dig_T1 = (u16)(c[0] | ((u16)c[1] << 8));
            cal->dig_T2 = (s16)(c[2] | ((u16)c[3] << 8));
            cal->dig_T3 = (s16)(c[4] | ((u16)c[5] << 8));
            cal->dig_P1 = (u16)(c[6] | ((u16)c[7] << 8));
            cal->dig_P2 = (s16)(c[8] | ((u16)c[9] << 8));
            cal->dig_P3 = (s16)(c[10] | ((u16)c[11] << 8));
            cal->dig_P4 = (s16)(c[12] | ((u16)c[13] << 8));
            cal->dig_P5 = (s16)(c[14] | ((u16)c[15] << 8));
            cal->dig_P6 = (s16)(c[16] | ((u16)c[17] << 8));
            cal->dig_P7 = (s16)(c[18] | ((u16)c[19] << 8));
            cal->dig_P8 = (s16)(c[20] | ((u16)c[21] << 8));
            cal->dig_P9 = (s16)(c[22] | ((u16)c[23] << 8));

            static const t3_reg_init_step_t k_bmp_init[] = {
                { 0xE0U, 0xB6U,  5U },
                { 0xF4U, 0xB3U,  0U },
                { 0xF5U, 0x14U, 20U },
            };
            u8 addr = T3_BMP280_ADDR;
            u8 ok = 0U;
            if (t3_sensor_run_init_seq(k_bmp_init, sizeof(k_bmp_init) / sizeof(k_bmp_init[0]),
                                       bsp_i2c1_write_step, bsp_delay_ms_step,
                                       &addr, &ok) != 0) {
                free(cal);
                return -1;
            }
            s_baro.bmp = cal;
        }
        const bmp280_calib_t *cal = s_baro.bmp;

        u8 raw[6] = {0};
        if (t3_i2c1_read_reg(T3_BMP280_ADDR, 0xF7, raw, sizeof(raw)) != 0) {
            return -1;
        }
        s32 adc_P = (s32)(((u32)raw[0] << 12) | ((u32)raw[1] << 4) | ((u32)raw[2] >> 4));
        s32 adc_T = (s32)(((u32)raw[3] << 12) | ((u32)raw[4] << 4) | ((u32)raw[5] >> 4));

        s32 var1 = ((((adc_T >> 3) - ((s32)cal->dig_T1 << 1))) * ((s32)cal->dig_T2)) >> 11;
        s32 var2 = (((((adc_T >> 4) - ((s32)cal->dig_T1)) *
                      ((adc_T >> 4) - ((s32)cal->dig_T1))) >> 12) *
                    ((s32)cal->dig_T3)) >> 14;
        s32 t_fine = var1 + var2;
        s32 temp_c = (t_fine * 5 + 128) >> 8;

        s64 pvar1 = (s64)t_fine - 128000;
        s64 pvar2 = pvar1 * pvar1 * (s64)cal->dig_P6;
        pvar2 = pvar2 + ((pvar1 * (s64)cal->dig_P5) << 17);
        pvar2 = pvar2 + (((s64)cal->dig_P4) << 35);
        pvar1 = ((pvar1 * pvar1 * (s64)cal->dig_P3) >> 8) + ((pvar1 * (s64)cal->dig_P2) << 12);
        pvar1 = (((((s64)1) << 47) + pvar1)) * ((s64)cal->dig_P1) >> 33;
        u32 press_pa = 0;
        if (pvar1 != 0) {
            s64 p = 1048576 - adc_P;
            p = (((p << 31) - pvar2) * 3125) / pvar1;
            pvar1 = (((s64)cal->dig_P9) * (p >> 13) * (p >> 13)) >> 25;
            pvar2 = (((s64)cal->dig_P8) * p) >> 19;
            p = ((p + pvar1 + pvar2) >> 8) + (((s64)cal->dig_P7) << 4);
            press_pa = (u32)(p >> 8);
        }

        out->valid = 1;
        out->is_ens220 = 0;
        out->pressure_pa = press_pa;
        out->temp_centi_c = (s16)temp_c;
        out->altitude_dm = baro_calc_altitude_dm(press_pa, sea_level_pa);
        return 0;
    }

    if (g_inventory.ens220_ok) {
        if (!s_baro.ens_inited) {
            static const t3_reg_init_step_t k_ens_init[] = {
                { 0x06U, 0x08U,  5U },
                { 0x06U, 0x80U,  0U },
                { 0x07U, 0x08U,  0U },
                { 0x08U, 0x00U,  0U },
                { 0x09U, 0x22U,  0U },
                { 0x06U, 0x13U, 20U },
            };
            u8 addr = T3_ENS220_ADDR;
            u8 ok = 0U;
            if (t3_sensor_run_init_seq(k_ens_init, sizeof(k_ens_init) / sizeof(k_ens_init[0]),
                                       bsp_i2c1_write_step, bsp_delay_ms_step,
                                       &addr, &ok) != 0) {
                return -1;
            }
            s_baro.ens_inited = ok;
        }

        u8 raw_p[3] = {0};
        if (t3_i2c1_read_reg(T3_ENS220_ADDR, 0x17, raw_p, 3) != 0) {
            return -1;
        }
        u32 p_raw = (u32)raw_p[0] | ((u32)raw_p[1] << 8) | ((u32)raw_p[2] << 16);
        u32 press_pa = p_raw / 64U; /* 64 LSB/Pa */

        u8 raw_t[2] = {0};
        s16 temp_c = 2500;
        if (t3_i2c1_read_reg(T3_ENS220_ADDR, 0x15, raw_t, 2) == 0) {
            s16 tr = (s16)((u16)raw_t[0] | ((u16)raw_t[1] << 8));
            temp_c = (s16)(((s32)tr * 100) / 64 - 27315);
        }

        out->valid = 1;
        out->is_ens220 = 1;
        out->pressure_pa = press_pa;
        out->temp_centi_c = temp_c;
        out->altitude_dm = baro_calc_altitude_dm(press_pa, sea_level_pa);
        return 0;
    }

    return -1;
}

void t3_bsp_read_usb_dp_dm(s32 *dp_mv, s32 *dm_mv)
{
#if T3_MODEL_HAS_USB_DATA
    gpio_set_mode(IO_PORT_SPILT(IO_PORTC_02), PORT_HIGHZ);
    gpio_set_mode(IO_PORT_SPILT(IO_PORTC_03), PORT_HIGHZ);
    u32 dm = adc_get_voltage_blocking(T3_USB_DM_ADC_CH);
    u32 dp = adc_get_voltage_blocking(T3_USB_DP_ADC_CH);
    if (dm_mv) *dm_mv = (s32)dm;
    if (dp_mv) *dp_mv = (s32)dp;
#else
    /* Leave the pins alone: one of them is a model strap on this board */
    if (dm_mv) *dm_mv = 0;
    if (dp_mv) *dp_mv = 0;
#endif
}

int t3_bsp_read_ntc_deci_c(s16 *temp_deci_c)
{
    /* Subset of OEM 150-entry NTC LUT (kOhm @ -30C..+110C in 5C steps for compact lookup) */
    static const float ntc_kohm_5c[29] = {
        1368.34f, 1010.15f, 753.67f, 568.18f, 432.62f, 332.51f, 257.87f, 201.66f,
        158.95f,  126.22f,  100.94f,  80.40f,  65.34f,  53.05f,  43.35f,  35.63f,
        29.45f,   24.47f,   20.43f,   17.14f,  14.44f,  12.22f,  10.38f,  8.86f,
        7.59f,    6.53f,    5.64f,    4.89f,   4.25f
    };
    gpio_set_mode(IO_PORT_SPILT(T3_NTC_IO), PORT_INPUT_PULLUP_10K);
    u32 raw = adc_get_value_blocking(T3_NTC_ADC_CH);
    if (raw >= 4090U) {
        if (temp_deci_c) *temp_deci_c = -300;
        return -1;
    }
    if (raw < 10U) {
        raw = 10U;
    }
    /* Internal pullup ~10 kOhm -> R_ntc = 10 * raw / (4095 - raw) */
    float rk = (10.0f * (float)raw) / (float)(4095U - raw);
    s16 deci_c = 1100;
    if (rk >= ntc_kohm_5c[0]) {
        deci_c = -300;
    } else {
        for (int i = 0; i < 28; i++) {
            if (rk >= ntc_kohm_5c[i + 1]) {
                float span = ntc_kohm_5c[i] - ntc_kohm_5c[i + 1];
                float frac = (span > 0.01f) ? ((ntc_kohm_5c[i] - rk) / span) : 0.0f;
                deci_c = (s16)((-30 + i * 5) * 10 + (int)(frac * 50.0f));
                break;
            }
        }
    }
    if (temp_deci_c) *temp_deci_c = deci_c;
    return 0;
}

int t3_bsp_capture_ripple(u16 *samples_mv, u16 count, u32 *vpp_mv, u32 *freq_hz)
{
    if (!samples_mv || count < 16U) {
        return -1;
    }
    gpio_set_mode(IO_PORT_SPILT(IO_PORTA_10), PORT_HIGHZ);
    unsigned long t0_us = jiffies_usec();
    for (u16 i = 0; i < count; i++) {
        u32 raw = adc_get_value_blocking(T3_RIPPLE_ADC_CH);
        /* 0.781738 mV/LSB (~3200 mV / 4096) */
        samples_mv[i] = (u16)((raw * 782U) / 1000U);
    }
    int du = jiffies_usec2offset(t0_us, jiffies_usec());
    uint32_t elapsed_us = (du > 0) ? (uint32_t)du : 0U;
    uint32_t vpp_tmp = 0U, freq_tmp = 0U;
    t3_ripple_analyze_mv(samples_mv, count, elapsed_us, &vpp_tmp, &freq_tmp);
    if (vpp_mv)  *vpp_mv  = (u32)vpp_tmp;
    if (freq_hz) *freq_hz = (u32)freq_tmp;
    return 0;
}

/* --- SDK compatibility stubs & LTO keep-alives --- */

#if (!TCFG_SYS_LVD_EN)
void check_power_on_voltage(void)
{
}

u16 get_vbat_value(void)
{
    return 420;
}

u8 get_vbat_percent(void)
{
    return 100;
}

u8 get_self_battery_level(void)
{
    return 9;
}
#endif

#if (!TCFG_LCD_TE_USED_PEND)
u32 lcd_get_te_frame_period_us(void)
{
    return 16666;
}

u8 lcd_get_te_line_period_us(void)
{
    return 69;
}

u32 lcd_get_spi_frame_period_us(void)
{
    return 16666;
}
#endif

int jl_wallpaper_sharing_recv(u8 *data, int length)
{
    (void)data;
    (void)length;
    return 0;
}

__attribute__((weak))
char bt_tws_get_local_channel(void)
{
    return 'L';
}

__attribute__((weak))
bool get_tws_sibling_connect_state(void)
{
    return 0;
}

__attribute__((weak))
u8 get_tws_sibling_bat_persent(void)
{
    return 0xFF;
}

/* --- OEM FlashDB Factory Calibration Reader (0x1F4000..0x1FE000, read-only) --- */

int t3_bsp_read_oem_cal(t3_oem_cal_t *out)
{
    static u8 s_fdb_buf[288];
    int found = 0;
    u32 best_off = 0;
    t3_oem_cal_t best = { 1.0f, 1.0f, 0.0f, 0.0f };

    /* Step by 200 B (88 B overlap > 84 B KV record) so pos>=4 always includes status_table */
    for (u32 off = 0x1F4000U; off < 0x1FE000U; off += 200U) {
        u32 rem = 0x1FE000U - off;
        u32 rlen = (rem < sizeof(s_fdb_buf)) ? rem : (u32)sizeof(s_fdb_buf);
        if (rlen < 84U) {
            break;
        }
        if (tzflash_read(s_fdb_buf, rlen, off) < 0) {
            continue;
        }
        for (u32 pos = 4U; pos + 80U <= rlen; pos++) {
            t3_oem_cal_t cur;
            if (t3_oem_cal_parse_kv00(s_fdb_buf, rlen, pos, &cur) == 0) {
                best     = cur;
                best_off = off + pos;
                found    = 1;
            }
        }
    }

    if (!found) {
        return -1;
    }
    extern volatile uint8_t g_t3_dbg_level;
    if (g_t3_dbg_level >= 2U) {
        printf("[t3-bsp] oem_cal @ 0x%06x: voff=%lduV izero=%lduA\n",
               (unsigned)best_off,
               (long)(best.v_offset_v * 1e6f),
               (long)(best.i_zero_a * 1e6f));
    }
    if (out) *out = best;
    return 0;
}

/* --- Bounded On-Device T3C1 Calibration NOR Flash Hooks (0x1F0000..0x1F1FFF & 0x1FE000..0x1FEFFF) --- */

extern void ble_busy_wait_idle(u8 type);

static int nvcal_check_task_and_range(u32 addr, u32 len)
{
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (len == 0U || len > 4096U) {
        return -1;
    }
    if (addr >= 0x001F0000U && addr <= (0x001F2000U - len)) {
        return 0;
    }
    if (addr >= 0x001FE000U && addr <= (0x001FF000U - len)) {
        return 0;
    }
    return -1;
}

int t3_bsp_nvcal_read(u32 addr, u8 *buf, u32 len)
{
    if (!buf || nvcal_check_task_and_range(addr, len) != 0) {
        return -1;
    }
    /* tzflash_origin_read calls sfc_drop_cache before XIP memcpy (verified in sdk.lst @ 0xc0684a4). */
    return (tzflash_origin_read(buf, addr, len) == (int)len) ? 0 : -1;
}

int t3_bsp_nvcal_write(u32 addr, const u8 *buf, u32 len)
{
    if (!buf || nvcal_check_task_and_range(addr, len) != 0) {
        return -1;
    }
    return (tzflash_write(buf, len, addr) == (int)len) ? 0 : -1;
}

int t3_bsp_nvcal_erase_4k(u32 addr)
{
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (addr != 0x001F0000U && addr != 0x001F1000U && addr != 0x001FE000U) {
        return -1;
    }
    /* Wait for BLE radio idle before ~30-50 ms IRQ-disabled 4 KiB sector erase (bt.c @ 0xc06712c). */
    ble_busy_wait_idle(0);
    return (tzflash_ioctl(IOCTL_ERASE_SECTOR, addr) == 0) ? 0 : -1;
}

/* --- Bounded 704 KiB LittleFS NOR Flash Hooks (0x140000..0x1EFFFF, 176 x 4 KiB) --- */

#define T3_BSP_LFS_BASE_ADDR  0x00140000U
#define T3_BSP_LFS_SIZE_BYTES 0x000B0000U
#define T3_BSP_LFS_END_ADDR   0x001F0000U

static int lfs_check_task_and_range(u32 rel_off, u32 len, u32 *out_abs_addr)
{
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (len == 0U || len > T3_BSP_LFS_SIZE_BYTES || rel_off > (T3_BSP_LFS_SIZE_BYTES - len)) {
        return -1;
    }
    u32 abs_addr = T3_BSP_LFS_BASE_ADDR + rel_off;
    if (abs_addr < T3_BSP_LFS_BASE_ADDR || abs_addr > (T3_BSP_LFS_END_ADDR - len)) {
        return -1;
    }
    *out_abs_addr = abs_addr;
    return 0;
}

int t3_bsp_lfs_read(u32 rel_off, u8 *buf, u32 len)
{
    u32 abs_addr = 0U;
    if (!buf || lfs_check_task_and_range(rel_off, len, &abs_addr) != 0) {
        return -1;
    }
    return (tzflash_origin_read(buf, abs_addr, len) == (int)len) ? 0 : -1;
}

int t3_bsp_lfs_prog(u32 rel_off, const u8 *buf, u32 len)
{
    u32 abs_addr = 0U;
    if (!buf || lfs_check_task_and_range(rel_off, len, &abs_addr) != 0) {
        return -1;
    }
    return (tzflash_write(buf, len, abs_addr) == (int)len) ? 0 : -1;
}

int t3_bsp_lfs_erase_4k(u32 rel_off)
{
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (rel_off >= T3_BSP_LFS_SIZE_BYTES || (rel_off & 0xFFFU) != 0U) {
        return -1;
    }
    u32 abs_addr = T3_BSP_LFS_BASE_ADDR + rel_off;
    if (abs_addr < T3_BSP_LFS_BASE_ADDR || abs_addr >= T3_BSP_LFS_END_ADDR) {
        return -1;
    }
    ble_busy_wait_idle(0);
    return (tzflash_ioctl(IOCTL_ERASE_SECTOR, abs_addr) == 0) ? 0 : -1;
}

/* --- On-Demand Internal Audio ADC (dB Meter & 16-Band Spectrum) --- */

extern struct audio_adc_hdl adc_hdl;
extern const struct adc_platform_cfg adc_platform_cfg_table[AUDIO_ADC_MAX_NUM];

#define T3_MIC_IRQ_POINTS 256
#define T3_MIC_BUF_NUM    2
#define T3_MIC_SNAP_N     512

static u8  s_mic_running = 0;
/* BR35 hardware PGA (audio_setup.c:456, audio_adc_mic_set_gain @ 0x0c09af84):
 * 0..5 -> ADA_CON1[26:24] = 0..5; ADA_CON0[24] = 0 (+6 dB normal preamp).
 * Note: audio_adc_mic_gain_boost() is an empty stub in BR35 media.a (verified in sdk.lst).
 * Default 5 matches P5 behavior (SDK silently clamped legacy 10 -> 5). */
static u8  s_mic_gain  = 5;
static u16 s_mic_srate = 16000;
static u8  s_mic_dcc   = 8;
static struct adc_mic_ch s_t3_mic_ch;
static struct audio_adc_output_hdl s_t3_mic_out;

static void t3_bsp_apply_mic_gain(u8 gain)
{
    int pga = (gain > 5U) ? 5 : (int)gain;
    audio_adc_mic_set_gain(&s_t3_mic_ch, AUDIO_ADC_MIC_0, pga);
}

/* 16-bank rotating ping-pong buffer in CPU-written locked D-cache SRAM (.dcache_bss):
 * 16 x 256 = 4,096 samples (8,192 B; 85.3 ms @ 48 kHz / 256 ms @ 16 kHz), reusing the
 * former 8 KiB .dcache_bss capture ring while eliminating s_mic_snap[512] (-1,024 B main .bss).
 * s_mic_pp_wr is incremented BEFORE writing bank (seq & 15) so consumers detect any bank
 * overwrite or mid-memcpy tear via (*t3_bsp_audio_pp_wr_ptr() - tag) > T3_MIC_PP_SLOTS. */
#define T3_MIC_PP_SLOTS 16U
static s16 s_mic_pp[T3_MIC_PP_SLOTS][T3_MIC_IRQ_POINTS]
    __attribute__((section(".dcache_bss"), aligned(4), used));
static u16 s_mic_pp_len[T3_MIC_PP_SLOTS];
static volatile u32 s_mic_pp_wr       = 0; /* claimed before bank write (overrun fence) */
static volatile u32 s_mic_pp_pub      = 0; /* published after bank write completes */
static volatile u32 s_mic_snap_seq    = 0; /* even = stable, odd = writer active */
static volatile u32 s_mic_snap_blocks = 0;
static u32 s_mic_last_seq = 0;
static u8  s_mic_last_db  = 0;
static u8  s_mic_has_db   = 0;
static void (*volatile s_mic_irq_hook)(unsigned long irq_us, const s16 *pcm, u16 count, u32 seq) = NULL;

/* ISR & rate-switch timing diagnostic counters */
static volatile u32 s_mic_isr_cnt       = 0;
static volatile u32 s_mic_isr_last_us   = 0;
static volatile u32 s_mic_isr_max_us    = 0;
static volatile u32 s_mic_srate_last_us = 0;
static volatile u32 s_mic_srate_max_us  = 0;

static int mic_is_valid_srate(u16 srate)
{
    switch (srate) {
    case 8000:
    case 11025:
    case 12000:
    case 16000:
    case 22050:
    case 24000:
    case 32000:
    case 44100:
    case 48000:
        return 1;
    default:
        return 0;
    }
}

/* Audio DMA hardware IRQ callback (IRQ_AUDIO_IDX=89, sdk.lst audio_adc_handler):
 * Copy-only producer: shifts sliding 512-sample seqlock snapshot and posts wake hook.
 * Zero FFT, zero ADPCM encoding, zero BLE calls in ISR (C4). */
static void t3_mic_output_cb(void *priv, s16 *data, int len)
{
    (void)priv;
    if (!data || len <= 0 || !s_mic_running) {
        return;
    }
    unsigned long t0 = jiffies_usec();

    int is_32 = adc_hdl.bit_width ? 1 : 0;
    int total = is_32 ? (len / 4) : (len / 2);
    int ch_num = (adc_hdl.channel_num >= 1 && adc_hdl.channel_num <= 4) ? adc_hdl.channel_num : 1;
    int frames = total / ch_num;
    if (frames <= 0) {
        return;
    }
    int copy_n = (frames > T3_MIC_IRQ_POINTS) ? T3_MIC_IRQ_POINTS : frames;
    const s32 *p32 = (const s32 *)data;

    /* Claim bank sequence BEFORE writing s_mic_pp[slot] so consumers can detect
     * both pre-copy overwrites and mid-memcpy tears deterministically. */
    u32 seq  = s_mic_pp_wr;
    u32 slot = seq & (T3_MIC_PP_SLOTS - 1U);
    s_mic_pp_wr = seq + 1U;
    __asm__ volatile("" ::: "memory");

    s16 *dst = s_mic_pp[slot];
    if (!is_32 && ch_num == 1) {
        memcpy(dst, data, (size_t)copy_n * sizeof(s16));
    } else {
        for (int i = 0; i < copy_n; i++) {
            int raw_idx = i * ch_num;
            dst[i] = is_32 ? (s16)(p32[raw_idx] >> 16) : data[raw_idx];
        }
    }

    /* Publish completed bank atomically under seqlock (zero memmove, no tail duplication) */
    s_mic_snap_seq++;
    __asm__ volatile("" ::: "memory");
    s_mic_pp_len[slot] = (u16)copy_n;
    s_mic_pp_pub       = seq + 1U;
    s_mic_snap_blocks++;
    __asm__ volatile("" ::: "memory");
    s_mic_snap_seq++;

    void (*hook)(unsigned long, const s16 *, u16, u32) = s_mic_irq_hook;
    if (hook) {
        hook(t0, dst, (u16)copy_n, seq);
    }

    int du = jiffies_usec2offset(t0, jiffies_usec());
    s_mic_isr_cnt++;
    if (du >= 0) {
        u32 dt = (u32)du;
        s_mic_isr_last_us = dt;
        if (dt > s_mic_isr_max_us) {
            s_mic_isr_max_us = dt;
        }
    }
}

int t3_bsp_audio_start(void)
{
    if (s_mic_running) {
        return 0;
    }
    s16 *dma_buf = (s16 *)zalloc(T3_MIC_BUF_NUM * T3_MIC_IRQ_POINTS * 4);
    if (!dma_buf) {
        return -1;
    }
    memset(&s_t3_mic_ch, 0, sizeof(s_t3_mic_ch));
    memset(&s_t3_mic_out, 0, sizeof(s_t3_mic_out));

    audio_adc_mic_set_sample_rate(&s_t3_mic_ch, s_mic_srate);
    struct mic_open_param mic_param[3];
    memset(mic_param, 0, sizeof(mic_param));
    audio_adc_param_fill(&mic_param[0], (struct adc_platform_cfg *)&adc_platform_cfg_table[0]);
    mic_param[0].mic_dcc = (u8)(s_mic_dcc & 0x0FU);
    if (audio_adc_mic_open(&s_t3_mic_ch, AUDIO_ADC_MIC_0, &adc_hdl, &mic_param[0]) != 0) {
        free(dma_buf);
        return -1;
    }
    t3_bsp_apply_mic_gain(s_mic_gain);
    if (audio_adc_mic_set_buffs(&s_t3_mic_ch, dma_buf, T3_MIC_IRQ_POINTS * 2, T3_MIC_BUF_NUM) != 0) {
        free(dma_buf);
        audio_adc_mic_close(&s_t3_mic_ch);
        return -1;
    }

    s_mic_pp_wr       = 0;
    s_mic_pp_pub      = 0;
    s_mic_snap_seq    = 0;
    s_mic_snap_blocks = 0;
    s_mic_last_seq    = 0;
    s_mic_last_db     = 0;
    s_mic_has_db      = 0;
    memset(s_mic_pp, 0, sizeof(s_mic_pp));
    memset(s_mic_pp_len, 0, sizeof(s_mic_pp_len));

    s_t3_mic_out.handler = t3_mic_output_cb;
    audio_adc_add_output_handler(&adc_hdl, &s_t3_mic_out);
    s_mic_running = 1;
    audio_adc_mic_start(&s_t3_mic_ch);
    /* Note: audio_adc_mic_start -> adc_core_digital_open (sdk.lst:129928,248473)
     * writes mic_param[0].mic_dcc into ADC_CON1[19:16] and 0x3223 into ADC_CON1[15:0]. */
    return 0;
}

void t3_bsp_audio_stop(void)
{
    if (!s_mic_running) {
        return;
    }
    s_mic_running = 0;
    audio_adc_del_output_handler(&adc_hdl, &s_t3_mic_out);
    audio_adc_mic_close(&s_t3_mic_ch); /* SDK audio_adc driver frees dma_buf */
}

int t3_bsp_audio_is_running(void)
{
    return s_mic_running ? 1 : 0;
}

int t3_bsp_audio_set_gain(u8 gain)
{
    if (gain > 5U) {
        return -1;
    }
    s_mic_gain = gain;
    if (s_mic_running) {
        t3_bsp_apply_mic_gain(gain);
        /* Drop pre-gain EMA & cached snapshot so gain step settles cleanly */
        s_mic_last_seq = (s_mic_snap_seq & ~1U);
        s_mic_last_db  = 0;
        s_mic_has_db   = 0;
    }
    return 0;
}

u8 t3_bsp_audio_get_gain(void)
{
    return s_mic_gain;
}

int t3_bsp_audio_set_srate(u16 srate)
{
    if (!mic_is_valid_srate(srate)) {
        return -1;
    }
    u16 prev = s_mic_srate;
    s_mic_srate = srate;
    if (s_mic_running && prev != srate) {
        unsigned long t0 = jiffies_usec();
        t3_bsp_audio_stop();
        if (t3_bsp_audio_start() != 0) {
            s_mic_srate = prev;
            if (t3_bsp_audio_start() != 0) {
                return -2; /* both restart and fallback failed: mic is now stopped */
            }
            return -1;
        }
        int du = jiffies_usec2offset(t0, jiffies_usec());
        if (du >= 0) {
            u32 dt = (u32)du;
            s_mic_srate_last_us = dt;
            if (dt > s_mic_srate_max_us) {
                s_mic_srate_max_us = dt;
            }
        }
    }
    return 0;
}

u16 t3_bsp_audio_get_srate(void)
{
    return s_mic_srate;
}

int t3_bsp_audio_set_dcc(u8 dcc)
{
    if (dcc > 15U) {
        return -1;
    }
    s_mic_dcc = dcc;
    if (s_mic_running) {
        /* Verified in sdk.lst (audio_adc_mic_start:248473, adc_core_digital_open:129928):
         * BR35 mic_dcc lives in ADC_CON1[19:16] (ADC_CON1[15:0] is fixed 0x3223). */
        JL_AUDADC->ADC_CON1 = (JL_AUDADC->ADC_CON1 & ~(0xFUL << 16)) | ((u32)(dcc & 0x0FU) << 16);
    }
    return 0;
}

u8 t3_bsp_audio_get_dcc(void)
{
    return s_mic_dcc;
}

void t3_bsp_audio_set_irq_hook(void (*hook)(unsigned long irq_us, const s16 *pcm, u16 count, u32 seq))
{
    s_mic_irq_hook = hook;
}

const volatile u32 *t3_bsp_audio_pp_wr_ptr(void)
{
    return &s_mic_pp_wr;
}

void t3_bsp_audio_get_dcache_pool(void **out_ptr, u32 *out_len)
{
    if (out_ptr) *out_ptr = (void *)s_mic_pp;
    if (out_len) *out_len = (u32)sizeof(s_mic_pp);
}

void t3_bsp_audio_set_0db_en(u8 en)
{
    audio_adc_mic_0dB_en(AUDIO_ADC_MIC_0, en ? 1 : 0);
}

void t3_bsp_audio_get_regs_ex(u32 *ada_con0, u32 *ada_con1, u32 *adc_con1)
{
    if (ada_con0) *ada_con0 = (u32)JL_ADDA->ADA_CON0;
    if (ada_con1) *ada_con1 = (u32)JL_ADDA->ADA_CON1;
    if (adc_con1) *adc_con1 = (u32)JL_AUDADC->ADC_CON1;
}

void t3_bsp_audio_get_diag_stats(u32 *isr_cnt, u32 *isr_last_us, u32 *isr_max_us,
                                 u32 *srate_last_us, u32 *srate_max_us,
                                 u32 *sys_hz)
{
    if (isr_cnt)       *isr_cnt       = s_mic_isr_cnt;
    if (isr_last_us)   *isr_last_us   = s_mic_isr_last_us;
    if (isr_max_us)    *isr_max_us    = s_mic_isr_max_us;
    if (srate_last_us) *srate_last_us = s_mic_srate_last_us;
    if (srate_max_us)  *srate_max_us  = s_mic_srate_max_us;
    if (sys_hz)        *sys_hz        = (u32)clk_get("sys");
}

void t3_bsp_audio_reset_diag_stats(void)
{
    s_mic_isr_cnt       = 0;
    s_mic_isr_last_us   = 0;
    s_mic_isr_max_us    = 0;
    s_mic_srate_last_us = 0;
    s_mic_srate_max_us  = 0;
}

int t3_bsp_audio_get_snapshot(s16 *out_buf, u16 n, u32 *out_seq)
{
    if (!s_mic_running || !out_buf) {
        return -1;
    }
    if (n != 64U && n != 128U && n != 256U && n != 512U) {
        return -1;
    }
    for (int tries = 0; tries < 4; tries++) {
        u32 seq_before = s_mic_snap_seq;
        if (seq_before & 1U) continue;
        __asm__ volatile("" ::: "memory");
        u32 pub = s_mic_pp_pub;
        if (pub == 0U) {
            return -1;
        }
        /* G3: reuse pure-C99 t3_aud_pp_gather_snapshot() (covered by host test 38d) so partial
         * copy_n < 256 blocks produce an exact contiguous, non-overlapping n-sample window. */
        u32 oldest = pub;
        if (t3_aud_pp_gather_snapshot((const int16_t (*)[T3_AUD_PP_BANK_SMP])s_mic_pp,
                                      (const uint16_t *)s_mic_pp_len,
                                      pub, n, out_buf, &oldest) != 0) {
            return -1;
        }
        __asm__ volatile("" ::: "memory");
        u32 seq_after = s_mic_snap_seq;
        u32 wr_after  = s_mic_pp_wr;
        if (seq_before == seq_after && (u32)(wr_after - oldest) <= T3_MIC_PP_SLOTS) {
            if (out_seq) *out_seq = seq_after;
            return 0;
        }
    }
    return -1;
}

int t3_bsp_audio_get_levels(u8 *out_db)
{
    if (!s_mic_running) {
        if (out_db) *out_db = 0;
        return -1;
    }
    u32 cur_seq = s_mic_snap_seq;
    if ((cur_seq & 1U) == 0U && cur_seq != s_mic_last_seq) {
        s16 x256[T3_MIC_IRQ_POINTS];
        u32 seq = 0;
        if (t3_bsp_audio_get_snapshot(x256, T3_MIC_IRQ_POINTS, &seq) == 0) {
            s_mic_last_seq = seq;
            u8 db_v5 = t3_fft_compute_dbrel(x256, T3_MIC_IRQ_POINTS);

            if (!s_mic_has_db) {
                s_mic_last_db = db_v5;
                s_mic_has_db  = 1;
            } else {
                s_mic_last_db = (u8)((s_mic_last_db * 2 + db_v5) / 3);
            }
        }
    }
    if (out_db) *out_db = s_mic_last_db;
    return 0;
}

/* T3_DIAG_CANDIDATE: USB crash/log ring buffer (2 KiB RAM0 @ 0x136600, diagnostic, planned for future gating) */
_Static_assert(sizeof(t3_usb_dbg_t) == T3_DBG_SIZE, "t3_usb_dbg_t size");

/* T3_DIAG_CANDIDATE: USB crash/log ring pointer helper, diagnostic, planned for future gating */
static inline volatile t3_usb_dbg_t *t3_dbg_ptr(void)
{
    return (volatile t3_usb_dbg_t *)T3_DBG_ADDR;
}

static inline void t3_dbg_zero_hdr(volatile t3_usb_dbg_t *d)
{
    volatile u32 *p = (volatile u32 *)d;
    for (u32 i = 0; i < 10U; i++) {
        p[i] = 0U;
    }
}

/* T3_DIAG_CANDIDATE: putbyte log-ring writer hooked by upstream debug_uart_config.c, planned for future gating */
void t3_usb_dbg_put_log(char a)
{
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    if (d->magic != T3_DBG_MAGIC) {
        t3_dbg_zero_hdr(d);
        d->magic = T3_DBG_MAGIC;
    }
    if (d->crash_magic == T3_DBG_CRASH_MAGIC) {
        return;
    }
    u16 pos = d->log_head;
    if (pos >= T3_DBG_LOG_CAP) {
        pos = 0U;
    }
    d->log[pos] = a;
    pos++;
    if (pos >= T3_DBG_LOG_CAP) {
        pos = 0U;
    }
    d->log_head = pos;
    if (d->log_len < T3_DBG_LOG_CAP) {
        d->log_len++;
    }
}

/* T3_DIAG_CANDIDATE: excpt_putbyte crash-dump writer hooked by upstream debug_uart_config.c, planned for future gating */
AT(.volatile_ram_code)
void t3_usb_dbg_put_excpt(char a)
{
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    if (d->magic != T3_DBG_MAGIC) {
        t3_dbg_zero_hdr(d);
        d->magic = T3_DBG_MAGIC;
    }
    if (d->crash_magic != T3_DBG_CRASH_MAGIC) {
        d->crash_magic = T3_DBG_CRASH_MAGIC;
        d->excpt_len = 0;
        d->flags &= (u16)~2U;
    }
    if (d->excpt_len < T3_DBG_EXCPT_CAP) {
        d->excpt[d->excpt_len++] = a;
    } else {
        d->flags |= 2U;
    }
}

/* T3_DIAG_CANDIDATE: USB vendor read/clear helpers (0xC0-0xDF/0xF9 via upstream user_setup.c), planned for future gating */
u8 *t3_usb_dbg_chunk_ptr(u8 chunk)
{
    return (u8 *)(T3_DBG_ADDR + ((u32)(chunk & 0x1FU) * 64U));
}

void t3_usb_dbg_clear(void)
{
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    d->crash_magic = 0;
    d->log_head = 0;
    d->log_len = 0;
    d->excpt_len = 0;
    d->flags = 0;
    d->stage = 0;
    d->ota_status = 0;
    d->ota_detail = 0;
    d->ota_heap_floor = 0;
    d->ota_port_min = 0;
    d->magic = T3_DBG_MAGIC;
}

/* --- v0.6.0 Phase 5: Bounded OTA Helpers & AT(.data_code) SPI0 RAM Commit --- */

#include "t3_ota.h"

#define T3_OTA_FLASH_LIMIT 0x00200000U
#define T3_JL_SPI0_CON     (*(volatile u32 *)0x00FE0700U)
#define T3_JL_SPI0_BUF     (*(volatile u32 *)0x00FE0708U)
#define T3_P33_WDT_CON     (*(volatile u8 *)0x00F2C818U)

extern void local_irq_disable(void);
extern void local_irq_enable(void);
extern void sfc_suspend(u32 enable);
extern void sfc_resume(u32 enable);
extern u8   sfc0_get_mode(void);
extern void sfc0_continue_switch(u32 enable);
extern void tzspi_cs(u32 level);
extern void udelay(u32 us);
extern void p33_soft_reset(void);

int t3_bsp_ota_raw_read(u32 abs_addr, u8 *buf, u32 len)
{
    if (!buf || len == 0U || len > 4096U || abs_addr > (T3_OTA_FLASH_LIMIT - len)) {
        return -1;
    }
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    return (tzflash_origin_read(buf, abs_addr, len) == (int)len) ? 0 : -1;
}

static void ota_res_backup_erase_ram(u32 abs_addr);
static void ota_res_backup_prog_ram(u32 abs_addr, const u8 *buf, u32 len);

int t3_bsp_ota_res_backup_erase(u32 abs_addr)
{
    if (cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (abs_addr < T3_OTA_RES_BACKUP_BASE || abs_addr >= T3_OTA_RES_BACKUP_END ||
        (abs_addr & 0xFFFU) != 0U) {
        return -1;
    }
    ble_busy_wait_idle(0);
    ota_res_backup_erase_ram(abs_addr);
    return 0;
}

int t3_bsp_ota_res_backup_prog(u32 abs_addr, const u8 *buf, u32 len)
{
    if (!buf || len == 0U || len > 256U || cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    if (abs_addr < T3_OTA_RES_BACKUP_BASE || abs_addr > (T3_OTA_RES_BACKUP_END - len)) {
        return -1;
    }
    if (((abs_addr & 0xFFU) + len) > 256U) {
        return -1;
    }
    ble_busy_wait_idle(0);
    ota_res_backup_prog_ram(abs_addr, buf, len);
    return 0;
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_spi_tx_byte_w(u8 b, u32 width_bits)
{
    T3_JL_SPI0_CON |= 0x4000U;
    T3_JL_SPI0_CON &= ~0x1000U;
    T3_JL_SPI0_CON = (T3_JL_SPI0_CON & ~0x0C00U) | (width_bits & 0x0C00U);
    T3_JL_SPI0_BUF = (u32)b;
    __asm__ volatile("csync");
    while (((s16)(T3_JL_SPI0_CON & 0xFFFFU)) >= 0) {
    }
    T3_JL_SPI0_CON |= 0x1000U;
    T3_JL_SPI0_CON &= ~0x0008U;
    T3_JL_SPI0_CON |= 0x4000U;
    T3_JL_SPI0_CON &= ~0x0C00U;
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_spi_tx_byte(u8 b)
{
    ota_spi_tx_byte_w(b, 0U);
}

AT(.volatile_ram_code) __attribute__((noinline))
static u8 ota_spi_rx_byte(void)
{
    T3_JL_SPI0_CON |= 0x0008U;
    T3_JL_SPI0_CON |= 0x4000U;
    T3_JL_SPI0_CON |= 0x1000U;
    T3_JL_SPI0_CON &= ~0x0C00U;
    T3_JL_SPI0_BUF = 0xFFU;
    __asm__ volatile("csync");
    while (((s16)(T3_JL_SPI0_CON & 0xFFFFU)) >= 0) {
    }
    u8 v = (u8)(T3_JL_SPI0_BUF & 0xFFU);
    T3_JL_SPI0_CON |= 0x1000U;
    T3_JL_SPI0_CON &= ~0x0008U;
    T3_JL_SPI0_CON |= 0x4000U;
    return v;
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_spi_wait_idle(void)
{
    for (;;) {
        tzspi_cs(0);
        ota_spi_tx_byte(0x05U);
        u8 sr1 = ota_spi_rx_byte();
        tzspi_cs(1);
        if ((sr1 & 0x01U) == 0U) {
            break;
        }
        T3_P33_WDT_CON = 0x40U;
        __asm__ volatile("csync");
        udelay(100);
    }
}

AT(.volatile_ram_code) __attribute__((noinline))
static int ota_spi_read(void *ctx, uint32_t abs_addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    tzspi_cs(0);
    ota_spi_tx_byte(0x03U);
    ota_spi_tx_byte((u8)(abs_addr >> 16));
    ota_spi_tx_byte((u8)(abs_addr >> 8));
    ota_spi_tx_byte((u8)abs_addr);
    for (uint32_t i = 0U; i < len; i++) {
        buf[i] = ota_spi_rx_byte();
    }
    tzspi_cs(1);
    return 0;
}

AT(.volatile_ram_code) __attribute__((noinline))
static int ota_spi_erase_4k(void *ctx, uint32_t abs_addr)
{
    (void)ctx;
    tzspi_cs(0);
    ota_spi_tx_byte(0x06U);
    tzspi_cs(1);
    udelay(1);
    tzspi_cs(0);
    ota_spi_tx_byte(0x20U);
    ota_spi_tx_byte((u8)(abs_addr >> 16));
    ota_spi_tx_byte((u8)(abs_addr >> 8));
    ota_spi_tx_byte((u8)abs_addr);
    tzspi_cs(1);
    udelay(1);
    ota_spi_wait_idle();
    return 0;
}

AT(.volatile_ram_code) __attribute__((noinline))
static int ota_spi_prog_page(void *ctx, uint32_t abs_addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    tzspi_cs(0);
    ota_spi_tx_byte(0x06U);
    tzspi_cs(1);
    udelay(1);
    tzspi_cs(0);
    ota_spi_tx_byte(0x02U);
    ota_spi_tx_byte((u8)(abs_addr >> 16));
    ota_spi_tx_byte((u8)(abs_addr >> 8));
    ota_spi_tx_byte((u8)abs_addr);
    for (uint32_t i = 0U; i < len; i++) {
        ota_spi_tx_byte(buf[i]);
    }
    tzspi_cs(1);
    udelay(1);
    ota_spi_wait_idle();
    return 0;
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_spi_global_unlock(void)
{
    tzspi_cs(0);
    ota_spi_tx_byte(0x06U);
    tzspi_cs(1);
    udelay(1);
    tzspi_cs(0);
    ota_spi_tx_byte(0x98U);
    tzspi_cs(1);
    udelay(1);
    ota_spi_wait_idle();
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_ram_wdt_pet(void *ctx)
{
    (void)ctx;
    T3_P33_WDT_CON = 0x40U;
    __asm__ volatile("csync");
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_ram_reboot(void *ctx)
{
    (void)ctx;
    ((volatile t3_usb_dbg_t *)T3_DBG_ADDR)->ota_status = T3_DBG_OTA_MAGIC | (5U << 8);
    p33_soft_reset();
    for (;;) {
    }
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_ram_spi_enter(void)
{
    local_irq_disable();
    sfc_suspend(1);
    u8 mode = sfc0_get_mode();
    u32 wbits = 0U;
    if ((mode | 0x04U) == 0x17U) {
        wbits = 0x0800U; /* 4-wire CRM exit */
    } else if (mode == 0x16U) {
        wbits = 0x0400U; /* 2-wire CRM exit */
    }
    tzspi_cs(0);
    for (int i = 0; i < 6; i++) {
        ota_spi_tx_byte_w(0xFFU, wbits);
    }
    tzspi_cs(1);
    udelay(1);
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_ram_spi_exit(void)
{
    sfc_resume(1);
    if ((sfc0_get_mode() & 0x10U) != 0U) {
        sfc0_continue_switch(0);
        sfc0_continue_switch(1);
    }
    local_irq_enable();
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_res_backup_erase_ram(u32 abs_addr)
{
    ota_ram_spi_enter();
    ota_spi_global_unlock();
    (void)ota_spi_erase_4k(NULL, abs_addr);
    ota_ram_spi_exit();
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_res_backup_prog_ram(u32 abs_addr, const u8 *buf, u32 len)
{
    ota_ram_spi_enter();
    (void)ota_spi_prog_page(NULL, abs_addr, buf, len);
    ota_ram_spi_exit();
}

AT(.volatile_ram_code) __attribute__((noinline))
static void ota_spiprobe_ram(u32 *out_jedec, u8 *out_sr1, u8 *out_sr2, u8 *out_sr3, u8 out_probe[16])
{
    ota_ram_spi_enter();

    tzspi_cs(0);
    ota_spi_tx_byte(0x9FU);
    u32 j0 = (u32)ota_spi_rx_byte();
    u32 j1 = (u32)ota_spi_rx_byte();
    u32 j2 = (u32)ota_spi_rx_byte();
    tzspi_cs(1);
    *out_jedec = (j0 << 16) | (j1 << 8) | j2;

    tzspi_cs(0);
    ota_spi_tx_byte(0x05U);
    *out_sr1 = ota_spi_rx_byte();
    tzspi_cs(1);

    tzspi_cs(0);
    ota_spi_tx_byte(0x35U);
    *out_sr2 = ota_spi_rx_byte();
    tzspi_cs(1);

    tzspi_cs(0);
    ota_spi_tx_byte(0x15U);
    *out_sr3 = ota_spi_rx_byte();
    tzspi_cs(1);

    (void)ota_spi_read(NULL, T3_OTA_SLOT_BASE, out_probe, 16U);

    ota_ram_spi_exit();
}

int t3_bsp_ota_spiprobe(char *buf, u32 cap)
{
    if (!buf || cap == 0U || cpu_in_irq() || cpu_irq_disabled()) {
        return -1;
    }
    u8 xip_probe[16], spi_probe[16];
    if (tzflash_origin_read(xip_probe, T3_OTA_SLOT_BASE, 16U) != 16) {
        return -1;
    }
    u32 jedec = 0U;
    u8 sr1 = 0U, sr2 = 0U, sr3 = 0U;
    ble_busy_wait_idle(0);
    ota_spiprobe_ram(&jedec, &sr1, &sr2, &sr3, spi_probe);
    u8 match = (memcmp(xip_probe, spi_probe, 16U) == 0) ? 1U : 0U;
    snprintf(buf, cap, "JEDEC=0x%06X,SR1=0x%02X,SR2=0x%02X,SR3=0x%02X,MATCH=%u",
             (unsigned)jedec, (unsigned)sr1, (unsigned)sr2, (unsigned)sr3, (unsigned)match);
    return 0;
}

AT(.volatile_ram_code) __attribute__((noinline))
static int ota_commit_ram_enter(const void *plan_ptr)
{
    t3_ota_commit_plan_t *plan = (t3_ota_commit_plan_t *)(uintptr_t)plan_ptr;
    volatile t3_usb_dbg_t *dbg = (volatile t3_usb_dbg_t *)T3_DBG_ADDR;
    dbg->ota_status = T3_DBG_OTA_MAGIC | (1U << 8);
    dbg->ota_detail = 0U;

    ota_ram_spi_enter();

    /* Mandatory non-destructive pre-erase SPI0 sanity gate */
    tzspi_cs(0);
    ota_spi_tx_byte(0x9FU);
    u32 j0 = (u32)ota_spi_rx_byte();
    u32 j1 = (u32)ota_spi_rx_byte();
    u32 j2 = (u32)ota_spi_rx_byte();
    tzspi_cs(1);
    u32 jedec = (j0 << 16) | (j1 << 8) | j2;

    u8 probe[16];
    (void)ota_spi_read(NULL, T3_OTA_SLOT_BASE, probe, 16U);
    u8 ok = (jedec != 0U && jedec != 0xFFFFFFU) ? 1U : 0U;
    for (u32 i = 0U; i < 16U; i++) {
        if (probe[i] != plan->old_head_probe[i]) {
            ok = 0U;
        }
    }
    dbg->ota_detail = (jedec & 0x00FFFFFFU) | ((u32)ok << 24);
    if (!ok) {
        dbg->ota_status = T3_DBG_OTA_MAGIC | (2U << 8) | 0xFEU;
        p33_soft_reset();
        for (;;) {
        }
    }

    /* Clear Puya SR1 BP bits if set while preserving SR2 (including QE bit 1) */
    tzspi_cs(0);
    ota_spi_tx_byte(0x05U);
    u8 sr1 = ota_spi_rx_byte();
    tzspi_cs(1);
    if ((sr1 & 0x7CU) != 0U) {
        tzspi_cs(0);
        ota_spi_tx_byte(0x35U);
        u8 sr2 = ota_spi_rx_byte();
        tzspi_cs(1);

        tzspi_cs(0);
        ota_spi_tx_byte(0x06U);
        tzspi_cs(1);
        udelay(1);
        tzspi_cs(0);
        ota_spi_tx_byte(0x01U);
        ota_spi_tx_byte(0x00U);
        ota_spi_tx_byte(sr2);
        tzspi_cs(1);
        udelay(1);
        ota_spi_wait_idle();
    }

    ota_spi_global_unlock();
    dbg->ota_status = T3_DBG_OTA_MAGIC | (3U << 8);

    t3_ota_ram_nor_t nor;
    nor.read_raw = ota_spi_read;
    nor.erase_4k = ota_spi_erase_4k;
    nor.prog_page = ota_spi_prog_page;
    nor.wdt_pet = ota_ram_wdt_pet;
    nor.reboot = ota_ram_reboot;

    int rc = t3_ota_commit_core(plan, &nor);
    dbg->ota_status = T3_DBG_OTA_MAGIC | (4U << 8) | ((u32)rc & 0xFFU);
    p33_soft_reset();
    for (;;) {
    }
    return rc;
}

void t3_bsp_ota_set_precommit_heap(u32 floor_b, u32 port_min_b)
{
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    if (d->magic != T3_DBG_MAGIC) {
        t3_dbg_zero_hdr(d);
        d->magic = T3_DBG_MAGIC;
    }
    d->ota_heap_floor = floor_b;
    d->ota_port_min   = port_min_b;
}

int t3_bsp_ota_commit_enter(const void *plan_ptr)
{
    t3_ble_scpi_quiesce_disconnect(300U);
    ble_busy_wait_idle(0);
    return ota_commit_ram_enter(plan_ptr);
}

void t3_bsp_soft_reboot(void)
{
    t3_ble_scpi_quiesce_disconnect(300U);
    ble_busy_wait_idle(0);
    p33_soft_reset();
    for (;;) {
    }
}

int t3_bsp_ota_last_status(char *buf, u32 cap)
{
    if (!buf || cap == 0U) {
        return -1;
    }
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    u32 raw = d->ota_status;
    u32 magic16 = 0U;
    u32 stage = 0U;
    int rc = 0;
    u32 detail = 0U;
    u32 hfloor = 0U;
    u32 pmin = 0U;
    if ((raw & 0xFFFF0000U) == T3_DBG_OTA_MAGIC) {
        magic16 = (raw >> 16) & 0xFFFFU;
        stage = (raw >> 8) & 0xFFU;
        rc = (int)(s8)(raw & 0xFFU);
        detail = d->ota_detail;
        hfloor = d->ota_heap_floor;
        pmin = d->ota_port_min;
    }
    snprintf(buf, cap,
             "MAGIC=0x%04X,STAGE=%u,RC=%d,DETAIL=0x%08X,BOOTS=%lu,HEAP_FLOOR=%lu,PORT_MIN=%lu",
             (unsigned)magic16, (unsigned)stage, rc, (unsigned)detail,
             (unsigned long)d->boot_count, (unsigned long)hfloor, (unsigned long)pmin);
    return 0;
}

int t3_bsp_diag_crash_status(char *buf, u32 cap)
{
    if (!buf || cap == 0U) {
        return -1;
    }
    volatile t3_usb_dbg_t *d = t3_dbg_ptr();
    u8 valid = (d->magic == T3_DBG_MAGIC && d->crash_magic == T3_DBG_CRASH_MAGIC) ? 1U : 0U;
    char excpt_snip[144];
    if (valid) {
        u16 elen = d->excpt_len;
        if (elen > T3_DBG_EXCPT_CAP) {
            elen = T3_DBG_EXCPT_CAP;
        }
        /* Prefer showing RETI + emu err / EMU_MSG so hardware fault reason is always visible. */
        u16 pos_reti = elen, pos_emu = elen, pos_usp = elen;
        for (u16 i = 0U; i < elen; i++) {
            if (pos_usp == elen && i + 5U <= elen &&
                d->excpt[i] == 'U' && d->excpt[i + 1U] == 'S' &&
                d->excpt[i + 2U] == 'P' && d->excpt[i + 3U] == ' ' &&
                d->excpt[i + 4U] == ':') {
                pos_usp = i;
            }
            if (pos_reti == elen && i + 6U <= elen &&
                d->excpt[i] == 'R' && d->excpt[i + 1U] == 'E' &&
                d->excpt[i + 2U] == 'T' && d->excpt[i + 3U] == 'I' &&
                d->excpt[i + 4U] == ' ' && d->excpt[i + 5U] == ':') {
                pos_reti = i;
            }
            if (pos_emu == elen && i + 7U <= elen &&
                d->excpt[i] == 'e' && d->excpt[i + 1U] == 'm' &&
                d->excpt[i + 2U] == 'u' && d->excpt[i + 3U] == ' ' &&
                d->excpt[i + 4U] == 'e' && d->excpt[i + 5U] == 'r' &&
                d->excpt[i + 6U] == 'r') {
                pos_emu = (i >= 8U) ? (u16)(i - 8U) : i;
            }
        }
        if (pos_emu == elen) {
            for (u16 i = 0U; i + 7U <= elen; i++) {
                if (d->excpt[i] == 'E' && d->excpt[i + 1U] == 'M' &&
                    d->excpt[i + 2U] == 'U' && d->excpt[i + 3U] == '_' &&
                    d->excpt[i + 4U] == 'M' && d->excpt[i + 5U] == 'S' &&
                    d->excpt[i + 6U] == 'G') {
                    pos_emu = i;
                    break;
                }
            }
        }
        u32 out = 0U;
        char prev = 0;
        u16 s1 = (pos_reti < elen) ? pos_reti : ((pos_usp < elen) ? pos_usp : 0U);
        u32 lim1 = (pos_emu < elen) ? 36U : 140U;
        for (u16 i = s1; i < elen && out < lim1; i++) {
            char c = d->excpt[i];
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
            else if ((u8)c < 0x20U || (u8)c > 0x7EU) continue;
            if (c == '"') c = '\'';
            if (c == ' ' && prev == ' ') continue;
            excpt_snip[out++] = c;
            prev = c;
        }
        if (pos_emu < elen && out + 3U < 140U) {
            excpt_snip[out++] = ' ';
            excpt_snip[out++] = '|';
            excpt_snip[out++] = ' ';
            prev = ' ';
            for (u16 i = pos_emu; i < elen && out < 140U; i++) {
                char c = d->excpt[i];
                if (c == '\r' || c == '\n' || c == '\t') c = ' ';
                else if ((u8)c < 0x20U || (u8)c > 0x7EU) continue;
                if (c == '"') c = '\'';
                if (c == ' ' && prev == ' ') continue;
                excpt_snip[out++] = c;
                prev = c;
            }
        }
        excpt_snip[out] = '\0';
        if (out == 0U) {
            snprintf(excpt_snip, sizeof(excpt_snip), "empty");
        }
    } else {
        snprintf(excpt_snip, sizeof(excpt_snip), "none");
    }
    snprintf(buf, cap, "VALID=%u,BOOTS=%lu,STAGE=0x%08X,FLAGS=0x%04X,EXCPT_LEN=%u,LOG_LEN=%u,\"%s\"",
             (unsigned)valid, (unsigned long)d->boot_count, (unsigned)d->stage,
             (unsigned)d->flags, (unsigned)d->excpt_len, (unsigned)d->log_len, excpt_snip);
    return 0;
}

