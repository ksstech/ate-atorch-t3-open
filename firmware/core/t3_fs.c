/*
 * ATORCH T3 Open Firmware — 704 KiB LittleFS & Standalone Logger Engine (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_fs.h"
#include "t3_time.h"

#include <stdio.h>
#include <string.h>

static void fs_lock(t3_fs_engine_t *fs)
{
    if (fs && fs->ops && fs->ops->lock) {
        fs->ops->lock(fs->ops_ctx);
    }
}

static void fs_unlock(t3_fs_engine_t *fs)
{
    if (fs && fs->ops && fs->ops->unlock) {
        fs->ops->unlock(fs->ops_ctx);
    }
}

static void fs_emit_event(t3_fs_engine_t *fs, uint8_t sev, uint8_t src,
                          const char *tag, int32_t v1, int32_t v2)
{
    if (fs && fs->ops && fs->ops->on_event) {
        fs->ops->on_event(fs->ops_ctx, sev, src, tag, v1, v2);
    }
}

/* --- LittleFS block-device callbacks (strictly bounded to 0..0x000B0000) --- */

static int lfs_bd_read(const struct lfs_config *c, lfs_block_t block,
                       lfs_off_t off, void *buffer, lfs_size_t size)
{
    t3_fs_engine_t *fs = (t3_fs_engine_t *)c->context;
    if (!fs || !fs->ops || !fs->ops->read || !buffer || block >= T3_FS_BLOCK_COUNT) {
        return LFS_ERR_IO;
    }
    if (off > T3_FS_BLOCK_SIZE || size > (T3_FS_BLOCK_SIZE - off)) {
        return LFS_ERR_IO;
    }
    uint32_t rel_off = (uint32_t)block * T3_FS_BLOCK_SIZE + (uint32_t)off;
    if (!t3_fs_rel_range_valid(rel_off, (uint32_t)size)) {
        return LFS_ERR_IO;
    }
    return (fs->ops->read(fs->ops_ctx, rel_off, (uint8_t *)buffer, (uint32_t)size) == 0)
               ? LFS_ERR_OK
               : LFS_ERR_IO;
}

static int lfs_bd_prog(const struct lfs_config *c, lfs_block_t block,
                       lfs_off_t off, const void *buffer, lfs_size_t size)
{
    t3_fs_engine_t *fs = (t3_fs_engine_t *)c->context;
    if (!fs || !fs->ops || !fs->ops->prog || !buffer || block >= T3_FS_BLOCK_COUNT) {
        return LFS_ERR_IO;
    }
    if (off > T3_FS_BLOCK_SIZE || size > (T3_FS_BLOCK_SIZE - off)) {
        return LFS_ERR_IO;
    }
    uint32_t rel_off = (uint32_t)block * T3_FS_BLOCK_SIZE + (uint32_t)off;
    if (!t3_fs_rel_range_valid(rel_off, (uint32_t)size)) {
        return LFS_ERR_IO;
    }
    return (fs->ops->prog(fs->ops_ctx, rel_off, (const uint8_t *)buffer, (uint32_t)size) == 0)
               ? LFS_ERR_OK
               : LFS_ERR_IO;
}

static int lfs_bd_erase(const struct lfs_config *c, lfs_block_t block)
{
    t3_fs_engine_t *fs = (t3_fs_engine_t *)c->context;
    if (!fs || !fs->ops || !fs->ops->erase_4k || block >= T3_FS_BLOCK_COUNT) {
        return LFS_ERR_IO;
    }
    uint32_t rel_off = (uint32_t)block * T3_FS_BLOCK_SIZE;
    if (!t3_fs_rel_erase_valid(rel_off)) {
        return LFS_ERR_IO;
    }
    return (fs->ops->erase_4k(fs->ops_ctx, rel_off) == 0) ? LFS_ERR_OK : LFS_ERR_IO;
}

static int lfs_bd_sync(const struct lfs_config *c)
{
    (void)c;
    return LFS_ERR_OK;
}

/* --- CRC-8 & 24-byte binary measurement record serialization --- */

uint8_t t3_log_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0x00U;
    if (!data) return 0U;
    for (size_t i = 0U; i < len; i++) {
        crc ^= data[i];
        for (uint8_t b = 0U; b < 8U; b++) {
            crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x07U) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_le32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

void t3_log_rec_serialize(const t3_log_rec_t *rec, uint8_t out24[24])
{
    if (!rec || !out24) return;
    put_le64(out24 + 0,  rec->ts_ms);
    put_le32(out24 + 8,  (uint32_t)rec->vbus_uv);
    put_le32(out24 + 12, (uint32_t)rec->ibus_ua);
    put_le32(out24 + 16, rec->power_uw);
    put_le16(out24 + 20, (uint16_t)rec->temp_deci_c);
    out24[22] = rec->flags;
    out24[23] = t3_log_crc8(out24, 23U);
}

int t3_log_rec_deserialize(const uint8_t in24[24], t3_log_rec_t *out)
{
    if (!in24 || !out) return -1;
    uint8_t exp_crc = t3_log_crc8(in24, 23U);
    if (in24[23] != exp_crc) {
        return -1;
    }
    out->ts_ms       = get_le64(in24 + 0);
    out->vbus_uv     = (int32_t)get_le32(in24 + 8);
    out->ibus_ua     = (int32_t)get_le32(in24 + 12);
    out->power_uw    = get_le32(in24 + 16);
    out->temp_deci_c = (int16_t)get_le16(in24 + 20);
    out->flags       = in24[22];
    out->crc8        = exp_crc;
    return 0;
}

/* --- Path normalization & validation --- */

int t3_fs_normalize_path(const char *in, char out[T3_FS_PATH_MAX + 1U])
{
    if (!in || !out || in[0] == '\0') {
        return -224;
    }
    for (const char *p = in; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c >= 0x7FU || c == '\\' || c == '"' || c == '\'') {
            return -224;
        }
    }

    size_t w = 0U;
    out[w++] = '/';
    const char *p = in;
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *seg = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        size_t slen = (size_t)(p - seg);
        if ((slen == 1U && seg[0] == '.') ||
            (slen == 2U && seg[0] == '.' && seg[1] == '.')) {
            return -224;
        }
        if (w > 1U) {
            if (w + 1U > T3_FS_PATH_MAX) return -224;
            out[w++] = '/';
        }
        if (w + slen > T3_FS_PATH_MAX) {
            return -224;
        }
        memcpy(out + w, seg, slen);
        w += slen;
    }
    out[w] = '\0';
    return 0;
}

