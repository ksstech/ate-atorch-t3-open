/*
 * ATORCH T3 Open Firmware — Native SCPI Engine (built on ksstech/scpi)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#ifndef T3_SCPI_H
#define T3_SCPI_H

#include <stddef.h>
#include <stdint.h>

#include "scpi.h"
#include "t3_meas.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*t3_scpi_write_fn)(const void *data, int len, void *tx_ctx);

typedef struct {
    const char          *serial;      /* e.g. "000001" */
    const char          *fw_version;  /* e.g. "0.1.0-scpi" */
    uint8_t              num_chans;   /* 1..scpiCHAN_MAX (0 = 1) */
    const t3_meas_ops_t *meas_ops;
    void                *meas_ctx;
} t3_scpi_config_t;

typedef struct {
    scpi_t     ctx;
    scpi_asm_t line_asm;
} t3_scpi_chan_t;

/* Initialize global ksstech/scpi core and register the T3 command table.
 * Returns 0 on success, -1 on error.
 */
int t3_scpi_global_init(const t3_scpi_config_t *cfg);

/* Initialize a transport channel (BLE NUS, TCP, unit-test buffer). */
void t3_scpi_chan_init(t3_scpi_chan_t *ch, uint8_t chan_id,
                       t3_scpi_write_fn write_fn, void *tx_ctx);

/* Reset line assembler state on a channel (e.g. on BLE disconnect). */
void t3_scpi_chan_reset_rx(t3_scpi_chan_t *ch);

/* Feed raw bytes from a transport into the channel's line assembler and execute
 * complete lines via ksstech/scpi.
 */
void t3_scpi_chan_feed(t3_scpi_chan_t *ch, const uint8_t *data, size_t len);

/* Approximate static RAM footprint of the SCPI module + one channel context. */
uint32_t t3_scpi_static_ram_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_SCPI_H */
