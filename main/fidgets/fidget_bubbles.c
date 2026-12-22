/* 23. Bubble Wrap — hex sheet of glossy bubbles, drag to pop in runs, slowly re-inflates */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BUBBLES 42
#define BUBBLE_R    26.0f

typedef struct {
    float x, y;
    bool popped;
    float inflate;    /* 1.0 = plump, 0.0 = flat */
    float reinflate_t;
    float pop_flash;
} bubble_t;

static struct {
    bubble_t b[MAX_BUBBLES];
    int count;
} s;

static void bubbles_create(void)
{
    memset(&s, 0, sizeof(s));
    const float dx = 62.0f;
    const float dy = 54.0f;
    for (int row = -3; row <= 3; row++) {
        float y = GFX_CY + (float)row * dy;
        float x_off = (row & 1) ? (dx * 0.5f) : 0.0f;
        for (int col = -3; col <= 3; col++) {
            float x = GFX_CX + (float)col * dx + x_off;
            if (hypotf(x - GFX_CX, y - GFX_CY) <= 186.0f && s.count < MAX_BUBBLES) {
                bubble_t *bb = &s.b[s.count++];
                bb->x = x;
                bb->y = y;
                bb->popped = false;
                bb->inflate = 1.0f;
            }
        }
    }
}

static void bubbles_tick(float dt, const bog_input_t *in)
{
    /* Shake re-inflates the whole sheet! */
    if (in->shake_event) {
        for (int i = 0; i < s.count; i++) {
            s.b[i].popped = false;
            s.b[i].reinflate_t = 0.0f;
        }
        audio_play_sfx(SFX_SUCCESS, 1.15f, 0.70f);
    }

    for (int i = 0; i < s.count; i++) {
        bubble_t *bb = &s.b[i];
        if (bb->pop_flash > 0.0f) bb->pop_flash -= dt;

        /* Drag or tap pops intact bubbles in rapid runs */
        if (in->touch_down && !bb->popped && bb->inflate > 0.72f) {
            if (hypotf(in->touch_x - bb->x, in->touch_y - bb->y) < BUBBLE_R + 4.0f) {
                bb->popped = true;
                bb->inflate = 0.0f;
                bb->pop_flash = 0.18f;
                bb->reinflate_t = 6.0f + (float)(rand() % 35) * 0.1f;
                float pitch = 0.85f + (float)(rand() % 45) * 0.01f;
                audio_play_sfx(SFX_POP, pitch, 0.90f);
                haptics_play(HAPTIC_POP);
            }
        }

        if (bb->popped) {
            bb->reinflate_t -= dt;
            if (bb->reinflate_t <= 0.0f) {
                bb->popped = false;
            }
        } else if (bb->inflate < 1.0f) {
            bb->inflate += dt * 1.4f;
            if (bb->inflate > 1.0f) bb->inflate = 1.0f;
        }
    }
}

static void bubbles_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x07131E));

    for (int i = 0; i < s.count; i++) {
        const bubble_t *bb = &s.b[i];
        if (bb->pop_flash > 0.0f) {
            float a = bb->pop_flash / 0.18f;
            gfx_ring(g, bb->x, bb->y, BUBBLE_R + (1.0f - a) * 14.0f, 4.0f, gfx_hex(0x7DD3FC), (uint8_t)(a * 220));
        }

        if (bb->popped) {
            /* Crinkled flat popped bubble */
            gfx_ring(g, bb->x, bb->y, BUBBLE_R - 2.0f, 2.0f, gfx_hex(0x1E3A5F), 150);
            gfx_line(g, bb->x - 10, bb->y - 6, bb->x + 9, bb->y + 8, gfx_hex(0x334155));
            gfx_line(g, bb->x + 8, bb->y - 9, bb->x - 7, bb->y + 7, gfx_hex(0x334155));
        } else {
            float r = BUBBLE_R * (0.45f + 0.55f * bb->inflate);
            gfx_fill_circle_a(g, bb->x, bb->y, r, gfx_hex(0x38BDF8), (uint8_t)(70 + bb->inflate * 70));
            gfx_ring(g, bb->x, bb->y, r - 1.5f, 3.0f, gfx_hex(0xBAE6FD), (uint8_t)(120 + bb->inflate * 110));
            /* Glossy dome highlight */
            gfx_fill_ellipse(g, bb->x - r * 0.30f, bb->y - r * 0.32f, r * 0.28f, r * 0.18f, gfx_hex(0xFFFFFF));
        }
    }
}

static void bubbles_destroy(void) {}

const fidget_desc_t g_fidget_bubbles = {
    .name = "Bubbles",
    .icon_glyph = "o",
    .accent_hex = 0x38BDF8,
    .create = bubbles_create,
    .tick = bubbles_tick,
    .render = bubbles_render,
    .destroy = bubbles_destroy,
};
