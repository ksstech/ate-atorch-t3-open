/*
 * ATORCH T3 Open Firmware — Pure-C99 On-Device Flash Calibration Engine (T3C1)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_nvcal.h"
#include "t3_meas.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(t3_nvcal_rec_t) == 128U, "T3C1 record size must be 128 B");

static void put_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_f32_le(uint8_t *p, float f)
{
    uint32_t w = 0U;
    memcpy(&w, &f, sizeof(w));
    put_u32_le(p, w);
}

static uint16_t get_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int f32_in_range(float v, float lo, float hi)
{
    return (isfinite(v) && v >= lo && v <= hi) ? 1 : 0;
}

const char *t3_nvcal_src_name(uint8_t src)
{
    switch ((t3_nvcal_src_t)src) {
    case T3_NVCAL_SRC_A:     return "A";
    case T3_NVCAL_SRC_B:     return "B";
    case T3_NVCAL_SRC_VAULT: return "VAULT";
    default:                 return "NONE";
    }
}

void t3_ripple_cal_init(t3_ripple_cal_t *cal)
{
    if (!cal) return;
    cal->vpp_gain   = 1.0f;
    cal->vpp_off_mv = 0.0f;
    cal->f_hp_hz    = 0.0f;
    cal->f_lp_hz    = 0.0f;
}

int t3_ripple_cal_set(t3_ripple_cal_t *cal, float vpp_gain, float vpp_off_mv,
                      float f_hp_hz, float f_lp_hz)
{
    if (!cal) return -200;
    if (!f32_in_range(vpp_gain,   T3_RIPP_CAL_GAIN_MIN,   T3_RIPP_CAL_GAIN_MAX)   ||
        !f32_in_range(vpp_off_mv, T3_RIPP_CAL_OFF_MIN_MV, T3_RIPP_CAL_OFF_MAX_MV) ||
        !f32_in_range(f_hp_hz,    T3_RIPP_CAL_FHP_MIN_HZ, T3_RIPP_CAL_FHP_MAX_HZ) ||
        !f32_in_range(f_lp_hz,    T3_RIPP_CAL_FLP_MIN_HZ, T3_RIPP_CAL_FLP_MAX_HZ)) {
        return -222;
    }
    cal->vpp_gain   = vpp_gain;
    cal->vpp_off_mv = vpp_off_mv;
    cal->f_hp_hz    = f_hp_hz;
    cal->f_lp_hz    = f_lp_hz;
    return 0;
}

uint32_t t3_ripple_cal_apply_uv(uint32_t raw_vpp_uv, const t3_ripple_cal_t *cal)
{
    if (raw_vpp_uv == 0U || !cal) {
        return raw_vpp_uv;
    }
    double cal_mv = ((double)raw_vpp_uv / 1000.0) * (double)cal->vpp_gain + (double)cal->vpp_off_mv;
    if (!(cal_mv > 0.0)) {
        return 0U;
    }
    if (cal_mv > 4000000.0) {
        cal_mv = 4000000.0;
    }
    return (uint32_t)(cal_mv * 1000.0 + 0.5);
}

void t3_trim_cal_init(t3_trim_cal_t *cal)
{
    if (!cal) return;
    cal->v_gain_mul  = 1.0f;
    cal->i_gain_mul  = 1.0f;
    cal->v_off_mv    = 0.0f;
    cal->i_zero_ma   = 0.0f;
    cal->ntc_off_c   = 0.0f;
    cal->baro_off_pa = 0.0f;
    cal->i_rev_mode  = T3_I_REV_AUTO;
}

int t3_trim_cal_set(t3_trim_cal_t *cal, float v_gain_mul, float i_gain_mul,
                    float v_off_mv, float i_zero_ma, float ntc_off_c, float baro_off_pa)
{
    if (!cal) return -200;
    if (!f32_in_range(v_gain_mul,  T3_TRIM_GAIN_MIN,        T3_TRIM_GAIN_MAX)        ||
        !f32_in_range(i_gain_mul,  T3_TRIM_GAIN_MIN,        T3_TRIM_GAIN_MAX)        ||
        !f32_in_range(v_off_mv,    T3_TRIM_VI_OFF_MIN,      T3_TRIM_VI_OFF_MAX)      ||
        !f32_in_range(i_zero_ma,   T3_TRIM_VI_OFF_MIN,      T3_TRIM_VI_OFF_MAX)      ||
        !f32_in_range(ntc_off_c,   T3_TRIM_NTC_OFF_MIN_C,   T3_TRIM_NTC_OFF_MAX_C)   ||
        !f32_in_range(baro_off_pa, T3_TRIM_BARO_OFF_MIN_PA, T3_TRIM_BARO_OFF_MAX_PA)) {
        return -222;
    }
    cal->v_gain_mul  = v_gain_mul;
    cal->i_gain_mul  = i_gain_mul;
    cal->v_off_mv    = v_off_mv;
    cal->i_zero_ma   = i_zero_ma;
    cal->ntc_off_c   = ntc_off_c;
    cal->baro_off_pa = baro_off_pa;
    return 0;
}

static int validate_rec_fields(const t3_nvcal_rec_t *r)
{
    if (r->magic != T3_NVCAL_MAGIC || r->version != T3_NVCAL_VERSION ||
        r->length != T3_NVCAL_REC_BYTES) {
        return -1;
    }
    if (r->seq == 0U || r->seq > T3_NVCAL_SEQ_MAX) {
        return -1;
    }
    if ((r->valid_mask & ~T3_NVCAL_MASK_ALL) != 0U) {
        return -1;
    }
    t3_att_cal_t    imu_chk;
    t3_ripple_cal_t ripp_chk;
    t3_trim_cal_t   trim_chk;
    if (t3_att_cal_set(&imu_chk, r->imu_ox_mg, r->imu_oy_mg, r->imu_oz_mg,
                       r->imu_gx, r->imu_gy, r->imu_gz) != 0) {
        return -1;
    }
    if (t3_ripple_cal_set(&ripp_chk, r->ripp_vpp_gain, r->ripp_vpp_off_mv,
                          r->ripp_f_hp_hz, r->ripp_f_lp_hz) != 0) {
        return -1;
    }
    if (t3_trim_cal_set(&trim_chk, r->v_gain_mul, r->i_gain_mul, r->v_off_mv,
                        r->i_zero_ma, r->ntc_off_c, r->baro_off_pa) != 0) {
        return -1;
    }
    return 0;
}

int t3_nvcal_rec_encode(const t3_nvcal_rec_t *rec, uint8_t out128[T3_NVCAL_REC_BYTES])
{
    if (!rec || !out128) return -1;
    if (validate_rec_fields(rec) != 0) return -1;

    memset(out128, 0, T3_NVCAL_REC_BYTES);
    put_u32_le(&out128[0],  rec->magic);
    put_u16_le(&out128[4],  rec->version);
    put_u16_le(&out128[6],  rec->length);
    put_u32_le(&out128[8],  rec->seq);
    put_u32_le(&out128[12], rec->valid_mask);

    put_f32_le(&out128[16], rec->imu_ox_mg);
    put_f32_le(&out128[20], rec->imu_oy_mg);
    put_f32_le(&out128[24], rec->imu_oz_mg);
    put_f32_le(&out128[28], rec->imu_gx);
    put_f32_le(&out128[32], rec->imu_gy);
    put_f32_le(&out128[36], rec->imu_gz);
    put_u32_le(&out128[40], rec->imu_epoch_s);

    put_f32_le(&out128[44], rec->ripp_vpp_gain);
    put_f32_le(&out128[48], rec->ripp_vpp_off_mv);
    put_f32_le(&out128[52], rec->ripp_f_hp_hz);
    put_f32_le(&out128[56], rec->ripp_f_lp_hz);
    put_u32_le(&out128[60], rec->ripp_epoch_s);

    put_f32_le(&out128[64], rec->v_gain_mul);
    put_f32_le(&out128[68], rec->i_gain_mul);
    put_f32_le(&out128[72], rec->v_off_mv);
    put_f32_le(&out128[76], rec->i_zero_ma);
    put_f32_le(&out128[80], rec->ntc_off_c);
    put_f32_le(&out128[84], rec->baro_off_pa);
    put_u32_le(&out128[88], rec->trim_epoch_s);

    out128[92] = rec->flags;
    /* +93..123 reserved[31] already zeroed */
    uint32_t crc = t3_fdb_crc32_ieee(out128, T3_NVCAL_PAYLOAD_BYTES);
    put_u32_le(&out128[124], crc);
    return 0;
}

