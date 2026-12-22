/* 28. Hourglass — flip device upside-down (IMU) or double-tap to invert sand flow! */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STREAM_GRAINS 48

typedef struct {
    float x, y, vy;
    bool active;
} hgrain_t;

static struct {
    float top_sand;   /* 0.0 .. 1.0 */
    float bot_sand;   /* 0.0 .. 1.0 */
    int dir;          /* +1 = top->bot, -1 = bot->top */
    float flip_cd;
    float sfx_t;
    hgrain_t grains[STREAM_GRAINS];
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void flip_hourglass(void)
{
    s.dir = -s.dir;
    s.flip_cd = 0.9f;
    for (int i = 0; i < STREAM_GRAINS; i++) s.grains[i].active = false;
    audio_play_sfx(SFX_POP, 0.95f, 0.65f);
}

static void hourglass_create(void)
{
    memset(&s, 0, sizeof(s));
    s.top_sand = 0.95f;
    s.bot_sand = 0.05f;
    s.dir = 1;
}

static void hourglass_tick(float dt, const bog_input_t *in)
{
    if (s.flip_cd > 0.0f) s.flip_cd -= dt;

    /* Flip via IMU orientation or double-tap */
    if (in->double_tap || (s.flip_cd <= 0.0f && ((s.dir == 1 && in->tilt_y < -0.58f) || (s.dir == -1 && in->tilt_y > 0.58f)))) {
        flip_hourglass();
    }

    /* Transfer sand between top and bottom bulbs (~25 s full run) */
    float rate = 0.042f * dt;
    bool flowing = false;
    if (s.dir == 1 && s.top_sand > 0.0f) {
        float d = (s.top_sand < rate) ? s.top_sand : rate;
        s.top_sand -= d;
        s.bot_sand += d;
        if (s.bot_sand > 1.0f) s.bot_sand = 1.0f;
        flowing = true;
    } else if (s.dir == -1 && s.bot_sand > 0.0f) {
        float d = (s.bot_sand < rate) ? s.bot_sand : rate;
        s.bot_sand -= d;
        s.top_sand += d;
        if (s.top_sand > 1.0f) s.top_sand = 1.0f;
        flowing = true;
    }

    if (flowing) {
        s.sfx_t -= dt;
        if (s.sfx_t <= 0.0f) {
            s.sfx_t = 0.14f;
            audio_play_sfx(SFX_SAND, 0.95f + frand01() * 0.25f, 0.30f);
        }
    }

    /* Stream falling grains through neck */
    for (int i = 0; i < STREAM_GRAINS; i++) {
        hgrain_t *gr = &s.grains[i];
        if (!gr->active) {
            if (flowing && frand01() < 0.25f) {
                gr->active = true;
                gr->x = GFX_CX + (frand01() - 0.5f) * 6.0f;
                gr->y = GFX_CY;
                gr->vy = (float)s.dir * (45.0f + frand01() * 40.0f);
            }
        } else {
            gr->vy += (float)s.dir * 380.0f * dt;
            gr->y  += gr->vy * dt;
            gr->x  += (frand01() - 0.5f) * 16.0f * dt;
            float limit_y = (s.dir == 1) ? (374.0f - s.bot_sand * 84.0f) : (92.0f + s.top_sand * 84.0f);
            if ((s.dir == 1 && gr->y >= limit_y) || (s.dir == -1 && gr->y <= limit_y)) {
                gr->active = false;
            }
        }
    }
}

static void hourglass_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x090812));

    /* Brass top and bottom endcaps */
    gfx_fill_rrect(g, GFX_CX - 112, 66, 224, 18, 9, gfx_hex(0xD97706));
    gfx_fill_rrect(g, GFX_CX - 112, 382, 224, 18, 9, gfx_hex(0xD97706));
    /* Side brass pillars */
    gfx_capsule(g, GFX_CX - 98, 84, GFX_CX - 98, 382, 4.0f, gfx_hex(0xB45309), 220);
    gfx_capsule(g, GFX_CX + 98, 84, GFX_CX + 98, 382, 4.0f, gfx_hex(0xB45309), 220);

    /* Glass silhouette (upper & lower cones meeting at neck) */
    gfx_fill_triangle(g, GFX_CX - 86, 86, GFX_CX + 86, 86, GFX_CX, GFX_CY + 6, gfx_hex(0x131D30));
    gfx_fill_triangle(g, GFX_CX - 86, 380, GFX_CX + 86, 380, GFX_CX, GFX_CY - 6, gfx_hex(0x131D30));

    /* Sand in top bulb */
    if (s.top_sand > 0.01f) {
        float h = sqrtf(s.top_sand) * 134.0f;
        float w = (h / 147.0f) * 80.0f;
        gfx_fill_triangle(g, GFX_CX - w, GFX_CY - h, GFX_CX + w, GFX_CY - h, GFX_CX, GFX_CY - 2, gfx_hex(0xFBBF24));
    }
    /* Sand in bottom bulb */
    if (s.bot_sand > 0.01f) {
        float h = s.bot_sand * 112.0f;
        gfx_fill_triangle(g, GFX_CX - 80, 378, GFX_CX + 80, 378, GFX_CX, 378 - h, gfx_hex(0xF59E0B));
        gfx_fill_triangle(g, GFX_CX - 66, 378, GFX_CX + 66, 378, GFX_CX, 378 - h * 0.85f, gfx_hex(0xFCD34D));
    }

    /* Falling sand grains */
    for (int i = 0; i < STREAM_GRAINS; i++) {
        if (s.grains[i].active) {
            gfx_fill_circle(g, s.grains[i].x, s.grains[i].y, 2.5f, gfx_hex(0xFDE68A));
        }
    }

    /* Glass outline */
    gfx_capsule(g, GFX_CX - 86, 86, GFX_CX - 6, GFX_CY, 3.0f, gfx_hex(0x7DD3FC), 160);
    gfx_capsule(g, GFX_CX + 86, 86, GFX_CX + 6, GFX_CY, 3.0f, gfx_hex(0x7DD3FC), 160);
    gfx_capsule(g, GFX_CX - 6, GFX_CY, GFX_CX - 86, 380, 3.0f, gfx_hex(0x7DD3FC), 160);
    gfx_capsule(g, GFX_CX + 6, GFX_CY, GFX_CX + 86, 380, 3.0f, gfx_hex(0x7DD3FC), 160);
}

static void hourglass_destroy(void) {}

const fidget_desc_t g_fidget_hourglass = {
    .name = "Hourglass",
    .icon_glyph = "H",
    .accent_hex = 0xFBBF24,
    .create = hourglass_create,
    .tick = hourglass_tick,
    .render = hourglass_render,
    .destroy = hourglass_destroy,
};
