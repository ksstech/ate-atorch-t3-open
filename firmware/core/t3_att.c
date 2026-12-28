/*
 * ATORCH T3 Open Firmware — Pure-C99 Accelerometer Attitude Engine
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_att.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define ATT_RAD2DEG   57.2957795f
#define ATT_DEG2RAD   0.0174532925f
#define ATT_ALPHA_25  0.30f
#define ATT_ALPHA_5   0.80f
#define ATT_HYST_DEG  0.075f /* 0.05 deg hysteresis band centred on x.x5 boundary */
#define ATT_G_NOM      1000.0f
#define ATT_MOT_ERR    100.0f
#define ATT_MOT_MS     200U
#define ATT_MOT_CAP_MS 280U  /* <= 300 ms max clear time at dt=40 ms decay */
#define ATT_MAX_TILT   75.0f

/* Fixed camera constants: azimuth = -32 deg, elevation = +24 deg */
#define CAM_COS_AZ    0.8480481f  /* cos(-32 deg) */
#define CAM_SIN_AZ   -0.5299193f  /* sin(-32 deg) */
#define CAM_COS_EL    0.9135455f  /* cos(+24 deg) */
#define CAM_SIN_EL    0.4067366f  /* sin(+24 deg) */

static int16_t round_d10(float deg)
{
    float s = deg * 10.0f;
    int32_t v = (s >= 0.0f) ? (int32_t)(s + 0.5f) : (int32_t)(s - 0.5f);
    if (v > 32767) v = 32767;
    if (v < -32767) v = -32767;
    return (int16_t)v;
}

static int16_t hyst_d10(float deg, int16_t prev, uint8_t force)
{
    if (force || prev == T3_ATT_ROLL_MASKED) {
        return round_d10(deg);
    }
    float diff = deg - (float)prev * 0.1f;
    if (fabsf(diff) >= ATT_HYST_DEG) {
        return round_d10(deg);
    }
    return prev;
}

static float wrap180(float deg)
{
    while (deg > 180.0f)  deg -= 360.0f;
    while (deg <= -180.0f) deg += 360.0f;
    return deg;
}

static void compute_raw_angles(float fx, float fy, float fz,
                               float *pitch, float *roll, float *tilt, float *g_mag)
{
    float g_xy = sqrtf(fx * fx + fy * fy);
    float g_xz = sqrtf(fx * fx + fz * fz);
    float gm   = sqrtf(fx * fx + fy * fy + fz * fz);
    *g_mag = gm;
    if (gm < 1.0f) {
        *pitch = 0.0f;
        *roll  = 0.0f;
        *tilt  = 0.0f;
        return;
    }
    *pitch = atan2f(fy, g_xz) * ATT_RAD2DEG;
    *roll  = atan2f(-fx, fz) * ATT_RAD2DEG;
    *tilt  = atan2f(g_xy, fz) * ATT_RAD2DEG;
}

