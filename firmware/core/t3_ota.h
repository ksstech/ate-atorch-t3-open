/*
 * ATORCH T3 Open Firmware — Stage-Verify-Then-RAM-Commit SCPI OTA Engine (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Architecture:
 *   1. Stage T3O1 (64 B header + LZMA1 32 KiB-dict payload) into /ota/stage.bin in
 *      704 KiB LittleFS (0x140000..0x1EFFFF) via 240 B-safe BLE SCPI Base64 chunks.
 *   2. Pre-flight verify (VERify?) using temporary RAM0 malloc() workspace (0 B
 *      permanent .bss): validates T3O1 header, extracts physical NOR extents[] of
 *      the staged payload, re-reads raw NOR via extents[] to verify comp_crc32,
 *      and dry-runs the exact AT(.data_code) LZMA1 decompressor (app_len, app_crc32,
 *      app_dcrc1, dcrc0).
 *   3. Commit (COMMit): preserves running unit's OEM res blob (0xD320 B) into
 *      0x12A000..0x137FFF, builds scrambled 256 B app_area_head (VM = 0x8000),
 *      and enters AT(.data_code) SPI0 RAM commit with zero XIP references.
 */
#ifndef T3_OTA_H
#define T3_OTA_H

#include <stddef.h>
#include <stdint.h>

#include "t3_fs.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(T3_OTA_TARGET_AC707N)
#define T3_OTA_RAMCODE __attribute__((section(".volatile_ram_code"), noinline))
#else
#define T3_OTA_RAMCODE
#endif

#define T3_OTA_MAGIC_0          'T'
#define T3_OTA_MAGIC_1          '3'
#define T3_OTA_MAGIC_2          'O'
#define T3_OTA_MAGIC_3          '1'
#define T3_OTA_VERSION          1U
#define T3_OTA_CODEC_LZMA1      2U
#define T3_OTA_HDR_SIZE         64U

#define T3_OTA_SLOT_BASE        0x00005000U
#define T3_OTA_APP_HEAD_SIZE    0x00000100U
#define T3_OTA_SLOT_END         0x00138000U
#define T3_OTA_SLOT_MAX_SIZE    (T3_OTA_SLOT_END - T3_OTA_SLOT_BASE) /* 0x133000 = 1,257,472 B */
#define T3_OTA_RES_BACKUP_BASE  0x0012A000U
#define T3_OTA_RES_BACKUP_END   0x00138000U /* 14 x 4 KiB = 57,344 B */
#define T3_OTA_RES_MAX_SIZE     0x0000E000U /* 56 KiB ceiling for OEM res */
#define T3_OTA_APP_MAX_LEN      (T3_OTA_RES_BACKUP_BASE - T3_OTA_SLOT_BASE - T3_OTA_APP_HEAD_SIZE)
#define T3_OTA_VM_SIZE          0x00008000U /* 32 KiB */
#define T3_OTA_SCRAMBLE_KEY     0x8D07U

#define T3_OTA_STAGE_DIR        "/ota"
#define T3_OTA_STAGE_PATH       T3_FS_OTA_STAGE_PATH
#define T3_OTA_MAX_EXTENTS      184U
#define T3_OTA_LZMA_DICT_MAX    32768U
#define T3_OTA_LZMA_PROBS_MAX   (1846U + (768U << 3)) /* lc+lp <= 3 -> 7,990 uint16_t (15,980 B) */
#define T3_OTA_MAX_CHUNK_B      162U /* 216 Base64 chars -> <= 238 B SCPI line */

typedef enum {
    T3_OTA_IDLE       = 0,
    T3_OTA_STAGING    = 1,
    T3_OTA_VERIFIED   = 2,
    T3_OTA_COMMITTING = 3,
    T3_OTA_ERROR      = 4
} t3_ota_state_t;

typedef struct {
    uint32_t flash_addr; /* Absolute NOR address in [0x140000..0x1EFFFF] */
    uint32_t byte_len;   /* Contiguous payload bytes at flash_addr */
} t3_ota_extent_t;

typedef struct {
    uint8_t  magic[4];
    uint16_t version;
    uint16_t codec;
    uint32_t flags;
    uint32_t comp_len;
    uint32_t app_len;
    uint32_t comp_crc32;
    uint32_t app_crc32;
    uint16_t app_dcrc1;
    uint16_t reserved;
    char     chip[8];
    uint8_t  reserved2[20];
    uint32_t hdr_crc32;
} t3_ota_hdr_t;

typedef struct {
    uint32_t app_len;
    uint32_t app_crc32;
    uint16_t app_dcrc1;
    uint16_t app_dcrc0;
    uint32_t comp_len;
    uint32_t comp_crc32;
    uint32_t extent_cnt;
} t3_ota_verify_info_t;

typedef struct {
    int  (*read_raw)(void *ctx, uint32_t abs_addr, uint8_t *buf, uint32_t len);
    int  (*erase_4k)(void *ctx, uint32_t abs_addr);
    int  (*prog_page)(void *ctx, uint32_t abs_addr, const uint8_t *buf, uint32_t len);
    void (*wdt_pet)(void *ctx);
    void (*reboot)(void *ctx);
} t3_ota_ram_nor_t;

