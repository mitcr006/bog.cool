/* 10. Bendy Lines — vertical harp strings with pluck physics & pentatonic SFX */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#define NUM_STRINGS 9

static const float s_penta[NUM_STRINGS] = {
    0.75f, 0.84f, 0.94f, 1.12f, 1.26f, 1.50f, 1.68f, 1.89f, 2.24f
};

static struct {
    float x[NUM_STRINGS];
    float disp[NUM_STRINGS];
    float vel[NUM_STRINGS];
    float pluck_y[NUM_STRINGS];
    float glow[NUM_STRINGS];
    bool held[NUM_STRINGS];
    float prev_tx;
    bool prev_down;
} s;

static void bendy_create(void)
{
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < NUM_STRINGS; i++) {
        s.x[i] = 73.0f + (float)i * 40.0f;
        s.pluck_y[i] = GFX_CY;
    }
}

static void bendy_tick(float dt, const bog_input_t *in)
{
    for (int i = 0; i < NUM_STRINGS; i++) {
        if (in->touch_down) {
            float dx = in->touch_x - s.x[i];
            bool crossed = s.prev_down && ((s.prev_tx - s.x[i]) * dx <= 0.0f) && (fabsf(s.prev_tx - in->touch_x) > 2.0f);
            if (fabsf(dx) < 22.0f || s.held[i]) {
                if (fabsf(dx) < 52.0f) {
                    s.held[i] = true;
                    s.disp[i] = dx;
                    s.vel[i] = 0.0f;
                    s.pluck_y[i] = in->touch_y;
                    s.glow[i] = 0.85f;
                } else {
                    /* Snapped past string! Pluck it! */
                    s.held[i] = false;
                    s.vel[i] = -s.disp[i] * 14.0f;
                    s.glow[i] = 1.0f;
                    audio_play_sfx(SFX_PLUCK, s_penta[i], 0.85f);
                }
            } else if (crossed) {
                s.disp[i] = (dx > 0 ? 28.0f : -28.0f);
                s.vel[i] = -s.disp[i] * 12.0f;
                s.pluck_y[i] = in->touch_y;
                s.glow[i] = 1.0f;
                audio_play_sfx(SFX_PLUCK, s_penta[i], 0.85f);
            }
        } else if (s.held[i]) {
            s.held[i] = false;
            s.vel[i] = -s.disp[i] * 12.0f;
            s.glow[i] = 1.0f;
            audio_play_sfx(SFX_PLUCK, s_penta[i], 0.80f);
        }

        if (!s.held[i]) {
            float k = 620.0f + (float)i * 40.0f;
            float a = -k * s.disp[i] - 8.5f * s.vel[i];
            s.vel[i] += a * dt;
            s.disp[i] += s.vel[i] * dt;
        }
        s.glow[i] *= powf(0.92f, dt * 60.0f);
    }
    s.prev_tx = in->touch_x;
    s.prev_down = in->touch_down;
}

static void bendy_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x080A14));

    for (int i = 0; i < NUM_STRINGS; i++) {
        float x0 = s.x[i];
        float dx = x0 - GFX_CX;
        float rem = 222.0f * 222.0f - dx * dx;
        if (rem <= 0.0f) continue;
        float hh = sqrtf(rem);
        float y_top = GFX_CY - hh;
        float y_bot = GFX_CY + hh;

        gfx_color_t col = gfx_hsv(160.0f + (float)i * 22.0f, 0.78f, 0.55f + s.glow[i] * 0.45f);
        const int segs = 12;
        float px = x0, py = y_top;
        for (int k = 1; k <= segs; k++) {
            float t = (float)k / (float)segs;
            float ny = y_top + (y_bot - y_top) * t;
            /* Bell-shaped displacement peaking near pluck_y */
            float env = sinf(t * 3.14159265f);
            float focus = 1.0f / (1.0f + fabsf(ny - s.pluck_y[i]) * 0.008f);
            float nx = x0 + s.disp[i] * env * (0.45f + 0.55f * focus);
            gfx_capsule(g, px, py, nx, ny, 3.0f + s.glow[i] * 2.5f, col, 240);
            px = nx;
            py = ny;
        }
    }
}

static void bendy_destroy(void) {}

const fidget_desc_t g_fidget_bendy = {
    .name = "Strings",
    .icon_glyph = "|",
    .accent_hex = 0xA78BFA,
    .create = bendy_create,
    .tick = bendy_tick,
    .render = bendy_render,
    .destroy = bendy_destroy,
};
