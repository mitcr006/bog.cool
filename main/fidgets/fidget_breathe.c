/* 22. Breathing Pacer — 4-4-4 expanding/holding/contracting calm circle */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static struct {
    int phase;        /* 0=INHALE (4s), 1=HOLD (4s), 2=EXHALE (4s) */
    float phase_t;
    bool paused;
    float time_s;
} s;

static void breathe_create(void)
{
    memset(&s, 0, sizeof(s));
    audio_play_sfx(SFX_PLINK, 0.75f, 0.45f);
}

static void breathe_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    if (in->tap) {
        s.paused = !s.paused;
        audio_play_sfx(SFX_PLINK, s.paused ? 0.65f : 0.90f, 0.40f);
    }
    if (s.paused) return;

    s.phase_t += dt;
    if (s.phase_t >= 4.0f) {
        s.phase_t -= 4.0f;
        s.phase = (s.phase + 1) % 3;
        const float notes[3] = { 0.75f, 1.00f, 0.63f };
        audio_play_sfx(SFX_PLINK, notes[s.phase], 0.42f);
        if (s.phase == 0) {
            haptics_play(HAPTIC_HEARTBEAT);
        }
    }
}

static void breathe_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x040B14));

    float u = s.phase_t / 4.0f;
    float smooth = 0.5f - 0.5f * cosf(u * M_PI);
    float level = 0.0f;
    if (s.phase == 0)      level = smooth;          /* Expand */
    else if (s.phase == 1) level = 1.0f;            /* Hold */
    else                   level = 1.0f - smooth;   /* Contract */

    float base_r = 46.0f + level * 116.0f;

    /* Outer phase-progress arc */
    gfx_color_t col = (s.phase == 0) ? gfx_hex(0x38BDF8) :
                      (s.phase == 1) ? gfx_hex(0x00F5D4) : gfx_hex(0x818CF8);
    gfx_ring(g, GFX_CX, GFX_CY, 206.0f, 5.0f, gfx_hex(0x132033), 200);
    gfx_arc(g, GFX_CX, GFX_CY, 206.0f, -M_PI * 0.5f, -M_PI * 0.5f + u * 2.0f * M_PI, 6.0f, col, 220);

    /* Layered translucent breathing petals / halos */
    gfx_fill_circle_a(g, GFX_CX, GFX_CY, base_r + 28.0f, col, 35);
    gfx_fill_circle_a(g, GFX_CX, GFX_CY, base_r + 12.0f, col, 65);
    gfx_fill_circle_a(g, GFX_CX, GFX_CY, base_r,         col, 145);
    gfx_ring(g, GFX_CX, GFX_CY, base_r, 4.0f, gfx_hex(0xE0F2FE), 200);

    /* Gentle phase label & 1..4 count */
    const char *lbl = s.paused ? "PAUSED" : ((s.phase == 0) ? "INHALE" : ((s.phase == 1) ? "HOLD" : "EXHALE"));
    int lw = (int)strlen(lbl) * 12;
    gfx_draw_text(g, GFX_CX - lw / 2, GFX_CY - 16, lbl, 2, gfx_hex(0xF8FAFC));

    char nbuf[16];
    snprintf(nbuf, sizeof(nbuf), "%d", 1 + (int)s.phase_t);
    gfx_draw_text(g, GFX_CX - 9, GFX_CY + 8, nbuf, 3, gfx_hex(0xE0F2FE));
}

static void breathe_destroy(void) {}

const fidget_desc_t g_fidget_breathe = {
    .name = "Breathe",
    .icon_glyph = "B",
    .accent_hex = 0x38BDF8,
    .create = breathe_create,
    .tick = breathe_tick,
    .render = breathe_render,
    .destroy = breathe_destroy,
};