int t3_nvcal_rec_decode(const uint8_t raw128[T3_NVCAL_REC_BYTES], t3_nvcal_rec_t *out)
{
    if (!raw128 || !out) return -1;

    uint32_t stored_crc = get_u32_le(&raw128[124]);
    uint32_t calc_crc   = t3_fdb_crc32_ieee(raw128, T3_NVCAL_PAYLOAD_BYTES);
    if (stored_crc != calc_crc) {
        return -1;
    }

    t3_nvcal_rec_t r;
    memset(&r, 0, sizeof(r));
    r.magic          = get_u32_le(&raw128[0]);
    r.version        = get_u16_le(&raw128[4]);
    r.length         = get_u16_le(&raw128[6]);
    r.seq            = get_u32_le(&raw128[8]);
    r.valid_mask     = get_u32_le(&raw128[12]);

    r.imu_ox_mg      = t3_read_f32_le(&raw128[16]);
    r.imu_oy_mg      = t3_read_f32_le(&raw128[20]);
    r.imu_oz_mg      = t3_read_f32_le(&raw128[24]);
    r.imu_gx         = t3_read_f32_le(&raw128[28]);
    r.imu_gy         = t3_read_f32_le(&raw128[32]);
    r.imu_gz         = t3_read_f32_le(&raw128[36]);
    r.imu_epoch_s    = get_u32_le(&raw128[40]);

    r.ripp_vpp_gain  = t3_read_f32_le(&raw128[44]);
    r.ripp_vpp_off_mv = t3_read_f32_le(&raw128[48]);
    r.ripp_f_hp_hz   = t3_read_f32_le(&raw128[52]);
    r.ripp_f_lp_hz   = t3_read_f32_le(&raw128[56]);
    r.ripp_epoch_s   = get_u32_le(&raw128[60]);

    r.v_gain_mul     = t3_read_f32_le(&raw128[64]);
    r.i_gain_mul     = t3_read_f32_le(&raw128[68]);
    r.v_off_mv       = t3_read_f32_le(&raw128[72]);
    r.i_zero_ma      = t3_read_f32_le(&raw128[76]);
    r.ntc_off_c      = t3_read_f32_le(&raw128[80]);
    r.baro_off_pa    = t3_read_f32_le(&raw128[84]);
    r.trim_epoch_s   = get_u32_le(&raw128[88]);

    r.flags          = raw128[92];
    memcpy(r.reserved, &raw128[93], 31U);
    r.crc32          = stored_crc;

    if (validate_rec_fields(&r) != 0) {
        return -1;
    }
    *out = r;
    return 0;
}

