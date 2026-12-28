/*
 * ATORCH T3 Open Firmware — Pure-C99 Accelerometer Attitude Engine (Zero SDK deps)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Measured SC7A20 axis ground truth in rot = 0 deg (reaction to gravity, mg):
 *   +X = screen RIGHT (ax ~ +1000 when right edge is up / HID left edge down, AUTO,90)
 *   +Y = USB-OUT / TOP (ay ~ +1030 when TOP/OUT end is up, AUTO,0)
 *   +Z = OUT of LCD   (az ~ +1074 flat screen up, -921 flat screen down)
 *
 * State struct is <= 36 B static RAM (0 B heap) so combined ATT RAM stays <= 64 B.
 */
#ifndef T3_ATT_H
#define T3_ATT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sentinel in roll_d10 when |pitch| > 80 deg (gimbal-lock roll mask -> "--.-deg") */
#define T3_ATT_ROLL_MASKED ((int16_t)-32768)

/* State flags bitmask */
#define T3_ATT_F_SEEDED      (1U << 0)
#define T3_ATT_F_VALID       (1U << 1)
#define T3_ATT_F_TARE_ACTIVE (1U << 2)
#define T3_ATT_F_MOTION      (1U << 3)
#define T3_ATT_F_ROLL_MASKED (1U << 4)
#define T3_ATT_F_LEVEL       (1U << 5)
#define T3_ATT_F_VIEW_ACTIVE (1U << 6)

/* Compact attitude engine state: 36 B exact (no heap). */
typedef struct {
    float    fx;              /* IIR filtered screen-local X (mg, + = screen LEFT) */
    float    fy;              /* IIR filtered screen-local Y (mg, + = screen TOP)  */
    float    fz;              /* IIR filtered screen-local Z (mg, + = screen OUT)  */
    int16_t  g0_x;            /* Q14 tared unit gravity vector X (16384 = 1.0)     */
    int16_t  g0_y;            /* Q14 tared unit gravity vector Y                   */
    int16_t  g0_z;            /* Q14 tared unit gravity vector Z                   */
    int16_t  tare_pitch_cdeg; /* tared pitch in 0.01 deg                           */
    int16_t  tare_roll_cdeg;  /* tared roll in 0.01 deg                            */
    int16_t  pitch_d10;       /* hysteresis-filtered displayed pitch in 0.1 deg    */
    int16_t  roll_d10;        /* displayed roll in 0.1 deg, or T3_ATT_ROLL_MASKED  */
    int16_t  tilt_d10;        /* displayed tilt in 0.1 deg (0..1800)               */
    uint16_t motion_ms;       /* consecutive ms with ||g| - 1000| > 100 mg         */
    uint16_t rot_deg;         /* active/locked screen rotation (0/90/180/270)      */
    uint16_t g_mag_mg;        /* filtered |g| magnitude in mg                      */
    uint8_t  flags;           /* T3_ATT_F_* bitmask                                */
    uint8_t  pad;
} t3_att_state_t;

/* Projected 3D orthographic T3 wireframe output (stack-only, 0 B static RAM). */
typedef struct {
    int16_t vx[8];        /* 8 box vertices: 0..3 = top (z=+hz), 4..7 = bottom (z=-hz)
                           *   0:(-hx,+hy,+hz) top-left-OUT  1:(+hx,+hy,+hz) top-right-OUT
                           *   2:(+hx,-hy,+hz) bot-right-IN  3:(-hx,-hy,+hz) bot-left-IN */
    int16_t vy[8];
    int16_t scr_x[4];     /* inset screen-area quad on top face */
    int16_t scr_y[4];
    int16_t in_lbl_x;     /* "IN" label anchor adjacent to USB-IN edge */
    int16_t in_lbl_y;
    uint8_t far_vtx;      /* index 0..7 of backmost vertex (its 3 incident edges are far) */
    uint8_t top_visible;  /* 1 if top (screen) face faces camera */
    uint8_t in_edge_a;    /* vertex index a of physical USB-IN edge on top face */
    uint8_t in_edge_b;    /* vertex index b of physical USB-IN edge on top face */
} t3_att_box3d_t;

