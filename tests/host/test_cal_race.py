#!/usr/bin/env python3
"""Current direction changes: CAL:LOAD racing with the REVERSE card, and late board detection.

Compiles the real functions from firmware/core/t3_sampler.c with mock mutexes. While one task
runs, the other is started at every mutex call in turn, as soon as the mutexes are free.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import os
import pathlib
import re
import shlex
import subprocess
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CORE = REPO_ROOT / "firmware" / "core"
FUNCTIONS = (
    "static uint8_t i_reverse_locked(void)",
    "static void flip_current_locked(void)",
    "static uint8_t i_dir_locked(void)",
    "static void direction_sync_locked(uint8_t old_rev)",
    "static void sampler_set_board(uint8_t board, uint8_t is_retry)",
    "static void sampler_board_guard(uint32_t now_ms)",
    "static int sampler_nvcal_load_apply(void)",
    "static int ops_curr_rev_set(void *ctx, uint8_t mode)",
    "uint8_t t3_sampler_get_curr_rev_mode(void)",
    "void t3_sampler_cycle_curr_reverse_local(void)",
)

PRELUDE = r"""
#include <stdio.h>
#include <string.h>
#include "t3_evlog.h"
#include "t3_meas.h"
#include "t3_nvcal.h"
#include "graph_cascade.h"

typedef int OS_MUTEX;
static OS_MUTEX s_cfg_mutex, s_snap_mutex, s_graph_mutex;
static t3_nvcal_engine_t  s_nvcal;
static t3_att_cal_t       s_acc_cal;
static t3_ripple_cal_t    s_ripp_cal;
static t3_trim_cal_t      s_trim_cal;
static t3_meas_snapshot_t s_snap;
static uint8_t  s_i_rev_auto, s_board, s_cal_ram_mask;
static graph_cascade_t s_cas_pwr;
static uint8_t s_pwr_t1[64U * 4U];
static uint8_t s_pwr_e0[16U * 8U];
static t3_board_guard_t s_board_guard;
static t3_adv_state_t   s_adv;
static t3_popup_state_t s_popup;
static uint32_t         s_adv_seq;
static uint8_t t3_bsp_detect_board(void);
static int mock_adv_show(const t3_popup_state_t *pop, uint32_t now_ms) { (void)pop; (void)now_ms; return 0; }
#define t3_adv_show(adv, pop, text, dur, accent, now) mock_adv_show(pop, now)
static uint32_t s_cal_imu_ts, s_cal_ripp_ts, s_cal_trim_ts;

static int  g_calls, g_start_at, g_started, g_bad_lock;
static void (*g_other)(void);

/* Start the other task from call g_start_at on, once it can take both mutexes. */
static void maybe_switch(void)
{
    if (!g_started && g_calls >= g_start_at && !s_cfg_mutex && !s_snap_mutex && !s_graph_mutex) {
        g_started = 1;
        g_other();
    }
}
static int os_mutex_pend(OS_MUTEX *m, int timeout)
{
    (void)timeout;
    maybe_switch();
    if (*m || (m == &s_cfg_mutex && (s_snap_mutex || s_graph_mutex)) ||
        (m == &s_snap_mutex && s_graph_mutex)) g_bad_lock = 1; /* order: cfg -> snap -> graph */
    *m = 1;
    g_calls++;
    return 0;
}
static int os_mutex_post(OS_MUTEX *m)
{
    if (!*m) g_bad_lock = 1;
    *m = 0;
    g_calls++;
    maybe_switch();
    return 0;
}
static uint32_t cal_now_epoch_s(void) { return 1700000000U; }
static void t3_sampler_log_event(int sev, int src, const char *tag, int32_t a, int32_t b)
{ (void)sev; (void)src; (void)tag; (void)a; (void)b; }
#define t3_sampler_adv_show(...)  (0)
uint8_t t3_sampler_get_curr_rev_mode(void);
void t3_sampler_cycle_curr_reverse_local(void);
"""

MAIN = r"""
static uint8_t g_flash[0x200000 - 0x1F0000];
static int fl_read(void *c, uint32_t a, uint8_t *b, uint32_t n)
{ (void)c; memcpy(b, g_flash + (a - 0x1F0000U), n); return 0; }
static int fl_write(void *c, uint32_t a, const uint8_t *b, uint32_t n)
{ (void)c; for (uint32_t i = 0; i < n; i++) g_flash[a - 0x1F0000U + i] &= b[i]; return 0; }
static int fl_erase(void *c, uint32_t a)
{ (void)c; memset(g_flash + (a - 0x1F0000U), 0xFF, 4096U); return 0; }
static const t3_nvcal_ops_t k_ops = { .read = fl_read, .write = fl_write, .erase_4k = fl_erase };

