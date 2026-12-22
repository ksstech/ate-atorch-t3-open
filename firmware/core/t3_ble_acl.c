/*
 * ATORCH T3 Open Firmware — BLE Central Peer-MAC Allowlist (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_ble_acl.h"

#include <stdio.h>
#include <string.h>

static uint32_t acl_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0U; i < n; i++) {
        c ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(c & 1U));
            c = (c >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return c ^ 0xFFFFFFFFU;
}

static void acl_lock(const t3_ble_acl_t *acl)
{
    if (acl && acl->ops && acl->ops->lock) acl->ops->lock(acl->ops_ctx);
}

static void acl_unlock(const t3_ble_acl_t *acl)
{
    if (acl && acl->ops && acl->ops->unlock) acl->ops->unlock(acl->ops_ctx);
}

static int hex_nib(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    return -1;
}

int t3_ble_acl_parse_mac(const char *str, uint8_t out6[6])
{
    if (!str || !out6 || strlen(str) != 17U) return -1;
    for (size_t i = 0U; i < 6U; i++) {
        int hi = hex_nib(str[i * 3U]);
        int lo = hex_nib(str[i * 3U + 1U]);
        if (hi < 0 || lo < 0) return -1;
        if (i < 5U && str[i * 3U + 2U] != ':') return -1;
        out6[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

void t3_ble_acl_fmt_mac(const uint8_t mac6[6], char out18[18])
{
    snprintf(out18, 18U, "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)mac6[0], (unsigned)mac6[1], (unsigned)mac6[2],
             (unsigned)mac6[3], (unsigned)mac6[4], (unsigned)mac6[5]);
}

static int acl_contains(const t3_ble_acl_t *acl, const uint8_t mac6[6])
{
    for (uint8_t i = 0U; i < acl->count && i < T3_BLE_ACL_MAX_MACS; i++) {
        if (memcmp(acl->macs[i], mac6, 6U) == 0) return 1;
    }
    return 0;
}

static int acl_save(t3_ble_acl_t *acl)
{
    if (!acl || !acl->fs || !acl->fs->mounted) return 0;

    uint8_t rec[T3_BLE_ACL_REC_BYTES];
    memset(rec, 0, sizeof(rec));
    rec[0] = 'T'; rec[1] = '3'; rec[2] = 'B'; rec[3] = 'A';
    rec[4] = 1U;
    acl_lock(acl);
    rec[5] = acl->enabled ? 1U : 0U;
    rec[6] = acl->count;
    for (uint8_t i = 0U; i < acl->count && i < T3_BLE_ACL_MAX_MACS; i++) {
        memcpy(&rec[8U + (size_t)i * 6U], acl->macs[i], 6U);
    }
    acl_unlock(acl);

    uint32_t crc = acl_crc32(rec, 32U);
    rec[32] = (uint8_t)(crc & 0xFFU);
    rec[33] = (uint8_t)((crc >> 8) & 0xFFU);
    rec[34] = (uint8_t)((crc >> 16) & 0xFFU);
    rec[35] = (uint8_t)((crc >> 24) & 0xFFU);

    if (acl->fs->ops && acl->fs->ops->lock) acl->fs->ops->lock(acl->fs->ops_ctx);
    int err = lfs_mkdir(&acl->fs->lfs, T3_BLE_ACL_CFG_DIR);
    if (err != 0 && err != LFS_ERR_EXIST) {
        if (acl->fs->ops && acl->fs->ops->unlock) acl->fs->ops->unlock(acl->fs->ops_ctx);
        return -200;
    }
    lfs_file_t f;
    err = lfs_file_opencfg(&acl->fs->lfs, &f, T3_BLE_ACL_CFG_PATH,
                           LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &acl->fs->fcfg);
    if (err != 0) {
        if (acl->fs->ops && acl->fs->ops->unlock) acl->fs->ops->unlock(acl->fs->ops_ctx);
        return -200;
    }
    lfs_ssize_t wr = lfs_file_write(&acl->fs->lfs, &f, rec, sizeof(rec));
    int cerr = lfs_file_close(&acl->fs->lfs, &f);
    if (acl->fs->ops && acl->fs->ops->unlock) acl->fs->ops->unlock(acl->fs->ops_ctx);
    return (wr == (lfs_ssize_t)sizeof(rec) && cerr == 0) ? 0 : -200;
}

void t3_ble_acl_init(t3_ble_acl_t *acl, t3_fs_engine_t *fs,
                     const t3_ble_acl_ops_t *ops, void *ops_ctx)
{
    if (!acl) return;
    memset(acl, 0, sizeof(*acl));
    acl->fs = fs;
    acl->ops = ops;
    acl->ops_ctx = ops_ctx;
}

int t3_ble_acl_load(t3_ble_acl_t *acl)
{
    if (!acl || !acl->fs || !acl->fs->mounted) return -1;
    uint8_t rec[T3_BLE_ACL_REC_BYTES];
    if (acl->fs->ops && acl->fs->ops->lock) acl->fs->ops->lock(acl->fs->ops_ctx);
    lfs_file_t f;
    int err = lfs_file_opencfg(&acl->fs->lfs, &f, T3_BLE_ACL_CFG_PATH, LFS_O_RDONLY, &acl->fs->fcfg);
    if (err != 0) {
        if (acl->fs->ops && acl->fs->ops->unlock) acl->fs->ops->unlock(acl->fs->ops_ctx);
        return 0; /* Missing config -> default open */
    }
    lfs_ssize_t rd = lfs_file_read(&acl->fs->lfs, &f, rec, sizeof(rec));
    (void)lfs_file_close(&acl->fs->lfs, &f);
    if (acl->fs->ops && acl->fs->ops->unlock) acl->fs->ops->unlock(acl->fs->ops_ctx);

    if (rd != (lfs_ssize_t)sizeof(rec) ||
        rec[0] != 'T' || rec[1] != '3' || rec[2] != 'B' || rec[3] != 'A' ||
        rec[4] != 1U || rec[6] > T3_BLE_ACL_MAX_MACS) {
        return -1;
    }
    uint32_t stored = (uint32_t)rec[32] | ((uint32_t)rec[33] << 8) |
                      ((uint32_t)rec[34] << 16) | ((uint32_t)rec[35] << 24);
    if (acl_crc32(rec, 32U) != stored) {
        return -1;
    }

    acl_lock(acl);
    acl->count = rec[6];
    acl->enabled = (rec[5] && acl->count > 0U) ? 1U : 0U;
    for (uint8_t i = 0U; i < acl->count; i++) {
        memcpy(acl->macs[i], &rec[8U + (size_t)i * 6U], 6U);
    }
    acl_unlock(acl);
    return 0;
}