static int buf_is_all_ff(const uint8_t *buf, size_t len)
{
    for (size_t i = 0U; i < len; i++) {
        if (buf[i] != 0xFFU) return 0;
    }
    return 1;
}

static int nv_read(const t3_nvcal_engine_t *eng, uint32_t addr, uint8_t *buf, uint32_t len)
{
    if (!eng || !eng->ops || !eng->ops->read || !t3_nvcal_range_valid(addr, len)) {
        return -1;
    }
    return eng->ops->read(eng->ctx, addr, buf, len);
}

static int nv_write(const t3_nvcal_engine_t *eng, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    if (!eng || !eng->ops || !eng->ops->write || !t3_nvcal_range_valid(addr, len)) {
        return -1;
    }
    return eng->ops->write(eng->ctx, addr, buf, len);
}

static int nv_erase_4k(const t3_nvcal_engine_t *eng, uint32_t addr)
{
    if (!eng || !eng->ops || !eng->ops->erase_4k || !t3_nvcal_erase_addr_valid(addr)) {
        return -1;
    }
    return eng->ops->erase_4k(eng->ctx, addr);
}

typedef struct {
    uint32_t       best_seq;
    t3_nvcal_rec_t best_rec;
    uint8_t        has_valid;
    uint8_t        next_clean_slot; /* 0..31 if clean 0xFF tail exists, else 32 */
} sector_scan_t;