static void task_load(void)  { (void)sampler_nvcal_load_apply(); }
static void task_cycle(void) { t3_sampler_cycle_curr_reverse_local(); }

static int run(const char *name, void (*first)(void), void (*other)(void))
{
    int fails = 0, ncalls = 0;
    for (int at = 0; at <= ncalls; at++) {
        memset(g_flash, 0xFF, sizeof(g_flash));
        memset(&s_snap, 0, sizeof(s_snap));
        t3_nvcal_init(&s_nvcal, &k_ops, NULL);
        g_started = 1; /* no switching during setup */
        if (t3_nvcal_save_i_rev_mode(&s_nvcal, T3_I_REV_AUTO, 1U) != 0) return 1;
        if (sampler_nvcal_load_apply() != 0) return 1;
        s_snap.ibus_ua = -1000000;

        g_calls = g_started = g_bad_lock = 0;
        g_start_at = at;
        g_other = other;
        first();
        ncalls = g_calls;
        if (!g_started) { g_started = 1; other(); }

        /* AUTO -> ON was saved, so either order must end with ON in RAM and on flash. */
        t3_att_cal_t imu; t3_ripple_cal_t ripp; t3_trim_cal_t trim;
        int rc = t3_nvcal_load(&s_nvcal, &imu, &ripp, &trim);
        if (rc != 0 || g_bad_lock || trim.i_rev_mode != T3_I_REV_ON ||
            s_trim_cal.i_rev_mode != T3_I_REV_ON || s_snap.ibus_ua != 1000000) {
            printf("%s, switch at call %d: flash=%u ram=%u ibus_ua=%ld bad_lock=%d\n", name, at,
                   (unsigned)trim.i_rev_mode, (unsigned)s_trim_cal.i_rev_mode,
                   (long)s_snap.ibus_ua, g_bad_lock);
            fails++;
        }
    }
    return fails;
}

/* A board detected late must not leave history recorded in the old direction. */
static int late_board(void)
{
    g_started = 1; /* no switching here */
    graph_cascade_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh = 2U; cfg.u8DerCh = 0U; cfg.u16ActiveRate_hz = 100U;
    cfg.u32T1Cap = 64U; cfg.pvT1Buf = s_pwr_t1;
    cfg.asCh[0] = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U, false, 0 };
    cfg.asCh[1] = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, false, 0 };
    cfg.u8NumTiers = 1U;
    cfg.asTiers[0] = (graph_tier_cfg_t){ 200U, 16U, graphENV_MINMAX, s_pwr_e0 };
    vGraphCascadeInit(&s_cas_pwr, &cfg);

    s_trim_cal.i_rev_mode = T3_I_REV_AUTO;
    s_board = T3_BOARD_UNKNOWN; s_i_rev_auto = 0U;
    s_snap.ibus_ua = -1000000;
    for (int i = 0; i < 60; i++) {
        int32_t raw[2] = { 5000, -1000 - i };
        vGraphCascadePush(&s_cas_pwr, raw);
    }
    sampler_set_board(T3_BOARD_BMP280, 0U);
    int bad = (s_snap.ibus_ua != 1000000);
    for (uint32_t i = 0U; i < 60U; i++) {
        int32_t out[2] = { 0, 0 };
        uint8_t m = 0U;
        if (!bGraphCascadeReadRaw(&s_cas_pwr, i, out, &m) || out[1] != (int32_t)(1000U + i)) bad = 1;
    }
    uint16_t cmin[2U * 16U], cmax[2U * 16U];
    uint8_t cval[16U];
    graph_val_cache_t cache;
    memset(&cache, 0, sizeof(cache));
    cache.u16Cols = 16U; cache.pu16Min = cmin; cache.pu16Max = cmax; cache.pu8ValidMask = cval;
    vGraphCascadeQueryWindow(&s_cas_pwr, 3200U, NULL, 0U, &cache);
    if (cache.ai32WinMin[1] != 1000 || cache.ai32WinMax[1] != 1059) bad = 1;
    if (bad) printf("late board detection left mixed directions\n");
    return bad;
}