/* --- Internal filesystem helpers --- */

static uint32_t fs_used_blocks_clamped(t3_fs_engine_t *fs)
{
    if (!fs || !fs->mounted) return 0U;
    lfs_ssize_t sz = lfs_fs_size(&fs->lfs);
    if (sz < 0) return 0U;
    return ((uint32_t)sz > T3_FS_BLOCK_COUNT) ? T3_FS_BLOCK_COUNT : (uint32_t)sz;
}

static uint32_t fs_stat_reg_size(t3_fs_engine_t *fs, const char *path)
{
    struct lfs_info info;
    if (!fs || !fs->mounted) return 0U;
    if (lfs_stat(&fs->lfs, path, &info) == LFS_ERR_OK && info.type == LFS_TYPE_REG) {
        return (uint32_t)info.size;
    }
    return 0U;
}

static void fs_refresh_cached_sizes(t3_fs_engine_t *fs)
{
    fs->meas_bytes   = fs_stat_reg_size(fs, "/log/meas.bin");
    fs->events_bytes = fs_stat_reg_size(fs, "/log/events.csv");
}

static int fs_superblocks_all_ff(t3_fs_engine_t *fs)
{
    if (!fs || !fs->ops || !fs->ops->read) return 0;
    /* Inspect superblock sectors 0 and 1 (0..8191, 8 KiB) in 64 B stack chunks. */
    uint8_t chunk[64];
    for (uint32_t off = 0U; off < 2U * T3_FS_BLOCK_SIZE; off += (uint32_t)sizeof(chunk)) {
        if (fs->ops->read(fs->ops_ctx, off, chunk, (uint32_t)sizeof(chunk)) != 0) {
            return 0;
        }
        for (size_t i = 0U; i < sizeof(chunk); i++) {
            if (chunk[i] != 0xFFU) {
                return 0;
            }
        }
    }
    return 1;
}

static void fs_wire_lfs_cfg(t3_fs_engine_t *fs)
{
    memset(&fs->cfg, 0, sizeof(fs->cfg));
    fs->cfg.context          = fs;
    fs->cfg.read             = lfs_bd_read;
    fs->cfg.prog             = lfs_bd_prog;
    fs->cfg.erase            = lfs_bd_erase;
    fs->cfg.sync             = lfs_bd_sync;
    fs->cfg.read_size        = T3_FS_READ_SIZE;
    fs->cfg.prog_size        = T3_FS_PROG_SIZE;
    fs->cfg.block_size       = T3_FS_BLOCK_SIZE;
    fs->cfg.block_count      = T3_FS_BLOCK_COUNT;
    fs->cfg.block_cycles     = T3_FS_BLOCK_CYCLES;
    fs->cfg.cache_size       = T3_FS_CACHE_SIZE;
    fs->cfg.lookahead_size   = T3_FS_LOOKAHEAD_SIZE;
    fs->cfg.read_buffer      = fs->read_buf;
    fs->cfg.prog_buffer      = fs->prog_buf;
    fs->cfg.lookahead_buffer = fs->lookahead_buf;
    fs->cfg.name_max         = T3_FS_PATH_MAX;

    memset(&fs->fcfg, 0, sizeof(fs->fcfg));
    fs->fcfg.buffer = fs->file_buf;
}

/* --- Public lifecycle & MMEMory:* API --- */

void t3_fs_init(t3_fs_engine_t *fs, const t3_fs_ops_t *ops, void *ops_ctx)
{
    if (!fs) return;
    memset(fs, 0, sizeof(*fs));
    fs->ops         = ops;
    fs->ops_ctx     = ops_ctx;
    fs->interval_ms = T3_LOG_INT_DEF_MS;
    fs->log_mode    = (uint8_t)T3_LOG_MODE_CIRC;
    fs->max_size_b  = T3_LOG_MAXSIZE_DEF_B;
    fs_wire_lfs_cfg(fs);
}