static void recompute_outputs(t3_att_state_t *st, uint8_t force_hyst)
{
    float raw_p = 0.0f, raw_r = 0.0f, raw_t = 0.0f, gm = 0.0f;
    compute_raw_angles(st->fx, st->fy, st->fz, &raw_p, &raw_r, &raw_t, &gm);

    uint32_t gm_u = (gm > 0.0f) ? (uint32_t)(gm + 0.5f) : 0U;
    if (gm_u > 65535U) gm_u = 65535U;
    st->g_mag_mg = (uint16_t)gm_u;

    uint8_t masked = (fabsf(raw_p) > 80.0f) ? 1U : 0U;
    float disp_p = raw_p;
    float disp_r = raw_r;
    float disp_t = raw_t;

    if (st->flags & T3_ATT_F_TARE_ACTIVE) {
        disp_p = raw_p - (float)st->tare_pitch_cdeg * 0.01f;
        if (disp_p > 180.0f)  disp_p = 180.0f;
        if (disp_p < -180.0f) disp_p = -180.0f;
        disp_r = wrap180(raw_r - (float)st->tare_roll_cdeg * 0.01f);

        /* Exact spherical relative tilt: atan2(|g_hat x g0|, g_hat . g0) */
        if (gm >= 1.0f) {
            float inv = 1.0f / gm;
            float gx = st->fx * inv, gy = st->fy * inv, gz = st->fz * inv;
            float g0x = (float)st->g0_x * (1.0f / 16384.0f);
            float g0y = (float)st->g0_y * (1.0f / 16384.0f);
            float g0z = (float)st->g0_z * (1.0f / 16384.0f);
            float cx = gy * g0z - gz * g0y;
            float cy = gz * g0x - gx * g0z;
            float cz = gx * g0y - gy * g0x;
            float cross_n = sqrtf(cx * cx + cy * cy + cz * cz);
            float dot_v   = gx * g0x + gy * g0y + gz * g0z;
            disp_t = atan2f(cross_n, dot_v) * ATT_RAD2DEG;
        } else {
            disp_t = 0.0f;
        }
    }

    st->pitch_d10 = hyst_d10(disp_p, st->pitch_d10, force_hyst);
    if (masked) {
        st->flags |= T3_ATT_F_ROLL_MASKED;
        st->roll_d10 = T3_ATT_ROLL_MASKED;
    } else {
        st->flags &= (uint8_t)~T3_ATT_F_ROLL_MASKED;
        st->roll_d10 = hyst_d10(disp_r, st->roll_d10, force_hyst);
    }
    st->tilt_d10 = hyst_d10(disp_t, st->tilt_d10, force_hyst);
    if (st->tilt_d10 < 0) st->tilt_d10 = 0;

    if ((st->flags & T3_ATT_F_VALID) && !(st->flags & T3_ATT_F_MOTION) && st->tilt_d10 < 10) {
        st->flags |= T3_ATT_F_LEVEL;
    } else {
        st->flags &= (uint8_t)~T3_ATT_F_LEVEL;
    }
}

void t3_att_init(t3_att_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
}

void t3_att_transform_rot(int16_t ax, int16_t ay, int16_t az, uint16_t rot_deg,
                          int16_t *sx, int16_t *sy, int16_t *sz)
{
    int32_t x = (int32_t)ax;
    int32_t y = (int32_t)ay;
    int32_t rx, ry;
    switch (rot_deg) {
    case 90U:  rx = -y; ry =  x; break;
    case 180U: rx = -x; ry = -y; break;
    case 270U: rx =  y; ry = -x; break;
    default:   rx =  x; ry =  y; break;
    }
    if (rx > 32767) rx = 32767;
    if (rx < -32768) rx = -32768;
    if (ry > 32767) ry = 32767;
    if (ry < -32768) ry = -32768;
    if (sx) *sx = (int16_t)rx;
    if (sy) *sy = (int16_t)ry;
    if (sz) *sz = az;
}

