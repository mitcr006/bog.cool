/* 9. Cracked Glass — procedural branching cracks on tap; shake to shatter & clear */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define MAX_SEGS 220

typedef struct {
    float x0, y0, x1, y1;
    uint8_t thick;
} crack_seg_t;

static struct {
    crack_seg_t segs[MAX_SEGS];
    int seg_count;
    float flash_t;
    float impact_x, impact_y;
    float clear_flash;
} s;

static float frand_range(float a, float b)
{
    return a + ((float)(rand() & 0x7FFF) / 32767.0f) * (b - a);
}

static void add_branch(float x, float y, float ang, float len, int depth)
{
    if (depth <= 0 || s.seg_count >= MAX_SEGS) return;
    float nx = x + cosf(ang) * len;
    float ny = y + sinf(ang) * len;
    s.segs[s.seg_count++] = (crack_seg_t){ x, y, nx, ny, (uint8_t)(depth > 2 ? 2 : 1) };

    if (hypotf(nx - GFX_CX, ny - GFX_CY) > 224.0f) return;

    add_branch(nx, ny, ang + frand_range(-0.35f, 0.35f), len * frand_range(0.75f, 0.95f), depth - 1);
    if ((rand() % 100) < 42 && s.seg_count < MAX_SEGS) {
        float side = (rand() & 1) ? 1.0f : -1.0f;
        add_branch(nx, ny, ang + side * frand_range(0.45f, 0.95f), len * 0.65f, depth - 2);
    }
}

static void spawn_crack(float x, float y)
{
    int rays = 6 + (rand() % 4);
    float base = frand_range(0.0f, 2.0f * M_PI);
    for (int i = 0; i < rays; i++) {
        float a = base + (float)i * (2.0f * M_PI / (float)rays) + frand_range(-0.22f, 0.22f);
        add_branch(x, y, a, frand_range(26.0f, 44.0f), 4);
    }
    s.impact_x = x;
    s.impact_y = y;
    s.flash_t = 0.20f;
    audio_play_sfx(SFX_GLASS_CRACK, frand_range(0.85f, 1.25f), 0.90f);
}

static void glass_create(void)
{
    memset(&s, 0, sizeof(s));
}

static void glass_tick(float dt, const bog_input_t *in)
{
    if (in->shake_event && s.seg_count > 0) {
        s.seg_count = 0;
        s.clear_flash = 0.35f;
        audio_play_sfx(SFX_GLASS_CRACK, 1.45f, 0.95f);
        audio_play_sfx(SFX_POP, 1.3f, 0.6f);
    }

    if (in->touch_just_pressed) {
        if (s.seg_count > MAX_SEGS - 25) {
            /* Trim oldest segments so cracking stays crisp */
            memmove(&s.segs[0], &s.segs[40], (size_t)(s.seg_count - 40) * sizeof(crack_seg_t));
            s.seg_count -= 40;
        }
        spawn_crack(in->touch_x, in->touch_y);
    }

    if (s.flash_t > 0.0f) s.flash_t -= dt;
    if (s.clear_flash > 0.0f) s.clear_flash -= dt;
}

static void glass_render(gfx_ctx_t *g)
{
    /* Sleek dark glass pane */
    gfx_clear(g, gfx_hex(0x0A1320));
    /* Subtle diagonal glass sheen */
    gfx_capsule(g, 110, 90, 290, 270, 55.0f, gfx_hex(0x16263D), 40);
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 4.0f, gfx_hex(0x38BDF8), 90);

    for (int i = 0; i < s.seg_count; i++) {
        const crack_seg_t *sg = &s.segs[i];
        gfx_capsule(g, sg->x0 + 1.5f, sg->y0 + 1.5f, sg->x1 + 1.5f, sg->y1 + 1.5f, (float)sg->thick, gfx_hex(0x38BDF8), 110);
        gfx_line(g, sg->x0, sg->y0, sg->x1, sg->y1, gfx_hex(0xF8FAFC));
    }

    if (s.flash_t > 0.0f) {
        float a = s.flash_t / 0.20f;
        gfx_fill_circle_a(g, s.impact_x, s.impact_y, 24.0f * a, gfx_hex(0xFFFFFF), (uint8_t)(a * 220));
    }
    if (s.clear_flash > 0.0f) {
        float a = s.clear_flash / 0.35f;
        gfx_ring(g, GFX_CX, GFX_CY, 40.0f + (1.0f - a) * 190.0f, 12.0f, gfx_hex(0xE0F2FE), (uint8_t)(a * 200));
    }
}

static void glass_destroy(void) {}

const fidget_desc_t g_fidget_glass = {
    .name = "Glass",
    .icon_glyph = "X",
    .accent_hex = 0xE0F2FE,
    .create = glass_create,
    .tick = glass_tick,
    .render = glass_render,
    .destroy = glass_destroy,
};