int t3_fs_boot_mount(t3_fs_engine_t *fs)
{
    if (!fs || !fs->ops) return -1;
    fs->ota_staged = 0U; /* an update does not survive a restart */
    if (fs->mounted) {
        (void)lfs_unmount(&fs->lfs);
        fs->mounted = 0U;
    }
    fs_wire_lfs_cfg(fs);

    int rc = lfs_mount(&fs->lfs, &fs->cfg);
    if (rc == LFS_ERR_OK) {
        int mrc = lfs_mkdir(&fs->lfs, "/log");
        if (mrc != LFS_ERR_OK && mrc != LFS_ERR_EXIST) {
            (void)lfs_unmount(&fs->lfs);
            fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", mrc, 0);
            return mrc;
        }
        fs->mounted = 1U;
        fs_refresh_cached_sizes(fs);
        uint32_t used_blk = fs_used_blocks_clamped(fs);
        fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "FS_MOUNT",
                      (int32_t)used_blk, (int32_t)T3_FS_BLOCK_COUNT);
        return 0;
    }

    /* Mount failed: auto-format ONLY if superblock sectors 0 & 1 (8 KiB) are 100% blank 0xFF. */
    if (!fs_superblocks_all_ff(fs)) {
        fs->mounted = 0U;
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rc, 0);
        return rc;
    }

    int frc = lfs_format(&fs->lfs, &fs->cfg);
    if (frc != LFS_ERR_OK) {
        fs->mounted = 0U;
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", frc, 0);
        return frc;
    }
    rc = lfs_mount(&fs->lfs, &fs->cfg);
    if (rc != LFS_ERR_OK) {
        fs->mounted = 0U;
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rc, 0);
        return rc;
    }
    int mrc = lfs_mkdir(&fs->lfs, "/log");
    if (mrc != LFS_ERR_OK && mrc != LFS_ERR_EXIST) {
        (void)lfs_unmount(&fs->lfs);
        fs->mounted = 0U;
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", mrc, 0);
        return mrc;
    }

    fs->mounted = 1U;
    fs_refresh_cached_sizes(fs);
    uint32_t used_blk = fs_used_blocks_clamped(fs);
    fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "FS_FORMAT", 0, 0);
    fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "FS_MOUNT",
                  (int32_t)used_blk, (int32_t)T3_FS_BLOCK_COUNT);
    return 0;
}

int t3_fs_unmount(t3_fs_engine_t *fs)
{
    if (!fs) return -1;
    if (fs->mounted) {
        (void)lfs_unmount(&fs->lfs);
        fs->mounted = 0U;
    }
    return 0;
}

int t3_fs_format(t3_fs_engine_t *fs)
{
    if (!fs || !fs->ops) return -200;
    if (fs->log_active || fs->ota_staged) {
        return -221;
    }
    fs_lock(fs);
    fs->meas_tail = fs->meas_head;
    fs->ev_tail   = fs->ev_head;
    fs->drops     = 0U;
    fs_unlock(fs);

    if (fs->mounted) {
        (void)lfs_unmount(&fs->lfs);
        fs->mounted = 0U;
    }
    fs_wire_lfs_cfg(fs);

    int rc = lfs_format(&fs->lfs, &fs->cfg);
    if (rc != LFS_ERR_OK) {
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rc, 1);
        return -200;
    }
    rc = lfs_mount(&fs->lfs, &fs->cfg);
    if (rc != LFS_ERR_OK) {
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rc, 1);
        return -200;
    }
    int mrc = lfs_mkdir(&fs->lfs, "/log");
    if (mrc != LFS_ERR_OK && mrc != LFS_ERR_EXIST) {
        (void)lfs_unmount(&fs->lfs);
        fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", mrc, 1);
        return -200;
    }
    fs->mounted      = 1U;
    fs->meas_bytes   = 0U;
    fs->events_bytes = 0U;
    fs->rotations    = 0U;
    fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "FS_FORMAT", 1, 0);
    return 0;
}

int t3_fs_format_status(t3_fs_engine_t *fs, char *buf, size_t cap)
{
    if (!fs || !buf || cap == 0U) return -200;
    if (fs->mounted) {
        (void)t3_fs_flush(fs, fs->last_flush_ms, 1U);
    }
    uint32_t used_blk = fs->mounted ? fs_used_blocks_clamped(fs) : 0U;
    uint32_t free_b   = fs->mounted ? ((T3_FS_BLOCK_COUNT - used_blk) * T3_FS_BLOCK_SIZE) : 0U;
    int w = snprintf(buf, cap,
                     "MOUNTED=%u,USED_BLK=%u,TOTAL_BLK=%u,FREE_B=%u,TOTAL_B=%u",
                     (unsigned)(fs->mounted ? 1U : 0U),
                     (unsigned)used_blk,
                     (unsigned)T3_FS_BLOCK_COUNT,
                     (unsigned)free_b,
                     (unsigned)T3_FS_SIZE_BYTES);
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

int t3_fs_catalog(t3_fs_engine_t *fs, const char *dir, char *buf, size_t cap)
{
    if (!fs || !buf || cap < 32U) return -200;
    char norm[T3_FS_PATH_MAX + 1U];
    const char *target = (dir && dir[0] != '\0') ? dir : "/log";
    if (dir && dir[0] == '\0') {
        return -224;
    }
    int prc = t3_fs_normalize_path(target, norm);
    if (prc != 0) return prc;
    if (!fs->mounted) return -200;

    (void)t3_fs_flush(fs, fs->last_flush_ms, 1U);

    lfs_dir_t d;
    int orc = lfs_dir_open(&fs->lfs, &d, norm);
    if (orc == LFS_ERR_NOENT || orc == LFS_ERR_NOTDIR) {
        return -256;
    }
    if (orc < 0) {
        return -200;
    }

    uint32_t used_blk = fs_used_blocks_clamped(fs);
    uint32_t used_b   = used_blk * T3_FS_BLOCK_SIZE;
    uint32_t free_b   = (T3_FS_BLOCK_COUNT - used_blk) * T3_FS_BLOCK_SIZE;

    size_t max_out = (cap - 1U < 248U) ? (cap - 1U) : 248U;
    int w = snprintf(buf, cap, "%u,%u", (unsigned)used_b, (unsigned)free_b);
    if (w < 0 || (size_t)w > max_out) {
        (void)lfs_dir_close(&fs->lfs, &d);
        return -200;
    }
    size_t pos = (size_t)w;

    struct lfs_info info;
    for (;;) {
        int rrc = lfs_dir_read(&fs->lfs, &d, &info);
        if (rrc < 0) {
            (void)lfs_dir_close(&fs->lfs, &d);
            return -200;
        }
        if (rrc == 0) {
            break;
        }
        if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) {
            continue;
        }
        char entry[96];
        char ftype = (info.type == LFS_TYPE_DIR) ? 'D' : 'F';
        uint32_t esz = (info.type == LFS_TYPE_REG) ? (uint32_t)info.size : 0U;
        int ew = snprintf(entry, sizeof(entry), ",\"%s,%c,%u\"",
                          info.name, ftype, (unsigned)esz);
        if (ew < 0 || (size_t)ew >= sizeof(entry)) {
            continue;
        }
        if (pos + (size_t)ew > max_out) {
            break; /* clean entry-boundary truncation before 250 chars */
        }
        memcpy(buf + pos, entry, (size_t)ew + 1U);
        pos += (size_t)ew;
    }

    (void)lfs_dir_close(&fs->lfs, &d);
    return 0;
}

