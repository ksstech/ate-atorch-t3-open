/*
 * ATORCH T3 Open Firmware — Pure-C99 On-Device Flash Calibration Engine (T3C1)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Flash layout (128 B fixed append-only CRC-32 records, 32 slots per 4 KiB sector):
 *   - Sector A:      0x1F0000..0x1F0FFF (4 KiB, ping-pong primary A)
 *   - Sector B:      0x1F1000..0x1F1FFF (4 KiB, ping-pong primary B)
 *   - Survival Vault:0x1FE000..0x1FEFFF (4 KiB, isolated mirror)
 *   - Protected:     < 0x1F0000, 0x1F2000..0x1FDFFF (BTIF/EXIF/OEM KV00), >= 0x1FF000 (key_mac)
 */
#ifndef T3_NVCAL_H
#define T3_NVCAL_H

#include <stddef.h>
#include <stdint.h>

#include "t3_att.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_NVCAL_MAGIC          0x31433354U /* "T3C1" little-endian */
#define T3_NVCAL_VERSION        1U
#define T3_NVCAL_REC_BYTES      128U
#define T3_NVCAL_PAYLOAD_BYTES  124U
#define T3_NVCAL_SECTOR_BYTES   4096U
#define T3_NVCAL_SLOTS_PER_SEC  32U
#define T3_NVCAL_SEQ_MAX        0xFFFFFFFEU

#define T3_NVCAL_ADDR_A         0x001F0000U
#define T3_NVCAL_ADDR_B         0x001F1000U
#define T3_NVCAL_ADDR_AB_END    0x001F2000U
#define T3_NVCAL_ADDR_VAULT     0x001FE000U
#define T3_NVCAL_ADDR_VAULT_END 0x001FF000U

/* Subsystem validity bitmask in t3_nvcal_rec_t.valid_mask */
#define T3_NVCAL_MASK_IMU       (1U << 0)
#define T3_NVCAL_MASK_RIPPLE    (1U << 1)
#define T3_NVCAL_MASK_TRIM      (1U << 2)
#define T3_NVCAL_MASK_ALL       0x07U

/* t3_nvcal_rec_t.flags bits, honoured only with T3_NVCAL_MASK_TRIM. <= v0.6.1 firmware
 * ignores this byte, so records stay readable in both directions. */
#define T3_NVCAL_FLAG_I_REVERSE (1U << 0) /* direction fixed to reversed */
#define T3_NVCAL_FLAG_I_NORMAL  (1U << 1) /* direction fixed to normal; neither bit = automatic */

/* t3_trim_cal_t.i_rev_mode */
#define T3_I_REV_AUTO           0U /* from the board type, see t3_meas_i_reverse_auto() */
#define T3_I_REV_ON             1U
#define T3_I_REV_OFF            2U

/* Ripple scope calibration limits */
#define T3_RIPP_CAL_GAIN_MIN    0.10f
#define T3_RIPP_CAL_GAIN_MAX    10.0f
#define T3_RIPP_CAL_OFF_MIN_MV  (-100.0f)
#define T3_RIPP_CAL_OFF_MAX_MV  100.0f
#define T3_RIPP_CAL_FHP_MIN_HZ  0.0f
#define T3_RIPP_CAL_FHP_MAX_HZ  5000.0f
#define T3_RIPP_CAL_FLP_MIN_HZ  0.0f
#define T3_RIPP_CAL_FLP_MAX_HZ  500000.0f

/* User fine electrical/environmental trim delta limits */
#define T3_TRIM_GAIN_MIN        0.95f
#define T3_TRIM_GAIN_MAX        1.05f
#define T3_TRIM_VI_OFF_MIN      (-100.0f)
#define T3_TRIM_VI_OFF_MAX      100.0f
#define T3_TRIM_NTC_OFF_MIN_C   (-10.0f)
#define T3_TRIM_NTC_OFF_MAX_C   10.0f
#define T3_TRIM_BARO_OFF_MIN_PA (-5000.0f)
#define T3_TRIM_BARO_OFF_MAX_PA 5000.0f

typedef enum {
    T3_NVCAL_SRC_NONE  = 0,
    T3_NVCAL_SRC_A     = 1,
    T3_NVCAL_SRC_B     = 2,
    T3_NVCAL_SRC_VAULT = 3
} t3_nvcal_src_t;

