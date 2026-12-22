/* 5. Slider — horizontal 9-detent magnetic slider with click SFX & 2px jolt */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#define NUM_DETENTS 9
#define TRACK_X0    78.0f
#define TRACK_X1    388.0f

static struct {
    float knob_x;
    float knob_v;
    int detent;
    bool grabbing;
    float jolt_x;
    float flash_t;
} s;

static float detent_x(int idx)
{
    return TRACK_X0 + (TRACK_X1 - TRACK_X0) * ((float)idx / (float)(NUM_DETENTS - 1));
}

static void slider_create(void)
{
    memset(&s, 0, sizeof(s));
    s.detent = 4;
    s.knob_x = detent_x(s.detent);
}

static void slider_tick(float dt, const bog_input_t *in)
{
    if (in->touch_just_pressed && fabsf(in->touch_y - GFX_CY) < 110.0f) {
        s.grabbing = true;
    }

    if (s.grabbing && in->touch_down) {
        float tx = in->touch_x;
        if (tx < TRACK_X0) tx = TRACK_X0;
        if (tx > TRACK_X1) tx = TRACK_X1;
        /* Magnetic pull toward nearest detent */
        int nearest = (int)roundf(((tx - TRACK_X0) / (TRACK_X1 - TRACK_X0)) * (float)(NUM_DETENTS - 1));
        if (nearest < 0) nearest = 0;
        if (nearest >= NUM_DETENTS) nearest = NUM_DETENTS - 1;
        float target = detent_x(nearest) * 0.55f + tx * 0.45f;
        s.knob_x += (target - s.knob_x) * (1.0f - powf(0.45f, dt * 60.0f));

        if (nearest != s.detent) {
            int dir = (nearest > s.detent) ? 1 : -1;
            s.detent = nearest;
            s.jolt_x = (float)dir * 2.5f;
            s.flash_t = 0.16f;
            if (nearest == 0 || nearest == NUM_DETENTS - 1) {
                audio_play_sfx(SFX_DETENT_THUNK, 1.0f, 0.95f);
                haptics_play(HAPTIC_CLICK);
            } else {
                audio_play_sfx(SFX_DETENT_CLACK, 0.88f + (float)nearest * 0.045f, 0.85f);
                haptics_play(HAPTIC_TICK);
            }
        }
    } else {
        s.grabbing = false;
        /* Snap cleanly into detent with spring */
        float target = detent_x(s.detent);
        float a = 420.0f * (target - s.knob_x) - 28.0f * s.knob_v;
        s.knob_v += a * dt;
        s.knob_x += s.knob_v * dt;
    }

    s.jolt_x *= powf(0.60f, dt * 60.0f);
    if (s.flash_t > 0.0f) s.flash_t -= dt;
}

static void slider_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070B14));
    g->offset_x += (int16_t)roundf(s.jolt_x);

    /* Track housing */
    gfx_fill_rrect(g, TRACK_X0 - 24, GFX_CY - 22, (TRACK_X1 - TRACK_X0) + 48, 44, 22, gfx_hex(0x161E31));
    gfx_capsule(g, TRACK_X0, GFX_CY, s.knob_x, GFX_CY, 8.0f, gfx_hex(0x38BDF8), 220);

    /* 9 detent notches */
    for (int i = 0; i < NUM_DETENTS; i++) {
        float x = detent_x(i);
        bool active = (i == s.detent);
        gfx_color_t c = active ? gfx_hex(0x00F5D4) : gfx_hex(0x475569);
        gfx_fill_circle(g, x, GFX_CY - 48, active ? 7.0f : 4.0f, c);
        gfx_fill_circle(g, x, GFX_CY + 48, active ? 7.0f : 4.0f, c);
        gfx_fill_circle(g, x, GFX_CY, 5.0f, active ? gfx_hex(0xFFFFFF) : gfx_hex(0x334155));
    }

    /* Slider thumb knob */
    if (s.flash_t > 0.0f) {
        float a = s.flash_t / 0.16f;
        gfx_ring(g, s.knob_x, GFX_CY, 38.0f + (1.0f - a) * 18.0f, 5.0f, gfx_hex(0x38BDF8), (uint8_t)(a * 200));
    }
    gfx_fill_circle(g, s.knob_x, GFX_CY, 34.0f, gfx_hex(0x38BDF8));
    gfx_fill_circle(g, s.knob_x, GFX_CY, 25.0f, gfx_hex(0x0F172A));
    gfx_fill_rrect(g, s.knob_x - 3, GFX_CY - 12, 6, 24, 3, gfx_hex(0xF8FAFC));

    g->offset_x -= (int16_t)roundf(s.jolt_x);
}

static void slider_destroy(void) {}

const fidget_desc_t g_fidget_slider = {
    .name = "Slider",
    .icon_glyph = "-",
    .accent_hex = 0x38BDF8,
    .create = slider_create,
    .tick = slider_tick,
    .render = slider_render,
    .destroy = slider_destroy,
};