int t3_fs_read_hex(t3_fs_engine_t *fs, const char *path, int32_t offset, int32_t len,
                   char *buf, size_t cap)
{
    if (!fs || !buf || cap < 16U) return -200;
    if (offset < 0 || len < 1 || len > (int32_t)T3_FS_HEX_MAX_LEN) {
        return -222;
    }
    char norm[T3_FS_PATH_MAX + 1U];
    int prc = t3_fs_normalize_path(path, norm);
    if (prc != 0) return prc;
    if (!fs->mounted) return -200;

    (void)t3_fs_flush(fs, fs->last_flush_ms, 1U);

    lfs_file_t f;
    int orc = lfs_file_opencfg(&fs->lfs, &f, norm, LFS_O_RDONLY, &fs->fcfg);
    if (orc == LFS_ERR_NOENT || orc == LFS_ERR_ISDIR) {
        return -256;
    }
    if (orc < 0) {
        return -200;
    }

    lfs_soff_t fsz = lfs_file_size(&fs->lfs, &f);
    if (fsz < 0) {
        (void)lfs_file_close(&fs->lfs, &f);
        return -200;
    }

    uint8_t raw[T3_FS_HEX_MAX_LEN];
    uint32_t got = 0U;
    if ((uint32_t)offset < (uint32_t)fsz) {
        if (lfs_file_seek(&fs->lfs, &f, (lfs_soff_t)offset, LFS_SEEK_SET) < 0) {
            (void)lfs_file_close(&fs->lfs, &f);
            return -200;
        }
        lfs_ssize_t rrc = lfs_file_read(&fs->lfs, &f, raw, (lfs_size_t)len);
        if (rrc < 0) {
            (void)lfs_file_close(&fs->lfs, &f);
            return -200;
        }
        got = (uint32_t)rrc;
    }
    (void)lfs_file_close(&fs->lfs, &f);

    uint8_t eof = ((uint32_t)offset + got >= (uint32_t)fsz) ? 1U : 0U;
    int w = snprintf(buf, cap, "%u,%u,", (unsigned)got, (unsigned)eof);
    if (w < 0 || (size_t)w + (size_t)got * 2U >= cap) {
        return -200;
    }
    static const char k_hex[] = "0123456789ABCDEF";
    char *dst = buf + w;
    for (uint32_t i = 0U; i < got; i++) {
        dst[i * 2U]      = k_hex[(raw[i] >> 4) & 0x0FU];
        dst[i * 2U + 1U] = k_hex[raw[i] & 0x0FU];
    }
    dst[got * 2U] = '\0';
    return 0;
}

static int is_protected_active_log_path(const t3_fs_engine_t *fs, const char *norm)
{
    if (fs->log_active) {
        if (strcmp(norm, "/log") == 0 ||
            strcmp(norm, "/log/meas.bin") == 0 ||
            strcmp(norm, "/log/meas.old") == 0 ||
            strcmp(norm, "/log/events.csv") == 0 ||
            strcmp(norm, "/log/events.old") == 0) {
            return 1;
        }
    }
    if (fs->events_enabled) {
        if (strcmp(norm, "/log") == 0 ||
            strcmp(norm, "/log/events.csv") == 0 ||
            strcmp(norm, "/log/events.old") == 0) {
            return 1;
        }
    }
    return 0;
}

int t3_fs_delete(t3_fs_engine_t *fs, const char *path)
{
    if (!fs) return -200;
    char norm[T3_FS_PATH_MAX + 1U];
    int prc = t3_fs_normalize_path(path, norm);
    if (prc != 0) return prc;
    if (strcmp(norm, "/") == 0) {
        return -224;
    }
    if (!fs->mounted) return -200;
    if (is_protected_active_log_path(fs, norm) ||
        (fs->ota_staged && strcmp(norm, T3_FS_OTA_STAGE_PATH) == 0)) {
        return -221;
    }

    struct lfs_info info;
    int src = lfs_stat(&fs->lfs, norm, &info);
    if (src == LFS_ERR_NOENT) {
        return -256;
    }
    if (src < 0) {
        return -200;
    }
    if (info.type == LFS_TYPE_DIR) {
        return -221;
    }

    int rrc = lfs_remove(&fs->lfs, norm);
    if (rrc == LFS_ERR_NOENT) return -256;
    if (rrc < 0) return -200;

    if (strcmp(norm, "/log/meas.bin") == 0) {
        fs->meas_bytes = 0U;
    } else if (strcmp(norm, "/log/events.csv") == 0) {
        fs->events_bytes = 0U;
    }
    return 0;
}

