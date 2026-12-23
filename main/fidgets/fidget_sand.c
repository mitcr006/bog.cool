/* 14. Kinetic Sand — cellular granular stacking with IMU tilt & shaker SFX */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include "esp_attr.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SAND_CELL 4
#define SAND_W    (GFX_W / SAND_CELL) /* 116 */
#define SAND_H    (GFX_H / SAND_CELL) /* 116 */
#define SAND_CX   (SAND_W / 2)
#define SAND_CY   (SAND_H / 2)
#define SAND_R2   (54 * 54)

static EXT_RAM_BSS_ATTR struct {
    uint8_t grid[SAND_H][SAND_W]; /* 0=empty, 1..6=warm sand color index */
    float hue_shift;
    float sfx_timer;
    uint32_t frame;
} s;

static const uint32_t s_sand_pal[7] = {
    0x000000, 0xFDE68A, 0xFCD34D, 0xFBBF24, 0xF59E0B, 0xFB923C, 0xF472B6
};

static inline bool in_circle(int gx, int gy)
{
    int dx = gx - SAND_CX, dy = gy - SAND_CY;
    return (dx * dx + dy * dy) <= SAND_R2;
}

static void sand_create(void)
{
    memset(&s, 0, sizeof(s));
    /* Seed a small starting mound at the bottom */
    for (int y = SAND_CY + 24; y < SAND_H - 4; y++) {
        for (int x = SAND_CX - 28; x <= SAND_CX + 28; x++) {
            if (in_circle(x, y) && (rand() % 100) < 75) {
                s.grid[y][x] = (uint8_t)(1 + (rand() % 4));
            }
        }
    }
}

static void sand_tick(float dt, const bog_input_t *in)
{
    s.frame++;
    if (in->shake_event) {
        /* Shake clears half and scatters */
        memset(s.grid, 0, sizeof(s.grid));
        audio_play_sfx(SFX_SAND, 1.3f, 0.8f);
    }

    /* Pour sand grains from finger */
    if (in->touch_down) {
        int cx = (int)(in->touch_x / (float)SAND_CELL);
        int cy = (int)(in->touch_y / (float)SAND_CELL);
        uint8_t col = (uint8_t)(1 + ((s.frame / 28) % 6));
        for (int k = 0; k < 10; k++) {
            int ox = cx + (rand() % 7) - 3;
            int oy = cy + (rand() % 5) - 2;
            if (ox >= 0 && ox < SAND_W && oy >= 0 && oy < SAND_H && in_circle(ox, oy)) {
                if (s.grid[oy][ox] == 0) {
                    s.grid[oy][ox] = col;
                }
            }
        }
        s.sfx_timer -= dt;
        if (s.sfx_timer <= 0.0f) {
            s.sfx_timer = 0.065f;
            audio_play_sfx(SFX_SAND, 0.90f + (float)(rand() % 30) * 0.01f, 0.70f);
        }
    }

    /* 8-way gravity direction from normalized IMU tilt (+x=right, +y=down) */
    float mag = hypotf(in->tilt_x, in->tilt_y);
    int gdx = 0, gdy = 1;
    if (mag >= 0.16f) {
        float gx = in->tilt_x / mag;
        float gy = in->tilt_y / mag;
        gdx = (gx > 0.38f) ? 1 : (gx < -0.38f ? -1 : 0);
        gdy = (gy > 0.38f) ? 1 : (gy < -0.38f ? -1 : 0);
        if (gdx == 0 && gdy == 0) gdy = 1;
    }

    /* Run 2 cellular automata steps per frame, always scanning opposite the gravity vector */
    for (int step = 0; step < 2; step++) {
        bool alt = ((s.frame + (uint32_t)step) & 1U) != 0;
        int y_inc = (gdy > 0) ? -1 : (gdy < 0 ? 1 : (alt ? -1 : 1));
        int x_inc = (gdx > 0) ? -1 : (gdx < 0 ? 1 : (alt ? -1 : 1));
        int y_start = (y_inc < 0) ? (SAND_H - 2) : 1;
        int y_end   = (y_inc < 0) ? 0 : (SAND_H - 1);
        int x_start = (x_inc < 0) ? (SAND_W - 2) : 1;
        int x_end   = (x_inc < 0) ? 0 : (SAND_W - 1);

        for (int y = y_start; y != y_end; y += y_inc) {
            for (int x = x_start; x != x_end; x += x_inc) {
                uint8_t v = s.grid[y][x];
                if (!v) continue;

                int nx = x + gdx;
                int ny = y + gdy;
                if (nx >= 0 && nx < SAND_W && ny >= 0 && ny < SAND_H &&
                    in_circle(nx, ny) && s.grid[ny][nx] == 0) {
                    s.grid[ny][nx] = v;
                    s.grid[y][x] = 0;
                    continue;
                }

                /* Two slide candidates based on vertical, horizontal, or diagonal gravity */
                int dir = ((rand() & 1) ? 1 : -1);
                int s1x, s1y, s2x, s2y;
                if (gdx == 0) {
                    s1x = x + dir; s1y = y + gdy;
                    s2x = x - dir; s2y = y + gdy;
                } else if (gdy == 0) {
                    s1x = x + gdx; s1y = y + dir;
                    s2x = x + gdx; s2y = y - dir;
                } else if (dir > 0) {
                    s1x = x + gdx; s1y = y;
                    s2x = x;       s2y = y + gdy;
                } else {
                    s1x = x;       s1y = y + gdy;
                    s2x = x + gdx; s2y = y;
                }

                if (s1x >= 0 && s1x < SAND_W && s1y >= 0 && s1y < SAND_H &&
                    in_circle(s1x, s1y) && s.grid[s1y][s1x] == 0) {
                    s.grid[s1y][s1x] = v;
                    s.grid[y][x] = 0;
                } else if (s2x >= 0 && s2x < SAND_W && s2y >= 0 && s2y < SAND_H &&
                           in_circle(s2x, s2y) && s.grid[s2y][s2x] == 0) {
                    s.grid[s2y][s2x] = v;
                    s.grid[y][x] = 0;
                }
            }
        }
    }
}

static void sand_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x090812));
    gfx_ring(g, GFX_CX, GFX_CY, 220.0f, 3.0f, gfx_hex(0x332C44), 190);

    gfx_color_t pal[7];
    for (int i = 0; i < 7; i++) pal[i] = gfx_hex(s_sand_pal[i]);

    for (int gy = 0; gy < SAND_H; gy++) {
        int py = gy * SAND_CELL;
        for (int gx = 0; gx < SAND_W; gx++) {
            uint8_t v = s.grid[gy][gx];
            if (v) {
                gfx_fill_rect(g, gx * SAND_CELL, py, SAND_CELL, SAND_CELL, pal[v]);
            }
        }
    }
}

static void sand_destroy(void) {}

const fidget_desc_t g_fidget_sand = {
    .name = "Sand",
    .icon_glyph = ":",
    .accent_hex = 0xFBBF24,
    .create = sand_create,
    .tick = sand_tick,
    .render = sand_render,
    .destroy = sand_destroy,
};