void t3_att_update(t3_att_state_t *st, int16_t ax, int16_t ay, int16_t az,
                   uint16_t rot_deg, uint16_t dt_ms, uint8_t fast_mode)
{
    if (!st) return;
    int16_t sx = 0, sy = 0, sz = 0;
    t3_att_transform_rot(ax, ay, az, rot_deg, &sx, &sy, &sz);

    uint8_t rot_changed = ((st->flags & T3_ATT_F_SEEDED) && (st->rot_deg != rot_deg)) ? 1U : 0U;
    uint8_t first       = (!(st->flags & T3_ATT_F_SEEDED) || rot_changed) ? 1U : 0U;

    if (first) {
        st->fx = (float)sx;
        st->fy = (float)sy;
        st->fz = (float)sz;
        st->rot_deg = rot_deg;
        st->flags |= T3_ATT_F_SEEDED;
        if (rot_changed) {
            /* Rotation frame changed: invalidate stale screen-frame tare */
            st->flags &= (uint8_t)~T3_ATT_F_TARE_ACTIVE;
            st->g0_x = st->g0_y = st->g0_z = 0;
            st->tare_pitch_cdeg = st->tare_roll_cdeg = 0;
        }
    } else {
        float alpha = fast_mode ? ATT_ALPHA_25 : ATT_ALPHA_5;
        st->fx += alpha * ((float)sx - st->fx);
        st->fy += alpha * ((float)sy - st->fy);
        st->fz += alpha * ((float)sz - st->fz);
    }

    st->flags |= T3_ATT_F_VALID;

    /* Motion detector: unfiltered |raw_g| deviates > 100 mg from 1000 mg.
     * Accumulate dt_ms (cap 280 ms, trip > 200 ms); decay by dt_ms on calm
     * samples and clear T3_ATT_F_MOTION when accumulator reaches 0 (<= 280 ms). */
    float rx = (float)sx, ry = (float)sy, rz = (float)sz;
    float raw_gm = sqrtf(rx * rx + ry * ry + rz * rz);
    if (fabsf(raw_gm - ATT_G_NOM) > ATT_MOT_ERR) {
        uint32_t acc = (uint32_t)st->motion_ms + (uint32_t)dt_ms;
        if (acc > ATT_MOT_CAP_MS) acc = ATT_MOT_CAP_MS;
        st->motion_ms = (uint16_t)acc;
        if (st->motion_ms > ATT_MOT_MS) {
            st->flags |= T3_ATT_F_MOTION;
        }
    } else {
        if (st->motion_ms > dt_ms) {
            st->motion_ms = (uint16_t)(st->motion_ms - dt_ms);
        } else {
            st->motion_ms = 0U;
            st->flags &= (uint8_t)~T3_ATT_F_MOTION;
        }
    }

    recompute_outputs(st, first);
}

void t3_att_set_invalid(t3_att_state_t *st)
{
    if (!st) return;
    st->flags &= (uint8_t)~(T3_ATT_F_VALID | T3_ATT_F_MOTION | T3_ATT_F_LEVEL);
    st->motion_ms = 0U;
}

int t3_att_zero(t3_att_state_t *st)
{
    if (!st || !(st->flags & T3_ATT_F_VALID)) {
        return -1;
    }
    float raw_p = 0.0f, raw_r = 0.0f, raw_t = 0.0f, gm = 0.0f;
    compute_raw_angles(st->fx, st->fy, st->fz, &raw_p, &raw_r, &raw_t, &gm);
    if (gm < 1.0f) {
        return -1;
    }
    float inv = 16384.0f / gm;
    int32_t qx = (int32_t)((st->fx * inv) + ((st->fx >= 0.0f) ? 0.5f : -0.5f));
    int32_t qy = (int32_t)((st->fy * inv) + ((st->fy >= 0.0f) ? 0.5f : -0.5f));
    int32_t qz = (int32_t)((st->fz * inv) + ((st->fz >= 0.0f) ? 0.5f : -0.5f));
    if (qx > 16384) qx = 16384;
    if (qx < -16384) qx = -16384;
    if (qy > 16384) qy = 16384;
    if (qy < -16384) qy = -16384;
    if (qz > 16384) qz = 16384;
    if (qz < -16384) qz = -16384;

    st->g0_x = (int16_t)qx;
    st->g0_y = (int16_t)qy;
    st->g0_z = (int16_t)qz;

    float pc = raw_p * 100.0f;
    float rc = raw_r * 100.0f;
    st->tare_pitch_cdeg = (int16_t)((pc >= 0.0f) ? (pc + 0.5f) : (pc - 0.5f));
    st->tare_roll_cdeg  = (int16_t)((rc >= 0.0f) ? (rc + 0.5f) : (rc - 0.5f));
    st->flags |= T3_ATT_F_TARE_ACTIVE;
    recompute_outputs(st, 1U);
    return 0;
}