/* --- Zero-jitter staging producers (called from t3_sampler / event logger) --- */

void t3_fs_sampler_tick(t3_fs_engine_t *fs, uint32_t now_raw_ms,
                        uint64_t ts_ms, uint8_t synced,
                        uint8_t ina_valid, int32_t vbus_uv, int32_t ibus_ua, int64_t power_uw,
                        uint8_t temp_valid, int16_t temp_deci_c, uint8_t dir_unk)
{
    if (!fs || !fs->log_active) return;

    uint8_t need_wake = 0U;
    fs_lock(fs);
    if (fs->log_active) {
        uint8_t due = 0U;
        uint32_t iv = fs->interval_ms ? fs->interval_ms : T3_LOG_INT_DEF_MS;
        if (fs->sample_arm) {
            fs->sample_arm     = 0U;
            fs->last_sample_ms = now_raw_ms;
            due                = 1U;
        } else if ((uint32_t)(now_raw_ms - fs->last_sample_ms) >= iv) {
            fs->last_sample_ms += iv;
            if ((uint32_t)(now_raw_ms - fs->last_sample_ms) >= iv) {
                fs->last_sample_ms = now_raw_ms;
            }
            due = 1U;
        }

        if (due) {
            uint32_t used = fs->meas_head - fs->meas_tail;
            if (used >= T3_LOG_RING_CAP) {
                fs->drops++;
                need_wake = 1U;
            } else {
                t3_log_rec_t rec;
                int64_t pw = (!ina_valid || power_uw < 0) ? 0 : power_uw;
                rec.ts_ms       = ts_ms;
                rec.vbus_uv     = ina_valid ? vbus_uv : 0;
                rec.ibus_ua     = ina_valid ? ibus_ua : 0;
                rec.power_uw    = (pw > (int64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)pw;
                rec.temp_deci_c = temp_valid ? temp_deci_c : 0;
                rec.flags       = (uint8_t)((synced ? T3_LOG_FLAG_SYNCED : 0U) |
                                            (ina_valid ? T3_LOG_FLAG_INA_VALID : 0U) |
                                            (temp_valid ? T3_LOG_FLAG_TEMP_VALID : 0U) |
                                            (dir_unk ? T3_LOG_FLAG_DIR_UNK : 0U));
                uint8_t raw24[24];
                t3_log_rec_serialize(&rec, raw24);
                rec.crc8 = raw24[23];
                fs->meas_ring[fs->meas_head & (T3_LOG_RING_CAP - 1U)] = rec;
                fs->meas_head++;
                if ((fs->meas_head - fs->meas_tail) >= T3_LOG_FLUSH_BATCH) {
                    need_wake = 1U;
                }
            }
        }
    }
    fs_unlock(fs);

    if (need_wake && fs->ops && fs->ops->wake_flush) {
        fs->ops->wake_flush(fs->ops_ctx);
    }
}

void t3_fs_stage_event(t3_fs_engine_t *fs, const t3_evlog_entry_t *ev)
{
    if (!fs || !ev || !fs->events_enabled) return;
    fs_lock(fs);
    if (fs->events_enabled) {
        if ((fs->ev_head - fs->ev_tail) >= T3_LOG_EVRING_CAP) {
            fs->ev_tail++;
        }
        fs->ev_ring[fs->ev_head & (T3_LOG_EVRING_CAP - 1U)] = *ev;
        fs->ev_head++;
    }
    fs_unlock(fs);
}

/* --- Priority-4 async & synchronous flush pump (runs on scpi_task) --- */

static int flush_events_locked_fs(t3_fs_engine_t *fs)
{
    lfs_file_t f;
    uint8_t file_open = 0U;

    for (uint32_t step = 0U; step < T3_LOG_EVRING_CAP; step++) {
        t3_evlog_entry_t ev;
        uint8_t has_ev = 0U;
        fs_lock(fs);
        if (fs->ev_head != fs->ev_tail) {
            ev = fs->ev_ring[fs->ev_tail & (T3_LOG_EVRING_CAP - 1U)];
            fs->ev_tail++;
            has_ev = 1U;
        }
        fs_unlock(fs);
        if (!has_ev) {
            break;
        }

        char line[T3_EVLOG_LINE_MAX];
        int n = t3_evlog_format_line(&ev, line, sizeof(line) - 1U);
        if (n <= 0) {
            continue;
        }
        line[n++] = '\n';

        if (fs->events_bytes + (uint32_t)n > T3_LOG_EVENTS_MAX_B) {
            if (file_open) {
                (void)lfs_file_close(&fs->lfs, &f);
                file_open = 0U;
            }
            int rrc = lfs_rename(&fs->lfs, "/log/events.csv", "/log/events.old");
            if (rrc < 0 && rrc != LFS_ERR_NOENT) {
                fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rrc, 5);
                return -200;
            }
            fs->events_bytes = 0U;
        }

        if (!file_open) {
            int orc = lfs_file_opencfg(&fs->lfs, &f, "/log/events.csv",
                                       LFS_O_WRONLY | LFS_O_CREAT | LFS_O_APPEND, &fs->fcfg);
            if (orc < 0) {
                fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", orc, 5);
                return -200;
            }
            file_open = 1U;
        }

        lfs_ssize_t w = lfs_file_write(&fs->lfs, &f, line, (lfs_size_t)n);
        if (w != (lfs_ssize_t)n) {
            (void)lfs_file_close(&fs->lfs, &f);
            fs->events_bytes = fs_stat_reg_size(fs, "/log/events.csv");
            fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", (int32_t)w, 5);
            return -200;
        }
        fs->events_bytes += (uint32_t)n;
    }

    if (file_open) {
        int crc = lfs_file_close(&fs->lfs, &f);
        if (crc < 0) {
            fs->events_bytes = fs_stat_reg_size(fs, "/log/events.csv");
            fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", crc, 5);
            return -200;
        }
    }
    return 0;
}