typedef struct {
    uint8_t          head_scrambled[T3_OTA_APP_HEAD_SIZE];
    uint8_t          old_head_probe[16]; /* Pre-erase sanity check of 0x005000..0x00500F */
    t3_ota_extent_t  extents[T3_OTA_MAX_EXTENTS];
    uint32_t         extent_cnt;
    uint32_t         comp_len;
    uint32_t         app_len;
    uint32_t         app_crc32;
    uint32_t         res_len;
    uint32_t         old_slot_end_4k;
    uint32_t         new_slot_end_4k;
    uint8_t         *dict_buf;    /* 32 KiB RAM0 workspace */
    uint16_t        *probs_buf;   /* <= 28,268 B RAM0 workspace */
    uint8_t          io_buf[256]; /* Raw NOR read buffer */
    uint8_t          page_buf[256];
} t3_ota_commit_plan_t;

typedef struct {
    int  (*raw_read)(void *ctx, uint32_t abs_addr, uint8_t *buf, uint32_t len);
    int  (*res_backup_erase_4k)(void *ctx, uint32_t abs_addr);
    int  (*res_backup_prog)(void *ctx, uint32_t abs_addr, const uint8_t *buf, uint32_t len);
    int  (*enter_ram_commit)(void *ctx, const t3_ota_commit_plan_t *plan);
    void (*stop_peripherals)(void *ctx);
    void (*paint_committing)(void *ctx);
    void (*hide_committing)(void *ctx);
    void (*delay_ms)(void *ctx, uint32_t ms);
    void (*fs_lock)(void *ctx);
    void (*fs_unlock)(void *ctx);
} t3_ota_ops_t;

typedef struct {
    t3_fs_engine_t      *fs;
    const t3_ota_ops_t  *ops;
    void                *ops_ctx;
    t3_ota_state_t       state;
    lfs_file_t           file;
    uint8_t              file_open;
    uint32_t             total_len;
    uint32_t             expected_file_crc32;
    uint32_t             written_bytes;
    uint32_t             running_crc32;
    uint32_t             seq_mismatches;
    uint32_t             comp_len;
    uint32_t             comp_crc32;
    uint32_t             app_len;
    uint32_t             app_crc32;
    uint16_t             app_dcrc1;
    uint16_t             app_dcrc0;
    uint8_t              dcrc0_valid;
    uint8_t              verified_head_tail[T3_OTA_APP_HEAD_SIZE - 0x20U];
    uint32_t             extent_cnt;
    t3_ota_extent_t      extents[T3_OTA_MAX_EXTENTS];
    char                 last_detail[64];
    volatile uint8_t     busy;          /* t3_ota_req_t: verify or install running */
    volatile uint8_t     pct;           /* progress of the verify step */
    volatile uint8_t     cancel;        /* set by another task: end a running verify soon */
    volatile uint8_t     fail;          /* t3_ota_req_t: step that failed, cleared by the next one */
    char                 fail_detail[32];
} t3_ota_t;

/* Steps of an update, as started from the update screen on the meter */
typedef enum { T3_OTA_REQ_NONE = 0, T3_OTA_REQ_VERIFY, T3_OTA_REQ_INSTALL, T3_OTA_REQ_CANCEL } t3_ota_req_t;

/* What the update screen shows */
typedef enum {
    T3_OTA_PH_NONE = 0,   /* no update: normal pages */
    T3_OTA_PH_UPLOAD,
    T3_OTA_PH_UPLOADED,   /* complete, not verified yet */
    T3_OTA_PH_VERIFY,
    T3_OTA_PH_READY,      /* verified, can be installed */
    T3_OTA_PH_INSTALL,
    T3_OTA_PH_FAILED
} t3_ota_phase_t;

typedef struct {
    uint8_t  phase;       /* t3_ota_phase_t */
    uint8_t  pct;         /* of the upload or verify step */
    uint8_t  fail;        /* t3_ota_req_t, NONE = the upload itself failed */
    uint32_t done_b;
    uint32_t total_b;
    char     detail[32];  /* reason of a failure */
} t3_ota_view_t;

void t3_ota_init(t3_ota_t *ota, t3_fs_engine_t *fs, const t3_ota_ops_t *ops, void *ops_ctx);
/* Lock-free: a verify holds the OTA mutex for many seconds. pending = step requested, not started yet. */
void t3_ota_get_view(const t3_ota_t *ota, uint8_t pending, t3_ota_view_t *out);
int  t3_ota_begin(t3_ota_t *ota, uint32_t total_len, uint32_t file_crc32, uint8_t clear_logs);
int  t3_ota_data(t3_ota_t *ota, uint32_t offset, const char *b64_str, size_t b64_len,
                 int *out_seq_mismatch);
int  t3_ota_pos(const t3_ota_t *ota, char *buf, size_t cap);
int  t3_ota_verify(t3_ota_t *ota, t3_ota_verify_info_t *out_info, char *detail, size_t dcap);
int  t3_ota_commit(t3_ota_t *ota);
int  t3_ota_abort(t3_ota_t *ota);
int  t3_ota_status(const t3_ota_t *ota, uint8_t armed, char *buf, size_t cap);

/* Pure-C99 AT(.data_code) RAM commit core (zero XIP references on target). */
int  T3_OTA_RAMCODE t3_ota_commit_core(t3_ota_commit_plan_t *plan, const t3_ota_ram_nor_t *nor);

#ifdef __cplusplus
}
#endif

#endif /* T3_OTA_H */
