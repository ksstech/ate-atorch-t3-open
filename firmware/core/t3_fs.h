/*
 * ATORCH T3 Open Firmware — 704 KiB LittleFS & Standalone Logger Engine (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Partition layout:
 *   - LittleFS region: 0x140000..0x1EFFFF (720,896 B = 704 KiB = 176 x 4 KiB blocks)
 *   - Zero heap (-DLFS_NO_MALLOC): static read/prog/file (256 B each) + lookahead (32 B)
 *   - Zero-jitter logging: t3_sampler stages 24 B binary records in a spinlocked 32-slot
 *     RAM ring; scpi_task flushes asynchronously to /log/meas.bin (and optional 16-slot
 *     mirrored event log lines to /log/events.csv).
 */
#ifndef T3_FS_H
#define T3_FS_H

#include <stddef.h>
#include <stdint.h>

#include "lfs.h"
#include "t3_evlog.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_FS_BASE_ADDR       0x00140000U
#define T3_FS_SIZE_BYTES      0x000B0000U /* 720,896 B = 704 KiB */
#define T3_FS_END_ADDR        0x001F0000U
#define T3_FS_BLOCK_SIZE      4096U
#define T3_FS_BLOCK_COUNT     176U
#define T3_FS_READ_SIZE       64U
#define T3_FS_PROG_SIZE       64U
#define T3_FS_CACHE_SIZE      256U
#define T3_FS_LOOKAHEAD_SIZE  32U
#define T3_FS_BLOCK_CYCLES    500
#define T3_FS_PATH_MAX        63U
#define T3_FS_HEX_MAX_LEN     96U

/* DATA:LOG configuration bounds & defaults */
#define T3_LOG_INT_MIN_MS     100U
#define T3_LOG_INT_MAX_MS     60000U
#define T3_LOG_INT_DEF_MS     1000U

#define T3_LOG_MAXSIZE_MIN_B  16384U
#define T3_LOG_MAXSIZE_MAX_B  655360U
#define T3_LOG_MAXSIZE_DEF_B  524288U

#define T3_LOG_EVENTS_MAX_B   65536U /* 64 KiB cap on /log/events.csv before rotation */
#define T3_LOG_FLUSH_BATCH    8U     /* flush when >= 8 records (192 B) queued */
#define T3_LOG_FLUSH_MS       2000U  /* or >= 2,000 ms since last flush */
#define T3_LOG_READ_MAX_CNT   3U     /* max records returned per DATA:LOG:READ? line */

#define T3_LOG_RING_CAP       32U
#define T3_LOG_EVRING_CAP     16U

/* t3_log_rec_t.flags bits */
#define T3_LOG_FLAG_SYNCED     (1U << 0)
#define T3_LOG_FLAG_INA_VALID  (1U << 1)
#define T3_LOG_FLAG_TEMP_VALID (1U << 2)
#define T3_LOG_FLAG_DIR_UNK    (1U << 3) /* board not detected: sign of ibus_ua is a guess */

typedef enum {
    T3_LOG_MODE_CIRC = 0,
    T3_LOG_MODE_STOP = 1
} t3_log_mode_t;

/* Exact 24-byte on-flash binary measurement log record (little-endian serialized). */
typedef struct {
    uint64_t ts_ms;       /* +0..7:   UTC epoch ms if (flags & 1), else uptime ms */
    int32_t  vbus_uv;     /* +8..11:  VBUS in microvolts */
    int32_t  ibus_ua;     /* +12..15: signed IBUS in microamps */
    uint32_t power_uw;    /* +16..19: power in microwatts */
    int16_t  temp_deci_c; /* +20..21: NTC temperature in 0.1 degC */
    uint8_t  flags;       /* +22:     T3_LOG_FLAG_* */
    uint8_t  crc8;        /* +23:     CRC-8 (poly 0x07, init 0x00) over bytes 0..22 */
} t3_log_rec_t;

typedef char t3_log_rec_size_check_t[(sizeof(t3_log_rec_t) == 24U) ? 1 : -1];

typedef struct {
    int  (*read)(void *ctx, uint32_t rel_off, uint8_t *buf, uint32_t len);
    int  (*prog)(void *ctx, uint32_t rel_off, const uint8_t *buf, uint32_t len);
    int  (*erase_4k)(void *ctx, uint32_t rel_off);
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void (*wake_flush)(void *ctx);
    void (*on_event)(void *ctx, uint8_t sev, uint8_t src, const char *tag, int32_t v1, int32_t v2);
} t3_fs_ops_t;

/* The staged update. The install reads its flash blocks directly, after the running firmware was erased. */
#define T3_FS_OTA_STAGE_PATH "/ota/stage.bin"