typedef struct {
    float vpp_gain;   /* 0.10..10.0 (def 1.0) */
    float vpp_off_mv; /* -100..+100 mV (def 0.0) */
    float f_hp_hz;    /* 0..5000 Hz (def 0.0) */
    float f_lp_hz;    /* 0..500000 Hz (def 0.0) */
} t3_ripple_cal_t;

typedef struct {
    float v_gain_mul;  /* 0.95..1.05 (def 1.0) */
    float i_gain_mul;  /* 0.95..1.05 (def 1.0) */
    float v_off_mv;    /* -100..+100 mV (def 0.0) */
    float i_zero_ma;   /* -100..+100 mA (def 0.0) */
    float ntc_off_c;   /* -10..+10 C (def 0.0) */
    float baro_off_pa; /* -5000..+5000 Pa (def 0.0) */
    uint8_t i_rev_mode; /* T3_I_REV_*: negate shunt current on boards with mirrored shunt side (def AUTO) */
} t3_trim_cal_t;

/* Exact 128-byte T3C1 on-flash calibration record (naturally aligned, 0 padding bytes). */
typedef struct {
    uint32_t magic;            /* +0..3:   0x31433354U ("T3C1" LE) */
    uint16_t version;          /* +4..5:   1 */
    uint16_t length;           /* +6..7:   128 */
    uint32_t seq;              /* +8..11:  monotonic 1..0xFFFFFFFEU */
    uint32_t valid_mask;       /* +12..15: T3_NVCAL_MASK_* */
    float    imu_ox_mg;        /* +16..43: 6-pose SC7A20 cal (28 B) */
    float    imu_oy_mg;
    float    imu_oz_mg;
    float    imu_gx;
    float    imu_gy;
    float    imu_gz;
    uint32_t imu_epoch_s;
    float    ripp_vpp_gain;    /* +44..63: ripple scope cal (20 B) */
    float    ripp_vpp_off_mv;
    float    ripp_f_hp_hz;
    float    ripp_f_lp_hz;
    uint32_t ripp_epoch_s;
    float    v_gain_mul;       /* +64..91: user fine trim deltas (28 B) */
    float    i_gain_mul;
    float    v_off_mv;
    float    i_zero_ma;
    float    ntc_off_c;
    float    baro_off_pa;
    uint32_t trim_epoch_s;
    uint8_t  flags;            /* +92:     T3_NVCAL_FLAG_* (0x00 on records from <= v0.6.1) */
    uint8_t  reserved[31];     /* +93..123: 0x00 */
    uint32_t crc32;            /* +124..127: IEEE 802.3 CRC-32 over bytes 0..123 */
} t3_nvcal_rec_t;

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert(sizeof(t3_nvcal_rec_t) == 128U, "t3_nvcal_rec_t must be exact 128 B");
#endif
typedef char t3_nvcal_rec_size_assert[(sizeof(t3_nvcal_rec_t) == 128U) ? 1 : -1];
typedef char t3_nvcal_rec_imu_off_assert[(offsetof(t3_nvcal_rec_t, imu_ox_mg) == 16U) ? 1 : -1];
typedef char t3_nvcal_rec_ripp_off_assert[(offsetof(t3_nvcal_rec_t, ripp_vpp_gain) == 44U) ? 1 : -1];
typedef char t3_nvcal_rec_trim_off_assert[(offsetof(t3_nvcal_rec_t, v_gain_mul) == 64U) ? 1 : -1];
typedef char t3_nvcal_rec_flags_off_assert[(offsetof(t3_nvcal_rec_t, flags) == 92U) ? 1 : -1];
typedef char t3_nvcal_rec_res_off_assert[(offsetof(t3_nvcal_rec_t, reserved) == 93U) ? 1 : -1];
typedef char t3_nvcal_rec_crc_off_assert[(offsetof(t3_nvcal_rec_t, crc32) == 124U) ? 1 : -1];

/* Pluggable NOR flash backend (BSP tzflash on target, 1->0 NOR simulator on host). */
typedef struct {
    int (*read)(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len);
    int (*write)(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len);
    int (*erase_4k)(void *ctx, uint32_t addr);
} t3_nvcal_ops_t;

typedef struct {
    uint32_t seq;
    uint32_t imu_epoch_s;
    uint32_t ripp_epoch_s;
    uint32_t trim_epoch_s;
    uint8_t  valid;      /* 1 if backed by a valid on-flash T3C1 record, else 0 */
    uint8_t  valid_mask; /* persisted record's T3_NVCAL_MASK_* */
    uint8_t  src;        /* t3_nvcal_src_t */
} t3_nvcal_status_t;