/* Scan all 32 x 128 B slots in one 4 KiB sector using only a 128 B stack buffer. */
static int scan_sector(const t3_nvcal_engine_t *eng, uint32_t base_addr, sector_scan_t *out)
{
    uint8_t raw[T3_NVCAL_REC_BYTES];
    int last_dirty = -1;
    memset(out, 0, sizeof(*out));

    for (uint32_t s = 0U; s < T3_NVCAL_SLOTS_PER_SEC; s++) {
        uint32_t addr = base_addr + s * T3_NVCAL_REC_BYTES;
        if (nv_read(eng, addr, raw, T3_NVCAL_REC_BYTES) != 0) {
            return -1;
        }
        if (buf_is_all_ff(raw, T3_NVCAL_REC_BYTES)) {
            continue;
        }
        last_dirty = (int)s;
        t3_nvcal_rec_t rec;
        if (t3_nvcal_rec_decode(raw, &rec) == 0) {
            if (!out->has_valid || rec.seq > out->best_seq) {
                out->has_valid = 1U;
                out->best_seq  = rec.seq;
                out->best_rec  = rec;
            }
        }
    }
    out->next_clean_slot = (uint8_t)(last_dirty + 1);
    return 0;
}

/* Two-phase power-fail-safe write: payload 0..123 first, CRC-32 124..127 last, then 128 B readback. */
static int write_and_verify_slot(const t3_nvcal_engine_t *eng, uint32_t slot_addr,
                                 const uint8_t raw128[T3_NVCAL_REC_BYTES])
{
    uint8_t rb[T3_NVCAL_REC_BYTES];
    if (nv_read(eng, slot_addr, rb, T3_NVCAL_REC_BYTES) != 0) {
        return -1;
    }
    if (!buf_is_all_ff(rb, T3_NVCAL_REC_BYTES)) {
        return -1;
    }
    if (nv_write(eng, slot_addr, raw128, T3_NVCAL_PAYLOAD_BYTES) != 0) {
        return -1;
    }
    if (nv_write(eng, slot_addr + T3_NVCAL_PAYLOAD_BYTES, &raw128[T3_NVCAL_PAYLOAD_BYTES], 4U) != 0) {
        return -1;
    }
    if (nv_read(eng, slot_addr, rb, T3_NVCAL_REC_BYTES) != 0) {
        return -1;
    }
    return (memcmp(rb, raw128, T3_NVCAL_REC_BYTES) == 0) ? 0 : -1;
}

void t3_nvcal_init(t3_nvcal_engine_t *eng, const t3_nvcal_ops_t *ops, void *ctx)
{
    if (!eng) return;
    memset(eng, 0, sizeof(*eng));
    eng->ops = ops;
    eng->ctx = ctx;
}

