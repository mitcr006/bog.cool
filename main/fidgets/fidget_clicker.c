/* 21. Clicker Counter — big domed tactile tally button with spring bounce & milestone pop */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include "core/storage.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    int count;
    float press_anim; /* 0..1 */
    float ring_t;
    float jolt_y;
} s;

static void clicker_create(void)
{
    memset(&s, 0, sizeof(s));
}

static void clicker_tick(float dt, const bog_input_t *in)
{
    s.press_anim *= powf(0.76f, dt * 60.0f);
    s.jolt_y *= powf(0.68f, dt * 60.0f);
    if (s.ring_t > 0.0f) s.ring_t -= dt;

    if (in->touch_just_pressed) {
        /* Bottom pills: -1 (left) and RST (right) */
        if (in->touch_y > 346.0f && in->touch_y < 416.0f) {
            if (in->touch_x < GFX_CX - 10.0f && s.count > 0) {
                s.count--;
                audio_play_sfx(SFX_CLICK, 0.80f, 0.70f);
                return;
            } else if (in->touch_x > GFX_CX + 10.0f && s.count > 0) {
                s.count = 0;
                audio_play_sfx(SFX_POP, 0.72f, 0.75f);
                return;
            }
        }
        /* Big center button */
        if (hypotf(in->touch_x - GFX_CX, in->touch_y - (GFX_CY - 16.0f)) < 145.0f) {
            s.count++;
            s.press_anim = 1.0f;
            s.ring_t = 0.28f;
            s.jolt_y = 3.0f;
            if (s.count % 10 == 0) {
                audio_play_sfx(SFX_SUCCESS, 1.05f, 0.85f);
            } else {
                audio_play_sfx(SFX_DETENT_CLACK, 0.92f + (float)(s.count % 10) * 0.04f, 0.92f);
            }
        }
    }
}

static void clicker_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070A13));
    g->offset_y += (int16_t)roundf(s.jolt_y);

    gfx_color_t accent = gfx_hex(storage_get_accent_hex());
    float cy = GFX_CY - 18.0f;

    if (s.ring_t > 0.0f) {
        float a = s.ring_t / 0.28f;
        gfx_ring(g, GFX_CX, cy, 128.0f + (1.0f - a) * 65.0f, 7.0f, accent, (uint8_t)(a * 210));
    }

    /* Recessed bezel + domed button */
    gfx_fill_circle(g, GFX_CX, cy + 6.0f, 134.0f, gfx_hex(0x161E31));
    float br = 122.0f - s.press_anim * 10.0f;
    float by = cy + s.press_anim * 6.0f;
    gfx_fill_circle(g, GFX_CX, by, br, accent);
    gfx_fill_circle(g, GFX_CX, by, br - 10.0f, gfx_hex(0x0E1626));
    gfx_ring(g, GFX_CX, by, br - 4.0f, 6.0f, accent, 255);

    /* Huge centered tally number */
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", s.count);
    int len = (int)strlen(buf);
    int sc = (len <= 2) ? 9 : ((len == 3) ? 7 : 5);
    int tw = len * 6 * sc;
    gfx_draw_text(g, GFX_CX - tw / 2, (int)by - (7 * sc) / 2, buf, sc, gfx_hex(0xF8FAFC));

    /* Bottom -1 and RST pills */
    gfx_fill_rrect(g, 112, 356, 102, 40, 20, gfx_hex(0x162033));
    gfx_draw_text(g, 151, 369, "-1", 2, gfx_hex(0x94A3B8));

    gfx_fill_rrect(g, 252, 356, 102, 40, 20, gfx_hex(0x281722));
    gfx_draw_text(g, 285, 369, "RST", 2, gfx_hex(0xFF5C8A));

    g->offset_y -= (int16_t)roundf(s.jolt_y);
}

static void clicker_destroy(void) {}

const fidget_desc_t g_fidget_clicker = {
    .name = "Clicker",
    .icon_glyph = "+",
    .accent_hex = 0x00F5D4,
    .create = clicker_create,
    .tick = clicker_tick,
    .render = clicker_render,
    .destroy = clicker_destroy,
};
