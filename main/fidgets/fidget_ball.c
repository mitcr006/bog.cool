/* 1. Ball — drag & fling bouncy ball inside the circular wall */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#define BALL_R 40.0f
#define ARENA_R 218.0f
#define TRAIL_LEN 8

static struct {
    float x, y, vx, vy;
    float squash, squash_ang;
    float flash_x, flash_y, flash_t;
    bool grabbing;
    float trail_x[TRAIL_LEN], trail_y[TRAIL_LEN];
    int trail_head;
} s;

static void ball_create(void)
{
    memset(&s, 0, sizeof(s));
    s.x = GFX_CX;
    s.y = GFX_CY - 40.0f;
    s.vx = 180.0f;
    s.vy = -80.0f;
    for (int i = 0; i < TRAIL_LEN; i++) { s.trail_x[i] = s.x; s.trail_y[i] = s.y; }
}

static void ball_tick(float dt, const bog_input_t *in)
{
    if (in->touch_just_pressed) {
        float d = hypotf(in->touch_x - s.x, in->touch_y - s.y);
        if (d < BALL_R + 48.0f) {
            s.grabbing = true;
            audio_play_sfx(SFX_POP, 1.15f, 0.7f);
        } else {
            /* Impulse kick toward tap */
            float dx = in->touch_x - s.x, dy = in->touch_y - s.y;
            float l = hypotf(dx, dy) + 1.0f;
            s.vx += (dx / l) * 620.0f;
            s.vy += (dy / l) * 620.0f;
            s.squash = 0.25f;
            s.squash_ang = atan2f(dy, dx);
            audio_play_sfx(SFX_BOUNCE, 1.25f, 0.75f);
        }
    }

    if (s.grabbing && in->touch_down) {
        s.x = in->touch_x;
        s.y = in->touch_y;
        s.vx = in->touch_vx * 1.15f;
        s.vy = in->touch_vy * 1.15f;
        /* Clamp inside arena */
        float dx = s.x - GFX_CX, dy = s.y - GFX_CY;
        float dist = hypotf(dx, dy);
        if (dist > ARENA_R - BALL_R) {
            s.x = GFX_CX + dx / dist * (ARENA_R - BALL_R);
            s.y = GFX_CY + dy / dist * (ARENA_R - BALL_R);
        }
    } else {
        s.grabbing = false;
        /* Gravity follows IMU tilt + slight downward default */
        float gx = in->tilt_x * 920.0f;
        float gy = 680.0f + in->tilt_y * 720.0f;
        if (in->shake_event) {
            s.vx += (in->accel_x * 65.0f);
            s.vy -= 540.0f;
        }
        s.vx += gx * dt;
        s.vy += gy * dt;
        s.vx *= powf(0.992f, dt * 60.0f);
        s.vy *= powf(0.992f, dt * 60.0f);
        s.x += s.vx * dt;
        s.y += s.vy * dt;

        /* Circular arena wall collision */
        float dx = s.x - GFX_CX, dy = s.y - GFX_CY;
        float dist = hypotf(dx, dy);
        float max_d = ARENA_R - BALL_R;
        if (dist > max_d && dist > 0.01f) {
            float nx = dx / dist, ny = dy / dist;
            s.x = GFX_CX + nx * max_d;
            s.y = GFX_CY + ny * max_d;
            float vn = s.vx * nx + s.vy * ny;
            if (vn > 0.0f) {
                float restitution = 0.84f;
                s.vx -= (1.0f + restitution) * vn * nx;
                s.vy -= (1.0f + restitution) * vn * ny;
                if (vn > 75.0f) {
                    float spd_norm = vn / 900.0f;
                    if (spd_norm > 1.0f) spd_norm = 1.0f;
                    s.squash = 0.14f + spd_norm * 0.28f;
                    s.squash_ang = atan2f(ny, nx);
                    s.flash_x = GFX_CX + nx * ARENA_R;
                    s.flash_y = GFX_CY + ny * ARENA_R;
                    s.flash_t = 0.22f;
                    audio_play_sfx(SFX_BOUNCE, 0.72f + spd_norm * 1.15f, 0.35f + spd_norm * 0.65f);
                    haptics_play_scaled(HAPTIC_POP, 0.30f + spd_norm * 0.70f);
                }
            }
        }
    }

    s.squash *= powf(0.80f, dt * 60.0f);
    if (s.flash_t > 0.0f) s.flash_t -= dt;

    s.trail_head = (s.trail_head + 1) % TRAIL_LEN;
    s.trail_x[s.trail_head] = s.x;
    s.trail_y[s.trail_head] = s.y;
}

static void ball_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070B14));
    gfx_ring(g, GFX_CX, GFX_CY, ARENA_R, 4.0f, gfx_hex(0x1E2D45), 220);

    if (s.flash_t > 0.0f) {
        float a = s.flash_t / 0.22f;
        gfx_ring(g, s.flash_x, s.flash_y, 12.0f + (1.0f - a) * 44.0f, 5.0f, gfx_hex(0x00F5D4), (uint8_t)(a * 220));
    }

    /* Motion trail */
    for (int i = 0; i < TRAIL_LEN; i++) {
        int idx = (s.trail_head + 1 + i) % TRAIL_LEN;
        float t = (float)(i + 1) / (float)TRAIL_LEN;
        gfx_fill_circle_a(g, s.trail_x[idx], s.trail_y[idx], BALL_R * t * 0.72f, gfx_hex(0x00D4B8), (uint8_t)(t * 55));
    }

    /* Ball with impact squash & stretch */
    float rx = BALL_R * (1.0f - s.squash);
    float ry = BALL_R * (1.0f + s.squash * 0.85f);
    gfx_glow_circle(g, s.x, s.y, BALL_R, BALL_R + 18.0f, gfx_hex(0x00F5D4), 110);
    gfx_fill_ellipse_rot(g, s.x, s.y, rx, ry, s.squash_ang, gfx_hex(0x00F5D4));
    gfx_fill_circle_a(g, s.x - 11.0f, s.y - 12.0f, 12.0f, gfx_hex(0xFFFFFF), 150);
}

static void ball_destroy(void) {}

const fidget_desc_t g_fidget_ball = {
    .name = "Ball",
    .icon_glyph = "O",
    .accent_hex = 0x00F5D4,
    .create = ball_create,
    .tick = ball_tick,
    .render = ball_render,
    .destroy = ball_destroy,
};