void t3_att_zero_clear(t3_att_state_t *st)
{
    if (!st) return;
    st->flags &= (uint8_t)~T3_ATT_F_TARE_ACTIVE;
    st->g0_x = st->g0_y = st->g0_z = 0;
    st->tare_pitch_cdeg = st->tare_roll_cdeg = 0;
    if (st->flags & T3_ATT_F_VALID) {
        recompute_outputs(st, 1U);
    }
}

void t3_att_pip_xy(const t3_att_state_t *st, int cx, int cy, int max_r,
                   int16_t *out_x, int16_t *out_y)
{
    if (!out_x || !out_y) return;
    *out_x = (int16_t)cx;
    *out_y = (int16_t)cy;
    if (!st || !(st->flags & T3_ATT_F_VALID) || max_r <= 0) {
        return;
    }

    float tilt_deg = (float)st->tilt_d10 * 0.1f;
    if (tilt_deg <= 0.01f) {
        return;
    }
    float clamped = (tilt_deg > ATT_MAX_TILT) ? ATT_MAX_TILT : tilt_deg;
    float r_px = (clamped * (float)max_r) / ATT_MAX_TILT;

    float dir_x = 0.0f, dir_y = 0.0f;
    if (st->flags & T3_ATT_F_TARE_ACTIVE) {
        /* Consistent with physical untared signs (+X=screen RIGHT, +Y=screen TOP):
         * +rel_pitch (top raised) -> +dy (down toward OUT);
         * +rel_roll  (left raised / right lowered) -> +dx (right);
         * -rel_roll  (right raised / left lowered) -> -dx (left). */
        float dx_d = (st->roll_d10 == T3_ATT_ROLL_MASKED) ? 0.0f : ((float)st->roll_d10 * 0.1f);
        float dy_d = (float)st->pitch_d10 * 0.1f;
        float h = sqrtf(dx_d * dx_d + dy_d * dy_d);
        if (h < 1e-4f) {
            return;
        }
        dir_x = dx_d / h;
        dir_y = dy_d / h;
    } else {
        /* Untared (+X=screen RIGHT, +Y=screen TOP):
         * -fx (left edge down / right up -> fx>0 -> -dx LEFT);
         * +fy (top edge up / bottom down -> fy>0 -> +dy DOWN). */
        float g_xy = sqrtf(st->fx * st->fx + st->fy * st->fy);
        if (g_xy < 1e-4f) {
            return;
        }
        dir_x = -st->fx / g_xy;
        dir_y =  st->fy / g_xy;
    }

    float px = (float)cx + r_px * dir_x;
    float py = (float)cy + r_px * dir_y;
    *out_x = (int16_t)((px >= 0.0f) ? (px + 0.5f) : (px - 0.5f));
    *out_y = (int16_t)((py >= 0.0f) ? (py + 0.5f) : (py - 0.5f));
}

void t3_att_ring_marker_xy(int cx, int cy, int r, int16_t *mx, int16_t *my)
{
    float d = (float)r * 0.70710678f;
    int16_t di = (int16_t)(d + 0.5f);
    if (mx) *mx = (int16_t)(cx + di);
    if (my) *my = (int16_t)(cy - di);
}

