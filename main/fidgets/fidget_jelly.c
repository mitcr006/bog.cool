/* 24. Jelly Blob — 20-vertex spring-mass wobbly jelly you poke, stretch & squish */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define JELLY_N      20
#define JELLY_BASE_R 112.0f

static struct {
    float x[JELLY_N], y[JELLY_N];
    float vx[JELLY_N], vy[JELLY_N];
    float cx, cy, cvx, cvy;
    int grabbed;
    float hue;
    float blop_cd;
} s;

static void jelly_create(void)
{
    memset(&s, 0, sizeof(s));
    s.cx = GFX_CX;
    s.cy = GFX_CY;
    s.grabbed = -1;
    s.hue = 330.0f;
    for (int i = 0; i < JELLY_N; i++) {
        float a = (float)i * (2.0f * M_PI / (float)JELLY_N);
        s.x[i] = s.cx + cosf(a) * JELLY_BASE_R;
        s.y[i] = s.cy + sinf(a) * JELLY_BASE_R;
    }
}

static void jelly_tick(float dt, const bog_input_t *in)
{
    if (s.blop_cd > 0.0f) s.blop_cd -= dt;

    if (in->shake_event) {
        for (int i = 0; i < JELLY_N; i++) {
            float a = (float)i * (2.0f * M_PI / (float)JELLY_N);
            s.vx[i] += cosf(a * 3.0f) * 320.0f;
            s.vy[i] += sinf(a * 2.0f) * 320.0f;
        }
        s.hue = fmodf(s.hue + 55.0f, 360.0f);
        audio_play_sfx(SFX_BOING, 0.90f, 0.85f);
    }

    if (in->touch_just_pressed) {
        float best = 95.0f;
        s.grabbed = -1;
        for (int i = 0; i < JELLY_N; i++) {
            float d = hypotf(in->touch_x - s.x[i], in->touch_y - s.y[i]);
            if (d < best) { best = d; s.grabbed = i; }
        }
        if (s.grabbed >= 0) {
            audio_play_sfx(SFX_POP, 0.72f, 0.70f);
        } else {
            /* Poke center squish */
            for (int i = 0; i < JELLY_N; i++) {
                float dx = s.x[i] - in->touch_x, dy = s.y[i] - in->touch_y;
                float d = hypotf(dx, dy) + 10.0f;
                if (d < 150.0f) {
                    s.vx[i] += (dx / d) * 340.0f;
                    s.vy[i] += (dy / d) * 340.0f;
                }
            }
            audio_play_sfx(SFX_BOING, 0.82f, 0.75f);
        }
    }

    if (s.grabbed >= 0 && in->touch_down) {
        int g0 = s.grabbed;
        int gm = (g0 + JELLY_N - 1) % JELLY_N;
        int gp = (g0 + 1) % JELLY_N;
        s.x[g0] += (in->touch_x - s.x[g0]) * 0.55f;
        s.y[g0] += (in->touch_y - s.y[g0]) * 0.55f;
        s.vx[g0] = s.vy[g0] = 0.0f;
        /* Pull immediate neighbours gently */
        s.vx[gm] += (in->touch_x - s.x[gm]) * 18.0f * dt;
        s.vy[gm] += (in->touch_y - s.y[gm]) * 18.0f * dt;
        s.vx[gp] += (in->touch_x - s.x[gp]) * 18.0f * dt;
        s.vy[gp] += (in->touch_y - s.y[gp]) * 18.0f * dt;
    } else if (s.grabbed >= 0) {
        s.grabbed = -1;
        if (s.blop_cd <= 0.0f) {
            audio_play_sfx(SFX_BOING, 0.85f + (float)(s.hue / 360.0f) * 0.35f, 0.80f);
            s.blop_cd = 0.16f;
        }
    }

    /* Center spring anchored softly toward screen center + IMU tilt slosh */
    float tx = GFX_CX + in->tilt_x * 46.0f;
    float ty = GFX_CY + in->tilt_y * 46.0f;
    s.cvx += ((tx - s.cx) * 90.0f - s.cvx * 5.0f) * dt;
    s.cvy += ((ty - s.cy) * 90.0f - s.cvy * 5.0f) * dt;
    s.cx += s.cvx * dt;
    s.cy += s.cvy * dt;

    /* Vertex radial + neighbour springs (2 substeps for lively stability) */
    float h = dt * 0.5f;
    for (int step = 0; step < 2; step++) {
        for (int i = 0; i < JELLY_N; i++) {
            if (i == s.grabbed && in->touch_down) continue;
            float a = (float)i * (2.0f * M_PI / (float)JELLY_N);
            float rest_x = s.cx + cosf(a) * JELLY_BASE_R;
            float rest_y = s.cy + sinf(a) * JELLY_BASE_R;

            int prev = (i + JELLY_N - 1) % JELLY_N;
            int next = (i + 1) % JELLY_N;
            float avg_x = 0.5f * (s.x[prev] + s.x[next]);
            float avg_y = 0.5f * (s.y[prev] + s.y[next]);

            float fx = (rest_x - s.x[i]) * 165.0f + (avg_x - s.x[i]) * 260.0f - s.vx[i] * 4.2f;
            float fy = (rest_y - s.y[i]) * 165.0f + (avg_y - s.y[i]) * 260.0f - s.vy[i] * 4.2f;

            s.vx[i] += fx * h;
            s.vy[i] += fy * h;
            s.x[i]  += s.vx[i] * h;
            s.y[i]  += s.vy[i] * h;

            /* Keep inside round screen */
            float dx = s.x[i] - GFX_CX, dy = s.y[i] - GFX_CY;
            float d = hypotf(dx, dy);
            if (d > 218.0f) {
                s.x[i] = GFX_CX + dx / d * 218.0f;
                s.y[i] = GFX_CY + dy / d * 218.0f;
                s.vx[i] *= -0.5f;
                s.vy[i] *= -0.5f;
            }
        }
    }
}

static void jelly_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x090712));

    gfx_color_t outer = gfx_hsv(s.hue, 0.78f, 0.92f);
    gfx_color_t inner = gfx_hsv(s.hue, 0.55f, 1.00f);

    /* Main jelly polygon */
    gfx_fill_poly(g, s.x, s.y, JELLY_N, outer);

    /* Inner translucent lighter core */
    float ix[JELLY_N], iy[JELLY_N];
    for (int i = 0; i < JELLY_N; i++) {
        ix[i] = s.cx + (s.x[i] - s.cx) * 0.74f;
        iy[i] = s.cy + (s.y[i] - s.cy) * 0.74f;
    }
    gfx_fill_poly(g, ix, iy, JELLY_N, inner);

    /* Smooth glossy perimeter + jelly highlight */
    for (int i = 0; i < JELLY_N; i++) {
        int j = (i + 1) % JELLY_N;
        gfx_capsule(g, s.x[i], s.y[i], s.x[j], s.y[j], 4.5f, gfx_hex(0xFFFFFF), 115);
    }
    gfx_fill_ellipse_rot(g, s.cx - 34.0f, s.cy - 38.0f, 28.0f, 14.0f, -0.55f, gfx_hex(0xFFFFFF));
    gfx_fill_circle(g, s.cx - 56.0f, s.cy - 14.0f, 7.0f, gfx_hex(0xFFFFFF));
}

static void jelly_destroy(void) {}

const fidget_desc_t g_fidget_jelly = {
    .name = "Jelly",
    .icon_glyph = "J",
    .accent_hex = 0xFF5C8A,
    .create = jelly_create,
    .tick = jelly_tick,
    .render = jelly_render,
    .destroy = jelly_destroy,
};
