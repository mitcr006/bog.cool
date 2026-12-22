/* 15. Virtual Lighter — flick flint wheel to spark, procedural flame tilts with IMU, shake extinguishes */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SPARKS 18

typedef struct {
    float x, y, vx, vy, life;
} spark_t;

static struct {
    bool lit;
    float flame_h;
    float flame_lean;
    float time_s;
    float wheel_ang;
    float flame_sfx_t;
    spark_t sparks[MAX_SPARKS];
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void spawn_sparks(void)
{
    for (int i = 0; i < MAX_SPARKS; i++) {
        float a = -2.5f + frand01() * 1.6f;
        float spd = 120.0f + frand01() * 240.0f;
        s.sparks[i].x = GFX_CX + 38.0f;
        s.sparks[i].y = 248.0f;
        s.sparks[i].vx = cosf(a) * spd;
        s.sparks[i].vy = sinf(a) * spd;
        s.sparks[i].life = 0.25f + frand01() * 0.28f;
    }
}

static void lighter_create(void)
{
    memset(&s, 0, sizeof(s));
}

static void lighter_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;

    /* Shake extinguishes flame */
    if (in->shake_event && s.lit) {
        s.lit = false;
        audio_play_sfx(SFX_POP, 0.55f, 0.65f);
    }

    /* Flick wheel zone (right side of lighter top, or fast swipe near center-right) */
    if (in->touch_down) {
        bool in_wheel = (in->touch_x > GFX_CX - 10 && in->touch_x < GFX_CX + 125 &&
                         in->touch_y > 175 && in->touch_y < 320);
        if (in_wheel) {
            s.wheel_ang += (in->touch_dy * 0.08f);
            if (in->touch_vy < -280.0f || in->touch_vy > 280.0f) {
                spawn_sparks();
                audio_play_sfx(SFX_SPARK, 0.90f + frand01() * 0.25f, 0.90f);
                if (!s.lit) {
                    s.lit = true;
                    s.flame_h = 0.3f;
                }
            }
        }
    }

    /* Flame growth & IMU tilt lean */
    float target_h = s.lit ? 1.0f : 0.0f;
    s.flame_h += (target_h - s.flame_h) * (1.0f - powf(0.84f, dt * 60.0f));
    float target_lean = -in->tilt_x * 54.0f;
    s.flame_lean += (target_lean - s.flame_lean) * (1.0f - powf(0.85f, dt * 60.0f));

    if (s.lit) {
        s.flame_sfx_t -= dt;
        if (s.flame_sfx_t <= 0.0f) {
            s.flame_sfx_t = 0.11f;
            audio_play_sfx(SFX_FLAME, 0.85f + frand01() * 0.30f, 0.55f);
        }
    }

    for (int i = 0; i < MAX_SPARKS; i++) {
        if (s.sparks[i].life > 0.0f) {
            s.sparks[i].life -= dt;
            s.sparks[i].vy += 420.0f * dt;
            s.sparks[i].x += s.sparks[i].vx * dt;
            s.sparks[i].y += s.sparks[i].vy * dt;
        }
    }
}

static void draw_flame_layer(gfx_ctx_t *g, float bx, float by, float w, float h, float lean, gfx_color_t col)
{
    if (h < 4.0f) return;
    int steps = 16;
    for (int i = 0; i < steps; i++) {
        float t = (float)i / (float)steps;
        float cy = by - t * h;
        float cx = bx + lean * (t * t) + sinf(s.time_s * 18.0f + t * 5.0f) * (5.0f * t);
        float rad = w * sinf(t * 3.14159f) * (1.0f - t * 0.42f);
        if (rad > 1.5f) gfx_fill_circle(g, cx, cy, rad, col);
    }
}

static void lighter_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x06070D));

    /* Warm ambient glow when lit */
    if (s.flame_h > 0.05f) {
        float flick = 0.92f + 0.08f * sinf(s.time_s * 27.0f);
        gfx_glow_circle(g, GFX_CX + s.flame_lean * 0.3f, 175.0f, 30.0f, 170.0f * s.flame_h * flick,
                        gfx_hex(0xFB923C), (uint8_t)(s.flame_h * 115));
    }

    /* Lighter metallic body */
    gfx_fill_rrect(g, GFX_CX - 66, 286, 132, 160, 22, gfx_hex(0x334155));
    gfx_fill_rrect(g, GFX_CX - 58, 294, 116, 144, 16, gfx_hex(0x475569));
    gfx_fill_rrect(g, GFX_CX - 48, 304, 18, 120, 9, gfx_hex(0x64748B));

    /* Wind guard chimney */
    gfx_fill_rrect(g, GFX_CX - 42, 232, 62, 58, 8, gfx_hex(0x94A3B8));
    gfx_fill_circle(g, GFX_CX - 18, 255, 6, gfx_hex(0x0F172A));
    gfx_fill_circle(g, GFX_CX - 2,  255, 6, gfx_hex(0x0F172A));

    /* Flint wheel (knurled circle) */
    float wx = GFX_CX + 40.0f, wy = 258.0f;
    gfx_fill_circle(g, wx, wy, 26.0f, gfx_hex(0xCBD5E1));
    for (int i = 0; i < 8; i++) {
        float a = s.wheel_ang + (float)i * (3.14159f / 4.0f);
        gfx_capsule(g, wx + cosf(a) * 14, wy + sinf(a) * 14, wx + cosf(a) * 25, wy + sinf(a) * 25, 2.0f, gfx_hex(0x334155), 240);
    }
    gfx_fill_circle(g, wx, wy, 10.0f, gfx_hex(0x475569));

    /* Wick */
    gfx_capsule(g, GFX_CX - 10, 234, GFX_CX - 10, 224, 3.0f, gfx_hex(0x1E293B), 255);

    /* Procedural layered flame */
    if (s.flame_h > 0.04f) {
        float flick = 1.0f + 0.09f * sinf(s.time_s * 23.0f) + 0.05f * cosf(s.time_s * 37.0f);
        float fh = 128.0f * s.flame_h * flick;
        draw_flame_layer(g, GFX_CX - 10, 226, 36.0f * s.flame_h, fh,          s.flame_lean,        gfx_hex(0xEA580C));
        draw_flame_layer(g, GFX_CX - 10, 226, 25.0f * s.flame_h, fh * 0.78f,  s.flame_lean * 0.75f, gfx_hex(0xFACC15));
        draw_flame_layer(g, GFX_CX - 10, 226, 13.0f * s.flame_h, fh * 0.45f,  s.flame_lean * 0.45f, gfx_hex(0xFEF9C3));
        gfx_fill_ellipse(g, GFX_CX - 10, 222, 10.0f * s.flame_h, 14.0f * s.flame_h, gfx_hex(0x38BDF8));
    }

    /* Flint sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        if (s.sparks[i].life > 0.0f) {
            gfx_fill_circle(g, s.sparks[i].x, s.sparks[i].y, 3.5f, gfx_hex(0xFEF08A));
        }
    }
}

static void lighter_destroy(void) {}

const fidget_desc_t g_fidget_lighter = {
    .name = "Lighter",
    .icon_glyph = "^",
    .accent_hex = 0xFB923C,
    .create = lighter_create,
    .tick = lighter_tick,
    .render = lighter_render,
    .destroy = lighter_destroy,
};