int t3_fs_flush(t3_fs_engine_t *fs, uint32_t now_raw_ms, uint8_t force)
{
    if (!fs) return -200;
    if (!fs->mounted) {
        return 0;
    }

    uint32_t m_cnt = 0U, e_cnt = 0U;
    fs_lock(fs);
    m_cnt = fs->meas_head - fs->meas_tail;
    e_cnt = fs->ev_head - fs->ev_tail;
    fs_unlock(fs);

    if (m_cnt == 0U && e_cnt == 0U) {
        return 0;
    }
    int elapsed_due = ((uint32_t)(now_raw_ms - fs->last_flush_ms) >= T3_LOG_FLUSH_MS) ? 1 : 0;
    if (!force && m_cnt < T3_LOG_FLUSH_BATCH && !elapsed_due) {
        return 0;
    }

    lfs_file_t f;
    uint8_t file_open = 0U;

    for (uint32_t step = 0U; step < T3_LOG_RING_CAP; step++) {
        uint8_t has_rec = 0U;
        fs_lock(fs);
        has_rec = (fs->meas_head != fs->meas_tail) ? 1U : 0U;
        fs_unlock(fs);
        if (!has_rec) {
            break;
        }

        if (fs->meas_bytes + 24U > fs->max_size_b) {
            if (file_open) {
                if (lfs_file_close(&fs->lfs, &f) < 0) {
                    fs->meas_bytes = fs_stat_reg_size(fs, "/log/meas.bin");
                    return -200;
                }
                file_open = 0U;
            }
            if (fs->log_mode == (uint8_t)T3_LOG_MODE_STOP) {
                uint8_t was_active = 0U;
                fs_lock(fs);
                was_active    = fs->log_active;
                fs->log_active = 0U;
                fs->meas_tail  = fs->meas_head;
                fs_unlock(fs);
                if (was_active) {
                    fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "LOG_STOP",
                                  (int32_t)(fs->meas_bytes / 24U), 1);
                }
                break;
            } else {
                uint32_t prev_b = fs->meas_bytes;
                int rrc = lfs_rename(&fs->lfs, "/log/meas.bin", "/log/meas.old");
                if (rrc < 0 && rrc != LFS_ERR_NOENT) {
                    fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", rrc, 2);
                    return -200;
                }
                fs->meas_bytes = 0U;
                fs->rotations++;
                fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "LOG_ROTATE",
                              (int32_t)fs->rotations, (int32_t)prev_b);
            }
        }

        t3_log_rec_t rec;
        fs_lock(fs);
        if (fs->meas_head != fs->meas_tail) {
            rec = fs->meas_ring[fs->meas_tail & (T3_LOG_RING_CAP - 1U)];
            fs->meas_tail++;
            has_rec = 1U;
        } else {
            has_rec = 0U;
        }
        fs_unlock(fs);
        if (!has_rec) {
            break;
        }

        if (!file_open) {
            int orc = lfs_file_opencfg(&fs->lfs, &f, "/log/meas.bin",
                                       LFS_O_WRONLY | LFS_O_CREAT | LFS_O_APPEND, &fs->fcfg);
            if (orc < 0) {
                fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", orc, 3);
                return -200;
            }
            file_open = 1U;
        }

        uint8_t raw24[24];
        t3_log_rec_serialize(&rec, raw24);
        lfs_ssize_t w = lfs_file_write(&fs->lfs, &f, raw24, 24U);
        if (w != 24) {
            (void)lfs_file_close(&fs->lfs, &f);
            fs->meas_bytes = fs_stat_reg_size(fs, "/log/meas.bin");
            fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", (int32_t)w, 3);
            return -200;
        }
        fs->meas_bytes += 24U;
    }

    if (file_open) {
        int crc = lfs_file_close(&fs->lfs, &f);
        if (crc < 0) {
            fs->meas_bytes = fs_stat_reg_size(fs, "/log/meas.bin");
            fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", crc, 4);
            return -200;
        }
    }

    int erc = flush_events_locked_fs(fs);
    fs->last_flush_ms = now_raw_ms;
    return erc;
}

/* --- DATA:LOG:* configuration, lifecycle, status & readback --- */

int t3_fs_log_set_interval(t3_fs_engine_t *fs, int32_t interval_ms, uint8_t src)
{
    if (!fs) return -200;
    if (interval_ms < (int32_t)T3_LOG_INT_MIN_MS || interval_ms > (int32_t)T3_LOG_INT_MAX_MS) {
        return -222;
    }
    uint8_t changed = 0U;
    fs_lock(fs);
    if (fs->interval_ms != (uint32_t)interval_ms) {
        fs->interval_ms = (uint32_t)interval_ms;
        changed = 1U;
    }
    fs_unlock(fs);
    if (changed) {
        fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_LOG_INT", interval_ms, (int32_t)src);
    }
    return 0;
}

uint32_t t3_fs_log_get_interval(const t3_fs_engine_t *fs)
{
    return fs ? fs->interval_ms : T3_LOG_INT_DEF_MS;
}