int t3_att_tilt_tag_box(const t3_att_state_t *st, int cx, int cy, int px, int py,
                        t3_att_tag_box_t *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!st || !(st->flags & T3_ATT_F_VALID) || (st->flags & T3_ATT_F_LEVEL)) {
        return 0;
    }

    int16_t t10 = st->tilt_d10;
    if (t10 < 0) t10 = 0;
    if (t10 > 1800) t10 = 1800;
    int len = snprintf(out->text, sizeof(out->text), "%d.%d\xB0",
                       (int)(t10 / 10), (int)(t10 % 10));
    if (len < 1) return 0;

    int text_w = len * 6 - 1;
    int bw = text_w + 4;
    int bh = 11;

    float dx = (float)(px - cx);
    float dy = (float)(py - cy);
    float dist = sqrtf(dx * dx + dy * dy);
    float ux = 0.0f, uy = -1.0f;
    if (dist >= 0.5f) {
        ux = dx / dist;
        uy = dy / dist;
    }

    float tx = (float)px + 20.0f * ux;
    float ty = (float)py + 14.0f * uy;
    float cdx = tx - (float)cx;
    float cdy = ty - (float)cy;
    uint8_t inward = 0U;
    if (cdx * cdx + cdy * cdy > 58.0f * 58.0f) {
        tx = (float)px - 20.0f * ux;
        ty = (float)py - 14.0f * uy;
        inward = 1U;
    }

    int tcx = (int)((tx >= 0.0f) ? (tx + 0.5f) : (tx - 0.5f));
    int tcy = (int)((ty >= 0.0f) ? (ty + 0.5f) : (ty - 0.5f));
    if (tcx < 17)  tcx = 17;
    if (tcx > 147) tcx = 147;
    if (tcy < 48)  tcy = 48;
    if (tcy > 188) tcy = 188;

    int x0 = tcx - bw / 2;
    int y0 = tcy - bh / 2;
    if (x0 < 1) x0 = 1;
    if (x0 + bw > 159) x0 = 159 - bw;

    out->x0      = (int16_t)x0;
    out->y0      = (int16_t)y0;
    out->w       = (int16_t)bw;
    out->h       = (int16_t)bh;
    out->cx      = (int16_t)tcx;
    out->cy      = (int16_t)tcy;
    out->visible = 1U;
    out->inward  = inward;
    return 1;
}

static void proj_pt(float x, float y, float z, int cx, int cy,
                    float cp, float sp, float cr, float sr,
                    int16_t *ox, int16_t *oy, float *oz_cam)
{
    /* Body coordinates: +x = screen RIGHT, +y = screen TOP (OUT in 0 deg), +z = OUT of screen.
     * Positive pitch raises +y (top/OUT); positive roll lowers -x (left) / raises +x (right). */
    /* 1. Roll about Y axis: roll < 0 raises +x (right edge), roll > 0 lowers +x (right edge) */
    float x1 = x * cr + z * sr;
    float y1 = y;
    float z1 = -x * sr + z * cr;
    /* 2. Pitch about X axis: pitch > 0 raises +y (top/IN edge) */
    float x2 = x1;
    float y2 = y1 * cp - z1 * sp;
    float z2 = y1 * sp + z1 * cp;
    /* 3. Camera azimuth (-32 deg about Z) */
    float x3 = x2 * CAM_COS_AZ - y2 * CAM_SIN_AZ;
    float y3 = x2 * CAM_SIN_AZ + y2 * CAM_COS_AZ;
    float z3 = z2;
    /* 4. Camera elevation (+24 deg, viewer at -Y/+Z): both +z and +y project UP (-scr_y) */
    float scr_x = (float)cx + x3;
    float scr_y = (float)cy - (z3 * CAM_COS_EL + y3 * CAM_SIN_EL);
    /* Camera depth (larger = closer to viewer at -Y, +Z) */
    float depth = -y3 * CAM_COS_EL + z3 * CAM_SIN_EL;

    *ox = (int16_t)((scr_x >= 0.0f) ? (scr_x + 0.5f) : (scr_x - 0.5f));
    *oy = (int16_t)((scr_y >= 0.0f) ? (scr_y + 0.5f) : (scr_y - 0.5f));
    if (oz_cam) *oz_cam = depth;
}

/* Compact range-reduced sin/cos (max error < 1.6e-4 on [-pi, pi]) so 3D wireframe
 * projection never pulls in libm's ~2.5 KB __kernel_rem_pio2f / sf_sin / sf_cos. */
