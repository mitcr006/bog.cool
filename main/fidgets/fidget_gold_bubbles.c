/* Unlockable Fidget: Golden Bubbles — unlocks at 5,000 total taps */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_GOLD_BUBBLES 42
#define GOLD_BUBBLE_R    26.0f

typedef struct {
    float x, y;
    bool popped;
    float inflate;
    float reinflate_t;
    float pop_flash;
} gold_bubble_t;

static struct {
    gold_bubble_t b[MAX_GOLD_BUBBLES];
    int count;
    float time_s;
} s;

static void gold_bubbles_create(void)
{
    memset(&s, 0, sizeof(s));
    const float dx = 62.0f;
    const float dy = 54.0f;
    for (int row = -3; row <= 3; row++) {
        float y = GFX_CY + (float)row * dy;
        float x_off = (row & 1) ? (dx * 0.5f) : 0.0f;
        for (int col = -3; col <= 3; col++) {
            float x = GFX_CX + (float)col * dx + x_off;
            if (hypotf(x - GFX_CX, y - GFX_CY) <= 186.0f && s.count < MAX_GOLD_BUBBLES) {
                gold_bubble_t *bb = &s.b[s.count++];
                bb->x = x;
                bb->y = y;
                bb->popped = false;
                bb->inflate = 1.0f;
            }
        }
    }
}

static void gold_bubbles_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;

    /* Shake re-inflates the golden sheet with a celebratory chime */
    if (in->shake_event) {
        for (int i = 0; i < s.count; i++) {
            s.b[i].popped = false;
            s.b[i].reinflate_t = 0.0f;
        }
        audio_play_sfx(SFX_SUCCESS, 1.25f, 0.75f);
        haptics_play(HAPTIC_SUCCESS);
    }

    for (int i = 0; i < s.count; i++) {
        gold_bubble_t *bb = &s.b[i];
        if (bb->pop_flash > 0.0f) bb->pop_flash -= dt;

        if (in->touch_down && !bb->popped && bb->inflate > 0.72f) {
            if (hypotf(in->touch_x - bb->x, in->touch_y - bb->y) < GOLD_BUBBLE_R + 4.0f) {
                bb->popped = true;
                bb->inflate = 0.0f;
                bb->pop_flash = 0.24f;
                bb->reinflate_t = 5.5f + (float)(rand() % 30) * 0.1f;
                /* Brighter crystalline golden pop pitch + subtle shimmer chime */
                float pitch = 1.22f + (float)(rand() % 46) * 0.01f;
                audio_play_sfx(SFX_POP, pitch, 0.90f);
                audio_play_sfx(SFX_PLINK, pitch * 1.12f, 0.28f);
                haptics_play(HAPTIC_POP);
            }
        }

        if (bb->popped) {
            bb->reinflate_t -= dt;
            if (bb->reinflate_t <= 0.0f) {
                bb->popped = false;
            }
        } else if (bb->inflate < 1.0f) {
            bb->inflate += dt * 1.5f;
            if (bb->inflate > 1.0f) bb->inflate = 1.0f;
        }
    }
}

static void gold_bubbles_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x130D02));
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, gfx_hex(0xFFD700), 65);

    for (int i = 0; i < s.count; i++) {
        const gold_bubble_t *bb = &s.b[i];
        if (bb->pop_flash > 0.0f) {
            float a = bb->pop_flash / 0.24f;
            gfx_ring(g, bb->x, bb->y, GOLD_BUBBLE_R + (1.0f - a) * 16.0f, 4.5f, gfx_hex(0xFFD700), (uint8_t)(a * 235));
            gfx_draw_star(g, bb->x, bb->y, 12.0f * a, 5.0f * a, s.time_s * 5.0f + (float)i, gfx_hex(0xFEF3C7));
        }

        if (bb->popped) {
            gfx_ring(g, bb->x, bb->y, GOLD_BUBBLE_R - 2.0f, 2.0f, gfx_hex(0x4A3509), 160);
            gfx_line(g, bb->x - 10, bb->y - 6, bb->x + 9, bb->y + 8, gfx_hex(0x6B4D10));
            gfx_line(g, bb->x + 8, bb->y - 9, bb->x - 7, bb->y + 7, gfx_hex(0x6B4D10));
        } else {
            float r = GOLD_BUBBLE_R * (0.45f + 0.55f * bb->inflate);
            float shimmer = 0.5f + 0.5f * sinf(s.time_s * 2.8f + (float)i * 0.45f);
            gfx_fill_circle_a(g, bb->x, bb->y, r, gfx_hex(0xF59E0B), (uint8_t)(85 + bb->inflate * 85));
            gfx_fill_circle_a(g, bb->x, bb->y, r * 0.72f, gfx_hex(0xFFD700), (uint8_t)(40 + shimmer * 50));
            gfx_ring(g, bb->x, bb->y, r - 1.5f, 3.0f, gfx_hex(0xFDE68A), (uint8_t)(135 + bb->inflate * 110));
            gfx_fill_ellipse(g, bb->x - r * 0.30f, bb->y - r * 0.32f, r * 0.28f, r * 0.18f, gfx_hex(0xFFFBEB));
        }
    }
}

static void gold_bubbles_destroy(void) {}

const fidget_desc_t g_fidget_gold_bubbles = {
    .name = "Gold Bubbles",
    .icon_glyph = "*",
    .accent_hex = 0xFFD700,
    .create = gold_bubbles_create,
    .tick = gold_bubbles_tick,
    .render = gold_bubbles_render,
    .destroy = gold_bubbles_destroy,
};