int t3_ble_acl_on_connect(t3_ble_acl_t *acl, uint8_t addr_type, const uint8_t peer_le6[6])
{
    if (!acl || !peer_le6) return 0;
    uint8_t be[6];
    for (int i = 0; i < 6; i++) {
        be[i] = peer_le6[5 - i];
    }
    int allowed = 1;
    acl_lock(acl);
    memcpy(acl->peer_mac, be, 6U);
    acl->peer_addr_type = addr_type;
    acl->peer_valid = 1U;
    if (acl->enabled && !acl_contains(acl, be)) {
        allowed = 0;
        acl->denied_cnt++;
    }
    acl_unlock(acl);
    return allowed ? 0 : -1;
}

void t3_ble_acl_on_disconnect(t3_ble_acl_t *acl)
{
    if (!acl) return;
    acl_lock(acl);
    acl->peer_valid = 0U;
    acl->peer_addr_type = 0U;
    memset(acl->peer_mac, 0, sizeof(acl->peer_mac));
    acl_unlock(acl);
}

int t3_ble_acl_get_peer(t3_ble_acl_t *acl, char *buf, size_t cap)
{
    if (!acl || !buf || cap == 0U) return -1;
    uint8_t valid = 0U, atype = 0U, mac[6];
    acl_lock(acl);
    valid = acl->peer_valid;
    atype = acl->peer_addr_type;
    memcpy(mac, acl->peer_mac, 6U);
    acl_unlock(acl);
    if (!valid) {
        snprintf(buf, cap, "\"NONE\",-1");
        return 0;
    }
    char mstr[18];
    t3_ble_acl_fmt_mac(mac, mstr);
    snprintf(buf, cap, "\"%s\",%u", mstr, (unsigned)atype);
    return 0;
}