int t3_nvcal_load(t3_nvcal_engine_t *eng,
                  t3_att_cal_t *out_imu,
                  t3_ripple_cal_t *out_ripp,
                  t3_trim_cal_t *out_trim)
{
    if (!eng || !eng->ops) return -1;
    if (out_imu)  t3_att_cal_init(out_imu);
    if (out_ripp) t3_ripple_cal_init(out_ripp);
    if (out_trim) t3_trim_cal_init(out_trim);

    static const uint32_t k_addrs[3] = {
        T3_NVCAL_ADDR_A, T3_NVCAL_ADDR_B, T3_NVCAL_ADDR_VAULT
    };
    static const uint8_t k_srcs[3] = {
        (uint8_t)T3_NVCAL_SRC_A, (uint8_t)T3_NVCAL_SRC_B, (uint8_t)T3_NVCAL_SRC_VAULT
    };

    uint8_t        found     = 0U;
    uint8_t        best_src  = (uint8_t)T3_NVCAL_SRC_NONE;
    uint32_t       best_seq  = 0U;
    t3_nvcal_rec_t best_rec;
    memset(&best_rec, 0, sizeof(best_rec));

    for (int i = 0; i < 3; i++) {
        sector_scan_t sc;
        if (scan_sector(eng, k_addrs[i], &sc) != 0) {
            return -1;
        }
        /* Strict '>' keeps primary A/B as SRC when Vault holds an identical mirrored seq. */
        if (sc.has_valid && (!found || sc.best_seq > best_seq)) {
            found    = 1U;
            best_seq = sc.best_seq;
            best_src = k_srcs[i];
            best_rec = sc.best_rec;
        }
    }

    memset(&eng->persisted, 0, sizeof(eng->persisted));
    if (!found) {
        return 0;
    }

    eng->persisted.valid        = 1U;
    eng->persisted.seq          = best_rec.seq;
    eng->persisted.valid_mask   = (uint8_t)best_rec.valid_mask;
    eng->persisted.src          = best_src;
    eng->persisted.imu_epoch_s  = best_rec.imu_epoch_s;
    eng->persisted.ripp_epoch_s = best_rec.ripp_epoch_s;
    eng->persisted.trim_epoch_s = best_rec.trim_epoch_s;

    if (out_imu && (best_rec.valid_mask & T3_NVCAL_MASK_IMU)) {
        (void)t3_att_cal_set(out_imu,
                             best_rec.imu_ox_mg, best_rec.imu_oy_mg, best_rec.imu_oz_mg,
                             best_rec.imu_gx, best_rec.imu_gy, best_rec.imu_gz);
    }
    if (out_ripp && (best_rec.valid_mask & T3_NVCAL_MASK_RIPPLE)) {
        (void)t3_ripple_cal_set(out_ripp,
                                best_rec.ripp_vpp_gain, best_rec.ripp_vpp_off_mv,
                                best_rec.ripp_f_hp_hz, best_rec.ripp_f_lp_hz);
    }
    if (out_trim && (best_rec.valid_mask & T3_NVCAL_MASK_TRIM)) {
        (void)t3_trim_cal_set(out_trim,
                              best_rec.v_gain_mul, best_rec.i_gain_mul,
                              best_rec.v_off_mv, best_rec.i_zero_ma,
                              best_rec.ntc_off_c, best_rec.baro_off_pa);
        out_trim->i_rev_mode = (best_rec.flags & T3_NVCAL_FLAG_I_REVERSE) ? T3_I_REV_ON :
                               (best_rec.flags & T3_NVCAL_FLAG_I_NORMAL)  ? T3_I_REV_OFF : T3_I_REV_AUTO;
    }
    return 0;
}