/* Initialize attitude state (volatile: clears tare, motion, valid). */
void t3_att_init(t3_att_state_t *st);

/* Transform physical SC7A20 (ax, ay, az) into screen-local (sx, sy, sz) for rot_deg (0/90/180/270). */
void t3_att_transform_rot(int16_t ax, int16_t ay, int16_t az, uint16_t rot_deg,
                          int16_t *sx, int16_t *sy, int16_t *sz);

/* Feed one accelerometer sample (physical mg).
 * fast_mode != 0: 25 Hz PAGE_ATT mode (alpha = 0.30); fast_mode == 0: 5 Hz off-page (alpha = 0.80).
 */
void t3_att_update(t3_att_state_t *st, int16_t ax, int16_t ay, int16_t az,
                   uint16_t rot_deg, uint16_t dt_ms, uint8_t fast_mode);

/* Mark IMU unavailable (sets valid=0, clears level/motion). */
void t3_att_set_invalid(t3_att_state_t *st);

/* Capture current filtered attitude as volatile tare (REL). Returns 0 on success, -1 if !valid. */
int t3_att_zero(t3_att_state_t *st);

/* Clear volatile tare and immediately restore absolute displayed angles. */
void t3_att_zero_clear(t3_att_state_t *st);

/* Compute 2D reticle pip pixel coordinates (low side, clamped to 75 deg = max_r). */
void t3_att_pip_xy(const t3_att_state_t *st, int cx, int cy, int max_r,
                   int16_t *out_x, int16_t *out_y);

/* Phase 2e: 2D reticle ring marker cross centre on upper-right 45-deg diagonal. */
void t3_att_ring_marker_xy(int cx, int cy, int r, int16_t *mx, int16_t *my);

/* Phase 2e: framed tilt tag layout next to 2D pip ("38.1°", up to "180.0°"). */
typedef struct {
    char    text[8];  /* e.g. "38.1\xB0" */
    int16_t x0;       /* frame top-left X */
    int16_t y0;       /* frame top-left Y */
    int16_t w;        /* frame width = text_w + 4 */
    int16_t h;        /* frame height = 11 */
    int16_t cx;       /* clamped centre X (17..147) */
    int16_t cy;       /* clamped centre Y (48..188) */
    uint8_t visible;  /* 0 when LEVEL or NO IMU, else 1 */
    uint8_t inward;   /* 1 if flipped inward (> 58 px from reticle centre) */
} t3_att_tag_box_t;

int t3_att_tilt_tag_box(const t3_att_state_t *st, int cx, int cy, int px, int py,
                        t3_att_tag_box_t *out);

/* Project 52x64x14 T3 body wireframe orthographically (camera az -32 deg, el +24 deg). */
void t3_att_project_box3d(const t3_att_state_t *st, int cx, int cy, t3_att_box3d_t *out);

/* Return SCPI state token: "NOIMU" | "MOTION" | "LEVEL" | "TRACK". */
const char *t3_att_state_str(const t3_att_state_t *st);

/* v0.5.2 P4: 6-position SC7A20 accelerometer calibration (RAM-only, 24 B, 0 B heap).
 * cal = (raw - offset_mg) * gain; preserved across *RST, never written to flash >= 0x138000. */
#define T3_ATT_CAL_OFF_MIN_MG  (-250.0f)
#define T3_ATT_CAL_OFF_MAX_MG  (250.0f)
#define T3_ATT_CAL_GAIN_MIN    (0.850f)
#define T3_ATT_CAL_GAIN_MAX    (1.150f)

typedef struct {
    float ox;
    float oy;
    float oz;
    float gx;
    float gy;
    float gz;
} t3_att_cal_t;

void t3_att_cal_init(t3_att_cal_t *cal);
int  t3_att_cal_set(t3_att_cal_t *cal, float ox, float oy, float oz,
                    float gx, float gy, float gz);
void t3_att_apply_cal(const t3_att_cal_t *cal,
                      int16_t raw_x, int16_t raw_y, int16_t raw_z,
                      int16_t *cal_x, int16_t *cal_y, int16_t *cal_z);

#ifdef __cplusplus
}
#endif

#endif /* T3_ATT_H */
