/* 32. Simon — four glowing quadrants, tones in sequence, repeat it back! */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define SIMON_MAX 40

typedef enum {
    SIMON_READY = 0,
    SIMON_SHOW,
    SIMON_INPUT,
    SIMON_ROUND_OK,
    SIMON_GAME_OVER
} simon_state_t;

/* 0=TL Green, 1=TR Red, 2=BL Yellow, 3=BR Blue */
static const uint32_t s_q_dim[4] = { 0x064E3B, 0x7F1D1D, 0x78350F, 0x1E3A8A };
static const uint32_t s_q_lit[4] = { 0x34D399, 0xFB7185, 0xFDE047, 0x38BDF8 };
static const float    s_q_pitch[4] = { 0.841f, 1.059f, 1.260f, 1.587f };

static struct {
    simon_state_t state;
    uint8_t seq[SIMON_MAX];
    int seq_len;
    int step;
    int score;
    int best;
    int lit_q;       /* -1 = none, 0..3 = lit quadrant */
    float timer;
} s;

static void start_game(void)
{
    s.seq_len = 1;
    s.seq[0] = (uint8_t)(rand() & 3);
    s.step = 0;
    s.score = 0;
    s.lit_q = -1;
    s.state = SIMON_SHOW;
    s.timer = 0.45f;
}

static void simon_create(void)
{
    memset(&s, 0, sizeof(s));
    s.lit_q = -1;
    s.state = SIMON_READY;
}

static int quadrant_from_xy(float x, float y)
{
    if (hypotf(x - GFX_CX, y - GFX_CY) < 58.0f) return -1;
    bool right = (x >= GFX_CX);
    bool bot   = (y >= GFX_CY);
    if (!bot && !right) return 0;
    if (!bot &&  right) return 1;
    if ( bot && !right) return 2;
    return 3;
}

static void simon_tick(float dt, const bog_input_t *in)
{
    switch (s.state) {
        case SIMON_READY:
        case SIMON_GAME_OVER:
            if (s.timer > 0.0f) s.timer -= dt;
            if (in->tap && s.timer <= 0.0f) {
                start_game();
            }
            break;

        case SIMON_SHOW:
            s.timer -= dt;
            if (s.timer <= 0.0f) {
                if (s.lit_q < 0) {
                    if (s.step >= s.seq_len) {
                        s.state = SIMON_INPUT;
                        s.step = 0;
                        s.lit_q = -1;
                    } else {
                        s.lit_q = s.seq[s.step];
                        audio_play_sfx(SFX_PLINK, s_q_pitch[s.lit_q], 0.90f);
                        s.timer = (s.seq_len > 8) ? 0.34f : 0.44f;
                    }
                } else {
                    s.lit_q = -1;
                    s.step++;
                    s.timer = 0.16f;
                }
            }
            break;

        case SIMON_INPUT:
            if (s.timer > 0.0f) {
                s.timer -= dt;
                if (s.timer <= 0.0f) s.lit_q = -1;
            }
            if (in->touch_just_pressed) {
                int q = quadrant_from_xy(in->touch_x, in->touch_y);
                if (q >= 0) {
                    s.lit_q = q;
                    s.timer = 0.24f;
                    if (q == s.seq[s.step]) {
                        audio_play_sfx(SFX_PLINK, s_q_pitch[q], 0.90f);
                        s.step++;
                        if (s.step >= s.seq_len) {
                            s.score = s.seq_len;
                            if (s.score > s.best) s.best = s.score;
                            s.state = SIMON_ROUND_OK;
                            s.timer = 0.65f;
                        }
                    } else {
                        audio_play_sfx(SFX_ERROR, 0.85f, 0.95f);
                        s.state = SIMON_GAME_OVER;
                        s.timer = 0.55f;
                    }
                }
            }
            break;

        case SIMON_ROUND_OK:
            s.timer -= dt;
            if (s.timer <= 0.35f) s.lit_q = -1;
            if (s.timer <= 0.0f) {
                if (s.seq_len < SIMON_MAX) {
                    s.seq[s.seq_len++] = (uint8_t)(rand() & 3);
                }
                s.step = 0;
                s.state = SIMON_SHOW;
                s.timer = 0.30f;
            }
            break;
    }
}

static void simon_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x06080F));

    /* Four bold curved arc quadrants (angles in radians: 0=Right, PI/2=Bottom) */
    const float a0[4] = {  M_PI + 0.10f,      -M_PI * 0.5f + 0.10f,  M_PI * 0.5f + 0.10f,  0.10f };
    const float a1[4] = {  M_PI * 1.5f - 0.10f, -0.10f,              M_PI - 0.10f,         M_PI * 0.5f - 0.10f };

    for (int i = 0; i < 4; i++) {
        bool lit = (s.lit_q == i) || (s.state == SIMON_GAME_OVER && s.timer > 0.25f);
        gfx_color_t col = gfx_hex(lit ? s_q_lit[i] : s_q_dim[i]);
        gfx_arc(g, GFX_CX, GFX_CY, 144.0f, a0[i], a1[i], 96.0f, col, 255);
        if (lit) {
            gfx_arc(g, GFX_CX, GFX_CY, 144.0f, a0[i], a1[i], 106.0f, gfx_hex(0xFFFFFF), 70);
        }
    }

    /* Center hub with score / prompt */
    gfx_fill_circle(g, GFX_CX, GFX_CY, 66.0f, gfx_hex(0x0A0E18));
    gfx_ring(g, GFX_CX, GFX_CY, 64.0f, 5.0f,
             (s.state == SIMON_GAME_OVER) ? gfx_hex(0xFF4D6D) : gfx_hex(0x334155), 255);

    if (s.state == SIMON_READY) {
        gfx_draw_text(g, GFX_CX - 30, GFX_CY - 16, "SIMON", 2, gfx_hex(0xF8FAFC));
        gfx_draw_text(g, GFX_CX - 18, GFX_CY + 8,  "TAP",   2, gfx_hex(0x00F5D4));
    } else if (s.state == SIMON_GAME_OVER) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", s.score);
        int lw = (int)strlen(buf) * 24;
        gfx_draw_text(g, GFX_CX - lw / 2, GFX_CY - 22, buf, 4, gfx_hex(0xFF4D6D));
        gfx_draw_text(g, GFX_CX - 30, GFX_CY + 16, "AGAIN", 2, gfx_hex(0x94A3B8));
    } else {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", s.score);
        int lw = (int)strlen(buf) * 24;
        gfx_draw_text(g, GFX_CX - lw / 2, GFX_CY - 18, buf, 4, gfx_hex(0xF8FAFC));
        gfx_draw_text(g, GFX_CX - 24, GFX_CY + 20, (s.state == SIMON_SHOW) ? "WAIT" : "PLAY", 2,
                      (s.state == SIMON_SHOW) ? gfx_hex(0xFBBF24) : gfx_hex(0x00F5D4));
    }
}

static void simon_destroy(void) {}

const fidget_desc_t g_fidget_simon = {
    .name = "Simon",
    .icon_glyph = "S",
    .accent_hex = 0x34D399,
    .create = simon_create,
    .tick = simon_tick,
    .render = simon_render,
    .destroy = simon_destroy,
};
