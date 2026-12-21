/*
 * ATORCH T3 Open Firmware — I2C Bus Diagnostic & Stress Helpers (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_I2C_DIAG_H
#define T3_I2C_DIAG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    T3_I2C_DRV_SOFT  = 0,
    T3_I2C_DRV_HW0   = 1,
    T3_I2C_DRV_HWP11 = 2,
} t3_i2c_drv_t;

typedef enum {
    T3_I2C_STRESS_IDLE    = 0,
    T3_I2C_STRESS_RUNNING = 1,
    T3_I2C_STRESS_DONE    = 2,
    T3_I2C_STRESS_ABORTED = 3,
} t3_i2c_stress_state_t;

#define T3_I2C_STRESS_MAX_COUNT  50000U
#define T3_I2C_BATCH_BUDGET_US   3000U  /* V04-11: max 3 ms per 10 ms tick */

/* INA226 2x16-bit register read: 2 * (1S + 9addrW + 9reg + 1Sr + 9addrR + 9hi + 9lo + 1P) = 96 bit periods */
#define T3_I2C_INA226_2REG_BITS  96U

typedef struct {
    uint8_t  state;         /* t3_i2c_stress_state_t */
    uint8_t  drv;           /* t3_i2c_drv_t */
    uint16_t khz;           /* configured kHz (100 or 400) */
    uint32_t done_cnt;      /* stress iterations completed */
    uint32_t target_cnt;    /* stress iterations requested */
    uint32_t tx_ok;         /* successful I2C transactions */
    uint32_t nack;          /* address/reg/data NACK errors */
    uint32_t timeout;       /* master/timeout/busy errors */
    uint32_t reslock_busy;  /* IIC_ERROR_RESLOCK_BUSY (-11) count */
    uint32_t mismatch;      /* chip ID / sanity verification mismatches */
    uint32_t recovery;      /* SDA-low 9-clock bus recoveries performed */
    uint32_t elapsed_ms;    /* stress run elapsed time in ms */
    uint32_t avg_us;        /* average stress iteration duration in us */
    uint32_t max_us;        /* max stress iteration duration in us */
    uint32_t ina_avg_us;    /* average INA226 2x16-bit read duration in us */
    uint32_t thru_khz;      /* effective throughput kHz (96 bits / ina_avg_us, incl. driver overhead) */
    uint32_t clk_reinit;    /* hw_iic_set_baud re-applies on clock scaling */
    uint32_t busoff;        /* P1-04: 1 s stuck-bus backoff count (after 3 consec fails) */
} t3_i2c_stats_t;

const char *t3_i2c_drv_name(uint8_t drv);
const char *t3_i2c_stress_state_name(uint8_t state);

/* Returns 0 on success, SCPI error code (-224 or -222) on failure */
int t3_i2c_parse_bus(const char *s, uint8_t *out_bus);
int t3_i2c_parse_drv(const char *s, uint8_t *out_drv);
int t3_i2c_validate_mode(uint8_t bus, uint8_t drv, int32_t khz);
int t3_i2c_validate_stress_count(int32_t count);

/* Throughput kHz (incl. driver overhead) from fixed INA226 2x16-bit read duration in us */
uint32_t t3_i2c_calc_thru_khz(uint32_t ina_avg_us);

/* Formatters returning chars written (or -1 on error) */
int t3_i2c_format_stats(const t3_i2c_stats_t *st, char *buf, size_t cap);
int t3_i2c_format_scan(uint8_t drv, uint16_t khz, const uint8_t *addrs,
                       uint8_t n_addrs, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_I2C_DIAG_H */
