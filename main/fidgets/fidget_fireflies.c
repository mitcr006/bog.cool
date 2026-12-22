/* 31. Fireflies — dark jar of drifting glowing fireflies; touch scatters, shake excites */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NUM_FLIES 34

typedef struct {
    float x, y, vx, vy;
    float phase, pulse_spd;
    float excite;
} fly_t;

static struct {
    fly_t f[NUM_FLIES];
    float time_s;
    float sfx_cd;
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void fireflies_create(void)
{
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < NUM_FLIES; i++) {
        float a = frand01() * 6.28318f;
        float r = sqrtf(frand01()) * 175.0f;
        s.f[i].x = GFX_CX + cosf(a) * r;
        s.f[i].y = GFX_CY + sinf(a) * r;
        s.f[i].vx = (frand01() - 0.5f) * 30.0f;
        s.f[i].vy = (frand01() - 0.5f) * 30.0f;
        s.f[i].phase = frand01() * 6.28318f;
        s.f[i].pulse_spd = 1.6f + frand01() * 2.2f;
        s.f[i].excite = 0.0f;
    }
}

static void fireflies_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    if (s.sfx_cd > 0.0f) s.sfx_cd -= dt;

    if (in->shake_event) {
        for (int i = 0; i < NUM_FLIES; i++) {
            float a = frand01() * 6.28318f;
            s.f[i].vx += cosf(a) * 240.0f;
            s.f[i].vy += sinf(a) * 240.0f;
            s.f[i].excite = 1.0f;
        }
        audio_play_sfx(SFX_PLINK, 1.35f, 0.55f);
        audio_play_sfx(SFX_PLINK, 1.68f, 0.45f);
    }

    int scattered = 0;
    for (int i = 0; i < NUM_FLIES; i++) {
        fly_t *fl = &s.f[i];
        fl->excite *= powf(0.975f, dt * 60.0f);

        /* Scatter away from finger */
        if (in->touch_down) {
            float dx = fl->x - in->touch_x;
            float dy = fl->y - in->touch_y;
            float d  = hypotf(dx, dy) + 1.0f;
            if (d < 115.0f) {
                float f = (1.0f - d / 115.0f) * 580.0f;
                fl->vx += (dx / d) * f * dt;
                fl->vy += (dy / d) * f * dt;
                fl->excite = 1.0f;
                scattered++;
            }
        } else {
            /* Gentle regrouping attraction toward soft center cluster */
            float cx = GFX_CX + sinf(s.time_s * 0.4f) * 35.0f;
            float cy = GFX_CY + cosf(s.time_s * 0.35f) * 35.0f;
            fl->vx += (cx - fl->x) * 0.45f * dt;
            fl->vy += (cy - fl->y) * 0.45f * dt;
        }

        /* Lazy organic wander */
        fl->vx += cosf(s.time_s * 1.4f + fl->phase * 2.0f) * 32.0f * dt;
        fl->vy += sinf(s.time_s * 1.2f + fl->phase * 3.0f) * 32.0f * dt;

        fl->vx *= powf(0.965f, dt * 60.0f);
        fl->vy *= powf(0.965f, dt * 60.0f);
        fl->x += fl->vx * dt;
        fl->y += fl->vy * dt;

        /* Glass jar boundary */
        float rx = fl->x - GFX_CX, ry = fl->y - GFX_CY;
        float dist = hypotf(rx, ry);
        if (dist > 200.0f) {
            fl->x = GFX_CX + rx / dist * 200.0f;
            fl->y = GFX_CY + ry / dist * 200.0f;
            fl->vx *= -0.7f;
            fl->vy *= -0.7f;
        }
    }

    if (scattered > 0 && s.sfx_cd <= 0.0f) {
        s.sfx_cd = 0.22f;
        audio_play_sfx(SFX_PLINK, 1.0f + frand01() * 0.70f, 0.35f);
    }
}

static void fireflies_render(gfx_ctx_t *g)
{
    /* Deep forest night jar */
    gfx_clear(g, gfx_hex(0x03070A));
    gfx_ring(g, GFX_CX, GFX_CY, 218.0f, 4.0f, gfx_hex(0x1A2E2A), 180);

    for (int i = 0; i < NUM_FLIES; i++) {
        const fly_t *fl = &s.f[i];
        float pulse = 0.45f + 0.55f * (0.5f + 0.5f * sinf(s.time_s * (fl->pulse_spd + fl->excite * 5.0f) + fl->phase));
        if (fl->excite > 0.2f) pulse = 0.8f + 0.2f * pulse;
        gfx_color_t glow = (i & 1) ? gfx_hex(0xBEF264) : gfx_hex(0xFDE047);
        gfx_fill_circle_a(g, fl->x, fl->y, 12.0f + pulse * 10.0f, glow, (uint8_t)(pulse * 55));
        gfx_fill_circle_a(g, fl->x, fl->y, 4.5f + pulse * 2.5f, glow, (uint8_t)(pulse * 195));
        gfx_fill_circle(g, fl->x, fl->y, 2.5f, gfx_hex(0xFFFFFF));
    }
}

static void fireflies_destroy(void) {}

const fidget_desc_t g_fidget_fireflies = {
    .name = "Fireflies",
    .icon_glyph = ".",
    .accent_hex = 0xBEF264,
    .create = fireflies_create,
    .tick = fireflies_tick,
    .render = fireflies_render,
    .destroy = fireflies_destroy,
};