static float att_sin_rad(float x)
{
    const float PI = 3.14159265f;
    const float HPI = 1.57079633f;
    while (x >  PI) x -= 2.0f * PI;
    while (x < -PI) x += 2.0f * PI;
    if (x >  HPI) x =  PI - x;
    if (x < -HPI) x = -PI - x;
    float x2 = x * x;
    return x * (1.0f - x2 * (0.16666667f - x2 * (0.00833333f - x2 * 0.00019841f)));
}

static float att_cos_rad(float x)
{
    return att_sin_rad(x + 1.57079633f);
}

void t3_att_project_box3d(const t3_att_state_t *st, int cx, int cy, t3_att_box3d_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    float p_rad = 0.0f, r_rad = 0.0f;
    uint16_t rot = 0U;
    if (st && (st->flags & T3_ATT_F_VALID)) {
        p_rad = ((float)st->pitch_d10 * 0.1f) * ATT_DEG2RAD;
        if (st->roll_d10 != T3_ATT_ROLL_MASKED) {
            r_rad = ((float)st->roll_d10 * 0.1f) * ATT_DEG2RAD;
        }
        rot = st->rot_deg;
    }

    float cp = att_cos_rad(p_rad), sp = att_sin_rad(p_rad);
    float cr = att_cos_rad(r_rad), sr = att_sin_rad(r_rad);

    /* Box dimensions: 52 x 64 x 14 logical px (swap X/Y extents in 90/270 deg) */
    float hx = (rot == 90U || rot == 270U) ? 32.0f : 26.0f;
    float hy = (rot == 90U || rot == 270U) ? 26.0f : 32.0f;
    const float hz = 7.0f;

    static const int8_t v_sgn[8][3] = {
        { -1, +1, +1 }, { +1, +1, +1 }, { +1, -1, +1 }, { -1, -1, +1 },
        { -1, +1, -1 }, { +1, +1, -1 }, { +1, -1, -1 }, { -1, -1, -1 },
    };

    float min_depth = 1e9f;
    uint8_t far_idx = 0U;
    for (uint8_t i = 0U; i < 8U; i++) {
        float d = 0.0f;
        proj_pt((float)v_sgn[i][0] * hx, (float)v_sgn[i][1] * hy, (float)v_sgn[i][2] * hz,
                cx, cy, cp, sp, cr, sr, &out->vx[i], &out->vy[i], &d);
        if (d < min_depth) {
            min_depth = d;
            far_idx = i;
        }
    }
    out->far_vtx = far_idx;

    /* Inset screen quad (78% of top face) */
    for (uint8_t i = 0U; i < 4U; i++) {
        proj_pt((float)v_sgn[i][0] * (hx * 0.78f), (float)v_sgn[i][1] * (hy * 0.78f), hz,
                cx, cy, cp, sp, cr, sr, &out->scr_x[i], &out->scr_y[i], NULL);
    }

    /* 2D signed cross product of top face (0->1 x 0->3) determines camera-facing visibility.
     * In screen coords (+X right, +Y down), flat z=+hz has 0->1 (+x), 0->3 (+y) -> cross > 0. */
    int32_t e1x = (int32_t)out->vx[1] - (int32_t)out->vx[0];
    int32_t e1y = (int32_t)out->vy[1] - (int32_t)out->vy[0];
    int32_t e2x = (int32_t)out->vx[3] - (int32_t)out->vx[0];
    int32_t e2y = (int32_t)out->vy[3] - (int32_t)out->vy[0];
    out->top_visible = ((e1x * e2y - e1y * e2x) > 0) ? 1U : 0U;

    /* USB-IN edge (bottom/female) on top face according to locked rotation (90 CW puts IN at RIGHT, 270 at LEFT) */
    float lx = 0.0f, ly = 0.0f;
    switch (rot) {
    case 90U:  out->in_edge_a = 1U; out->in_edge_b = 2U; lx =  hx + 9.0f; ly =  0.0f; break;
    case 180U: out->in_edge_a = 0U; out->in_edge_b = 1U; lx =  0.0f;      ly =  hy + 9.0f; break;
    case 270U: out->in_edge_a = 3U; out->in_edge_b = 0U; lx = -hx - 9.0f; ly =  0.0f; break;
    default:   out->in_edge_a = 2U; out->in_edge_b = 3U; lx =  0.0f;      ly = -hy - 9.0f; break;
    }
    proj_pt(lx, ly, hz, cx, cy, cp, sp, cr, sr, &out->in_lbl_x, &out->in_lbl_y, NULL);
}

