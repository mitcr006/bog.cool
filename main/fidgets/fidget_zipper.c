/* 8. Zipper — vertical interlocking teeth with pull tab & direction-aware zip SFX */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#define ZIP_Y0     76.0f
#define ZIP_Y1     390.0f
#define ZIP_TEETH  22

static struct {
    float pull_y;
    int last_tooth;
    bool grabbing;
    float jolt_x;
} s;

static void zipper_create(void)
{
    memset(&s, 0, sizeof(s));
    s.pull_y = ZIP_Y0 + 30.0f;
    s.last_tooth = 2;
}

static void zipper_tick(float dt, const bog_input_t *in)
{
    if (in->touch_just_pressed && fabsf(in->touch_x - GFX_CX) < 105.0f) {
        s.grabbing = true;
    }

    if (s.grabbing && in->touch_down) {
        float ty = in->touch_y;
        if (ty < ZIP_Y0) ty = ZIP_Y0;
        if (ty > ZIP_Y1) ty = ZIP_Y1;
        s.pull_y += (ty - s.pull_y) * (1.0f - powf(0.30f, dt * 60.0f));
    } else {
        s.grabbing = false;
    }

    int cur_tooth = (int)(((s.pull_y - ZIP_Y0) / (ZIP_Y1 - ZIP_Y0)) * (float)ZIP_TEETH);
    if (cur_tooth != s.last_tooth) {
        bool opening = (cur_tooth > s.last_tooth);
        s.last_tooth = cur_tooth;
        s.jolt_x = opening ? 2.0f : -2.0f;
        float frac = (float)cur_tooth / (float)ZIP_TEETH;
        if (opening) {
            audio_play_sfx(SFX_ZIP_OPEN, 0.85f + frac * 0.45f, 0.85f);
        } else {
            audio_play_sfx(SFX_ZIP_CLOSE, 1.25f - frac * 0.40f, 0.85f);
        }
        haptics_play(HAPTIC_TICK);
    }
    s.jolt_x *= powf(0.65f, dt * 60.0f);
}

static void zipper_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x0A0F1D));
    g->offset_x += (int16_t)roundf(s.jolt_x);

    /* Revealed bright inner fabric above the pull */
    float open_h = s.pull_y - ZIP_Y0;
    if (open_h > 4.0f) {
        float spread = open_h * 0.36f;
        if (spread > 110.0f) spread = 110.0f;
        gfx_fill_triangle(g, GFX_CX - spread, ZIP_Y0 - 30, GFX_CX + spread, ZIP_Y0 - 30, GFX_CX, s.pull_y, gfx_hex(0x14B8A6));
        gfx_fill_triangle(g, GFX_CX - spread * 0.65f, ZIP_Y0 - 30, GFX_CX + spread * 0.65f, ZIP_Y0 - 30, GFX_CX, s.pull_y - 12, gfx_hex(0x2DD4BF));
    }

    /* Interlocking teeth */
    float step = (ZIP_Y1 - ZIP_Y0) / (float)ZIP_TEETH;
    for (int i = 0; i <= ZIP_TEETH; i++) {
        float y = ZIP_Y0 + (float)i * step;
        float sep = 0.0f;
        if (y < s.pull_y) {
            sep = (s.pull_y - y) * 0.36f;
            if (sep > 110.0f) sep = 110.0f;
        }
        float l_x = GFX_CX - sep - 14.0f;
        float r_x = GFX_CX + sep + 2.0f;
        gfx_fill_rrect(g, l_x, y - 4.0f, 14.0f, 8.0f, 3.0f, gfx_hex(0xE2E8F0));
        gfx_fill_rrect(g, r_x, y + 2.0f, 14.0f, 8.0f, 3.0f, gfx_hex(0xCBD5E1));
    }

    /* Zipper slider body + pull tab */
    gfx_fill_rrect(g, GFX_CX - 18, s.pull_y - 16, 36, 34, 9, gfx_hex(0xF59E0B));
    gfx_fill_rrect(g, GFX_CX - 11, s.pull_y + 12, 22, 42, 10, gfx_hex(0xFBBF24));
    gfx_fill_circle(g, GFX_CX, s.pull_y + 38, 6.0f, gfx_hex(0x0A0F1D));

    g->offset_x -= (int16_t)roundf(s.jolt_x);
}

static void zipper_destroy(void) {}

const fidget_desc_t g_fidget_zipper = {
    .name = "Zipper",
    .icon_glyph = "Z",
    .accent_hex = 0xFBBF24,
    .create = zipper_create,
    .tick = zipper_tick,
    .render = zipper_render,
    .destroy = zipper_destroy,
};