int t3_fs_log_set_mode(t3_fs_engine_t *fs, uint8_t mode, uint8_t src)
{
    if (!fs) return -200;
    if (mode != (uint8_t)T3_LOG_MODE_CIRC && mode != (uint8_t)T3_LOG_MODE_STOP) {
        return -224;
    }
    uint8_t changed = 0U;
    fs_lock(fs);
    if (fs->log_mode != mode) {
        fs->log_mode = mode;
        changed = 1U;
    }
    fs_unlock(fs);
    if (changed) {
        fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_LOG_MOD", (int32_t)mode, (int32_t)src);
    }
    return 0;
}

uint8_t t3_fs_log_get_mode(const t3_fs_engine_t *fs)
{
    return fs ? fs->log_mode : (uint8_t)T3_LOG_MODE_CIRC;
}

int t3_fs_log_set_maxsize(t3_fs_engine_t *fs, int32_t max_size_b, uint8_t src)
{
    if (!fs) return -200;
    if (max_size_b < (int32_t)T3_LOG_MAXSIZE_MIN_B || max_size_b > (int32_t)T3_LOG_MAXSIZE_MAX_B) {
        return -222;
    }
    uint8_t changed = 0U;
    if (fs->max_size_b != (uint32_t)max_size_b) {
        fs->max_size_b = (uint32_t)max_size_b;
        changed = 1U;
    }
    if (changed) {
        fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_LOG_MAX", max_size_b, (int32_t)src);
    }
    return 0;
}

uint32_t t3_fs_log_get_maxsize(const t3_fs_engine_t *fs)
{
    return fs ? fs->max_size_b : T3_LOG_MAXSIZE_DEF_B;
}

int t3_fs_log_set_events(t3_fs_engine_t *fs, uint8_t enable, uint8_t src)
{
    if (!fs) return -200;
    uint8_t want = enable ? 1U : 0U;
    if (want && !fs->mounted) {
        return -200;
    }
    uint8_t changed = 0U;
    if (!want && fs->events_enabled && fs->mounted) {
        (void)t3_fs_flush(fs, fs->last_flush_ms, 1U);
    }
    fs_lock(fs);
    if (fs->events_enabled != want) {
        fs->events_enabled = want;
        if (!want) {
            fs->ev_tail = fs->ev_head;
        }
        changed = 1U;
    }
    fs_unlock(fs);
    if (changed) {
        fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "CFG_LOG_EVT", (int32_t)want, (int32_t)src);
    }
    return 0;
}

uint8_t t3_fs_log_get_events(const t3_fs_engine_t *fs)
{
    return fs ? (fs->events_enabled ? 1U : 0U) : 0U;
}

int t3_fs_log_start(t3_fs_engine_t *fs, uint32_t now_raw_ms)
{
    if (!fs || !fs->mounted) return -200;
    if (fs->log_active) return -221;

    fs_refresh_cached_sizes(fs);
    if (fs->log_mode == (uint8_t)T3_LOG_MODE_STOP && (fs->meas_bytes + 24U > fs->max_size_b)) {
        return -221;
    }

    fs_lock(fs);
    fs->meas_head      = 0U;
    fs->meas_tail      = 0U;
    fs->drops          = 0U;
    fs->last_sample_ms = now_raw_ms;
    fs->last_flush_ms  = now_raw_ms;
    fs->sample_arm     = 1U;
    fs->log_active     = 1U;
    uint32_t iv        = fs->interval_ms;
    uint8_t  mode      = fs->log_mode;
    fs_unlock(fs);

    fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "LOG_START", (int32_t)iv, (int32_t)mode);
    return 0;
}

int t3_fs_log_stop(t3_fs_engine_t *fs, uint32_t now_raw_ms, int32_t reason)
{
    if (!fs) return -200;
    uint8_t was_active = 0U;
    fs_lock(fs);
    was_active     = fs->log_active;
    fs->log_active = 0U;
    fs->sample_arm = 0U;
    fs_unlock(fs);

    int rc = 0;
    if (fs->mounted) {
        rc = t3_fs_flush(fs, now_raw_ms, 1U);
    }
    if (was_active) {
        fs_emit_event(fs, T3_EVSEV_NOTICE, T3_EVSRC_SYS, "LOG_STOP",
                      (int32_t)(fs->meas_bytes / 24U), reason);
        if (fs->events_enabled && fs->mounted) {
            (void)t3_fs_flush(fs, now_raw_ms, 1U);
        }
    }
    return rc;
}

int t3_fs_log_clear(t3_fs_engine_t *fs)
{
    if (!fs || !fs->mounted) return -200;
    if (fs->log_active) return -221;

    fs_lock(fs);
    fs->meas_tail = fs->meas_head;
    fs->ev_tail   = fs->ev_head;
    fs->drops     = 0U;
    fs_unlock(fs);

    static const char * const k_files[] = {
        "/log/meas.bin", "/log/meas.old", "/log/events.csv", "/log/events.old"
    };
    int32_t removed = 0;
    for (size_t i = 0U; i < sizeof(k_files) / sizeof(k_files[0]); i++) {
        int rrc = lfs_remove(&fs->lfs, k_files[i]);
        if (rrc == LFS_ERR_OK) {
            removed++;
        } else if (rrc != LFS_ERR_NOENT) {
            return -200;
        }
    }
    fs->meas_bytes   = 0U;
    fs->events_bytes = 0U;
    fs->rotations    = 0U;
    fs_emit_event(fs, T3_EVSEV_INFO, T3_EVSRC_SYS, "LOG_CLEAR", removed, 0);
    return 0;
}

