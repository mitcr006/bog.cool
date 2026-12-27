/* 30. Kaleidoscope — draw with one finger, mirrored into 6-fold neon symmetry; shake to clear */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static struct {
    uint16_t *canvas;  /* 466x466 persistent PSRAM canvas */
    bool has_prev;
    float prev_x, prev_y;
    float hue;
    float sfx_cd;
    float clear_flash;
} s;

static void clear_canvas(void)
{
    if (!s.canvas) return;
    gfx_ctx_t cg = { .fb = s.canvas, .offset_x = 0, .offset_y = 0 };
    gfx_clear(&cg, gfx_hex(0x04050B));
    /* Subtle 6-sector guide lines */
    for (int i = 0; i < 6; i++) {
        float a = (float)i * (M_PI / 3.0f);
        gfx_line(&cg, GFX_CX, GFX_CY, GFX_CX + cosf(a) * 222.0f, GFX_CY + sinf(a) * 222.0f, gfx_hex(0x131726));
    }
}

static void kaleido_create(void)
{
    if (s.canvas) {
        heap_caps_free(s.canvas);
    }
    memset(&s, 0, sizeof(s));
    s.canvas = heap_caps_malloc(GFX_W * GFX_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.hue = 180.0f;
    clear_canvas();
}

static void draw_sym_segment(float x0, float y0, float x1, float y1, gfx_color_t col)
{
    if (!s.canvas) return;
    gfx_ctx_t cg = { .fb = s.canvas, .offset_x = 0, .offset_y = 0 };
    float dx0 = x0 - GFX_CX, dy0 = y0 - GFX_CY;
    float dx1 = x1 - GFX_CX, dy1 = y1 - GFX_CY;

    for (int k = 0; k < 6; k++) {
        float a = (float)k * (2.0f * M_PI / 6.0f);
        float ca = cosf(a), sa = sinf(a);

        /* Rotational copy */
        float rx0 = GFX_CX + dx0 * ca - dy0 * sa;
        float ry0 = GFX_CY + dx0 * sa + dy0 * ca;
        float rx1 = GFX_CX + dx1 * ca - dy1 * sa;
        float ry1 = GFX_CY + dx1 * sa + dy1 * ca;
        gfx_capsule(&cg, rx0, ry0, rx1, ry1, 4.5f, col, 240);

        /* Mirror copy (12-way kaleidoscopic reflection) */
        float mx0 = GFX_CX + dx0 * ca + dy0 * sa;
        float my0 = GFX_CY + dx0 * sa - dy0 * ca;
        float mx1 = GFX_CX + dx1 * ca + dy1 * sa;
        float my1 = GFX_CY + dx1 * sa - dy1 * ca;
        gfx_capsule(&cg, mx0, my0, mx1, my1, 4.5f, col, 240);
    }
}

static void kaleido_tick(float dt, const bog_input_t *in)
{
    if (s.sfx_cd > 0.0f) s.sfx_cd -= dt;
    if (s.clear_flash > 0.0f) s.clear_flash -= dt;

    if (in->shake_event) {
        clear_canvas();
        s.clear_flash = 0.30f;
        audio_play_sfx(SFX_POP, 1.35f, 0.75f);
        return;
    }

    if (in->touch_down) {
        s.hue = fmodf(s.hue + dt * 55.0f, 360.0f);
        gfx_color_t col = gfx_hsv(s.hue, 0.92f, 1.0f);
        if (s.has_prev) {
            float step = hypotf(in->touch_x - s.prev_x, in->touch_y - s.prev_y);
            if (step > 1.5f) {
                draw_sym_segment(s.prev_x, s.prev_y, in->touch_x, in->touch_y, col);
                if (s.sfx_cd <= 0.0f && step > 5.0f) {
                    s.sfx_cd = 0.14f;
                    audio_play_sfx(SFX_PLINK, 0.75f + (s.hue / 360.0f) * 0.90f, 0.32f);
                }
            }
        } else {
            draw_sym_segment(in->touch_x, in->touch_y, in->touch_x + 0.5f, in->touch_y + 0.5f, col);
        }
        s.prev_x = in->touch_x;
        s.prev_y = in->touch_y;
        s.has_prev = true;
    } else {
        s.has_prev = false;
    }
}

static void kaleido_render(gfx_ctx_t *g)
{
    if (s.canvas) {
        memcpy(g->fb, s.canvas, GFX_W * GFX_H * sizeof(uint16_t));
    } else {
        gfx_clear(g, gfx_hex(0x04050B));
    }

    if (s.clear_flash > 0.0f) {
        float a = s.clear_flash / 0.30f;
        gfx_ring(g, GFX_CX, GFX_CY, 30.0f + (1.0f - a) * 195.0f, 10.0f, gfx_hex(0xFFFFFF), (uint8_t)(a * 210));
    }
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 4.0f, gfx_hsv(s.hue, 0.8f, 0.9f), 140);
}

static void kaleido_destroy(void)
{
    if (s.canvas) {
        heap_caps_free(s.canvas);
        s.canvas = NULL;
    }
}

const fidget_desc_t g_fidget_kaleidoscope = {
    .name = "Kaleido",
    .icon_glyph = "*",
    .accent_hex = 0xE879F9,
    .create = kaleido_create,
    .tick = kaleido_tick,
    .render = kaleido_render,
    .destroy = kaleido_destroy,
};