typedef struct {
    const t3_fs_ops_t     *ops;
    void                  *ops_ctx;
    lfs_t                  lfs;
    struct lfs_config      cfg;
    struct lfs_file_config fcfg;
    uint8_t                read_buf[T3_FS_CACHE_SIZE];
    uint8_t                prog_buf[T3_FS_CACHE_SIZE];
    uint8_t                file_buf[T3_FS_CACHE_SIZE];
    uint8_t                lookahead_buf[T3_FS_LOOKAHEAD_SIZE];
    uint8_t                mounted;
    uint8_t                ota_staged;     /* OTA in progress: keep T3_FS_OTA_STAGE_PATH, no format */

    /* Standalone logger configuration & status */
    volatile uint8_t       log_active;
    volatile uint8_t       log_mode;       /* T3_LOG_MODE_CIRC (0) or T3_LOG_MODE_STOP (1) */
    volatile uint8_t       events_enabled; /* 0 or 1 */
    volatile uint8_t       sample_arm;     /* 1 = capture immediately on next sampler tick */
    volatile uint32_t      interval_ms;    /* 100..60000 (def 1000) */
    uint32_t               max_size_b;     /* 16384..655360 (def 524288) */
    uint32_t               last_sample_ms;
    uint32_t               last_flush_ms;
    uint32_t               meas_bytes;     /* committed bytes in /log/meas.bin */
    uint32_t               events_bytes;   /* committed bytes in /log/events.csv */
    uint32_t               drops;          /* staging ring overflow drops */
    uint32_t               rotations;      /* /log/meas.bin -> /log/meas.old rotation count */

    /* Spinlocked 32-slot measurement staging ring (768 B) */
    t3_log_rec_t           meas_ring[T3_LOG_RING_CAP];
    uint32_t               meas_head;
    uint32_t               meas_tail;

    /* Spinlocked 16-slot event mirror ring (512 B) */
    t3_evlog_entry_t       ev_ring[T3_LOG_EVRING_CAP];
    uint32_t               ev_head;
    uint32_t               ev_tail;
} t3_fs_engine_t;

/* Relative offset range validators for [0 .. 0x000B0000) (0x140000..0x1EFFFF). */
static inline int t3_fs_rel_range_valid(uint32_t rel_off, uint32_t len)
{
    if (len == 0U || len > T3_FS_SIZE_BYTES || rel_off > (T3_FS_SIZE_BYTES - len)) {
        return 0;
    }
    return 1;
}

static inline int t3_fs_rel_erase_valid(uint32_t rel_off)
{
    return (rel_off < T3_FS_SIZE_BYTES && (rel_off & 0xFFFU) == 0U) ? 1 : 0;
}

/* SMBus / ITU CRC-8 (poly 0x07, init 0x00) over len bytes. */
uint8_t t3_log_crc8(const uint8_t *data, size_t len);
void    t3_log_rec_serialize(const t3_log_rec_t *rec, uint8_t out24[24]);
int     t3_log_rec_deserialize(const uint8_t in24[24], t3_log_rec_t *out);

/* Normalize path into out[64] (leading '/', no '..', no trailing '/', len 1..63).
 * Returns 0 on valid path, -224 on invalid path. */
int t3_fs_normalize_path(const char *in, char out[T3_FS_PATH_MAX + 1U]);

/* Engine lifecycle & MMEMory:* operations (serialize externally with OS_MUTEX on RTOS). */
void t3_fs_init(t3_fs_engine_t *fs, const t3_fs_ops_t *ops, void *ops_ctx);
int  t3_fs_boot_mount(t3_fs_engine_t *fs);
int  t3_fs_unmount(t3_fs_engine_t *fs);
int  t3_fs_format(t3_fs_engine_t *fs);
int  t3_fs_format_status(t3_fs_engine_t *fs, char *buf, size_t cap);
int  t3_fs_catalog(t3_fs_engine_t *fs, const char *dir, char *buf, size_t cap);
int  t3_fs_read_hex(t3_fs_engine_t *fs, const char *path, int32_t offset, int32_t len,
                    char *buf, size_t cap);
int  t3_fs_delete(t3_fs_engine_t *fs, const char *path);

/* Real-time zero-flash-I/O staging producers (safe from t3_sampler / t3_sampler_log_event). */
void t3_fs_sampler_tick(t3_fs_engine_t *fs, uint32_t now_raw_ms,
                        uint64_t ts_ms, uint8_t synced,
                        uint8_t ina_valid, int32_t vbus_uv, int32_t ibus_ua, int64_t power_uw,
                        uint8_t temp_valid, int16_t temp_deci_c, uint8_t dir_unk);
void t3_fs_stage_event(t3_fs_engine_t *fs, const t3_evlog_entry_t *ev);

/* Async & synchronous flush pump (runs on scpi_task, NEVER on t3_sampler). */
int  t3_fs_flush(t3_fs_engine_t *fs, uint32_t now_raw_ms, uint8_t force);

/* DATA:LOG:* configuration, control, status & readback. */
int  t3_fs_log_set_interval(t3_fs_engine_t *fs, int32_t interval_ms, uint8_t src);
uint32_t t3_fs_log_get_interval(const t3_fs_engine_t *fs);
int  t3_fs_log_set_mode(t3_fs_engine_t *fs, uint8_t mode, uint8_t src);
uint8_t t3_fs_log_get_mode(const t3_fs_engine_t *fs);
int  t3_fs_log_set_maxsize(t3_fs_engine_t *fs, int32_t max_size_b, uint8_t src);
uint32_t t3_fs_log_get_maxsize(const t3_fs_engine_t *fs);
int  t3_fs_log_set_events(t3_fs_engine_t *fs, uint8_t enable, uint8_t src);
uint8_t t3_fs_log_get_events(const t3_fs_engine_t *fs);

int  t3_fs_log_start(t3_fs_engine_t *fs, uint32_t now_raw_ms);
int  t3_fs_log_stop(t3_fs_engine_t *fs, uint32_t now_raw_ms, int32_t reason);
int  t3_fs_log_clear(t3_fs_engine_t *fs);
void t3_fs_log_on_rst(t3_fs_engine_t *fs, uint32_t now_raw_ms);
int  t3_fs_log_status(t3_fs_engine_t *fs, uint32_t now_raw_ms, char *buf, size_t cap);
int  t3_fs_log_read(t3_fs_engine_t *fs, uint32_t now_raw_ms,
                    int32_t start_idx, int32_t count, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_FS_H */
