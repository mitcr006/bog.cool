/* 20. Coin Flip / Decision Spinner — tap/flick/shake to settle tea-or-coffee disputes */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static struct {
    bool spinner_mode;  /* false=Coin Flip, true=Decision Spinner */
    /* Coin state */
    float flip_ang;
    float flip_vel;
    bool flipping;
    bool heads;
    /* Spinner state */
    float arrow_ang;
    float arrow_vel;
    int last_seg;
    float flash_t;
} s;

static void trigger_flip(void)
{
    if (!s.spinner_mode) {
        s.flipping = true;
        s.flip_vel = 26.0f + (float)(rand() % 14);
        s.heads = (rand() & 1) != 0;
        audio_play_sfx(SFX_DING, 1.35f, 0.80f);
    } else {
        s.arrow_vel = 22.0f + (float)(rand() % 18);
        audio_play_sfx(SFX_WHIR, 1.2f, 0.70f);
    }
}

static void coin_create(void)
{
    memset(&s, 0, sizeof(s));
    s.heads = true;
}

static void coin_tick(float dt, const bog_input_t *in)
{
    if (s.flash_t > 0.0f) s.flash_t -= dt;

    if (in->shake_event) {
        trigger_flip();
    } else if (in->tap) {
        if (in->touch_y > 350.0f && in->touch_y < 420.0f && fabsf(in->touch_x - GFX_CX) < 88.0f) {
            s.spinner_mode = !s.spinner_mode;
            audio_play_sfx(SFX_CLICK, 1.1f, 0.75f);
            return;
        }
        trigger_flip();
    }

    if (!s.spinner_mode) {
        if (s.flipping) {
            s.flip_ang += s.flip_vel * dt;
            s.flip_vel *= powf(0.955f, dt * 60.0f);
            if (s.flip_vel < 1.8f) {
                s.flipping = false;
                s.flip_ang = s.heads ? 0.0f : M_PI;
                s.flash_t = 0.30f;
                audio_play_sfx(SFX_SUCCESS, s.heads ? 1.10f : 0.92f, 0.85f);
            }
        }
    } else {
        if (fabsf(s.arrow_vel) > 0.05f) {
            s.arrow_ang += s.arrow_vel * dt;
            s.arrow_vel *= powf(0.968f, dt * 60.0f);
            int seg = (int)floorf(s.arrow_ang / (M_PI * 0.5f));
            if (seg != s.last_seg) {
                s.last_seg = seg;
                audio_play_sfx(SFX_RATCHET_CW, 0.95f + (float)(seg & 3) * 0.08f, 0.65f);
            }
            if (fabsf(s.arrow_vel) < 0.25f) {
                s.arrow_vel = 0.0f;
                s.flash_t = 0.35f;
                audio_play_sfx(SFX_SUCCESS, 1.05f, 0.85f);
            }
        }
    }
}

static void coin_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070B14));

    if (!s.spinner_mode) {
        float c = cosf(s.flip_ang);
        bool show_heads = (c >= 0.0f);
        float rx = 108.0f * (fabsf(c) < 0.08f ? 0.08f : fabsf(c));
        float ry = 108.0f;
        float cy = GFX_CY - 18.0f - (s.flipping ? (s.flip_vel * 1.4f) : 0.0f);

        gfx_color_t rim  = show_heads ? gfx_hex(0xF59E0B) : gfx_hex(0x94A3B8);
        gfx_color_t face = show_heads ? gfx_hex(0xFCD34D) : gfx_hex(0xCBD5E1);

        if (s.flash_t > 0.0f) {
            float a = s.flash_t / 0.30f;
            gfx_ring(g, GFX_CX, cy, 118.0f + (1.0f - a) * 42.0f, 6.0f, face, (uint8_t)(a * 210));
        }

        gfx_fill_ellipse(g, GFX_CX + 6.0f, cy, rx, ry, rim);
        gfx_fill_ellipse(g, GFX_CX, cy, rx, ry, face);
        if (rx > 34.0f) {
            gfx_fill_ellipse(g, GFX_CX, cy, rx * 0.82f, ry * 0.82f, rim);
            if (!s.flipping) {
                gfx_draw_text(g, GFX_CX - 45, (int)cy - 10, show_heads ? "HEADS" : "TAILS", 3, gfx_hex(0x0F172A));
            }
        }
    } else {
        /* 2-side / 4-quadrant Decision Wheel */
        float cy = GFX_CY - 12.0f;
        gfx_arc(g, GFX_CX, cy, 134.0f, -M_PI * 0.5f,  M_PI * 0.5f, 34.0f, gfx_hex(0x00F5D4), 210);
        gfx_arc(g, GFX_CX, cy, 134.0f,  M_PI * 0.5f,  M_PI * 1.5f, 34.0f, gfx_hex(0xFF5C8A), 210);
        gfx_draw_text(g, GFX_CX + 58, (int)cy - 8, "YES", 3, gfx_hex(0x00F5D4));
        gfx_draw_text(g, GFX_CX - 104, (int)cy - 8, "NO",  3, gfx_hex(0xFF5C8A));

        /* Spinning pointer arrow */
        float ax = GFX_CX + cosf(s.arrow_ang) * 102.0f;
        float ay = cy     + sinf(s.arrow_ang) * 102.0f;
        float bx = GFX_CX - cosf(s.arrow_ang) * 42.0f;
        float by = cy     - sinf(s.arrow_ang) * 42.0f;
        gfx_capsule(g, bx, by, ax, ay, 8.0f, gfx_hex(0xF8FAFC), 255);
        gfx_fill_circle(g, ax, ay, 13.0f, gfx_hex(0xFFD166));
        gfx_fill_circle(g, GFX_CX, cy, 20.0f, gfx_hex(0x1E293B));
        gfx_fill_circle(g, GFX_CX, cy, 10.0f, gfx_hex(0xF8FAFC));
    }

    /* Mode toggle pill */
    gfx_fill_rrect(g, GFX_CX - 76, 360, 152, 40, 20, gfx_hex(0x162432));
    gfx_draw_text(g, GFX_CX - (s.spinner_mode ? 42 : 24), 373, s.spinner_mode ? "SPINNER" : "COIN", 2, gfx_hex(0xFFD166));
}

static void coin_destroy(void) {}

const fidget_desc_t g_fidget_coin = {
    .name = "Coin",
    .icon_glyph = "$",
    .accent_hex = 0xFCD34D,
    .create = coin_create,
    .tick = coin_tick,
    .render = coin_render,
    .destroy = coin_destroy,
};