const char *t3_att_state_str(const t3_att_state_t *st)
{
    if (!st || !(st->flags & T3_ATT_F_VALID)) return "NOIMU";
    if (st->flags & T3_ATT_F_MOTION)          return "MOTION";
    if (st->flags & T3_ATT_F_LEVEL)           return "LEVEL";
    return "TRACK";
}

void t3_att_cal_init(t3_att_cal_t *cal)
{
    if (!cal) return;
    cal->ox = 0.0f;
    cal->oy = 0.0f;
    cal->oz = 0.0f;
    cal->gx = 1.0f;
    cal->gy = 1.0f;
    cal->gz = 1.0f;
}

static int att_cal_in_range(float v, float lo, float hi)
{
    /* Rejects NaN, Inf, and out-of-range values without relying on -ffinite-math */
    return (v >= lo && v <= hi) ? 1 : 0;
}

int t3_att_cal_set(t3_att_cal_t *cal, float ox, float oy, float oz,
                   float gx, float gy, float gz)
{
    if (!cal) return -200;
    if (!att_cal_in_range(ox, T3_ATT_CAL_OFF_MIN_MG, T3_ATT_CAL_OFF_MAX_MG) ||
        !att_cal_in_range(oy, T3_ATT_CAL_OFF_MIN_MG, T3_ATT_CAL_OFF_MAX_MG) ||
        !att_cal_in_range(oz, T3_ATT_CAL_OFF_MIN_MG, T3_ATT_CAL_OFF_MAX_MG) ||
        !att_cal_in_range(gx, T3_ATT_CAL_GAIN_MIN,   T3_ATT_CAL_GAIN_MAX)   ||
        !att_cal_in_range(gy, T3_ATT_CAL_GAIN_MIN,   T3_ATT_CAL_GAIN_MAX)   ||
        !att_cal_in_range(gz, T3_ATT_CAL_GAIN_MIN,   T3_ATT_CAL_GAIN_MAX)) {
        return -222;
    }
    cal->ox = ox;
    cal->oy = oy;
    cal->oz = oz;
    cal->gx = gx;
    cal->gy = gy;
    cal->gz = gz;
    return 0;
}

static int16_t att_cal_axis(int16_t raw, float off, float gain)
{
    float v = ((float)raw - off) * gain;
    int32_t i = (v >= 0.0f) ? (int32_t)(v + 0.5f) : (int32_t)(v - 0.5f);
    if (i > 32767)  i = 32767;
    if (i < -32768) i = -32768;
    return (int16_t)i;
}

void t3_att_apply_cal(const t3_att_cal_t *cal,
                      int16_t raw_x, int16_t raw_y, int16_t raw_z,
                      int16_t *cal_x, int16_t *cal_y, int16_t *cal_z)
{
    int16_t cx = raw_x, cy = raw_y, cz = raw_z;
    if (cal) {
        cx = att_cal_axis(raw_x, cal->ox, cal->gx);
        cy = att_cal_axis(raw_y, cal->oy, cal->gy);
        cz = att_cal_axis(raw_z, cal->oz, cal->gz);
    }
    if (cal_x) *cal_x = cx;
    if (cal_y) *cal_y = cy;
    if (cal_z) *cal_z = cz;
}