int t3_nvcal_save(t3_nvcal_engine_t *eng,
                  uint8_t valid_mask,
                  const t3_att_cal_t *imu, uint32_t imu_epoch_s,
                  const t3_ripple_cal_t *ripp, uint32_t ripp_epoch_s,
                  const t3_trim_cal_t *trim, uint32_t trim_epoch_s)
{
    if (!eng || !eng->ops) return -1;
    if ((valid_mask & ~T3_NVCAL_MASK_ALL) != 0U) return -1;

    sector_scan_t sc_a, sc_b, sc_v;
    if (scan_sector(eng, T3_NVCAL_ADDR_A, &sc_a) != 0 ||
        scan_sector(eng, T3_NVCAL_ADDR_B, &sc_b) != 0 ||
        scan_sector(eng, T3_NVCAL_ADDR_VAULT, &sc_v) != 0) {
        return -1;
    }

    uint32_t max_seq = 0U;
    if (sc_a.has_valid && sc_a.best_seq > max_seq) max_seq = sc_a.best_seq;
    if (sc_b.has_valid && sc_b.best_seq > max_seq) max_seq = sc_b.best_seq;
    if (sc_v.has_valid && sc_v.best_seq > max_seq) max_seq = sc_v.best_seq;
    if (max_seq >= T3_NVCAL_SEQ_MAX) {
        return -1;
    }
    uint32_t new_seq = max_seq + 1U;

    t3_att_cal_t    id_imu;
    t3_ripple_cal_t id_ripp;
    t3_trim_cal_t   id_trim;
    t3_att_cal_init(&id_imu);
    t3_ripple_cal_init(&id_ripp);
    t3_trim_cal_init(&id_trim);

    const t3_att_cal_t    *use_imu  = ((valid_mask & T3_NVCAL_MASK_IMU)    && imu)  ? imu  : &id_imu;
    const t3_ripple_cal_t *use_ripp = ((valid_mask & T3_NVCAL_MASK_RIPPLE) && ripp) ? ripp : &id_ripp;
    const t3_trim_cal_t   *use_trim = ((valid_mask & T3_NVCAL_MASK_TRIM)   && trim) ? trim : &id_trim;

    t3_nvcal_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic           = T3_NVCAL_MAGIC;
    rec.version         = T3_NVCAL_VERSION;
    rec.length          = T3_NVCAL_REC_BYTES;
    rec.seq             = new_seq;
    rec.valid_mask      = (uint32_t)valid_mask;

    rec.imu_ox_mg       = use_imu->ox;
    rec.imu_oy_mg       = use_imu->oy;
    rec.imu_oz_mg       = use_imu->oz;
    rec.imu_gx          = use_imu->gx;
    rec.imu_gy          = use_imu->gy;
    rec.imu_gz          = use_imu->gz;
    rec.imu_epoch_s     = (valid_mask & T3_NVCAL_MASK_IMU) ? imu_epoch_s : 0U;

    rec.ripp_vpp_gain   = use_ripp->vpp_gain;
    rec.ripp_vpp_off_mv = use_ripp->vpp_off_mv;
    rec.ripp_f_hp_hz    = use_ripp->f_hp_hz;
    rec.ripp_f_lp_hz    = use_ripp->f_lp_hz;
    rec.ripp_epoch_s    = (valid_mask & T3_NVCAL_MASK_RIPPLE) ? ripp_epoch_s : 0U;

    rec.v_gain_mul      = use_trim->v_gain_mul;
    rec.i_gain_mul      = use_trim->i_gain_mul;
    rec.v_off_mv        = use_trim->v_off_mv;
    rec.i_zero_ma       = use_trim->i_zero_ma;
    rec.ntc_off_c       = use_trim->ntc_off_c;
    rec.baro_off_pa     = use_trim->baro_off_pa;
    rec.trim_epoch_s    = (valid_mask & T3_NVCAL_MASK_TRIM) ? trim_epoch_s : 0U;
    rec.flags           = (use_trim->i_rev_mode == T3_I_REV_ON)  ? (uint8_t)T3_NVCAL_FLAG_I_REVERSE :
                          (use_trim->i_rev_mode == T3_I_REV_OFF) ? (uint8_t)T3_NVCAL_FLAG_I_NORMAL : 0U;

    uint8_t raw[T3_NVCAL_REC_BYTES];
    if (t3_nvcal_rec_encode(&rec, raw) != 0) {
        return -1;
    }

    /* Choose active primary sector (B if B has strictly newer seq than A, else A). */
    uint8_t use_b = (sc_b.has_valid && (!sc_a.has_valid || sc_b.best_seq > sc_a.best_seq)) ? 1U : 0U;
    uint32_t       act_base = use_b ? T3_NVCAL_ADDR_B : T3_NVCAL_ADDR_A;
    uint8_t        act_src  = use_b ? (uint8_t)T3_NVCAL_SRC_B : (uint8_t)T3_NVCAL_SRC_A;
    uint8_t        act_slot = use_b ? sc_b.next_clean_slot : sc_a.next_clean_slot;

    uint32_t write_base = act_base;
    uint8_t  write_src  = act_src;
    uint8_t  write_slot = act_slot;

    if (write_slot >= T3_NVCAL_SLOTS_PER_SEC) {
        /* Active primary sector full: ping-pong to alternate sector BEFORE touching active sector! */
        uint8_t alt_is_b = use_b ? 0U : 1U;
        write_base = alt_is_b ? T3_NVCAL_ADDR_B : T3_NVCAL_ADDR_A;
        write_src  = alt_is_b ? (uint8_t)T3_NVCAL_SRC_B : (uint8_t)T3_NVCAL_SRC_A;
        uint8_t alt_next = alt_is_b ? sc_b.next_clean_slot : sc_a.next_clean_slot;
        if (alt_next != 0U) {
            if (nv_erase_4k(eng, write_base) != 0) {
                return -1;
            }
        }
        write_slot = 0U;
    }

    if (write_and_verify_slot(eng, write_base + (uint32_t)write_slot * T3_NVCAL_REC_BYTES, raw) != 0) {
        return -1;
    }

    /* Update survival vault mirror (0x1FE000) after primary record is committed & verified. */
    uint8_t v_slot = sc_v.next_clean_slot;
    if (v_slot >= T3_NVCAL_SLOTS_PER_SEC) {
        if (nv_erase_4k(eng, T3_NVCAL_ADDR_VAULT) != 0) {
            return -1;
        }
        v_slot = 0U;
    }
    if (write_and_verify_slot(eng, T3_NVCAL_ADDR_VAULT + (uint32_t)v_slot * T3_NVCAL_REC_BYTES, raw) != 0) {
        return -1;
    }

    eng->persisted.valid        = 1U;
    eng->persisted.seq          = new_seq;
    eng->persisted.valid_mask   = valid_mask;
    eng->persisted.src          = write_src;
    eng->persisted.imu_epoch_s  = rec.imu_epoch_s;
    eng->persisted.ripp_epoch_s = rec.ripp_epoch_s;
    eng->persisted.trim_epoch_s = rec.trim_epoch_s;
    return 0;
}

