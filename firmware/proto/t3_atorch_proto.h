/*
 * ATORCH T3 Open Firmware — Legacy ATorch 36-Byte Telemetry & 10-Byte RX Protocol
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Pure C99, zero SDK dependencies — host-testable.
 */
#ifndef T3_ATORCH_PROTO_H
#define T3_ATORCH_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "t3_meas.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_ATORCH_FRAME_LEN 36U
#define T3_ATORCH_CMD_LEN   10U

/* Encode a 36-byte ATorch USB-C meter telemetry frame matching the reference
 * Open-Atorch-T3 / stock layout (u16 hours at [23..24], mins [25], secs [26],
 * brightness [27], constants [28..29]=0x1388 & [32..33]=0x028A, checksum [35]).
 */
void t3_atorch_encode_frame(const t3_meas_snapshot_t *snap,
                            uint8_t backlight_pct,
                            uint8_t out[T3_ATORCH_FRAME_LEN]);

/* Validate a 10-byte ATorch RX command frame (header FF 55 11 03 + checksum
 * (sum(data[2..8]) & 0xFF) ^ 0x44 == data[9]).
 * Returns 0 on valid frame and writes command byte to *out_cmd; -1 otherwise.
 */
int t3_atorch_validate_rx_cmd(const uint8_t *data, size_t len, uint8_t *out_cmd);

#ifdef __cplusplus
}
#endif

#endif /* T3_ATORCH_PROTO_H */
