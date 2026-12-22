/* 7. Spiral Maze — glowing concentric spiral with tilt/drag dot & rising hum */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define SPIRAL_TURNS 4.5f
#define SPIRAL_MAX_R 190.0f
#define SPIRAL_MIN_R 16.0f

static struct {
    float prog;      /* 0.0 = outer start, 1.0 = center goal */
    float vel;
    float hum_timer;
    float win_flash;
    float time_s;
} s;

static void spiral_pos(float prog, float *x, float *y)
{
    float u = 1.0f - prog;
    float a = u * SPIRAL_TURNS * 2.0f * M_PI;
    float r = SPIRAL_MIN_R + u * (SPIRAL_MAX_R - SPIRAL_MIN_R);
    *x = GFX_CX + cosf(a) * r;
    *y = GFX_CY + sinf(a) * r;
}

static void spiral_create(void)
{
    memset(&s, 0, sizeof(s));
    s.prog = 0.08f;
}

static void spiral_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    float px, py, nx, ny;
    spiral_pos(s.prog, &px, &py);
    spiral_pos(s.prog + 0.005f, &nx, &ny);
    float tx = nx - px, ty = ny - py;
    float tlen = hypotf(tx, ty) + 0.0001f;
    tx /= tlen;
    ty /= tlen;

    if (in->touch_down) {
        /* Pull dot along spiral tangent toward touch point */
        float dx = in->touch_x - px, dy = in->touch_y - py;
        float proj = dx * tx + dy * ty;
        s.vel = proj * 0.0045f;
    } else {
        /* IMU tilt drives dot along spiral tangent */
        float force = (in->tilt_x * tx + in->tilt_y * ty) * 0.85f;
        s.vel += force * dt;
        s.vel *= powf(0.92f, dt * 60.0f);
    }

    s.prog += s.vel * dt;
    if (s.prog < 0.0f) { s.prog = 0.0f; s.vel = 0.0f; }
    if (s.prog >= 0.995f) {
        s.prog = 0.04f;
        s.vel = 0.0f;
        s.win_flash = 0.55f;
        audio_play_sfx(SFX_SUCCESS, 1.0f, 0.95f);
    }

    /* Soft hum rising in pitch as dot approaches center */
    if (fabsf(s.vel) > 0.035f) {
        s.hum_timer -= dt;
        if (s.hum_timer <= 0.0f) {
            s.hum_timer = 0.095f;
            audio_play_sfx(SFX_HUM, 0.65f + s.prog * 1.95f, 0.35f + s.prog * 0.35f);
        }
    }
    if (s.win_flash > 0.0f) s.win_flash -= dt;
}

static void spiral_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060914));

    /* Glowing concentric spiral */
    const int steps = 110;
    float px, py;
    spiral_pos(0.0f, &px, &py);
    for (int i = 1; i <= steps; i++) {
        float p = (float)i / (float)steps;
        float nx, ny;
        spiral_pos(p, &nx, &ny);
        bool passed = (p <= s.prog);
        gfx_color_t col = passed ? gfx_hsv(175.0f + p * 110.0f, 0.90f, 0.95f) : gfx_hex(0x1E293B);
        gfx_capsule(g, px, py, nx, ny, passed ? 4.5f : 3.5f, col, passed ? 235 : 180);
        px = nx; py = ny;
    }

    /* Center beacon */
    float pulse = 1.0f + 0.15f * sinf(s.time_s * 5.0f);
    gfx_glow_circle(g, GFX_CX, GFX_CY, 10.0f, 34.0f * pulse, gfx_hex(0xFFD166), 140);
    gfx_fill_circle(g, GFX_CX, GFX_CY, 11.0f, gfx_hex(0xFFD166));

    if (s.win_flash > 0.0f) {
        float a = s.win_flash / 0.55f;
        gfx_ring(g, GFX_CX, GFX_CY, 25.0f + (1.0f - a) * 195.0f, 8.0f, gfx_hex(0x00F5D4), (uint8_t)(a * 220));
    }

    /* Moving glowing dot */
    float dx, dy;
    spiral_pos(s.prog, &dx, &dy);
    gfx_glow_circle(g, dx, dy, 12.0f, 30.0f, gfx_hex(0x00F5D4), 170);
    gfx_fill_circle(g, dx, dy, 13.0f, gfx_hex(0xFFFFFF));
}

static void spiral_destroy(void) {}

const fidget_desc_t g_fidget_spiral = {
    .name = "Spiral",
    .icon_glyph = "@",
    .accent_hex = 0x34D399,
    .create = spiral_create,
    .tick = spiral_tick,
    .render = spiral_render,
    .destroy = spiral_destroy,
};
