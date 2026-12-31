/*
 * ATORCH T3 Open Firmware — Stage-Verify-Then-RAM-Commit SCPI OTA Engine (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_ota.h"
#include "t3_mem_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- Pure-C99 T3_OTA_RAMCODE helpers (ZERO .rodata tables, ZERO switch, ZERO libc) --- */

static uint32_t T3_OTA_RAMCODE ota_crc32_update(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    uint32_t c = crc ^ 0xFFFFFFFFU;
    for (uint32_t i = 0U; i < len; i++) {
        c ^= (uint32_t)buf[i];
        for (uint32_t b = 0U; b < 8U; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(c & 1U));
            c = (c >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return c ^ 0xFFFFFFFFU;
}

static uint16_t T3_OTA_RAMCODE ota_crc16_xmodem_step(uint16_t crc, uint8_t byte)
{
    crc ^= (uint16_t)((uint16_t)byte << 8);
    for (uint32_t b = 0U; b < 8U; b++) {
        if (crc & 0x8000U) {
            crc = (uint16_t)(((crc << 1) ^ 0x1021U) & 0xFFFFU);
        } else {
            crc = (uint16_t)((crc << 1) & 0xFFFFU);
        }
    }
    return crc;
}

static void T3_OTA_RAMCODE ota_lfsr_crypt_32(uint8_t *dst, const uint8_t *src, uint32_t rel_off)
{
    uint16_t s = (uint16_t)((T3_OTA_SCRAMBLE_KEY ^ (rel_off >> 2)) & 0xFFFFU);
    for (uint32_t i = 0U; i < 32U; i++) {
        dst[i] = (uint8_t)(src[i] ^ (uint8_t)(s & 0xFFU));
        if (s & 0x8000U) {
            s = (uint16_t)(((s << 1) ^ 0x1021U) & 0xFFFFU);
        } else {
            s = (uint16_t)((s << 1) & 0xFFFFU);
        }
    }
}

static void T3_OTA_RAMCODE ota_memzero(void *dst, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (uint32_t i = 0U; i < len; i++) {
        p[i] = 0U;
    }
}

/* --- Raw NOR Extent Stream Reader (T3_OTA_RAMCODE) --- */

typedef struct {
    const t3_ota_ram_nor_t *nor;
    void                   *nor_ctx;
    const t3_ota_extent_t  *extents;
    uint32_t                extent_cnt;
    uint32_t                ext_idx;
    uint32_t                ext_off;
    uint8_t                *io_buf;
    uint32_t                buf_pos;
    uint32_t                buf_len;
    uint32_t                total_read;
    uint32_t                comp_len;
    int                     io_err;
} ota_ext_reader_t;

static int T3_OTA_RAMCODE ext_reader_byte(ota_ext_reader_t *r, uint8_t *out)
{
    if (r->io_err) {
        return -1;
    }
    if (r->buf_pos >= r->buf_len) {
        if (r->total_read >= r->comp_len) {
            return -1;
        }
        while (r->ext_idx < r->extent_cnt &&
               r->ext_off >= r->extents[r->ext_idx].byte_len) {
            r->ext_idx++;
            r->ext_off = 0U;
        }
        if (r->ext_idx >= r->extent_cnt) {
            return -1;
        }
        uint32_t avail_ext = r->extents[r->ext_idx].byte_len - r->ext_off;
        uint32_t avail_rem = r->comp_len - r->total_read;
        uint32_t chunk = (avail_ext < avail_rem) ? avail_ext : avail_rem;
        if (chunk > 256U) {
            chunk = 256U;
        }
        if (r->nor->read_raw(r->nor_ctx,
                             r->extents[r->ext_idx].flash_addr + r->ext_off,
                             r->io_buf, chunk) != 0) {
            r->io_err = 1;
            return -1;
        }
        r->ext_off += chunk;
        r->buf_pos = 0U;
        r->buf_len = chunk;
    }
    *out = r->io_buf[r->buf_pos++];
    r->total_read++;
    return 0;
}

/* --- Pure-C99 Streaming LZMA1 (FORMAT_ALONE) Decompressor (T3_OTA_RAMCODE) --- */

#define LZMA_NUM_TOP_BITS   24U
#define LZMA_TOP_VALUE      (1U << LZMA_NUM_TOP_BITS)
#define LZMA_NUM_BIT_BITS   11U
#define LZMA_BIT_TOTAL      (1U << LZMA_NUM_BIT_BITS)
#define LZMA_NUM_MOVE_BITS  5U

#define LZMA_NUM_STATES     12U
#define LZMA_NUM_POS_BITS   4U
#define LZMA_NUM_POS_STATES (1U << LZMA_NUM_POS_BITS)
#define LZMA_NUM_LEN_LOW    8U
#define LZMA_NUM_LEN_MID    8U
#define LZMA_NUM_LEN_HIGH   256U
#define LZMA_LEN_CHOICE     0U
#define LZMA_LEN_CHOICE2    1U
#define LZMA_LEN_LOW        2U
#define LZMA_LEN_MID        (LZMA_LEN_LOW + (LZMA_NUM_POS_STATES << 3))
#define LZMA_LEN_HIGH       (LZMA_LEN_MID + (LZMA_NUM_POS_STATES << 3))
#define LZMA_NUM_LEN_PROBS  (LZMA_LEN_HIGH + LZMA_NUM_LEN_HIGH)

#define LZMA_IS_MATCH       0U
#define LZMA_IS_REP         (LZMA_IS_MATCH + (LZMA_NUM_STATES << LZMA_NUM_POS_BITS))
#define LZMA_IS_REP_G0      (LZMA_IS_REP + LZMA_NUM_STATES)
#define LZMA_IS_REP_G1      (LZMA_IS_REP_G0 + LZMA_NUM_STATES)
#define LZMA_IS_REP_G2      (LZMA_IS_REP_G1 + LZMA_NUM_STATES)
#define LZMA_IS_REP0_LONG   (LZMA_IS_REP_G2 + LZMA_NUM_STATES)
#define LZMA_POS_SLOT       (LZMA_IS_REP0_LONG + (LZMA_NUM_STATES << LZMA_NUM_POS_BITS))
#define LZMA_SPEC_POS       (LZMA_POS_SLOT + (4U << 6))
#define LZMA_ALIGN          (LZMA_SPEC_POS + 114U)
#define LZMA_LEN_CODER      (LZMA_ALIGN + 16U)
#define LZMA_REP_LEN_CODER  (LZMA_LEN_CODER + LZMA_NUM_LEN_PROBS)
#define LZMA_LITERAL        (LZMA_REP_LEN_CODER + LZMA_NUM_LEN_PROBS)

typedef struct {
    ota_ext_reader_t *rd;
    uint32_t          range;
    uint32_t          code;
    uint16_t         *probs;
} lzma_rc_t;

static int T3_OTA_RAMCODE rc_norm(lzma_rc_t *rc)
{
    if (rc->range < LZMA_TOP_VALUE) {
        uint8_t b = 0U;
        if (ext_reader_byte(rc->rd, &b) != 0) {
            return -1;
        }
        rc->range <<= 8;
        rc->code = (rc->code << 8) | (uint32_t)b;
    }
    return 0;
}

static int T3_OTA_RAMCODE rc_bit(lzma_rc_t *rc, uint32_t prob_idx, uint32_t *out_bit)
{
    if (rc_norm(rc) != 0) {
        return -1;
    }
    uint32_t prob = (uint32_t)rc->probs[prob_idx];
    uint32_t bound = (rc->range >> LZMA_NUM_BIT_BITS) * prob;
    if (rc->code < bound) {
        rc->range = bound;
        rc->probs[prob_idx] = (uint16_t)(prob + ((LZMA_BIT_TOTAL - prob) >> LZMA_NUM_MOVE_BITS));
        *out_bit = 0U;
    } else {
        rc->range -= bound;
        rc->code -= bound;
        rc->probs[prob_idx] = (uint16_t)(prob - (prob >> LZMA_NUM_MOVE_BITS));
        *out_bit = 1U;
    }
    return 0;
}

static int T3_OTA_RAMCODE rc_direct(lzma_rc_t *rc, uint32_t num_bits, uint32_t *out_val)
{
    uint32_t res = 0U;
    for (uint32_t i = 0U; i < num_bits; i++) {
        if (rc_norm(rc) != 0) {
            return -1;
        }
        rc->range >>= 1;
        uint32_t t = (rc->code - rc->range) >> 31;
        rc->code -= rc->range & (t - 1U);
        res = (res << 1) | (1U - t);
    }
    *out_val = res;
    return 0;
}

static int T3_OTA_RAMCODE rc_bittree(lzma_rc_t *rc, uint32_t base_idx, uint32_t num_bits, uint32_t *out_sym)
{
    uint32_t m = 1U;
    for (uint32_t i = 0U; i < num_bits; i++) {
        uint32_t bit = 0U;
        if (rc_bit(rc, base_idx + m, &bit) != 0) {
            return -1;
        }
        m = (m << 1) | bit;
    }
    *out_sym = m - (1U << num_bits);
    return 0;
}

static int T3_OTA_RAMCODE rc_bittree_rev(lzma_rc_t *rc, uint32_t base_idx, uint32_t num_bits, uint32_t *out_sym)
{
    uint32_t m = 1U;
    uint32_t sym = 0U;
    for (uint32_t i = 0U; i < num_bits; i++) {
        uint32_t bit = 0U;
        if (rc_bit(rc, base_idx + m, &bit) != 0) {
            return -1;
        }
        m = (m << 1) | bit;
        sym |= (bit << i);
    }
    *out_sym = sym;
    return 0;
}

static int T3_OTA_RAMCODE rc_len(lzma_rc_t *rc, uint32_t base_idx, uint32_t pos_state, uint32_t *out_len)
{
    uint32_t bit = 0U;
    if (rc_bit(rc, base_idx + LZMA_LEN_CHOICE, &bit) != 0) {
        return -1;
    }
    if (bit == 0U) {
        uint32_t sym = 0U;
        if (rc_bittree(rc, base_idx + LZMA_LEN_LOW + (pos_state << 3), 3U, &sym) != 0) {
            return -1;
        }
        *out_len = sym;
        return 0;
    }
    if (rc_bit(rc, base_idx + LZMA_LEN_CHOICE2, &bit) != 0) {
        return -1;
    }
    if (bit == 0U) {
        uint32_t sym = 0U;
        if (rc_bittree(rc, base_idx + LZMA_LEN_MID + (pos_state << 3), 3U, &sym) != 0) {
            return -1;
        }
        *out_len = 8U + sym;
        return 0;
    }
    uint32_t sym = 0U;
    if (rc_bittree(rc, base_idx + LZMA_LEN_HIGH, 8U, &sym) != 0) {
        return -1;
    }
    *out_len = 16U + sym;
    return 0;
}

typedef int (*ota_emit_fn)(void *ctx, uint8_t byte);

static int T3_OTA_RAMCODE ota_lzma1_decompress(ota_ext_reader_t *rd,
                                               uint8_t *dict, uint32_t dict_cap,
                                               uint16_t *probs,
                                               uint32_t expected_out_len,
                                               ota_emit_fn emit, void *emit_ctx)
{
    uint8_t hdr[13];
    for (uint32_t i = 0U; i < 13U; i++) {
        if (ext_reader_byte(rd, &hdr[i]) != 0) {
            return -1;
        }
    }
    uint32_t d = (uint32_t)hdr[0];
    if (d >= 9U * 5U * 5U) {
        return -2;
    }
    uint32_t lc = d % 9U;
    d /= 9U;
    uint32_t lp = d % 5U;
    uint32_t pb = d / 5U;
    if (lc + lp > 3U || pb > 4U) {
        return -2;
    }

    uint32_t dict_size = (uint32_t)hdr[1] | ((uint32_t)hdr[2] << 8) |
                         ((uint32_t)hdr[3] << 16) | ((uint32_t)hdr[4] << 24);
    if (dict_size == 0U) {
        dict_size = 1U;
    }
    if (dict_size > dict_cap) {
        return -3;
    }

    uint64_t uncomp_size = 0ULL;
    for (uint32_t i = 0U; i < 8U; i++) {
        uncomp_size |= ((uint64_t)hdr[5U + i]) << (i * 8U);
    }
    if (uncomp_size != 0xFFFFFFFFFFFFFFFFULL && uncomp_size != (uint64_t)expected_out_len) {
        return -4;
    }

    uint32_t num_probs = LZMA_LITERAL + (768U << (lc + lp));
    for (uint32_t i = 0U; i < num_probs; i++) {
        probs[i] = (uint16_t)(LZMA_BIT_TOTAL >> 1);
    }

    lzma_rc_t rc;
    rc.rd = rd;
    rc.range = 0xFFFFFFFFU;
    rc.code = 0U;
    rc.probs = probs;
    uint8_t first_b = 0U;
    if (ext_reader_byte(rd, &first_b) != 0 || first_b != 0U) {
        return -5;
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        uint8_t cb = 0U;
        if (ext_reader_byte(rd, &cb) != 0) {
            return -5;
        }
        rc.code = (rc.code << 8) | (uint32_t)cb;
    }

    uint32_t state = 0U;
    uint32_t rep0 = 1U, rep1 = 1U, rep2 = 1U, rep3 = 1U;
    uint32_t dict_pos = 0U;
    uint32_t out_pos = 0U;
    uint32_t pos_mask = (1U << pb) - 1U;
    uint32_t lp_mask = (1U << lp) - 1U;
    uint8_t  prev_byte = 0U;

    while (out_pos < expected_out_len) {
        uint32_t pos_state = out_pos & pos_mask;
        uint32_t is_match = 0U;
        if (rc_bit(&rc, LZMA_IS_MATCH + (state << LZMA_NUM_POS_BITS) + pos_state, &is_match) != 0) {
            return -6;
        }
        if (is_match == 0U) {
            uint32_t lit_idx = ((out_pos & lp_mask) << lc) + ((uint32_t)prev_byte >> (8U - lc));
            uint32_t base = LZMA_LITERAL + 768U * lit_idx;
            uint32_t sym = 1U;
            if (state < 7U) {
                if (rc_bittree(&rc, base, 8U, &sym) != 0) {
                    return -6;
                }
            } else {
                uint32_t m_pos = (dict_pos >= rep0) ? (dict_pos - rep0) : (dict_size - (rep0 - dict_pos));
                uint32_t match_byte = (uint32_t)dict[m_pos];
                uint32_t offset = 0x100U;
                while (sym < 0x100U) {
                    uint32_t match_bit = (match_byte >> 7) & 1U;
                    match_byte <<= 1;
                    uint32_t bit = 0U;
                    if (rc_bit(&rc, base + offset + (match_bit << 8) + sym, &bit) != 0) {
                        return -6;
                    }
                    sym = (sym << 1) | bit;
                    offset &= ~(bit ^ match_bit) << 8;
                    if ((offset == 0U) && (bit != match_bit)) {
                        while (sym < 0x100U) {
                            uint32_t b2 = 0U;
                            if (rc_bit(&rc, base + sym, &b2) != 0) {
                                return -6;
                            }
                            sym = (sym << 1) | b2;
                        }
                        break;
                    }
                }
                sym -= 0x100U;
            }
            uint8_t ob = (uint8_t)sym;
            dict[dict_pos] = ob;
            dict_pos++;
            if (dict_pos >= dict_size) {
                dict_pos = 0U;
            }
            prev_byte = ob;
            out_pos++;
            if (emit(emit_ctx, ob) != 0) {
                return -7;
            }
            if (state < 4U) state = 0U;
            else if (state < 10U) state -= 3U;
            else state -= 6U;
        } else {
            uint32_t len = 0U;
            uint32_t is_rep = 0U;
            if (rc_bit(&rc, LZMA_IS_REP + state, &is_rep) != 0) {
                return -6;
            }
            if (is_rep != 0U) {
                uint32_t is_rep_g0 = 0U;
                if (rc_bit(&rc, LZMA_IS_REP_G0 + state, &is_rep_g0) != 0) {
                    return -6;
                }
                if (is_rep_g0 == 0U) {
                    uint32_t is_long = 0U;
                    if (rc_bit(&rc, LZMA_IS_REP0_LONG + (state << LZMA_NUM_POS_BITS) + pos_state, &is_long) != 0) {
                        return -6;
                    }
                    if (is_long == 0U) {
                        state = (state < 7U) ? 9U : 11U;
                        uint32_t m_pos = (dict_pos >= rep0) ? (dict_pos - rep0) : (dict_size - (rep0 - dict_pos));
                        uint8_t ob = dict[m_pos];
                        dict[dict_pos] = ob;
                        dict_pos++;
                        if (dict_pos >= dict_size) {
                            dict_pos = 0U;
                        }
                        prev_byte = ob;
                        out_pos++;
                        if (emit(emit_ctx, ob) != 0) {
                            return -7;
                        }
                        continue;
                    }
                } else {
                    uint32_t is_rep_g1 = 0U;
                    uint32_t dist = 0U;
                    if (rc_bit(&rc, LZMA_IS_REP_G1 + state, &is_rep_g1) != 0) {
                        return -6;
                    }
                    if (is_rep_g1 == 0U) {
                        dist = rep1;
                    } else {
                        uint32_t is_rep_g2 = 0U;
                        if (rc_bit(&rc, LZMA_IS_REP_G2 + state, &is_rep_g2) != 0) {
                            return -6;
                        }
                        if (is_rep_g2 == 0U) {
                            dist = rep2;
                        } else {
                            dist = rep3;
                            rep3 = rep2;
                        }
                        rep2 = rep1;
                    }
                    rep1 = rep0;
                    rep0 = dist;
                }
                if (rc_len(&rc, LZMA_REP_LEN_CODER, pos_state, &len) != 0) {
                    return -6;
                }
                state = (state < 7U) ? 8U : 11U;
            } else {
                rep3 = rep2;
                rep2 = rep1;
                rep1 = rep0;
                if (rc_len(&rc, LZMA_LEN_CODER, pos_state, &len) != 0) {
                    return -6;
                }
                state = (state < 7U) ? 7U : 10U;
                uint32_t len_state = (len < 4U) ? len : 3U;
                uint32_t pos_slot = 0U;
                if (rc_bittree(&rc, LZMA_POS_SLOT + (len_state << 6), 6U, &pos_slot) != 0) {
                    return -6;
                }
                if (pos_slot >= 4U) {
                    uint32_t num_direct = (pos_slot >> 1) - 1U;
                    uint32_t dist = (2U | (pos_slot & 1U)) << num_direct;
                    if (pos_slot < 14U) {
                        uint32_t rev_sym = 0U;
                        if (rc_bittree_rev(&rc, LZMA_SPEC_POS + dist - pos_slot - 1U, num_direct, &rev_sym) != 0) {
                            return -6;
                        }
                        dist += rev_sym;
                    } else {
                        uint32_t dir_bits = 0U;
                        uint32_t align_bits = 0U;
                        if (rc_direct(&rc, num_direct - 4U, &dir_bits) != 0) {
                            return -6;
                        }
                        dist += dir_bits << 4;
                        if (rc_bittree_rev(&rc, LZMA_ALIGN, 4U, &align_bits) != 0) {
                            return -6;
                        }
                        dist += align_bits;
                    }
                    rep0 = dist + 1U;
                } else {
                    rep0 = pos_slot + 1U;
                }
            }
            len += 2U;
            if (rep0 == 0U || rep0 > dict_size || rep0 > out_pos) {
                return -8;
            }
            if (out_pos + len > expected_out_len) {
                return -9;
            }
            for (uint32_t i = 0U; i < len; i++) {
                uint32_t m_pos = (dict_pos >= rep0) ? (dict_pos - rep0) : (dict_size - (rep0 - dict_pos));
                uint8_t ob = dict[m_pos];
                dict[dict_pos] = ob;
                dict_pos++;
                if (dict_pos >= dict_size) {
                    dict_pos = 0U;
                }
                prev_byte = ob;
                out_pos++;
                if (emit(emit_ctx, ob) != 0) {
                    return -7;
                }
            }
        }
    }
    return 0;
}

/* --- RAM Commit Pipeline (T3_OTA_RAMCODE) --- */

typedef struct {
    t3_ota_commit_plan_t   *plan;
    const t3_ota_ram_nor_t *nor;
    void                   *nor_ctx;
    uint8_t                 blk32[32];
    uint32_t                blk_fill;
    uint32_t                rel_off;
    uint32_t                page_fill;
    uint32_t                prog_addr;
    uint32_t                body_crc32;
} ota_prog_pipe_t;

static int T3_OTA_RAMCODE pipe_flush_page(ota_prog_pipe_t *p)
{
    if (p->page_fill == 0U) {
        return 0;
    }
    if (p->nor->prog_page(p->nor_ctx, p->prog_addr, p->plan->page_buf, p->page_fill) != 0) {
        return -1;
    }
    p->body_crc32 = ota_crc32_update(p->body_crc32, p->plan->page_buf, p->page_fill);
    p->prog_addr += p->page_fill;
    p->page_fill = 0U;
    return 0;
}

static int T3_OTA_RAMCODE pipe_push_plain_byte(void *ctx, uint8_t b)
{
    ota_prog_pipe_t *p = (ota_prog_pipe_t *)ctx;
    p->blk32[p->blk_fill++] = b;
    if (p->blk_fill == 32U) {
        uint8_t enc[32];
        ota_lfsr_crypt_32(enc, p->blk32, p->rel_off);
        p->rel_off += 32U;
        p->blk_fill = 0U;
        for (uint32_t i = 0U; i < 32U; i++) {
            p->plan->page_buf[p->page_fill++] = enc[i];
            if (p->page_fill == 256U) {
                if (pipe_flush_page(p) != 0) {
                    return -1;
                }
            }
        }
    }
    return 0;
}

int T3_OTA_RAMCODE t3_ota_commit_core(t3_ota_commit_plan_t *plan, const t3_ota_ram_nor_t *nor)
{
    if (!plan || !nor || !nor->read_raw || !nor->erase_4k || !nor->prog_page ||
        !nor->wdt_pet || !nor->reboot) {
        return -1;
    }
    void *nor_ctx = NULL;

    /* 1. Erase old/new slot sectors (0x005000 .. max(old_end, new_end)), leaving 0x005000..FF as 0xFF */
    uint32_t erase_end = (plan->old_slot_end_4k > plan->new_slot_end_4k)
                             ? plan->old_slot_end_4k
                             : plan->new_slot_end_4k;
    for (uint32_t addr = T3_OTA_SLOT_BASE; addr < erase_end; addr += 4096U) {
        nor->wdt_pet(nor_ctx);
        if (nor->erase_4k(nor_ctx, addr) != 0) {
            return -2;
        }
    }

    /* 2. Stream-decompress app.bin + preserved res + 0xFF padding -> scramble -> program 0x005100.. */
    ota_prog_pipe_t pipe;
    ota_memzero(&pipe, (uint32_t)sizeof(pipe));
    pipe.plan = plan;
    pipe.nor = nor;
    pipe.nor_ctx = nor_ctx;
    pipe.rel_off = T3_OTA_APP_HEAD_SIZE;
    pipe.prog_addr = T3_OTA_SLOT_BASE + T3_OTA_APP_HEAD_SIZE;

    ota_ext_reader_t rd;
    ota_memzero(&rd, (uint32_t)sizeof(rd));
    rd.nor = nor;
    rd.nor_ctx = nor_ctx;
    rd.extents = plan->extents;
    rd.extent_cnt = plan->extent_cnt;
    rd.io_buf = plan->io_buf;
    rd.comp_len = plan->comp_len;

    if (ota_lzma1_decompress(&rd, plan->dict_buf, T3_OTA_LZMA_DICT_MAX,
                             plan->probs_buf, plan->app_len,
                             pipe_push_plain_byte, &pipe) != 0) {
        return -3;
    }

    /* 3. Stream preserved OEM res from 0x12A000.. */
    for (uint32_t off = 0U; off < plan->res_len; ) {
        uint32_t chunk = plan->res_len - off;
        if (chunk > 256U) {
            chunk = 256U;
        }
        if (nor->read_raw(nor_ctx, T3_OTA_RES_BACKUP_BASE + off, plan->io_buf, chunk) != 0) {
            return -4;
        }
        for (uint32_t i = 0U; i < chunk; i++) {
            if (pipe_push_plain_byte(&pipe, plan->io_buf[i]) != 0) {
                return -4;
            }
        }
        off += chunk;
    }

    /* Pad tail to new_slot_end_4k with plain 0xFF (scrambled) */
    uint32_t new_slot_bytes = plan->new_slot_end_4k - T3_OTA_SLOT_BASE;
    while (pipe.rel_off < new_slot_bytes) {
        if (pipe_push_plain_byte(&pipe, 0xFFU) != 0) {
            return -5;
        }
    }
    if (pipe_flush_page(&pipe) != 0) {
        return -5;
    }

    /* 4. Full readback CRC-32 verification of 0x005100..new_slot_end_4k */
    uint32_t rb_crc = 0U;
    for (uint32_t addr = T3_OTA_SLOT_BASE + T3_OTA_APP_HEAD_SIZE;
         addr < plan->new_slot_end_4k; addr += 256U) {
        if ((addr & 0xFFFU) == 0U) {
            nor->wdt_pet(nor_ctx);
        }
        if (nor->read_raw(nor_ctx, addr, plan->io_buf, 256U) != 0) {
            return -6;
        }
        rb_crc = ota_crc32_update(rb_crc, plan->io_buf, 256U);
    }
    if (rb_crc != pipe.body_crc32) {
        return -7;
    }

    /* 5. Program 0x005000..0x0050FF (app_area_head) LAST and verify readback */
    if (nor->prog_page(nor_ctx, T3_OTA_SLOT_BASE, plan->head_scrambled, T3_OTA_APP_HEAD_SIZE) != 0) {
        return -8;
    }
    if (nor->read_raw(nor_ctx, T3_OTA_SLOT_BASE, plan->io_buf, T3_OTA_APP_HEAD_SIZE) != 0) {
        return -9;
    }
    for (uint32_t i = 0U; i < T3_OTA_APP_HEAD_SIZE; i++) {
        if (plan->io_buf[i] != plan->head_scrambled[i]) {
            return -10;
        }
    }

    /* 6. Erase temporary OEM res backup 0x12A000..0x137FFF back to 0xFF */
    for (uint32_t addr = T3_OTA_RES_BACKUP_BASE; addr < T3_OTA_RES_BACKUP_END; addr += 4096U) {
        nor->wdt_pet(nor_ctx);
        if (nor->erase_4k(nor_ctx, addr) != 0) {
            return -11;
        }
    }

    /* 7. Trigger chip reset */
    nor->reboot(nor_ctx);
    return 0;
}

/* --- Pre-Flight & Staging API (XIP + LittleFS alive) --- */

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return 26 + (int)(c - 'a');
    if (c >= '0' && c <= '9') return 52 + (int)(c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64_decode(const char *src, size_t len, uint8_t *dst, size_t cap, size_t *out_len)
{
    if (!src || !dst || !out_len || len == 0U || (len % 4U) != 0U) {
        return -1;
    }
    size_t out = 0U;
    for (size_t i = 0U; i < len; i += 4U) {
        int v0 = b64_val(src[i]);
        int v1 = b64_val(src[i + 1U]);
        int pad2 = (src[i + 2U] == '=');
        int pad3 = (src[i + 3U] == '=');
        if (v0 < 0 || v1 < 0) return -1;
        if (pad2 && !pad3) return -1;
        if ((pad2 || pad3) && (i + 4U != len)) return -1;
        int v2 = pad2 ? 0 : b64_val(src[i + 2U]);
        int v3 = pad3 ? 0 : b64_val(src[i + 3U]);
        if (v2 < 0 || v3 < 0) return -1;
        uint32_t tri = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
        if (out >= cap) return -1;
        dst[out++] = (uint8_t)((tri >> 16) & 0xFFU);
        if (!pad2) {
            if (out >= cap) return -1;
            dst[out++] = (uint8_t)((tri >> 8) & 0xFFU);
        }
        if (!pad3) {
            if (out >= cap) return -1;
            dst[out++] = (uint8_t)(tri & 0xFFU);
        }
    }
    *out_len = out;
    return 0;
}

static void ota_fs_lock(const t3_ota_t *ota)
{
    if (ota && ota->ops && ota->ops->fs_lock) ota->ops->fs_lock(ota->ops_ctx);
}

static void ota_fs_unlock(const t3_ota_t *ota)
{
    if (ota && ota->ops && ota->ops->fs_unlock) ota->ops->fs_unlock(ota->ops_ctx);
}

static void ota_close_file(t3_ota_t *ota)
{
    if (ota->file_open && ota->fs && ota->fs->mounted) {
        ota_fs_lock(ota);
        (void)lfs_file_close(&ota->fs->lfs, &ota->file);
        ota_fs_unlock(ota);
        ota->file_open = 0U;
    }
}

void t3_ota_init(t3_ota_t *ota, t3_fs_engine_t *fs, const t3_ota_ops_t *ops, void *ops_ctx)
{
    if (!ota) return;
    memset(ota, 0, sizeof(*ota));
    ota->fs = fs;
    ota->ops = ops;
    ota->ops_ctx = ops_ctx;
    ota->state = T3_OTA_IDLE;
    snprintf(ota->last_detail, sizeof(ota->last_detail), "idle");
}

int t3_ota_begin(t3_ota_t *ota, uint32_t total_len, uint32_t file_crc32, uint8_t clear_logs)
{
    if (!ota || !ota->fs || !ota->fs->mounted) {
        return -200;
    }
    if (total_len <= T3_OTA_HDR_SIZE + 13U || total_len > (T3_FS_SIZE_BYTES - 16384U)) {
        return -222;
    }
    if (ota->ops && ota->ops->stop_peripherals) {
        ota->ops->stop_peripherals(ota->ops_ctx);
    }
    ota_close_file(ota);

    /* A package verified earlier is gone from here on, also when this upload cannot start */
    ota->state = T3_OTA_IDLE;
    ota->fail = T3_OTA_REQ_NONE;
    ota->total_len = 0U;
    ota->written_bytes = 0U;
    ota->dcrc0_valid = 0U;
    ota->extent_cnt = 0U;

    ota_fs_lock(ota);
    ota->fs->ota_staged = 0U;
    (void)t3_fs_delete(ota->fs, T3_OTA_STAGE_PATH);
    if (clear_logs) {
        (void)t3_fs_delete(ota->fs, "/log/meas.bin");
        (void)t3_fs_delete(ota->fs, "/log/meas.old");
        (void)t3_fs_delete(ota->fs, "/log/events.csv");
    }

    lfs_ssize_t used = lfs_fs_size(&ota->fs->lfs);
    if (used < 0) {
        ota_fs_unlock(ota);
        return -200;
    }
    uint32_t free_blocks = (used < (lfs_ssize_t)T3_FS_BLOCK_COUNT)
                               ? (T3_FS_BLOCK_COUNT - (uint32_t)used)
                               : 0U;
    /* Reserve 4 blocks for metadata/CTZ skip lists */
    if (free_blocks * 4000U < total_len + 16384U) {
        ota_fs_unlock(ota);
        snprintf(ota->last_detail, sizeof(ota->last_detail), "media_full");
        return -257;
    }

    int err = lfs_mkdir(&ota->fs->lfs, T3_OTA_STAGE_DIR);
    if (err != 0 && err != LFS_ERR_EXIST) {
        ota_fs_unlock(ota);
        return -200;
    }
    err = lfs_file_opencfg(&ota->fs->lfs, &ota->file, T3_OTA_STAGE_PATH,
                           LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &ota->fs->fcfg);
    if (err == 0) ota->fs->ota_staged = 1U; /* until ABORt, the next BEGin or the restart */
    ota_fs_unlock(ota);
    if (err != 0) {
        return -200;
    }

    ota->file_open = 1U;
    ota->fail = T3_OTA_REQ_NONE;
    ota->state = T3_OTA_STAGING;
    ota->total_len = total_len;
    ota->expected_file_crc32 = file_crc32;
    ota->written_bytes = 0U;
    ota->running_crc32 = 0U;
    ota->seq_mismatches = 0U;
    ota->dcrc0_valid = 0U;
    ota->extent_cnt = 0U;
    snprintf(ota->last_detail, sizeof(ota->last_detail), "staging");
    return 0;
}

int t3_ota_data(t3_ota_t *ota, uint32_t offset, const char *b64_str, size_t b64_len,
                int *out_seq_mismatch)
{
    if (out_seq_mismatch) *out_seq_mismatch = 0;
    if (!ota || !ota->fs || !ota->fs->mounted || ota->state != T3_OTA_STAGING || !ota->file_open) {
        return -200;
    }
    if (offset != ota->written_bytes) {
        ota->seq_mismatches++;
        if (out_seq_mismatch) *out_seq_mismatch = 1;
        return 0; /* Recoverable via SYST:OTA:POS? */
    }
    uint8_t bin[T3_OTA_MAX_CHUNK_B];
    size_t bin_len = 0U;
    if (b64_decode(b64_str, b64_len, bin, sizeof(bin), &bin_len) != 0 || bin_len == 0U) {
        return -222;
    }
    if (ota->written_bytes + (uint32_t)bin_len > ota->total_len) {
        return -222;
    }

    ota_fs_lock(ota);
    lfs_ssize_t wr = lfs_file_write(&ota->fs->lfs, &ota->file, bin, (lfs_size_t)bin_len);
    int sync_err = 0;
    if (wr == (lfs_ssize_t)bin_len && (ota->written_bytes + (uint32_t)bin_len == ota->total_len)) {
        sync_err = lfs_file_close(&ota->fs->lfs, &ota->file);
        ota->file_open = 0U;
    }
    ota_fs_unlock(ota);

    if (wr != (lfs_ssize_t)bin_len || sync_err != 0) {
        ota->state = T3_OTA_ERROR;
        snprintf(ota->last_detail, sizeof(ota->last_detail), "lfs_write_err");
        return -200;
    }

    ota->running_crc32 = ota_crc32_update(ota->running_crc32, bin, (uint32_t)bin_len);
    ota->written_bytes += (uint32_t)bin_len;
    return 0;
}

int t3_ota_pos(const t3_ota_t *ota, char *buf, size_t cap)
{
    if (!ota || !buf || cap == 0U) return -1;
    snprintf(buf, cap, "%u,%lu,%lu,0x%08X,%lu",
             (unsigned)ota->state,
             (unsigned long)ota->written_bytes,
             (unsigned long)ota->total_len,
             (unsigned)ota->running_crc32,
             (unsigned long)ota->seq_mismatches);
    return 0;
}

/* The same CRCs with small tables, 4 bits at a time. Not for the RAM commit code, which must not read
 * tables from flash. */
static uint32_t fast_crc32(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    static const uint32_t t[16] = {
        0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU, 0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU, 0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU
    };
    uint32_t c = ~crc;
    while (len--) {
        c ^= *buf++;
        c = (c >> 4) ^ t[c & 15U];
        c = (c >> 4) ^ t[c & 15U];
    }
    return ~c;
}

static uint16_t fast_crc16(uint16_t crc, uint8_t b)
{
    static const uint16_t t[16] = {
        0x0000U, 0x1021U, 0x2042U, 0x3063U, 0x4084U, 0x50A5U, 0x60C6U, 0x70E7U,
        0x8108U, 0x9129U, 0xA14AU, 0xB16BU, 0xC18CU, 0xD1ADU, 0xE1CEU, 0xF1EFU
    };
    crc = (uint16_t)((crc << 4) ^ t[(crc >> 12) ^ (b >> 4)]);
    return (uint16_t)((crc << 4) ^ t[(crc >> 12) ^ (b & 15U)]);
}

typedef struct {
    uint32_t out_len;
    uint32_t app_len;   /* expected, for the progress; 0 = do not report */
    uint32_t app_crc32;
    uint16_t dcrc1;
    uint16_t dcrc0;
    t3_ota_t *ota;
} ota_dryrun_ctx_t;

static int dryrun_emit_byte(void *ctx, uint8_t b)
{
    ota_dryrun_ctx_t *d = (ota_dryrun_ctx_t *)ctx;
    d->app_crc32 = fast_crc32(d->app_crc32, &b, 1U);
    d->dcrc1 = fast_crc16(d->dcrc1, b);
    d->dcrc0 = fast_crc16(d->dcrc0, b);
    d->out_len++;
    if ((d->out_len & 0x3FFFU) == 0U && d->ota && d->ota->ops && d->ota->ops->delay_ms) {
        if (d->app_len) d->ota->pct = (uint8_t)(10U + (d->out_len / 1024U) * 90U / (d->app_len / 1024U + 1U));
        d->ota->ops->delay_ms(d->ota->ops_ctx, 10U);
        if (d->ota->cancel) return -1;
    }
    return 0;
}

static int verify_raw_nor_read(void *ctx, uint32_t abs_addr, uint8_t *buf, uint32_t len)
{
    t3_ota_t *ota = (t3_ota_t *)ctx;
    if (!ota->ops || !ota->ops->raw_read) return -1;
    return ota->ops->raw_read(ota->ops_ctx, abs_addr, buf, len);
}

static int ota_extract_extents_and_hdr(t3_ota_t *ota, uint8_t hdr_raw[T3_OTA_HDR_SIZE])
{
    ota_close_file(ota);
    ota_fs_lock(ota);
    lfs_file_t f;
    int err = lfs_file_opencfg(&ota->fs->lfs, &f, T3_OTA_STAGE_PATH, LFS_O_RDONLY, &ota->fs->fcfg);
    if (err != 0) {
        ota_fs_unlock(ota);
        return -1;
    }
    lfs_ssize_t rd = lfs_file_read(&ota->fs->lfs, &f, hdr_raw, T3_OTA_HDR_SIZE);
    if (rd != (lfs_ssize_t)T3_OTA_HDR_SIZE) {
        (void)lfs_file_close(&ota->fs->lfs, &f);
        ota_fs_unlock(ota);
        return -2;
    }

    ota->extent_cnt = 0U;
    uint32_t rem = ota->total_len - T3_OTA_HDR_SIZE;
    while (rem > 0U) {
        uint8_t first_b = 0U;
        if (lfs_file_read(&ota->fs->lfs, &f, &first_b, 1U) != 1) {
            (void)lfs_file_close(&ota->fs->lfs, &f);
            ota_fs_unlock(ota);
            return -3;
        }
        if ((f.flags & LFS_F_INLINE) || f.block >= T3_FS_BLOCK_COUNT || f.off == 0U ||
            f.off > T3_FS_BLOCK_SIZE) {
            (void)lfs_file_close(&ota->fs->lfs, &f);
            ota_fs_unlock(ota);
            return -4;
        }
        uint32_t phys_addr = T3_FS_BASE_ADDR + (uint32_t)f.block * T3_FS_BLOCK_SIZE +
                             (uint32_t)(f.off - 1U);
        uint32_t avail_blk = T3_FS_BLOCK_SIZE - (uint32_t)f.off;
        uint32_t more = ((rem - 1U) < avail_blk) ? (rem - 1U) : avail_blk;
        /* Only the block address is needed: the content is read and checked from the raw flash later */
        if (more > 0U && lfs_file_seek(&ota->fs->lfs, &f, (lfs_soff_t)more, LFS_SEEK_CUR) < 0) {
            (void)lfs_file_close(&ota->fs->lfs, &f);
            ota_fs_unlock(ota);
            return -5;
        }
        uint32_t span = 1U + more;
        if (ota->extent_cnt > 0U &&
            ota->extents[ota->extent_cnt - 1U].flash_addr +
                ota->extents[ota->extent_cnt - 1U].byte_len == phys_addr) {
            ota->extents[ota->extent_cnt - 1U].byte_len += span;
        } else {
            if (ota->extent_cnt >= T3_OTA_MAX_EXTENTS) {
                (void)lfs_file_close(&ota->fs->lfs, &f);
                ota_fs_unlock(ota);
                return -6;
            }
            ota->extents[ota->extent_cnt].flash_addr = phys_addr;
            ota->extents[ota->extent_cnt].byte_len = span;
            ota->extent_cnt++;
        }
        rem -= span;
    }

    (void)lfs_file_close(&ota->fs->lfs, &f);
    ota_fs_unlock(ota);
    return 0;
}

static void ota_prepare_head_entries(uint8_t head_plain[T3_OTA_APP_HEAD_SIZE],
                                     uint32_t app_len, uint16_t app_dcrc1)
{
    wr_le16(&head_plain[32 + 2], app_dcrc1);
    wr_le32(&head_plain[32 + 8], app_len);
    uint16_t hcrc1 = 0U;
    for (uint32_t i = 2U; i < 32U; i++) hcrc1 = ota_crc16_xmodem_step(hcrc1, head_plain[32U + i]);
    wr_le16(&head_plain[32 + 0], hcrc1);

    wr_le32(&head_plain[64 + 8], T3_OTA_VM_SIZE);
    uint16_t hcrc2 = 0U;
    for (uint32_t i = 2U; i < 32U; i++) hcrc2 = ota_crc16_xmodem_step(hcrc2, head_plain[64U + i]);
    wr_le16(&head_plain[64 + 0], hcrc2);
}

static int ota_verify_run(t3_ota_t *ota, t3_ota_verify_info_t *out_info, char *detail, size_t dcap)
{
    if (!ota || !ota->fs || !ota->fs->mounted || !ota->ops || !ota->ops->raw_read) {
        if (detail && dcap) snprintf(detail, dcap, "not_ready");
        return -1;
    }
    if (ota->state != T3_OTA_STAGING && ota->state != T3_OTA_VERIFIED) {
        if (detail && dcap) snprintf(detail, dcap, "bad_state");
        return -1;
    }
    if (ota->written_bytes != ota->total_len || ota->total_len <= T3_OTA_HDR_SIZE + 13U) {
        if (detail && dcap) snprintf(detail, dcap, "incomplete");
        return -1;
    }
    if (ota->running_crc32 != ota->expected_file_crc32) {
        if (detail && dcap) snprintf(detail, dcap, "file_crc_mismatch");
        return -1;
    }

    uint8_t  *dict_buf = (uint8_t *)malloc(T3_OTA_LZMA_DICT_MAX);
    uint16_t *probs_buf = (uint16_t *)malloc(T3_OTA_LZMA_PROBS_MAX * sizeof(uint16_t));
    uint8_t  *io_buf = (uint8_t *)malloc(256U);
    if (!dict_buf || !probs_buf || !io_buf) {
        free(dict_buf);
        free(probs_buf);
        free(io_buf);
        if (detail && dcap) snprintf(detail, dcap, "oom");
        return -1;
    }
    t3_mem_probe();

    uint8_t hdr_raw[T3_OTA_HDR_SIZE];
    int rc = ota_extract_extents_and_hdr(ota, hdr_raw);
    if (rc != 0) {
        free(dict_buf); free(probs_buf); free(io_buf);
        if (detail && dcap) snprintf(detail, dcap, "extent_err_%d", rc);
        return -1;
    }

    uint16_t ver = rd_le16(&hdr_raw[4]);
    uint16_t codec = rd_le16(&hdr_raw[6]);
    uint32_t comp_len = rd_le32(&hdr_raw[12]);
    uint32_t app_len = rd_le32(&hdr_raw[16]);
    uint32_t comp_crc32 = rd_le32(&hdr_raw[20]);
    uint32_t app_crc32 = rd_le32(&hdr_raw[24]);
    uint16_t app_dcrc1 = rd_le16(&hdr_raw[28]);
    uint32_t hdr_crc32 = rd_le32(&hdr_raw[60]);

    if (hdr_raw[0] != T3_OTA_MAGIC_0 || hdr_raw[1] != T3_OTA_MAGIC_1 ||
        hdr_raw[2] != T3_OTA_MAGIC_2 || hdr_raw[3] != T3_OTA_MAGIC_3 ||
        ver != T3_OTA_VERSION || codec != T3_OTA_CODEC_LZMA1 ||
        memcmp(&hdr_raw[32], "AC707N\0\0", 8) != 0 ||
        ota_crc32_update(0U, hdr_raw, 60U) != hdr_crc32) {
        free(dict_buf); free(probs_buf); free(io_buf);
        if (detail && dcap) snprintf(detail, dcap, "bad_hdr");
        return -1;
    }
    if (comp_len + T3_OTA_HDR_SIZE != ota->total_len ||
        app_len == 0U || (app_len % 32U) != 0U || app_len > T3_OTA_APP_MAX_LEN) {
        free(dict_buf); free(probs_buf); free(io_buf);
        if (detail && dcap) snprintf(detail, dcap, "bad_len");
        return -1;
    }

    /* Raw NOR extent re-read verification (bypasses LittleFS) */
    uint32_t raw_crc = 0U;
    uint32_t raw_done = 0U;
    for (uint32_t i = 0U; i < ota->extent_cnt; i++) {
        uint32_t addr = ota->extents[i].flash_addr;
        uint32_t rem = ota->extents[i].byte_len;
        while (rem > 0U) {
            uint32_t ch = (rem > 256U) ? 256U : rem;
            if (ota->ops->raw_read(ota->ops_ctx, addr, io_buf, ch) != 0) {
                free(dict_buf); free(probs_buf); free(io_buf);
                if (detail && dcap) snprintf(detail, dcap, "raw_read_err");
                return -1;
            }
            raw_crc = fast_crc32(raw_crc, io_buf, ch);
            addr += ch;
            rem -= ch;
            raw_done += ch;
            if ((raw_done & 0x7FFFU) == 0U && ota->ops->delay_ms) {
                ota->pct = (uint8_t)((raw_done / 1024U) * 10U / (comp_len / 1024U + 1U));
                ota->ops->delay_ms(ota->ops_ctx, 10U);
                if (ota->cancel) {
                    free(dict_buf); free(probs_buf); free(io_buf);
                    return -1;
                }
            }
        }
    }
    if (raw_crc != comp_crc32) {
        free(dict_buf); free(probs_buf); free(io_buf);
        if (detail && dcap) snprintf(detail, dcap, "comp_crc_mismatch");
        return -1;
    }

    /* Full LZMA1 dry-run decompression from raw NOR extents */
    t3_ota_ram_nor_t vnor;
    memset(&vnor, 0, sizeof(vnor));
    vnor.read_raw = verify_raw_nor_read;

    ota_ext_reader_t rd;
    memset(&rd, 0, sizeof(rd));
    rd.nor = &vnor;
    rd.nor_ctx = ota;
    rd.extents = ota->extents;
    rd.extent_cnt = ota->extent_cnt;
    rd.io_buf = io_buf;
    rd.comp_len = comp_len;

    ota_dryrun_ctx_t dr;
    memset(&dr, 0, sizeof(dr));
    dr.ota = ota;
    dr.app_len = app_len;
    uint8_t head_scr[T3_OTA_APP_HEAD_SIZE];
    uint8_t head_plain[T3_OTA_APP_HEAD_SIZE];
    uint8_t can_cache_dcrc0 = 0U;
    if (ota->ops->raw_read(ota->ops_ctx, T3_OTA_SLOT_BASE, head_scr, T3_OTA_APP_HEAD_SIZE) == 0) {
        for (uint32_t rel = 0U; rel < T3_OTA_APP_HEAD_SIZE; rel += 32U) {
            ota_lfsr_crypt_32(&head_plain[rel], &head_scr[rel], rel);
        }
        if (memcmp(&head_plain[0], "app_area_head", 13) == 0 ||
            memcmp(&head_plain[16], "app_area_head", 13) == 0) {
            ota_prepare_head_entries(head_plain, app_len, app_dcrc1);
            for (uint32_t i = 0x20U; i < T3_OTA_APP_HEAD_SIZE; i++) {
                dr.dcrc0 = ota_crc16_xmodem_step(dr.dcrc0, head_plain[i]);
            }
            can_cache_dcrc0 = 1U;
        }
    }
    int drc = ota_lzma1_decompress(&rd, dict_buf, T3_OTA_LZMA_DICT_MAX,
                                   probs_buf, app_len, dryrun_emit_byte, &dr);
    free(dict_buf);
    free(probs_buf);
    free(io_buf);

    if (drc != 0 || dr.out_len != app_len || dr.app_crc32 != app_crc32 || dr.dcrc1 != app_dcrc1) {
        ota->dcrc0_valid = 0U;
        if (detail && dcap) snprintf(detail, dcap, "lzma_verify_err_%d", drc);
        return -1;
    }

    ota->comp_len = comp_len;
    ota->comp_crc32 = comp_crc32;
    ota->app_len = app_len;
    ota->app_crc32 = app_crc32;
    ota->app_dcrc1 = app_dcrc1;
    if (can_cache_dcrc0) {
        ota->app_dcrc0 = dr.dcrc0;
        memcpy(ota->verified_head_tail, &head_plain[0x20], T3_OTA_APP_HEAD_SIZE - 0x20U);
        ota->dcrc0_valid = 1U;
    } else {
        ota->app_dcrc0 = 0U;
        ota->dcrc0_valid = 0U;
    }
    ota->state = T3_OTA_VERIFIED;
    snprintf(ota->last_detail, sizeof(ota->last_detail), "verified");
    if (out_info) {
        out_info->app_len = app_len;
        out_info->app_crc32 = app_crc32;
        out_info->app_dcrc1 = app_dcrc1;
        out_info->app_dcrc0 = ota->app_dcrc0;
        out_info->comp_len = comp_len;
        out_info->comp_crc32 = comp_crc32;
        out_info->extent_cnt = ota->extent_cnt;
    }
    if (detail && dcap) snprintf(detail, dcap, "ok");
    return 0;
}

static void ota_set_failed(t3_ota_t *ota, uint8_t step, const char *detail)
{
    snprintf(ota->fail_detail, sizeof(ota->fail_detail), "%.31s", detail);
    ota->fail = step;
}

int t3_ota_verify(t3_ota_t *ota, t3_ota_verify_info_t *out_info, char *detail, size_t dcap)
{
    char why[64] = "";
    /* Asked too early (nothing uploaded, or still uploading): an error reply, but not a failed update */
    uint8_t complete = (ota && (ota->state == T3_OTA_STAGING || ota->state == T3_OTA_VERIFIED) &&
                        ota->total_len != 0U && ota->written_bytes == ota->total_len) ? 1U : 0U;
    if (complete) {
        ota->pct  = 0U;
        ota->fail = T3_OTA_REQ_NONE;
        ota->busy = T3_OTA_REQ_VERIFY;
    }
    int rc = ota_verify_run(ota, out_info, why, sizeof(why));
    if (complete) {
        if (rc != 0) {
            ota->state = T3_OTA_STAGING; /* a package that passed before must not stay installable */
            if (ota->cancel) snprintf(why, sizeof(why), "cancelled");
            ota_set_failed(ota, T3_OTA_REQ_VERIFY, why);
        }
        ota->busy = T3_OTA_REQ_NONE;
    }
    if (detail && dcap) snprintf(detail, dcap, "%s", why);
    return rc;
}

/* Is the flash that the install is going to read still the verified package? */
static int ota_package_intact(t3_ota_t *ota, uint8_t *io_buf)
{
    uint32_t crc = 0U, done = 0U;
    for (uint32_t i = 0U; i < ota->extent_cnt; i++) {
        uint32_t addr = ota->extents[i].flash_addr;
        uint32_t rem = ota->extents[i].byte_len;
        while (rem > 0U) {
            uint32_t ch = (rem > 256U) ? 256U : rem;
            if (ota->ops->raw_read(ota->ops_ctx, addr, io_buf, ch) != 0) return 0;
            crc = fast_crc32(crc, io_buf, ch);
            addr += ch;
            rem -= ch;
            done += ch;
            if ((done & 0x7FFFU) == 0U && ota->ops->delay_ms) ota->ops->delay_ms(ota->ops_ctx, 10U);
        }
    }
    return (done == ota->comp_len && crc == ota->comp_crc32) ? 1 : 0;
}

#define OTA_RC_CHANGED (-250) /* internal, reported as -200 */

static int ota_commit_run(t3_ota_t *ota)
{
    if (!ota || ota->state != T3_OTA_VERIFIED || !ota->ops ||
        !ota->ops->raw_read || !ota->ops->res_backup_erase_4k ||
        !ota->ops->res_backup_prog || !ota->ops->enter_ram_commit) {
        return -200;
    }

    t3_ota_commit_plan_t *plan = (t3_ota_commit_plan_t *)malloc(sizeof(t3_ota_commit_plan_t));
    uint8_t *dict_buf = (uint8_t *)malloc(T3_OTA_LZMA_DICT_MAX);
    uint16_t *probs_buf = (uint16_t *)malloc(T3_OTA_LZMA_PROBS_MAX * sizeof(uint16_t));
    if (!plan || !dict_buf || !probs_buf) {
        free(plan); free(dict_buf); free(probs_buf);
        return -200;
    }
    t3_mem_probe();
    memset(plan, 0, sizeof(*plan));
    plan->dict_buf = dict_buf;
    plan->probs_buf = probs_buf;
    plan->extent_cnt = ota->extent_cnt;
    memcpy(plan->extents, ota->extents, ota->extent_cnt * sizeof(t3_ota_extent_t));
    plan->comp_len = ota->comp_len;
    plan->app_len = ota->app_len;
    plan->app_crc32 = ota->app_crc32;

    /* 1. Read & descramble existing 256 B app_area_head from 0x005000 */
    uint8_t head_scr[T3_OTA_APP_HEAD_SIZE];
    uint8_t head_plain[T3_OTA_APP_HEAD_SIZE];
    if (ota->ops->raw_read(ota->ops_ctx, T3_OTA_SLOT_BASE, head_scr, T3_OTA_APP_HEAD_SIZE) != 0) {
        free(plan); free(dict_buf); free(probs_buf);
        return -200;
    }
    memcpy(plan->old_head_probe, head_scr, 16U);
    for (uint32_t rel = 0U; rel < T3_OTA_APP_HEAD_SIZE; rel += 32U) {
        ota_lfsr_crypt_32(&head_plain[rel], &head_scr[rel], rel);
    }

    uint32_t old_app_len = rd_le32(&head_plain[32 + 8]);
    if (memcmp(&head_plain[0], "app_area_head", 13) != 0 &&
        memcmp(&head_plain[16], "app_area_head", 13) != 0) {
        free(plan); free(dict_buf); free(probs_buf);
        return -200;
    }
    if (old_app_len == 0U || (old_app_len % 32U) != 0U ||
        T3_OTA_APP_HEAD_SIZE + old_app_len > T3_OTA_SLOT_MAX_SIZE) {
        free(plan); free(dict_buf); free(probs_buf);
        return -200;
    }

    /* 2. Locate OEM res immediately after 0x100 + old_app_len, trim trailing 0xFF, 32 B align */
    uint32_t res_rel_start = T3_OTA_APP_HEAD_SIZE + old_app_len;
    uint32_t res_scan_max = T3_OTA_SLOT_MAX_SIZE - res_rel_start;
    if (res_scan_max > T3_OTA_RES_MAX_SIZE) {
        res_scan_max = T3_OTA_RES_MAX_SIZE;
    }
    res_scan_max &= ~31U;

    uint32_t res_last_nonff = 0U;
    uint8_t  blk_scr[32], blk_plain[32];
    for (uint32_t off = 0U; off < res_scan_max; off += 32U) {
        if (ota->ops->raw_read(ota->ops_ctx, T3_OTA_SLOT_BASE + res_rel_start + off, blk_scr, 32U) != 0) {
            free(plan); free(dict_buf); free(probs_buf);
            return -200;
        }
        /* Stop at any raw 0xFF 32-byte block (unwritten NOR flash tail or past old_slot_end_4k) */
        uint8_t all_ff = 1U;
        for (uint32_t j = 0U; j < 32U; j++) {
            if (blk_scr[j] != 0xFFU) { all_ff = 0U; break; }
        }
        if (all_ff) {
            break;
        }
        ota_lfsr_crypt_32(blk_plain, blk_scr, res_rel_start + off);
        for (uint32_t j = 0U; j < 32U; j++) {
            if (blk_plain[j] != 0xFFU) {
                res_last_nonff = off + j + 1U;
            }
        }
    }
    uint32_t res_len = (res_last_nonff + 31U) & ~31U;
    plan->res_len = res_len;

    uint32_t old_used_end = T3_OTA_SLOT_BASE + res_rel_start + res_len;
    plan->old_slot_end_4k = (old_used_end + 4095U) & ~4095U;
    uint32_t new_used_end = T3_OTA_SLOT_BASE + T3_OTA_APP_HEAD_SIZE + ota->app_len + res_len;
    if (new_used_end > T3_OTA_RES_BACKUP_BASE) {
        free(plan); free(dict_buf); free(probs_buf);
        return -257;
    }
    plan->new_slot_end_4k = (new_used_end + 4095U) & ~4095U;

    /* 3. Preserve OEM res into 0x12A000..0x137FFF & verify CRC-32 before touching 0x005000 */
    uint32_t res_crc = 0U;
    uint32_t res_sectors = (res_len + 4095U) / 4096U;
    for (uint32_t s = 0U; s < res_sectors; s++) {
        if (ota->ops->res_backup_erase_4k(ota->ops_ctx, T3_OTA_RES_BACKUP_BASE + s * 4096U) != 0) {
            free(plan); free(dict_buf); free(probs_buf);
            return -200;
        }
        if (ota->ops->delay_ms) {
            ota->ops->delay_ms(ota->ops_ctx, 10U);
        }
    }
    for (uint32_t off = 0U; off < res_len; off += 256U) {
        uint8_t page[256];
        uint32_t ch = (res_len - off < 256U) ? (res_len - off) : 256U;
        for (uint32_t sub = 0U; sub < ch; sub += 32U) {
            if (ota->ops->raw_read(ota->ops_ctx,
                                   T3_OTA_SLOT_BASE + res_rel_start + off + sub,
                                   blk_scr, 32U) != 0) {
                free(plan); free(dict_buf); free(probs_buf);
                return -200;
            }
            ota_lfsr_crypt_32(&page[sub], blk_scr, res_rel_start + off + sub);
        }
        res_crc = ota_crc32_update(res_crc, page, ch);
        if (ota->ops->res_backup_prog(ota->ops_ctx, T3_OTA_RES_BACKUP_BASE + off, page, ch) != 0) {
            free(plan); free(dict_buf); free(probs_buf);
            return -200;
        }
        if (((off >> 8) & 0x0FU) == 0U && ota->ops->delay_ms) {
            ota->ops->delay_ms(ota->ops_ctx, 10U);
        }
    }
    uint32_t res_rb_crc = 0U;
    for (uint32_t off = 0U; off < res_len; off += 256U) {
        uint8_t page[256];
        uint32_t ch = (res_len - off < 256U) ? (res_len - off) : 256U;
        if (ota->ops->raw_read(ota->ops_ctx, T3_OTA_RES_BACKUP_BASE + off, page, ch) != 0) {
            free(plan); free(dict_buf); free(probs_buf);
            return -200;
        }
        res_rb_crc = ota_crc32_update(res_rb_crc, page, ch);
    }
    if (res_rb_crc != res_crc) {
        free(plan); free(dict_buf); free(probs_buf);
        return -200;
    }

    /* 4. Build new 256 B app_area_head (entry[1] app.bin, entry[2] VM=0x8000, entry[0] dcrc0) */
    ota_prepare_head_entries(head_plain, ota->app_len, ota->app_dcrc1);

    uint16_t dcrc0 = 0U;
    if (ota->dcrc0_valid &&
        memcmp(&head_plain[0x20], ota->verified_head_tail, T3_OTA_APP_HEAD_SIZE - 0x20U) == 0) {
        dcrc0 = ota->app_dcrc0;
    } else {
        /* Fallback: compute dcrc0 over head_plain[0x20..0xFF] + uncompressed app.bin stream */
        t3_ota_ram_nor_t vnor;
        memset(&vnor, 0, sizeof(vnor));
        vnor.read_raw = verify_raw_nor_read;
        ota_ext_reader_t rd;
        memset(&rd, 0, sizeof(rd));
        rd.nor = &vnor;
        rd.nor_ctx = ota;
        rd.extents = plan->extents;
        rd.extent_cnt = plan->extent_cnt;
        rd.io_buf = plan->io_buf;
        rd.comp_len = plan->comp_len;

        ota_dryrun_ctx_t dr;
        memset(&dr, 0, sizeof(dr));
        dr.ota = ota;
        for (uint32_t i = 0x20U; i < T3_OTA_APP_HEAD_SIZE; i++) {
            dr.dcrc0 = ota_crc16_xmodem_step(dr.dcrc0, head_plain[i]);
        }
        if (ota_lzma1_decompress(&rd, dict_buf, T3_OTA_LZMA_DICT_MAX,
                                 probs_buf, ota->app_len, dryrun_emit_byte, &dr) != 0) {
            free(plan); free(dict_buf); free(probs_buf);
            return -200;
        }
        dcrc0 = dr.dcrc0;
        ota->app_dcrc0 = dcrc0;
    }

    wr_le16(&head_plain[2], dcrc0);
    wr_le32(&head_plain[8], T3_OTA_APP_HEAD_SIZE + ota->app_len);
    uint16_t hcrc0 = 0U;
    for (uint32_t i = 2U; i < 32U; i++) hcrc0 = ota_crc16_xmodem_step(hcrc0, head_plain[i]);
    wr_le16(&head_plain[0], hcrc0);

    memcpy(plan->old_head_probe, head_scr, 16U);
    for (uint32_t rel = 0U; rel < T3_OTA_APP_HEAD_SIZE; rel += 32U) {
        ota_lfsr_crypt_32(&plan->head_scrambled[rel], &head_plain[rel], rel);
    }

    /* 5. Paint LCD warning, flush BLE TX, and enter AT(.data_code) commit */
    ota->state = T3_OTA_COMMITTING;
    if (ota->ops->paint_committing) {
        ota->ops->paint_committing(ota->ops_ctx);
    }
    if (ota->ops->delay_ms) {
        ota->ops->delay_ms(ota->ops_ctx, 50U);
    }

    /* Last check before the running firmware is erased. From then on there is no way back. */
    int crc = ota_package_intact(ota, plan->io_buf) ? ota->ops->enter_ram_commit(ota->ops_ctx, plan) : OTA_RC_CHANGED;
    /* On real target enter_ram_commit() reboots and never returns; on error/host unfreeze UI */
    if (ota->ops->hide_committing) {
        ota->ops->hide_committing(ota->ops_ctx);
    }
    free(plan);
    free(dict_buf);
    free(probs_buf);
    return crc;
}

int t3_ota_commit(t3_ota_t *ota)
{
    if (!ota || ota->state != T3_OTA_VERIFIED) return -200;
    ota->fail = T3_OTA_REQ_NONE;
    ota->busy = T3_OTA_REQ_INSTALL;
    int rc = ota_commit_run(ota);
    if (rc != 0) { /* the old firmware is still running */
        char why[32];
        if (rc == OTA_RC_CHANGED) {
            snprintf(why, sizeof(why), "package_changed");
            rc = -200;
        } else {
            snprintf(why, sizeof(why), (rc == -257) ? "too_big" : "error_%d", rc);
        }
        if (ota->state == T3_OTA_COMMITTING) ota->state = T3_OTA_ERROR;
        ota_set_failed(ota, T3_OTA_REQ_INSTALL, why);
    }
    ota->busy = T3_OTA_REQ_NONE;
    return rc;
}

void t3_ota_get_view(const t3_ota_t *ota, uint8_t pending, t3_ota_view_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!ota) return;
    uint8_t busy = ota->busy ? ota->busy : pending;
    out->done_b  = ota->written_bytes;
    out->total_b = ota->total_len;
    if (busy == T3_OTA_REQ_VERIFY) {
        out->phase = T3_OTA_PH_VERIFY;
        out->pct   = ota->busy ? ota->pct : 0U;
    } else if (busy == T3_OTA_REQ_INSTALL || (ota->state == T3_OTA_COMMITTING && !ota->fail)) {
        out->phase = T3_OTA_PH_INSTALL;
    } else if (ota->fail || ota->state == T3_OTA_ERROR) {
        out->phase = T3_OTA_PH_FAILED;
        out->fail  = ota->fail;
        snprintf(out->detail, sizeof(out->detail), "%.31s", ota->fail ? ota->fail_detail : "storage_error");
    } else if (ota->state == T3_OTA_VERIFIED) {
        out->phase = T3_OTA_PH_READY;
    } else if (ota->state == T3_OTA_STAGING) {
        out->phase = (out->done_b >= out->total_b) ? T3_OTA_PH_UPLOADED : T3_OTA_PH_UPLOAD;
        out->pct   = out->total_b ? (uint8_t)((uint64_t)out->done_b * 100U / out->total_b) : 0U;
    }
}

int t3_ota_abort(t3_ota_t *ota)
{
    if (!ota) return -1;
    ota_close_file(ota);
    if (ota->fs && ota->fs->mounted) {
        ota_fs_lock(ota);
        ota->fs->ota_staged = 0U;
        (void)t3_fs_delete(ota->fs, T3_OTA_STAGE_PATH);
        ota_fs_unlock(ota);
    }
    ota->state = T3_OTA_IDLE;
    ota->fail = T3_OTA_REQ_NONE;
    ota->total_len = 0U;
    ota->expected_file_crc32 = 0U;
    ota->written_bytes = 0U;
    ota->running_crc32 = 0U;
    ota->seq_mismatches = 0U;
    ota->dcrc0_valid = 0U;
    ota->extent_cnt = 0U;
    snprintf(ota->last_detail, sizeof(ota->last_detail), "aborted");
    return 0;
}

int t3_ota_status(const t3_ota_t *ota, uint8_t armed, char *buf, size_t cap)
{
    if (!ota || !buf || cap == 0U) return -1;
    uint8_t verified = (ota->state == T3_OTA_VERIFIED) ? 1U : 0U;
    snprintf(buf, cap, "%u,%u,%lu,%lu,0x%08X,%u",
             (unsigned)ota->state,
             (unsigned)(armed ? 1U : 0U),
             (unsigned long)ota->written_bytes,
             (unsigned long)ota->total_len,
             (unsigned)ota->running_crc32,
             (unsigned)verified);
    return 0;
}
