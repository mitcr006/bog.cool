/* 3. Ratchet — 30-tooth gear wheel with directional pawl clack & inertia */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define NUM_TEETH 30

static struct {
    float angle;
    float omega;
    float prev_ang;
    bool dragging;
    int last_tooth;
    float pawl_kick;
    float jolt_y;
} s;

static void ratchet_create(void)
{
    memset(&s, 0, sizeof(s));
    s.last_tooth = 0;
}

static void ratchet_tick(float dt, const bog_input_t *in)
{
    float dx = in->touch_x - GFX_CX;
    float dy = in->touch_y - GFX_CY;
    float r = hypotf(dx, dy);

    if (in->touch_just_pressed && r > 24.0f) {
        s.dragging = true;
        s.prev_ang = atan2f(dy, dx);
    }

    if (s.dragging && in->touch_down && r > 18.0f) {
        float ang = atan2f(dy, dx);
        float da = ang - s.prev_ang;
        while (da > M_PI)  da -= 2.0f * M_PI;
        while (da < -M_PI) da += 2.0f * M_PI;
        s.angle += da;
        if (dt > 0.001f) s.omega = s.omega * 0.6f + (da / dt) * 0.4f;
        s.prev_ang = ang;
    } else {
        s.dragging = false;
        s.angle += s.omega * dt;
        /* Mechanical detent damping */
        s.omega *= powf(0.93f, dt * 60.0f);
        /* Gently settle into nearest tooth detent */
        float tooth_span = (2.0f * M_PI) / (float)NUM_TEETH;
        float nearest = roundf(s.angle / tooth_span) * tooth_span;
        s.angle += (nearest - s.angle) * (1.0f - powf(0.85f, dt * 60.0f)) * (fabsf(s.omega) < 1.5f ? 1.0f : 0.0f);
        if (fabsf(s.omega) < 0.05f) s.omega = 0.0f;
    }

    /* Check tooth crossing */
    float tooth_span = (2.0f * M_PI) / (float)NUM_TEETH;
    int cur_tooth = (int)floorf(s.angle / tooth_span);
    if (cur_tooth != s.last_tooth) {
        int dir = (cur_tooth > s.last_tooth) ? 1 : -1;
        s.last_tooth = cur_tooth;
        s.pawl_kick = (float)dir * 0.42f;
        s.jolt_y = (float)dir * 2.5f;
        float spd = fabsf(s.omega) / 20.0f;
        if (spd > 1.0f) spd = 1.0f;
        if (dir > 0) {
            audio_play_sfx(SFX_RATCHET_CW, 0.95f + spd * 0.30f, 0.70f + spd * 0.30f);
        } else {
            audio_play_sfx(SFX_RATCHET_CCW, 0.95f + spd * 0.25f, 0.70f + spd * 0.30f);
        }
        haptics_play(HAPTIC_CLACK);
    }

    s.pawl_kick *= powf(0.75f, dt * 60.0f);
    s.jolt_y *= powf(0.70f, dt * 60.0f);
}

static void ratchet_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x0B0E16));
    g->offset_y += (int16_t)roundf(s.jolt_y);

    const float r_base = 138.0f;
    const float r_tip  = 162.0f;
    const float step   = (2.0f * M_PI) / (float)NUM_TEETH;

    /* 30 teeth */
    for (int i = 0; i < NUM_TEETH; i++) {
        float a0 = s.angle + (float)i * step;
        float a1 = a0 + step * 0.48f;
        float a2 = a0 + step * 0.78f;
        gfx_fill_triangle(g,
                          GFX_CX + cosf(a0) * (r_base - 6), GFX_CY + sinf(a0) * (r_base - 6),
                          GFX_CX + cosf(a1) * r_tip,        GFX_CY + sinf(a1) * r_tip,
                          GFX_CX + cosf(a2) * (r_base - 6), GFX_CY + sinf(a2) * (r_base - 6),
                          gfx_hex(0xF59E0B));
    }

    /* Gear body + spokes */
    gfx_fill_circle(g, GFX_CX, GFX_CY, r_base, gfx_hex(0x1E293B));
    gfx_ring(g, GFX_CX, GFX_CY, r_base - 4.0f, 8.0f, gfx_hex(0xF59E0B), 255);
    for (int i = 0; i < 6; i++) {
        float a = s.angle + (float)i * (M_PI / 3.0f);
        gfx_capsule(g, GFX_CX, GFX_CY,
                    GFX_CX + cosf(a) * (r_base - 14.0f),
                    GFX_CY + sinf(a) * (r_base - 14.0f),
                    9.0f, gfx_hex(0x334155), 255);
    }
    gfx_fill_circle(g, GFX_CX, GFX_CY, 42.0f, gfx_hex(0x0F172A));
    gfx_ring(g, GFX_CX, GFX_CY, 38.0f, 6.0f, gfx_hex(0xFBBF24), 255);

    /* Top mechanical pawl */
    float px = GFX_CX, py = 42.0f;
    float pang = M_PI * 0.5f + s.pawl_kick;
    float tx = px + cosf(pang) * 34.0f;
    float ty = py + sinf(pang) * 34.0f;
    gfx_capsule(g, px, py, tx, ty, 8.0f, gfx_hex(0xF8FAFC), 255);
    gfx_fill_circle(g, px, py, 12.0f, gfx_hex(0xEF4444));

    g->offset_y -= (int16_t)roundf(s.jolt_y);
}

static void ratchet_destroy(void) {}

const fidget_desc_t g_fidget_ratchet = {
    .name = "Ratchet",
    .icon_glyph = "#",
    .accent_hex = 0xF59E0B,
    .create = ratchet_create,
    .tick = ratchet_tick,
    .render = ratchet_render,
    .destroy = ratchet_destroy,
};
