/* 27. Tilt Labyrinth — roll a shiny marble through concentric circular maze walls to the center hole */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define MAZE_RINGS   4
#define MARBLE_R     11.0f
#define OUTER_WALL_R 208.0f
#define HOLE_R       18.0f

static const float s_ring_r[MAZE_RINGS] = { 56.0f, 102.0f, 148.0f, 194.0f };

static struct {
    float gap_ang[MAZE_RINGS];
    float gap_half[MAZE_RINGS];
    float bx, by, vx, vy;
    float win_t;
    int wins;
    float hit_cd;
} s;

static float norm_ang(float a)
{
    while (a >  M_PI) a -= 2.0f * M_PI;
    while (a < -M_PI) a += 2.0f * M_PI;
    return a;
}

static void generate_maze(void)
{
    for (int i = 0; i < MAZE_RINGS; i++) {
        s.gap_ang[i]  = ((float)(rand() % 360) * M_PI / 180.0f) - M_PI;
        s.gap_half[i] = 0.28f + (i == 0 ? 0.14f : 0.0f); /* forgiving doorway width */
    }
    /* Start marble in outer lane opposite outer gap */
    float start_a = norm_ang(s.gap_ang[MAZE_RINGS - 1] + M_PI);
    s.bx = GFX_CX + cosf(start_a) * (OUTER_WALL_R - 22.0f);
    s.by = GFX_CY + sinf(start_a) * (OUTER_WALL_R - 22.0f);
    s.vx = s.vy = 0.0f;
}

static void labyrinth_create(void)
{
    memset(&s, 0, sizeof(s));
    generate_maze();
}

static void labyrinth_tick(float dt, const bog_input_t *in)
{
    if (s.hit_cd > 0.0f) s.hit_cd -= dt;
    if (s.win_t > 0.0f) {
        s.win_t -= dt;
        if (s.win_t <= 0.0f) generate_maze();
        return;
    }

    if (in->shake_event) {
        generate_maze();
        audio_play_sfx(SFX_POP, 1.0f, 0.70f);
        return;
    }

    /* IMU tilt accelerates marble (also allow touch nudge as fallback) */
    float ax = in->tilt_x * 680.0f;
    float ay = in->tilt_y * 680.0f;
    if (in->touch_down) {
        ax += (in->touch_x - s.bx) * 3.5f;
        ay += (in->touch_y - s.by) * 3.5f;
    }

    s.vx += ax * dt;
    s.vy += ay * dt;
    s.vx *= powf(0.965f, dt * 60.0f);
    s.vy *= powf(0.965f, dt * 60.0f);

    float prev_r = hypotf(s.bx - GFX_CX, s.by - GFX_CY);
    s.bx += s.vx * dt;
    s.by += s.vy * dt;

    float dx = s.bx - GFX_CX, dy = s.by - GFX_CY;
    float r  = hypotf(dx, dy);
    float ang = atan2f(dy, dx);
    float nx = (r > 0.01f) ? (dx / r) : 1.0f;
    float ny = (r > 0.01f) ? (dy / r) : 0.0f;

    /* Outer arena wall */
    if (r > OUTER_WALL_R - MARBLE_R) {
        s.bx = GFX_CX + nx * (OUTER_WALL_R - MARBLE_R);
        s.by = GFX_CY + ny * (OUTER_WALL_R - MARBLE_R);
        float vn = s.vx * nx + s.vy * ny;
        if (vn > 0.0f) {
            s.vx -= 1.45f * vn * nx;
            s.vy -= 1.45f * vn * ny;
            if (vn > 80.0f && s.hit_cd <= 0.0f) {
                audio_play_sfx(SFX_CLACK, 0.85f, 0.55f);
                s.hit_cd = 0.08f;
            }
        }
    }

    /* Concentric ring wall collisions (skip inside doorway gap) */
    for (int i = 0; i < MAZE_RINGS; i++) {
        float wr = s_ring_r[i];
        float da = fabsf(norm_ang(ang - s.gap_ang[i]));
        if (da < s.gap_half[i] - 0.05f) continue; /* inside doorway */

        float wall_t = 4.0f + MARBLE_R;
        if (fabsf(r - wr) < wall_t) {
            bool from_out = (prev_r >= wr);
            float target_r = from_out ? (wr + wall_t) : (wr - wall_t);
            s.bx = GFX_CX + nx * target_r;
            s.by = GFX_CY + ny * target_r;
            float vn = s.vx * nx + s.vy * ny;
            if ((from_out && vn < 0.0f) || (!from_out && vn > 0.0f)) {
                s.vx -= 1.45f * vn * nx;
                s.vy -= 1.45f * vn * ny;
                if (fabsf(vn) > 70.0f && s.hit_cd <= 0.0f) {
                    audio_play_sfx(SFX_CLACK, 0.90f + (float)i * 0.08f, 0.50f);
                    s.hit_cd = 0.09f;
                }
            }
        }
    }

    /* Check center goal hole! */
    if (r < HOLE_R) {
        s.win_t = 0.85f;
        s.wins++;
        audio_play_sfx(SFX_SUCCESS, 1.0f, 0.95f);
    }
}

static void labyrinth_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x0B0F1A));

    /* Outer wall */
    gfx_ring(g, GFX_CX, GFX_CY, OUTER_WALL_R, 7.0f, gfx_hex(0x475569), 255);

    /* Concentric maze walls with gaps */
    for (int i = 0; i < MAZE_RINGS; i++) {
        float a0 = s.gap_ang[i] + s.gap_half[i];
        float a1 = s.gap_ang[i] - s.gap_half[i] + 2.0f * M_PI;
        gfx_color_t col = gfx_hsv(185.0f + (float)i * 18.0f, 0.68f, 0.88f);
        gfx_arc(g, GFX_CX, GFX_CY, s_ring_r[i], a0, a1, 7.0f, col, 245);
    }

    /* Center goal hole */
    gfx_glow_circle(g, GFX_CX, GFX_CY, HOLE_R, HOLE_R + 18.0f, gfx_hex(0xFFD166), 130);
    gfx_fill_circle(g, GFX_CX, GFX_CY, HOLE_R, gfx_hex(0x030509));
    gfx_ring(g, GFX_CX, GFX_CY, HOLE_R, 4.0f, gfx_hex(0xFFD166), 255);

    if (s.win_t > 0.0f) {
        float a = s.win_t / 0.85f;
        gfx_ring(g, GFX_CX, GFX_CY, 24.0f + (1.0f - a) * 185.0f, 8.0f, gfx_hex(0x00F5D4), (uint8_t)(a * 230));
    } else {
        /* Shiny steel marble */
        gfx_fill_circle(g, s.bx, s.by, MARBLE_R, gfx_hex(0xE2E8F0));
        gfx_fill_circle(g, s.bx - 3.0f, s.by - 3.5f, 4.0f, gfx_hex(0xFFFFFF));
    }
}

static void labyrinth_destroy(void) {}

const fidget_desc_t g_fidget_labyrinth = {
    .name = "Labyrinth",
    .icon_glyph = "M",
    .accent_hex = 0x38BDF8,
    .create = labyrinth_create,
    .tick = labyrinth_tick,
    .render = labyrinth_render,
    .destroy = labyrinth_destroy,
};