typedef struct {
    const t3_nvcal_ops_t *ops;
    void                 *ctx;
    t3_nvcal_status_t     persisted;
} t3_nvcal_engine_t;

/* Hard boundary check shared by t3_nvcal.c, t3_bsp.c, and host NOR flash simulator:
 * allows ONLY [0x1F0000..0x1F1FFF] (A/B) and [0x1FE000..0x1FEFFF] (Vault). */
static inline int t3_nvcal_range_valid(uint32_t addr, uint32_t len)
{
    if (len == 0U || len > T3_NVCAL_SECTOR_BYTES) {
        return 0;
    }
    if (addr >= T3_NVCAL_ADDR_A && addr <= (T3_NVCAL_ADDR_AB_END - len)) {
        return 1;
    }
    if (addr >= T3_NVCAL_ADDR_VAULT && addr <= (T3_NVCAL_ADDR_VAULT_END - len)) {
        return 1;
    }
    return 0;
}

static inline int t3_nvcal_erase_addr_valid(uint32_t addr)
{
    return (addr == T3_NVCAL_ADDR_A ||
            addr == T3_NVCAL_ADDR_B ||
            addr == T3_NVCAL_ADDR_VAULT) ? 1 : 0;
}

const char *t3_nvcal_src_name(uint8_t src);

void     t3_ripple_cal_init(t3_ripple_cal_t *cal);
int      t3_ripple_cal_set(t3_ripple_cal_t *cal, float vpp_gain, float vpp_off_mv,
                           float f_hp_hz, float f_lp_hz);
uint32_t t3_ripple_cal_apply_uv(uint32_t raw_vpp_uv, const t3_ripple_cal_t *cal);

void t3_trim_cal_init(t3_trim_cal_t *cal);
/* Sets the numeric trims only; cal->i_rev_mode is left unchanged. */
int  t3_trim_cal_set(t3_trim_cal_t *cal, float v_gain_mul, float i_gain_mul,
                     float v_off_mv, float i_zero_ma, float ntc_off_c, float baro_off_pa);

/* Encode / decode & CRC-32 + range-validate a 128 B T3C1 record. */
int t3_nvcal_rec_encode(const t3_nvcal_rec_t *rec, uint8_t out128[T3_NVCAL_REC_BYTES]);
int t3_nvcal_rec_decode(const uint8_t raw128[T3_NVCAL_REC_BYTES], t3_nvcal_rec_t *out);

void t3_nvcal_init(t3_nvcal_engine_t *eng, const t3_nvcal_ops_t *ops, void *ctx);

/* Scan A (0x1F0000), B (0x1F1000), and Vault (0x1FE000) for highest-seq valid T3C1 record.
 * Resets out_imu/out_ripp/out_trim to identity first, then applies active valid_mask blocks.
 * Returns 0 on success (check eng->persisted.valid: 1 if found, 0 if blank 0xFF), < 0 on I/O error. */
int t3_nvcal_load(t3_nvcal_engine_t *eng,
                  t3_att_cal_t *out_imu,
                  t3_ripple_cal_t *out_ripp,
                  t3_trim_cal_t *out_trim);

/* Power-fail-atomic append / A-B ping-pong save + Vault mirror update with 128 B readback check.
 * Writes bytes 0..123 first and trailing crc32 (124..127) last.
 * Returns 0 on success, < 0 on validation or flash I/O / readback error. */
int t3_nvcal_save(t3_nvcal_engine_t *eng,
                  uint8_t valid_mask,
                  const t3_att_cal_t *imu, uint32_t imu_epoch_s,
                  const t3_ripple_cal_t *ripp, uint32_t ripp_epoch_s,
                  const t3_trim_cal_t *trim, uint32_t trim_epoch_s);

/* Persist only the current-direction mode (T3_I_REV_*), carrying over the calibration already on flash
 * (unsaved RAM calibration is not written). Returns 0 if a reload gives the new mode (also when only
 * the vault mirror write failed), < 0 if the mode is not persisted. */
int t3_nvcal_save_i_rev_mode(t3_nvcal_engine_t *eng, uint8_t i_rev_mode, uint32_t epoch_s);

int t3_nvcal_format_status(const t3_nvcal_status_t *st, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_NVCAL_H */
