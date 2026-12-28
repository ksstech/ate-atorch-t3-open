/*
 * ATORCH T3 Open Firmware — BLE NUS SCPI, Event Log & Audio Capture Transport
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_BLE_SCPI_H
#define T3_BLE_SCPI_H

#include <stdint.h>
#include "t3_meas.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize BLE SCPI transport and start the "t3_scpi" RTOS task. */
int t3_ble_scpi_start(void);

/* Thread-safe BLE link info query (for SYST:COMM:BLE:STAT? and UI). */
int t3_ble_scpi_get_link_info(t3_ble_link_info_t *out);

/* Hooks called by SDK ble_rcsp_server.c (from "btstack" task context). */
void t3_ble_scpi_on_connect(uint16_t con_handle);
int  t3_ble_scpi_on_connect_ex(uint16_t con_handle, uint8_t addr_type, const uint8_t peer_le6[6]);
void t3_ble_scpi_on_disconnect(void);
void t3_ble_scpi_on_mtu(uint16_t mtu);
void t3_ble_scpi_on_cccd(uint8_t enabled);
void t3_ble_scpi_on_log_cccd(uint8_t enabled);
void t3_ble_scpi_on_aud_cccd(uint8_t enabled);
void t3_ble_scpi_on_rx(const uint8_t *data, uint16_t len);
void t3_ble_scpi_on_can_send(void);

/* Wake t3_scpi priority-4 audio TX pump (safe from t3_audio). */
void    t3_ble_scpi_wake_tx(void);
uint8_t t3_ble_scpi_aud_ready(uint16_t *out_mtu);
void    t3_ble_scpi_quiesce_disconnect(uint32_t timeout_ms);

uint32_t t3_ble_scpi_get_rx_bytes(void);
uint32_t t3_ble_scpi_get_tx_bytes(void);
uint32_t t3_ble_scpi_static_ram_bytes(void);
/* P3 Step 0 (C7): sustained 6E400005 notify throughput benchmark. */
int     t3_ble_scpi_diag_aud_bench_start(uint16_t pkt_len, uint16_t dur_ms);
void    t3_ble_scpi_diag_aud_bench_abort(void);
int     t3_ble_scpi_diag_aud_bench_status(char *buf, size_t cap);
uint8_t t3_ble_scpi_diag_aud_bench_is_active(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_BLE_SCPI_H */