/* The flag in the snapshot, which MEAS:CURR? uses, must follow every change without a new sample. */
static int g_probe_bad, g_probes;
static uint8_t g_probe_result;
static uint8_t t3_bsp_detect_board(void)
{
    g_probes++;
    if (s_snap.i_dir != T3_I_DIR_PENDING || i_dir_locked() != T3_I_DIR_PENDING) g_probe_bad = 1;
    return g_probe_result;
}

static int trust_flag(void)
{
    int bad = 0;
    g_started = 1;
    memset(&s_board_guard, 0, sizeof(s_board_guard));
    s_trim_cal.i_rev_mode = T3_I_REV_AUTO;
    sampler_set_board(T3_BOARD_UNKNOWN, 0U);
    bad |= (s_snap.i_dir != T3_I_DIR_PENDING) << 0;
    (void)ops_curr_rev_set(NULL, T3_I_REV_ON);
    bad |= (s_snap.i_dir != T3_I_DIR_OK) << 1;
    (void)ops_curr_rev_set(NULL, T3_I_REV_AUTO);
    bad |= (s_snap.i_dir != T3_I_DIR_PENDING) << 2;

    /* CAL:LOAD from fixed to AUTO */
    if (t3_nvcal_save_i_rev_mode(&s_nvcal, T3_I_REV_AUTO, 2U) != 0) return 1;
    (void)ops_curr_rev_set(NULL, T3_I_REV_OFF);
    if (sampler_nvcal_load_apply() != 0) return 1;
    bad |= (s_snap.i_dir != T3_I_DIR_PENDING) << 3;

    /* PENDING during every probe, FALLBACK right after the last one */
    g_probe_result = T3_BOARD_UNKNOWN;
    for (unsigned i = 0; i < T3_BOARD_RETRY_MAX; i++) sampler_board_guard(0U);
    bad |= (g_probe_bad || g_probes != (int)T3_BOARD_RETRY_MAX) << 4;
    bad |= (s_snap.i_dir != T3_I_DIR_FALLBACK) << 5;
    sampler_board_guard(0U);
    bad |= (g_probes != (int)T3_BOARD_RETRY_MAX || !s_board_guard.warned) << 6;

    /* The last probe succeeds */
    s_board_guard.tries = (uint8_t)(T3_BOARD_RETRY_MAX - 1U);
    sampler_set_board(T3_BOARD_UNKNOWN, 0U);
    g_probe_result = T3_BOARD_BMP280;
    sampler_board_guard(0U);
    bad |= (g_probe_bad || s_snap.i_dir != T3_I_DIR_OK || s_i_rev_auto != 1U) << 7;
    if (bad) printf("trust flag out of step: 0x%02x\n", (unsigned)bad);
    return bad ? 1 : 0;
}

int main(void)
{
    int fails = run("REVERSE during CAL:LOAD", task_load, task_cycle);
    fails += run("CAL:LOAD during REVERSE", task_cycle, task_load);
    fails += late_board();
    fails += trust_flag();
    return fails ? 1 : 0;
}
"""


def _extract(src: str, signature: str) -> str:
    match = re.search(re.escape(signature) + r"\n\{\n.*?\n\}\n", src, re.S)
    if match is None:
        raise AssertionError(f"not found in t3_sampler.c: {signature}")
    return match.group(0)


class CalLoadReverseRaceTest(unittest.TestCase):
    def test_every_switch_point(self) -> None:
        src = (CORE / "t3_sampler.c").read_text(encoding="utf-8")
        code = PRELUDE + "\n".join(_extract(src, sig) for sig in FUNCTIONS) + MAIN
        with tempfile.TemporaryDirectory() as tmp:
            c_file, exe = pathlib.Path(tmp, "race.c"), pathlib.Path(tmp, "race")
            c_file.write_text(code, encoding="utf-8")
            cmd = shlex.split(os.environ.get("CC", "cc")) + [
                "-std=c99", "-O1", "-Wall", "-Wextra", "-Werror",
                "-DGRAPH_CASCADE_CFG_I32=0", "-DGRAPH_CASCADE_CFG_AVG=0",
                f"-I{CORE}", f"-I{REPO_ROOT / 'vendor' / 'graphing'}", "-o", str(exe),
                str(c_file), str(CORE / "t3_nvcal.c"), str(CORE / "t3_att.c"),
                str(REPO_ROOT / "vendor" / "graphing" / "graph_cascade.c"), "-lm"]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(cc.returncode, 0, "\n" + cc.stderr)
            res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
        self.assertEqual(res.returncode, 0, "\n" + res.stdout + res.stderr)


if __name__ == "__main__":
    unittest.main()
