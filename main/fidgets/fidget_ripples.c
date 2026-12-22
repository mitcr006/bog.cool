/* 11. Ripples (ASMR) — expanding glowing ripples + drifting dots + pentatonic plinks */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RIPPLES 14
#define MAX_DOTS    26

static const float s_pentatonic[10] = {
    0.50f, 0.562f, 0.630f, 0.750f, 0.841f, 1.00f, 1.122f, 1.260f, 1.500f, 1.682f
};

typedef struct {
    float x, y, r, max_r, life, max_life;
    float hue;
} ripple_t;

typedef struct {
    float x, y, vx, vy, r, hue, phase;
} drift_dot_t;

static struct {
    ripple_t rip[MAX_RIPPLES];
    int rip_head;
    drift_dot_t dots[MAX_DOTS];
    float drag_cooldown;
    float time_s;
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void spawn_ripple(float x, float y, bool play_sound)
{
    ripple_t *r = &s.rip[s.rip_head];
    s.rip_head = (s.rip_head + 1) % MAX_RIPPLES;
    r->x = x;
    r->y = y;
    r->r = 8.0f;
    r->max_r = 120.0f + frand01() * 110.0f;
    r->max_life = 1.15f + frand01() * 0.65f;
    r->life = r->max_life;
    r->hue = 155.0f + frand01() * 130.0f;

    /* Nudge nearby drifting dots */
    for (int i = 0; i < MAX_DOTS; i++) {
        float dx = s.dots[i].x - x, dy = s.dots[i].y - y;
        float d = hypotf(dx, dy) + 1.0f;
        if (d < 130.0f) {
            s.dots[i].vx += (dx / d) * 60.0f;
            s.dots[i].vy += (dy / d) * 60.0f;
        }
    }

    if (play_sound) {
        int note = rand() % 10;
        audio_play_sfx(SFX_PLINK, s_pentatonic[note], 0.55f + frand01() * 0.35f);
    }
}

static void ripples_create(void)
{
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < MAX_DOTS; i++) {
        float a = frand01() * 6.28318f;
        float d = sqrtf(frand01()) * 190.0f;
        s.dots[i].x = GFX_CX + cosf(a) * d;
        s.dots[i].y = GFX_CY + sinf(a) * d;
        s.dots[i].vx = (frand01() - 0.5f) * 20.0f;
        s.dots[i].vy = (frand01() - 0.5f) * 20.0f;
        s.dots[i].r = 3.0f + frand01() * 4.5f;
        s.dots[i].hue = 165.0f + frand01() * 120.0f;
        s.dots[i].phase = frand01() * 6.28f;
    }
    spawn_ripple(GFX_CX, GFX_CY, false);
}

static void ripples_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    if (s.drag_cooldown > 0.0f) s.drag_cooldown -= dt;

    if (in->touch_just_pressed) {
        spawn_ripple(in->touch_x, in->touch_y, true);
        s.drag_cooldown = 0.14f;
    } else if (in->touch_down && s.drag_cooldown <= 0.0f && hypotf(in->touch_dx, in->touch_dy) > 6.0f) {
        spawn_ripple(in->touch_x, in->touch_y, true);
        s.drag_cooldown = 0.16f;
    }

    for (int i = 0; i < MAX_RIPPLES; i++) {
        if (s.rip[i].life > 0.0f) {
            s.rip[i].life -= dt;
            float t = 1.0f - (s.rip[i].life / s.rip[i].max_life);
            s.rip[i].r = 8.0f + (s.rip[i].max_r - 8.0f) * (1.0f - (1.0f - t) * (1.0f - t));
        }
    }

    for (int i = 0; i < MAX_DOTS; i++) {
        drift_dot_t *d = &s.dots[i];
        d->x += d->vx * dt;
        d->y += d->vy * dt;
        d->vx *= 0.985f;
        d->vy *= 0.985f;
        d->vx += cosf(s.time_s * 0.7f + d->phase) * 4.0f * dt;
        d->vy += sinf(s.time_s * 0.6f + d->phase) * 4.0f * dt;
        float dx = d->x - GFX_CX, dy = d->y - GFX_CY;
        float dist = hypotf(dx, dy);
        if (dist > 205.0f) {
            d->vx -= (dx / dist) * 28.0f * dt;
            d->vy -= (dy / dist) * 28.0f * dt;
        }
    }
}

static void ripples_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x040A12));

    for (int i = 0; i < MAX_DOTS; i++) {
        drift_dot_t *d = &s.dots[i];
        float pulse = 0.65f + 0.35f * sinf(s.time_s * 2.4f + d->phase);
        gfx_fill_circle_a(g, d->x, d->y, d->r, gfx_hsv(d->hue, 0.7f, 0.95f), (uint8_t)(pulse * 180));
    }

    for (int i = 0; i < MAX_RIPPLES; i++) {
        ripple_t *r = &s.rip[i];
        if (r->life <= 0.0f) continue;
        float a = r->life / r->max_life;
        gfx_color_t col = gfx_hsv(r->hue, 0.85f, 1.0f);
        gfx_ring(g, r->x, r->y, r->r, 4.0f * a + 1.5f, col, (uint8_t)(a * 225));
        if (r->r > 24.0f) {
            gfx_ring(g, r->x, r->y, r->r * 0.68f, 2.5f * a + 1.0f, col, (uint8_t)(a * 110));
        }
    }
}

static void ripples_destroy(void) {}

const fidget_desc_t g_fidget_ripples = {
    .name = "Ripples",
    .icon_glyph = "o",
    .accent_hex = 0x22D3EE,
    .create = ripples_create,
    .tick = ripples_tick,
    .render = ripples_render,
    .destroy = ripples_destroy,
};
