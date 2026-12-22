/* 6. Newton's Cradle — 5 pendulum balls with elastic collisions & clack SFX */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#define CRADLE_N      5
#define CRADLE_R      24.0f
#define CRADLE_LEN    175.0f
#define CRADLE_TOP_Y  106.0f

static struct {
    float ang[CRADLE_N];
    float omg[CRADLE_N];
    float pivot_x[CRADLE_N];
    int grabbed;
    float flash_x, flash_y, flash_t;
} s;

static void ball_pos(int i, float *bx, float *by)
{
    *bx = s.pivot_x[i] + sinf(s.ang[i]) * CRADLE_LEN;
    *by = CRADLE_TOP_Y + cosf(s.ang[i]) * CRADLE_LEN;
}

static void cradle_create(void)
{
    memset(&s, 0, sizeof(s));
    s.grabbed = -1;
    float start_x = GFX_CX - (CRADLE_N - 1) * CRADLE_R;
    for (int i = 0; i < CRADLE_N; i++) {
        s.pivot_x[i] = start_x + (float)i * (CRADLE_R * 2.0f + 0.5f);
    }
    s.ang[0] = -0.82f;
}

static void cradle_tick(float dt, const bog_input_t *in)
{
    if (in->touch_just_pressed) {
        s.grabbed = -1;
        float best_d = 58.0f;
        for (int i = 0; i < CRADLE_N; i++) {
            float bx, by;
            ball_pos(i, &bx, &by);
            float d = hypotf(in->touch_x - bx, in->touch_y - by);
            if (d < best_d) { best_d = d; s.grabbed = i; }
        }
    }

    if (s.grabbed >= 0 && in->touch_down) {
        int i = s.grabbed;
        float dx = in->touch_x - s.pivot_x[i];
        float dy = in->touch_y - CRADLE_TOP_Y;
        if (dy < 25.0f) dy = 25.0f;
        float a = atan2f(dx, dy);
        if (a < -1.15f) a = -1.15f;
        if (a >  1.15f) a =  1.15f;
        s.ang[i] = a;
        s.omg[i] = 0.0f;
        /* Push adjacent balls if overlapping */
        for (int k = i - 1; k >= 0; k--) {
            if (s.ang[k] > s.ang[k + 1]) { s.ang[k] = s.ang[k + 1]; s.omg[k] = 0.0f; }
        }
        for (int k = i + 1; k < CRADLE_N; k++) {
            if (s.ang[k] < s.ang[k - 1]) { s.ang[k] = s.ang[k - 1]; s.omg[k] = 0.0f; }
        }
    } else {
        s.grabbed = -1;
        /* Substepped pendulum + elastic collisions */
        const int sub = 4;
        float h = dt / (float)sub;
        const float g_over_l = 16.5f;
        for (int step = 0; step < sub; step++) {
            for (int i = 0; i < CRADLE_N; i++) {
                float alpha = -g_over_l * sinf(s.ang[i]);
                s.omg[i] += alpha * h;
                s.omg[i] *= (1.0f - 0.14f * h);
                s.ang[i] += s.omg[i] * h;
            }
            /* Pairwise adjacent collisions */
            for (int i = 0; i < CRADLE_N - 1; i++) {
                float x0, y0, x1, y1;
                ball_pos(i, &x0, &y0);
                ball_pos(i + 1, &x1, &y1);
                float dist = hypotf(x1 - x0, y1 - y0);
                float min_d = CRADLE_R * 2.0f;
                if (dist < min_d && s.omg[i] > s.omg[i + 1]) {
                    float impact = s.omg[i] - s.omg[i + 1];
                    float tmp = s.omg[i];
                    s.omg[i]     = s.omg[i + 1] * 0.985f;
                    s.omg[i + 1] = tmp * 0.985f;
                    /* Separate angles slightly */
                    float mid = 0.5f * (s.ang[i] + s.ang[i + 1]);
                    if (s.ang[i] > s.ang[i + 1]) { s.ang[i] = mid; s.ang[i + 1] = mid; }
                    if (impact > 0.35f) {
                        float vol = impact / 3.8f;
                        if (vol > 1.0f) vol = 1.0f;
                        audio_play_sfx(SFX_CLACK, 0.92f + vol * 0.25f, 0.28f + vol * 0.72f);
                        haptics_play_scaled(HAPTIC_CLACK, 0.30f + vol * 0.70f);
                        s.flash_x = 0.5f * (x0 + x1);
                        s.flash_y = 0.5f * (y0 + y1);
                        s.flash_t = 0.14f;
                    }
                }
            }
        }
    }
    if (s.flash_t > 0.0f) s.flash_t -= dt;
}

static void cradle_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070B14));

    /* Top crossbar */
    gfx_capsule(g, s.pivot_x[0] - 28, CRADLE_TOP_Y, s.pivot_x[CRADLE_N - 1] + 28, CRADLE_TOP_Y, 7.0f, gfx_hex(0x475569), 255);

    if (s.flash_t > 0.0f) {
        float a = s.flash_t / 0.14f;
        gfx_fill_circle_a(g, s.flash_x, s.flash_y, 26.0f * (1.2f - a * 0.5f), gfx_hex(0xFFF3B0), (uint8_t)(a * 190));
    }

    for (int i = 0; i < CRADLE_N; i++) {
        float bx, by;
        ball_pos(i, &bx, &by);
        gfx_capsule(g, s.pivot_x[i], CRADLE_TOP_Y, bx, by, 1.5f, gfx_hex(0x94A3B8), 210);
        gfx_fill_circle(g, bx, by, CRADLE_R, gfx_hex(0xCBD5E1));
        gfx_fill_circle(g, bx - 6.0f, by - 7.0f, 8.0f, gfx_hex(0xFFFFFF));
        gfx_ring(g, bx, by, CRADLE_R - 1.0f, 2.5f, gfx_hex(0x64748B), 200);
    }
}

static void cradle_destroy(void) {}

const fidget_desc_t g_fidget_cradle = {
    .name = "Cradle",
    .icon_glyph = "C",
    .accent_hex = 0xCBD5E1,
    .create = cradle_create,
    .tick = cradle_tick,
    .render = cradle_render,
    .destroy = cradle_destroy,
};
