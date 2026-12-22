/* 29. Rain Window — droplets race down misty bokeh glass; finger wipes clear paths */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DROPS   46
#define MAX_WIPES   36

typedef struct {
    float x, y, vy, r, trail;
    bool racing;
} drop_t;

typedef struct {
    float x, y, life;
} wipe_pt_t;

static struct {
    drop_t drops[MAX_DROPS];
    wipe_pt_t wipes[MAX_WIPES];
    int wipe_head;
    float rain_sfx_t;
    float time_s;
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void spawn_drop(drop_t *d, bool random_y)
{
    d->x = 30.0f + frand01() * 406.0f;
    d->y = random_y ? (20.0f + frand01() * 420.0f) : (10.0f + frand01() * 75.0f);
    d->r = 2.5f + frand01() * 5.0f;
    d->vy = (d->r > 5.0f) ? (35.0f + frand01() * 55.0f) : (2.0f + frand01() * 12.0f);
    d->racing = (d->r > 4.8f);
    d->trail = 0.0f;
}

static void rain_create(void)
{
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < MAX_DROPS; i++) spawn_drop(&s.drops[i], true);
}

static void rain_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;

    /* Gentle ambient rain patter */
    s.rain_sfx_t -= dt;
    if (s.rain_sfx_t <= 0.0f) {
        s.rain_sfx_t = 0.16f + frand01() * 0.14f;
        audio_play_sfx(SFX_SAND, 0.75f + frand01() * 0.45f, 0.22f);
    }

    /* Finger acts as a wiper clearing mist & pushing droplets aside */
    if (in->touch_down) {
        s.wipes[s.wipe_head] = (wipe_pt_t){ in->touch_x, in->touch_y, 3.8f };
        s.wipe_head = (s.wipe_head + 1) % MAX_WIPES;
        for (int i = 0; i < MAX_DROPS; i++) {
            float dx = s.drops[i].x - in->touch_x;
            float dy = s.drops[i].y - in->touch_y;
            float d = hypotf(dx, dy);
            if (d < 42.0f) {
                s.drops[i].x += (dx / (d + 1.0f)) * 18.0f;
                s.drops[i].y += (dy / (d + 1.0f)) * 18.0f;
                s.drops[i].racing = true;
                s.drops[i].vy += 45.0f;
            }
        }
    }

    for (int i = 0; i < MAX_WIPES; i++) {
        if (s.wipes[i].life > 0.0f) s.wipes[i].life -= dt;
    }

    for (int i = 0; i < MAX_DROPS; i++) {
        drop_t *d = &s.drops[i];
        /* Bead grows slowly until heavy enough to race down glass */
        d->r += dt * 0.35f;
        if (!d->racing && d->r > 5.4f) {
            d->racing = true;
            d->vy = 45.0f + frand01() * 55.0f;
        }
        if (d->racing) {
            d->vy += (65.0f + in->tilt_y * 75.0f) * dt;
            if (d->vy > 210.0f) d->vy = 210.0f;
            d->x += (in->tilt_x * 45.0f + sinf(d->y * 0.06f + (float)i) * 14.0f) * dt;
            d->y += d->vy * dt;
            d->trail += d->vy * dt * 0.45f;
            if (d->trail > 48.0f) d->trail = 48.0f;
        } else {
            d->y += d->vy * dt;
        }
        if (d->y > 460.0f || d->x < 12.0f || d->x > 454.0f) {
            spawn_drop(d, false);
        }
    }
}

static void rain_render(gfx_ctx_t *g)
{
    /* Misty twilight blue windowpane */
    gfx_clear(g, gfx_hex(0x0B1626));

    /* Soft blurred city bokeh lights behind the glass */
    gfx_fill_circle_a(g, 130, 150, 56, gfx_hex(0xF59E0B), 42);
    gfx_fill_circle_a(g, 330, 180, 62, gfx_hex(0x38BDF8), 38);
    gfx_fill_circle_a(g, 210, 320, 72, gfx_hex(0xFF5C8A), 32);
    gfx_fill_circle_a(g, 350, 310, 48, gfx_hex(0xFCD34D), 36);

    /* Cleared wiper paths reveal crisper dark night sky underneath */
    for (int i = 0; i < MAX_WIPES; i++) {
        if (s.wipes[i].life > 0.0f) {
            float a = s.wipes[i].life / 3.8f;
            gfx_fill_circle_a(g, s.wipes[i].x, s.wipes[i].y, 32.0f, gfx_hex(0x040912), (uint8_t)(a * 175));
        }
    }

    /* Raindrops & shimmering trails */
    for (int i = 0; i < MAX_DROPS; i++) {
        const drop_t *d = &s.drops[i];
        if (d->trail > 3.0f) {
            gfx_capsule(g, d->x, d->y - d->trail, d->x, d->y, d->r * 0.38f, gfx_hex(0x7DD3FC), 75);
        }
        gfx_fill_circle_a(g, d->x, d->y, d->r, gfx_hex(0xBAE6FD), 145);
        gfx_fill_circle(g, d->x - d->r * 0.30f, d->y - d->r * 0.30f, d->r * 0.32f, gfx_hex(0xFFFFFF));
    }

    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, gfx_hex(0x1E3A5F), 180);
}

static void rain_destroy(void) {}

const fidget_desc_t g_fidget_rain = {
    .name = "Rain",
    .icon_glyph = ",",
    .accent_hex = 0x7DD3FC,
    .create = rain_create,
    .tick = rain_tick,
    .render = rain_render,
    .destroy = rain_destroy,
};