int t3_nvcal_save_i_rev_mode(t3_nvcal_engine_t *eng, uint8_t i_rev_mode, uint32_t epoch_s)
{
    if (i_rev_mode > T3_I_REV_OFF) return -1;
    t3_att_cal_t    imu;
    t3_ripple_cal_t ripp;
    t3_trim_cal_t   trim;
    if (t3_nvcal_load(eng, &imu, &ripp, &trim) != 0) {
        return -1;
    }
    trim.i_rev_mode = i_rev_mode;
    const t3_nvcal_status_t st = eng->persisted;
    if (t3_nvcal_save(eng, (uint8_t)(st.valid_mask | T3_NVCAL_MASK_TRIM),
                      &imu, st.imu_epoch_s, &ripp, st.ripp_epoch_s, &trim, epoch_s) == 0) {
        return 0;
    }
    /* The primary record may be committed even if the vault mirror failed: report what a reboot loads. */
    uint8_t want = i_rev_mode;
    uint32_t old_seq = st.valid ? st.seq : 0U;
    if (t3_nvcal_load(eng, &imu, &ripp, &trim) != 0) {
        return -1;
    }
    return (eng->persisted.valid && eng->persisted.seq != old_seq && trim.i_rev_mode == want) ? 0 : -1;
}

int t3_nvcal_format_status(const t3_nvcal_status_t *st, char *buf, size_t cap)
{
    if (!st || !buf || cap == 0U) return -200;
    int w = snprintf(buf, cap,
                     "VALID=%u,SEQ=%u,MASK=0x%02X,SRC=%s,IMU_TS=%u,RIPP_TS=%u,TRIM_TS=%u",
                     (unsigned)(st->valid ? 1U : 0U),
                     (unsigned)(st->valid ? st->seq : 0U),
                     (unsigned)(st->valid ? st->valid_mask : 0U),
                     t3_nvcal_src_name(st->valid ? st->src : (uint8_t)T3_NVCAL_SRC_NONE),
                     (unsigned)(st->valid ? st->imu_epoch_s : 0U),
                     (unsigned)(st->valid ? st->ripp_epoch_s : 0U),
                     (unsigned)(st->valid ? st->trim_epoch_s : 0U));
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}
