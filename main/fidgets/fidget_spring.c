/* 4. Spring — anchored coil spring with true harmonic oscillation & boing SFX */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

static struct {
    float disp_y;   /* handle displacement from rest (px) */
    float disp_x;
    float vel_y;
    float vel_x;
    bool grabbing;
    float glow;
} s;

static void spring_create(void)
{
    memset(&s, 0, sizeof(s));
}

static void spring_tick(float dt, const bog_input_t *in)
{
    float hx = GFX_CX + s.disp_x;
    float hy = GFX_CY + s.disp_y;

    if (in->touch_just_pressed) {
        if (hypotf(in->touch_x - hx, in->touch_y - hy) < 90.0f) {
            s.grabbing = true;
            audio_play_sfx(SFX_CLICK, 0.9f, 0.6f);
        }
    }

    if (s.grabbing && in->touch_down) {
        float dx = in->touch_x - GFX_CX;
        float dy = in->touch_y - GFX_CY;
        if (dx < -95.0f) dx = -95.0f;
        if (dx >  95.0f) dx =  95.0f;
        if (dy < -110.0f) dy = -110.0f;
        if (dy >  125.0f) dy =  125.0f;
        s.disp_x = dx;
        s.disp_y = dy;
        s.vel_x = 0.0f;
        s.vel_y = 0.0f;
        s.glow = fabsf(dy) / 125.0f;
    } else {
        if (s.grabbing) {
            s.grabbing = false;
            float stretch = hypotf(s.disp_x, s.disp_y) / 130.0f;
            if (stretch > 1.0f) stretch = 1.0f;
            if (stretch > 0.12f) {
                audio_play_sfx(SFX_BOING, 0.72f + stretch * 0.95f, 0.45f + stretch * 0.55f);
                s.glow = 1.0f;
            }
        }
        /* True damped harmonic oscillator */
        const float k = 280.0f;
        const float c = 3.2f;
        float ay = -k * s.disp_y - c * s.vel_y;
        float ax = -k * 0.85f * s.disp_x - c * s.vel_x;
        s.vel_y += ay * dt;
        s.vel_x += ax * dt;
        s.disp_y += s.vel_y * dt;
        s.disp_x += s.vel_x * dt;
        s.glow *= powf(0.92f, dt * 60.0f);
    }
}

static void draw_coil(gfx_ctx_t *g, float x0, float y0, float x1, float y1, int turns, float width, gfx_color_t color)
{
    float px = x0, py = y0;
    for (int i = 1; i <= turns * 2; i++) {
        float t = (float)i / (float)(turns * 2);
        float bx = x0 + (x1 - x0) * t;
        float by = y0 + (y1 - y0) * t;
        float side = (i == turns * 2) ? 0.0f : ((i & 1) ? width : -width);
        float nx = bx + side;
        float ny = by;
        gfx_capsule(g, px, py, nx, ny, 5.5f, color, 255);
        px = nx;
        py = ny;
    }
}

static void spring_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x080B14));

    float hx = GFX_CX + s.disp_x;
    float hy = GFX_CY + s.disp_y;

    /* Anchors top and bottom */
    gfx_fill_rrect(g, GFX_CX - 54, 42, 108, 16, 8, gfx_hex(0x334155));
    gfx_fill_rrect(g, GFX_CX - 54, 408, 108, 16, 8, gfx_hex(0x334155));

    /* Top coil & bottom coil */
    gfx_color_t top_col = gfx_hsv(165.0f + s.glow * 45.0f, 0.85f, 0.95f);
    gfx_color_t bot_col = gfx_hsv(205.0f - s.glow * 30.0f, 0.80f, 0.90f);
    draw_coil(g, GFX_CX, 58, hx, hy - 26, 6, 36.0f, top_col);
    draw_coil(g, hx, hy + 26, GFX_CX, 408, 6, 36.0f, bot_col);

    /* Center grip puck */
    if (s.glow > 0.05f) {
        gfx_glow_circle(g, hx, hy, 32.0f, 62.0f, top_col, (uint8_t)(s.glow * 160));
    }
    gfx_fill_circle(g, hx, hy, 34.0f, gfx_hex(0x0F172A));
    gfx_ring(g, hx, hy, 32.0f, 7.0f, top_col, 255);
    gfx_fill_circle(g, hx, hy, 12.0f, gfx_hex(0xF8FAFC));
}

static void spring_destroy(void) {}

const fidget_desc_t g_fidget_spring = {
    .name = "Spring",
    .icon_glyph = "~",
    .accent_hex = 0x2DD4BF,
    .create = spring_create,
    .tick = spring_tick,
    .render = spring_render,
    .destroy = spring_destroy,
};
