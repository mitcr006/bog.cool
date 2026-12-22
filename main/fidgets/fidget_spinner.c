/* 2. Spinner — 3-lobed fidget spinner with motion-blur ghosts & RPM whir */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static struct {
    float angle;
    float omega; /* rad/s */
    float prev_touch_ang;
    bool dragging;
    float click_accum;
    float flash_t;
} s;

static void spinner_create(void)
{
    memset(&s, 0, sizeof(s));
    s.omega = 8.0f;
}

static void spinner_tick(float dt, const bog_input_t *in)
{
    float dx = in->touch_x - GFX_CX;
    float dy = in->touch_y - GFX_CY;
    float r = hypotf(dx, dy);

    if (in->touch_just_pressed && r > 22.0f) {
        s.dragging = true;
        s.prev_touch_ang = atan2f(dy, dx);
    }

    if (s.dragging && in->touch_down && r > 18.0f) {
        float ang = atan2f(dy, dx);
        float da = ang - s.prev_touch_ang;
        while (da > M_PI)  da -= 2.0f * M_PI;
        while (da < -M_PI) da += 2.0f * M_PI;
        s.angle += da;
        if (dt > 0.001f) {
            float inst_w = da / dt;
            s.omega = s.omega * 0.55f + inst_w * 0.45f;
        }
        s.prev_touch_ang = ang;
    } else {
        if (s.dragging) {
            s.dragging = false;
            /* Clamp max spin speed */
            if (s.omega > 55.0f)  s.omega = 55.0f;
            if (s.omega < -55.0f) s.omega = -55.0f;
            if (fabsf(s.omega) > 8.0f) s.flash_t = 0.18f;
        }
        s.angle += s.omega * dt;
        /* Realistic bearing drag (viscous + tiny coulomb) */
        s.omega *= powf(0.986f, dt * 60.0f);
        if (fabsf(s.omega) < 0.08f) s.omega = 0.0f;
    }

    /* Whir/click SFX whose rate follows RPM */
    float abs_w = fabsf(s.omega);
    if (abs_w > 1.2f) {
        s.click_accum += abs_w * dt;
        float step = (2.0f * M_PI) / 3.0f;
        if (s.click_accum >= step) {
            s.click_accum = fmodf(s.click_accum, step);
            float norm = abs_w / 42.0f;
            if (norm > 1.0f) norm = 1.0f;
            audio_play_sfx(SFX_WHIR, 0.70f + norm * 1.45f, 0.25f + norm * 0.55f);
            /* Single TICK per lobe pass only at low RPM; silent at speed */
            if (abs_w < 10.0f) {
                haptics_play(HAPTIC_TICK);
            }
        }
    }
    if (s.flash_t > 0.0f) s.flash_t -= dt;
}

static void draw_lobe_set(gfx_ctx_t *g, float ang, gfx_color_t body, gfx_color_t ring, uint8_t alpha)
{
    const float arm_r = 112.0f;
    for (int i = 0; i < 3; i++) {
        float a = ang + (float)i * (2.0f * M_PI / 3.0f);
        float lx = GFX_CX + cosf(a) * arm_r;
        float ly = GFX_CY + sinf(a) * arm_r;
        gfx_capsule(g, GFX_CX, GFX_CY, lx, ly, 26.0f, body, alpha);
        gfx_fill_circle_a(g, lx, ly, 50.0f, body, alpha);
        gfx_fill_circle_a(g, lx, ly, 26.0f, gfx_hex(0x090D18), alpha);
        gfx_ring(g, lx, ly, 31.0f, 5.0f, ring, alpha);
    }
}

static void spinner_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070A12));

    /* Speed halo */
    float abs_w = fabsf(s.omega);
    float spd = abs_w / 38.0f;
    if (spd > 1.0f) spd = 1.0f;
    if (spd > 0.05f) {
        gfx_ring(g, GFX_CX, GFX_CY, 166.0f, 4.0f + spd * 6.0f, gfx_hex(0xFF5C8A), (uint8_t)(spd * 130));
    }

    /* Ghost motion-blur lobes at speed */
    if (abs_w > 5.0f) {
        int ghosts = (abs_w > 18.0f) ? 3 : 2;
        float sign = (s.omega >= 0.0f) ? 1.0f : -1.0f;
        for (int i = ghosts; i >= 1; i--) {
            float ga = s.angle - sign * (float)i * (0.09f + spd * 0.10f);
            uint8_t a = (uint8_t)(75 / i);
            draw_lobe_set(g, ga, gfx_hex(0xFF5C8A), gfx_hex(0xFFD166), a);
        }
    }

    draw_lobe_set(g, s.angle, gfx_hex(0xFF477E), gfx_hex(0xFFD166), 255);

    /* Center bearing cap */
    gfx_fill_circle(g, GFX_CX, GFX_CY, 46.0f, gfx_hex(0x1E2538));
    gfx_ring(g, GFX_CX, GFX_CY, 40.0f, 5.0f, gfx_hex(0xFFD166), 230);
    gfx_fill_circle(g, GFX_CX, GFX_CY, 18.0f, gfx_hex(0xF8FAFC));
}

static void spinner_destroy(void) {}

const fidget_desc_t g_fidget_spinner = {
    .name = "Spinner",
    .icon_glyph = "*",
    .accent_hex = 0xFF477E,
    .create = spinner_create,
    .tick = spinner_tick,
    .render = spinner_render,
    .destroy = spinner_destroy,
};