void t3_fs_log_on_rst(t3_fs_engine_t *fs, uint32_t now_raw_ms)
{
    if (!fs) return;
    if (fs->log_active) {
        (void)t3_fs_log_stop(fs, now_raw_ms, 2 /* *RST */);
    }
    if (fs->events_enabled) {
        (void)t3_fs_log_set_events(fs, 0U, 1U /* *RST */);
    }
}

int t3_fs_log_status(t3_fs_engine_t *fs, uint32_t now_raw_ms, char *buf, size_t cap)
{
    if (!fs || !buf || cap == 0U) return -200;
    if (fs->mounted) {
        (void)t3_fs_flush(fs, now_raw_ms, 1U);
    }

    uint8_t  act  = 0U, mode = 0U, ev = 0U;
    uint32_t iv   = 0U, drp  = 0U;
    fs_lock(fs);
    act  = fs->log_active;
    mode = fs->log_mode;
    ev   = fs->events_enabled;
    iv   = fs->interval_ms;
    drp  = fs->drops;
    fs_unlock(fs);

    uint32_t bytes = fs->mounted ? fs->meas_bytes : 0U;
    uint32_t recs  = bytes / 24U;
    int w = snprintf(buf, cap,
                     "ACTIVE=%u,INT_MS=%u,MODE=%s,RECS=%u,BYTES=%u,DROPS=%u,EVENTS=%u",
                     (unsigned)(act ? 1U : 0U),
                     (unsigned)iv,
                     (mode == (uint8_t)T3_LOG_MODE_STOP) ? "STOP" : "CIRC",
                     (unsigned)recs,
                     (unsigned)bytes,
                     (unsigned)drp,
                     (unsigned)(ev ? 1U : 0U));
    return (w < 0 || (size_t)w >= cap) ? -200 : 0;
}

int t3_fs_log_read(t3_fs_engine_t *fs, uint32_t now_raw_ms,
                   int32_t start_idx, int32_t count, char *buf, size_t cap)
{
    if (!fs || !buf || cap < 32U) return -200;
    if (start_idx < 0 || count < 1 || count > (int32_t)T3_LOG_READ_MAX_CNT) {
        return -222;
    }
    if (!fs->mounted) return -200;

    (void)t3_fs_flush(fs, now_raw_ms, 1U);

    lfs_file_t f;
    int orc = lfs_file_opencfg(&fs->lfs, &f, "/log/meas.bin", LFS_O_RDONLY, &fs->fcfg);
    if (orc == LFS_ERR_NOENT) {
        int w = snprintf(buf, cap, "0,0");
        return (w < 0 || (size_t)w >= cap) ? -200 : 0;
    }
    if (orc < 0) {
        return -200;
    }

    lfs_soff_t fsz = lfs_file_size(&fs->lfs, &f);
    if (fsz < 0) {
        (void)lfs_file_close(&fs->lfs, &f);
        return -200;
    }
    uint32_t total_recs = (uint32_t)fsz / 24U;
    uint32_t avail = ((uint32_t)start_idx < total_recs)
                         ? (total_recs - (uint32_t)start_idx)
                         : 0U;
    uint32_t ret_n = (avail < (uint32_t)count) ? avail : (uint32_t)count;

    t3_log_rec_t recs[T3_LOG_READ_MAX_CNT];
    if (ret_n > 0U) {
        lfs_soff_t byte_off = (lfs_soff_t)((uint32_t)start_idx * 24U);
        if (lfs_file_seek(&fs->lfs, &f, byte_off, LFS_SEEK_SET) < 0) {
            (void)lfs_file_close(&fs->lfs, &f);
            return -200;
        }
        for (uint32_t i = 0U; i < ret_n; i++) {
            uint8_t raw24[24];
            lfs_ssize_t rrc = lfs_file_read(&fs->lfs, &f, raw24, 24U);
            if (rrc != 24 || t3_log_rec_deserialize(raw24, &recs[i]) != 0) {
                (void)lfs_file_close(&fs->lfs, &f);
                fs_emit_event(fs, T3_EVSEV_ERR, T3_EVSRC_SYS, "FS_ERR", -84, 6);
                return -200;
            }
        }
    }
    (void)lfs_file_close(&fs->lfs, &f);

    int w = snprintf(buf, cap, "%u,%u", (unsigned)ret_n, (unsigned)total_recs);
    if (w < 0 || (size_t)w >= cap) return -200;
    size_t pos = (size_t)w;

    for (uint32_t i = 0U; i < ret_n; i++) {
        char tbuf[24];
        if (t3_time_format_u64(recs[i].ts_ms, tbuf, sizeof(tbuf)) < 0) {
            return -200;
        }
        char cbuf[16];
        if (recs[i].flags & T3_LOG_FLAG_TEMP_VALID) {
            snprintf(cbuf, sizeof(cbuf), "%.1f", (double)recs[i].temp_deci_c / 10.0);
        } else {
            snprintf(cbuf, sizeof(cbuf), "9.91E37");
        }
        uint8_t synced = (recs[i].flags & T3_LOG_FLAG_SYNCED) ? 1U : 0U;
        int rw = snprintf(buf + pos, cap - pos,
                          ";%u,%s,%u,%.4f,%.4f,%.4f,%s",
                          (unsigned)((uint32_t)start_idx + i),
                          tbuf,
                          (unsigned)synced,
                          (double)recs[i].vbus_uv / 1e6,
                          (double)recs[i].ibus_ua / 1e6,
                          (double)recs[i].power_uw / 1e6,
                          cbuf);
        if (rw < 0 || pos + (size_t)rw >= cap) {
            return -200;
        }
        pos += (size_t)rw;
    }
    return 0;
}
