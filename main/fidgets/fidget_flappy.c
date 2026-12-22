/* 16. Flappy — forgiving round-screen mini-game with dot score & dizzy flash on death */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include "core/storage.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PIPE_COUNT   3
#define PIPE_W       44.0f
#define PIPE_GAP     138.0f  /* forgiving gap */
#define PIPE_SPACING 210.0f
#define BIRD_X       150.0f
#define BIRD_R       18.0f

typedef struct {
    float x;
    float gap_y;
    bool scored;
} pipe_t;

static struct {
    int state; /* 0=ready, 1=playing, 2=dead */
    float bird_y, bird_vy;
    pipe_t pipes[PIPE_COUNT];
    int score;
    int best;
    float dizzy_timer;
    float time_s;
} s;

static void reset_run(void)
{
    s.state = 0;
    s.bird_y = GFX_CY;
    s.bird_vy = 0.0f;
    s.score = 0;
    for (int i = 0; i < PIPE_COUNT; i++) {
        s.pipes[i].x = 460.0f + (float)i * PIPE_SPACING;
        s.pipes[i].gap_y = 160.0f + (float)(rand() % 146);
        s.pipes[i].scored = false;
    }
}

static void flappy_create(void)
{
    memset(&s, 0, sizeof(s));
    s.best = storage_get()->flappy_best;
    reset_run();
}

static void die_now(void)
{
    s.state = 2;
    s.dizzy_timer = 0.85f;
    audio_play_sfx(SFX_SPLAT, 1.0f, 0.95f);
    if (s.score > s.best) {
        s.best = s.score;
        storage_set_flappy_best(s.best);
    }
}

static void flappy_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;

    if (s.state == 0) {
        s.bird_y = GFX_CY + sinf(s.time_s * 4.5f) * 14.0f;
        if (in->touch_just_pressed) {
            s.state = 1;
            s.bird_vy = -290.0f;
            audio_play_sfx(SFX_FLAP, 1.0f, 0.85f);
        }
        return;
    }

    if (s.state == 2) {
        if (s.dizzy_timer > 0.0f) s.dizzy_timer -= dt;
        /* Instant restart on tap after brief splat flash */
        if (in->touch_just_pressed && s.dizzy_timer < 0.65f) {
            reset_run();
            s.state = 1;
            s.bird_vy = -290.0f;
            audio_play_sfx(SFX_FLAP, 1.0f, 0.85f);
        }
        return;
    }

    /* Playing */
    if (in->touch_just_pressed) {
        s.bird_vy = -290.0f;
        audio_play_sfx(SFX_FLAP, 1.0f + (float)(s.score % 5) * 0.04f, 0.80f);
    }

    s.bird_vy += 760.0f * dt;
    if (s.bird_vy > 420.0f) s.bird_vy = 420.0f;
    s.bird_y += s.bird_vy * dt;

    /* Forgiving circular screen vertical bounds at BIRD_X */
    if (s.bird_y < 68.0f) { s.bird_y = 68.0f; s.bird_vy = 0.0f; }
    if (s.bird_y > 398.0f) { die_now(); return; }

    /* Pipes */
    for (int i = 0; i < PIPE_COUNT; i++) {
        s.pipes[i].x -= 135.0f * dt;
        if (s.pipes[i].x < -PIPE_W) {
            float max_x = s.pipes[0].x;
            for (int k = 1; k < PIPE_COUNT; k++) if (s.pipes[k].x > max_x) max_x = s.pipes[k].x;
            s.pipes[i].x = max_x + PIPE_SPACING;
            s.pipes[i].gap_y = 155.0f + (float)(rand() % 156);
            s.pipes[i].scored = false;
        }
        if (!s.pipes[i].scored && s.pipes[i].x + PIPE_W * 0.5f < BIRD_X) {
            s.pipes[i].scored = true;
            s.score++;
            audio_play_sfx(SFX_DING, 1.0f + (float)(s.score % 8) * 0.06f, 0.70f);
        }
        /* Collision check (slightly forgiving radius) */
        if (BIRD_X + BIRD_R - 4.0f > s.pipes[i].x && BIRD_X - BIRD_R + 4.0f < s.pipes[i].x + PIPE_W) {
            float top_edge = s.pipes[i].gap_y - PIPE_GAP * 0.5f;
            float bot_edge = s.pipes[i].gap_y + PIPE_GAP * 0.5f;
            if (s.bird_y - BIRD_R + 4.0f < top_edge || s.bird_y + BIRD_R - 4.0f > bot_edge) {
                die_now();
                return;
            }
        }
    }
}

