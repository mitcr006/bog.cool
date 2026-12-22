/* 13. Lightning — crackling electric arcs between finger & rim anchors + zap SFX */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define NUM_ANCHORS 6

static struct {
    float tx, ty;
    bool active;
    float zap_timer;
    uint32_t seed;
    float fade;
} s;

static uint32_t lrand(void)
{
    s.seed = s.seed * 1664525U + 1013904223U;
    return s.seed;
}

static float lrand_sym(void)
{
    return ((float)(lrand() & 0xFFFF) / 32767.5f) - 1.0f;
}

static void lightning_create(void)
{
    memset(&s, 0, sizeof(s));
    s.tx = GFX_CX;
    s.ty = GFX_CY;
    s.seed = 0xCAFEBABEU;
}

static void lightning_tick(float dt, const bog_input_t *in)
{
    if (in->touch_down) {
        s.active = true;
        s.tx = in->touch_x;
        s.ty = in->touch_y;
        s.fade = 1.0f;
        s.zap_timer -= dt;
        if (s.zap_timer <= 0.0f) {
            s.zap_timer = 0.075f;
            float dist = hypotf(s.tx - GFX_CX, s.ty - GFX_CY) / 220.0f;
            audio_play_sfx(SFX_ZAP, 0.80f + dist * 0.70f + (float)(rand() % 20) * 0.015f, 0.75f);
        }
    } else {
        s.active = false;
        s.fade *= powf(0.82f, dt * 60.0f);
    }
    s.seed ^= (uint32_t)(dt * 100000.0f) + 7919U;
}

static void draw_bolt(gfx_ctx_t *g, float x0, float y0, float x1, float y1, uint8_t alpha)
{
    const int segs = 10;
    float dx = x1 - x0, dy = y1 - y0;
    float len = hypotf(dx, dy) + 1.0f;
    float nx = -dy / len, ny = dx / len;

    float px = x0, py = y0;
    for (int i = 1; i <= segs; i++) {
        float t = (float)i / (float)segs;
        float env = sinf(t * M_PI);
        float jitter = (i == segs) ? 0.0f : lrand_sym() * (22.0f * env);
        float qx = x0 + dx * t + nx * jitter;
        float qy = y0 + dy * t + ny * jitter;
        /* Outer purple/cyan halo + hot white core */
        gfx_capsule(g, px, py, qx, qy, 4.5f, gfx_hex(0x6366F1), (uint8_t)(alpha / 2));
        gfx_capsule(g, px, py, qx, qy, 2.2f, gfx_hex(0x38BDF8), alpha);
        gfx_line(g, px, py, qx, qy, gfx_hex(0xFFFFFF));
        px = qx;
        py = qy;
    }
}

static void lightning_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x05060E));

    /* Plasma globe rim nodes */
    for (int i = 0; i < NUM_ANCHORS; i++) {
        float a = (float)i * (2.0f * M_PI / (float)NUM_ANCHORS);
        float ax = GFX_CX + cosf(a) * 214.0f;
        float ay = GFX_CY + sinf(a) * 214.0f;
        gfx_fill_circle(g, ax, ay, 7.0f, gfx_hex(0x4F46E5));
        if (s.fade > 0.06f) {
            float d = hypotf(ax - s.tx, ay - s.ty);
            if (d < 340.0f) {
                uint8_t al = (uint8_t)(s.fade * (1.0f - d / 390.0f) * 255.0f);
                if (al > 20) draw_bolt(g, ax, ay, s.tx, s.ty, al);
            }
        }
    }

    /* Center plasma core */
    gfx_glow_circle(g, GFX_CX, GFX_CY, 16.0f, 44.0f, gfx_hex(0x818CF8), 110);
    gfx_fill_circle(g, GFX_CX, GFX_CY, 16.0f, gfx_hex(0xC7D2FE));

    if (s.fade > 0.06f) {
        draw_bolt(g, GFX_CX, GFX_CY, s.tx, s.ty, (uint8_t)(s.fade * 255.0f));
        gfx_glow_circle(g, s.tx, s.ty, 10.0f, 38.0f, gfx_hex(0x38BDF8), (uint8_t)(s.fade * 200));
        gfx_fill_circle_a(g, s.tx, s.ty, 10.0f, gfx_hex(0xFFFFFF), (uint8_t)(s.fade * 255));
    }
}

static void lightning_destroy(void) {}

const fidget_desc_t g_fidget_lightning = {
    .name = "Lightning",
    .icon_glyph = "!",
    .accent_hex = 0x818CF8,
    .create = lightning_create,
    .tick = lightning_tick,
    .render = lightning_render,
    .destroy = lightning_destroy,
};
