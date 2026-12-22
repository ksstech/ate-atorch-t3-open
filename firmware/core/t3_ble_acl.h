/*
 * ATORCH T3 Open Firmware — BLE Central Peer-MAC Allowlist (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_BLE_ACL_H
#define T3_BLE_ACL_H

#include <stddef.h>
#include <stdint.h>

#include "t3_fs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_BLE_ACL_MAX_MACS  4U
#define T3_BLE_ACL_CFG_DIR   "/cfg"
#define T3_BLE_ACL_CFG_PATH  "/cfg/ble_acl.bin"
#define T3_BLE_ACL_REC_BYTES 36U

typedef struct {
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void (*fs_lock)(void *ctx);
    void (*fs_unlock)(void *ctx);
} t3_ble_acl_ops_t;

typedef struct {
    t3_fs_engine_t         *fs;
    const t3_ble_acl_ops_t *ops;
    void                   *ops_ctx;
    uint8_t                 enabled;
    uint8_t                 count;
    uint8_t                 macs[T3_BLE_ACL_MAX_MACS][6]; /* Canonical AA:BB:CC:DD:EE:FF order */
    uint32_t                denied_cnt;
    uint8_t                 peer_valid;
    uint8_t                 peer_addr_type;
    uint8_t                 peer_mac[6];
} t3_ble_acl_t;

void t3_ble_acl_init(t3_ble_acl_t *acl, t3_fs_engine_t *fs,
                     const t3_ble_acl_ops_t *ops, void *ops_ctx);
int  t3_ble_acl_load(t3_ble_acl_t *acl);

/* Called on HCI_SUBEVENT_LE_CONNECTION_COMPLETE (peer_le6 is 6 B little-endian from HCI).
 * Returns 0 if allowed, -1 if denied (increments denied_cnt). */
int  t3_ble_acl_on_connect(t3_ble_acl_t *acl, uint8_t addr_type, const uint8_t peer_le6[6]);
void t3_ble_acl_on_disconnect(t3_ble_acl_t *acl);

int  t3_ble_acl_parse_mac(const char *str, uint8_t out6[6]);
void t3_ble_acl_fmt_mac(const uint8_t mac6[6], char out18[18]);

int  t3_ble_acl_get_peer(t3_ble_acl_t *acl, char *buf, size_t cap);
int  t3_ble_acl_get_status(t3_ble_acl_t *acl, char *buf, size_t cap);
int  t3_ble_acl_add(t3_ble_acl_t *acl, const char *arg);
int  t3_ble_acl_set_state(t3_ble_acl_t *acl, uint8_t enable);
int  t3_ble_acl_clear(t3_ble_acl_t *acl);
uint8_t t3_ble_acl_is_enabled(t3_ble_acl_t *acl);

#ifdef __cplusplus
}
#endif

#endif /* T3_BLE_ACL_H */