static void flappy_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x071321));

    /* Pipes */
    for (int i = 0; i < PIPE_COUNT; i++) {
        float px = s.pipes[i].x;
        float top_h = s.pipes[i].gap_y - PIPE_GAP * 0.5f;
        float bot_y = s.pipes[i].gap_y + PIPE_GAP * 0.5f;
        gfx_fill_rrect(g, px, 0, PIPE_W, top_h, 10, gfx_hex(0x10B981));
        gfx_fill_rrect(g, px - 4, top_h - 18, PIPE_W + 8, 18, 6, gfx_hex(0x34D399));
        gfx_fill_rrect(g, px, bot_y, PIPE_W, GFX_H - bot_y, 10, gfx_hex(0x10B981));
        gfx_fill_rrect(g, px - 4, bot_y, PIPE_W + 8, 18, 6, gfx_hex(0x34D399));
    }

    /* Simple round bird */
    gfx_fill_circle(g, BIRD_X, s.bird_y, BIRD_R, gfx_hex(0xFFD166));
    /* Wing */
    float wing_y = s.bird_y + (s.bird_vy < 0 ? 5.0f : -4.0f);
    gfx_fill_ellipse(g, BIRD_X - 7.0f, wing_y, 10.0f, 6.0f, gfx_hex(0xF59E0B));
    /* Eye + beak */
    gfx_fill_circle(g, BIRD_X + 7.0f, s.bird_y - 5.0f, 6.0f, gfx_hex(0xFFFFFF));
    gfx_fill_circle(g, BIRD_X + 9.0f, s.bird_y - 5.0f, 3.0f, gfx_hex(0x0F172A));
    gfx_fill_triangle(g, BIRD_X + 15, s.bird_y - 3, BIRD_X + 28, s.bird_y + 2, BIRD_X + 15, s.bird_y + 7, gfx_hex(0xFF5C8A));

    /* Score shown as glowing dots along top arc (1 dot = 1 pipe, gold dot = 5 pipes) */
    int golds = s.score / 5;
    int ones  = s.score % 5;
    int total_dots = golds + ones;
    if (total_dots > 12) total_dots = 12;
    for (int i = 0; i < total_dots; i++) {
        float ang = -1.5708f + ((float)i - 0.5f * (float)(total_dots - 1)) * 0.14f;
        float dx = GFX_CX + cosf(ang) * 190.0f;
        float dy = GFX_CY + sinf(ang) * 190.0f;
        bool is_gold = (i < golds);
        gfx_fill_circle(g, dx, dy, is_gold ? 8.0f : 5.5f, is_gold ? gfx_hex(0xFFD166) : gfx_hex(0x00F5D4));
    }

    /* Brief dizzy face flash on death */
    if (s.state == 2 && s.dizzy_timer > 0.0f) {
        float a = s.dizzy_timer / 0.85f;
        gfx_fill_circle_a(g, GFX_CX, GFX_CY, 120.0f, gfx_hex(0x0B0E18), (uint8_t)(a * 215));
        gfx_draw_spiral(g, GFX_CX - 42, GFX_CY - 12, 26.0f, 2.2f, s.time_s * 9.0f, 5.0f, gfx_hex(0xC084FC));
        gfx_draw_spiral(g, GFX_CX + 42, GFX_CY - 12, 26.0f, 2.2f, -s.time_s * 9.0f, 5.0f, gfx_hex(0xC084FC));
        gfx_ring(g, GFX_CX, GFX_CY + 44, 16.0f, 5.0f, gfx_hex(0xF8FAFC), (uint8_t)(a * 240));
    }
}

static void flappy_destroy(void) {}

const fidget_desc_t g_fidget_flappy = {
    .name = "Flappy",
    .icon_glyph = ">",
    .accent_hex = 0x10B981,
    .create = flappy_create,
    .tick = flappy_tick,
    .render = flappy_render,
    .destroy = flappy_destroy,
};