int t3_ble_acl_get_status(t3_ble_acl_t *acl, char *buf, size_t cap)
{
    if (!acl || !buf || cap == 0U) return -1;
    uint8_t en = 0U, cnt = 0U, pv = 0U;
    uint32_t denied = 0U;
    uint8_t macs[T3_BLE_ACL_MAX_MACS][6];
    uint8_t pmac[6];
    acl_lock(acl);
    en = acl->enabled;
    cnt = acl->count;
    denied = acl->denied_cnt;
    pv = acl->peer_valid;
    memcpy(macs, acl->macs, sizeof(macs));
    memcpy(pmac, acl->peer_mac, 6U);
    acl_unlock(acl);

    char pstr[18] = "NONE";
    if (pv) t3_ble_acl_fmt_mac(pmac, pstr);

    char lstr[80];
    size_t lpos = 0U;
    lstr[0] = '\0';
    for (uint8_t i = 0U; i < cnt && i < T3_BLE_ACL_MAX_MACS; i++) {
        char mstr[18];
        t3_ble_acl_fmt_mac(macs[i], mstr);
        int w = snprintf(lstr + lpos, sizeof(lstr) - lpos, "%s%s", (i > 0U) ? ";" : "", mstr);
        if (w > 0 && lpos + (size_t)w < sizeof(lstr)) lpos += (size_t)w;
    }
    snprintf(buf, cap, "STATE=%u,COUNT=%u,DENIED=%lu,PEER=\"%s\",LIST=\"%s\"",
             (unsigned)en, (unsigned)cnt, (unsigned long)denied, pstr, lstr);
    return 0;
}

int t3_ble_acl_add(t3_ble_acl_t *acl, const char *arg)
{
    if (!acl || !arg || !arg[0]) return -224;
    uint8_t mac[6];
    if (strcmp(arg, "PEER") == 0 || strcmp(arg, "peer") == 0) {
        acl_lock(acl);
        uint8_t pv = acl->peer_valid;
        memcpy(mac, acl->peer_mac, 6U);
        acl_unlock(acl);
        if (!pv) return -224;
    } else if (t3_ble_acl_parse_mac(arg, mac) != 0) {
        return -224;
    }

    acl_lock(acl);
    if (acl_contains(acl, mac)) {
        acl_unlock(acl);
        return 0; /* Idempotent */
    }
    if (acl->count >= T3_BLE_ACL_MAX_MACS) {
        acl_unlock(acl);
        return -222;
    }
    memcpy(acl->macs[acl->count], mac, 6U);
    acl->count++;
    acl_unlock(acl);
    return acl_save(acl);
}

int t3_ble_acl_set_state(t3_ble_acl_t *acl, uint8_t enable)
{
    if (!acl) return -200;
    uint8_t want = enable ? 1U : 0U;
    acl_lock(acl);
    if (want) {
        if (acl->count == 0U) {
            acl_unlock(acl);
            return -221;
        }
        if (acl->peer_valid && !acl_contains(acl, acl->peer_mac)) {
            acl_unlock(acl);
            return -221; /* Prevent self-lockout over active BLE */
        }
    }
    acl->enabled = want;
    acl_unlock(acl);
    return acl_save(acl);
}

int t3_ble_acl_clear(t3_ble_acl_t *acl)
{
    if (!acl) return -200;
    acl_lock(acl);
    acl->enabled = 0U;
    acl->count = 0U;
    acl->denied_cnt = 0U;
    memset(acl->macs, 0, sizeof(acl->macs));
    acl_unlock(acl);
    if (acl->fs && acl->fs->mounted) {
        (void)t3_fs_delete(acl->fs, T3_BLE_ACL_CFG_PATH);
    }
    return 0;
}

uint8_t t3_ble_acl_is_enabled(t3_ble_acl_t *acl)
{
    if (!acl) return 0U;
    acl_lock(acl);
    uint8_t en = acl->enabled ? 1U : 0U;
    acl_unlock(acl);
    return en;
}
