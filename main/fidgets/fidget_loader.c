/* 12. Loading Bar / Spinner — parody stim that almost resolves (1 in 20 -> confetti!) */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define MAX_CONFETTI 36

typedef struct {
    float x, y, vx, vy, life;
    gfx_color_t col;
} confetti_t;

static struct {
    float progress;       /* 0..1 */
    float wobble_t;
    int state;            /* 0=filling, 1=wobbling near 94%, 2=resolved confetti */
    int attempts;
    float spin_ang;
    float spin_vel;
    float state_timer;
    confetti_t conf[MAX_CONFETTI];
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void trigger_confetti(void)
{
    for (int i = 0; i < MAX_CONFETTI; i++) {
        float a = frand01() * 2.0f * M_PI;
        float spd = 120.0f + frand01() * 220.0f;
        s.conf[i].x = GFX_CX;
        s.conf[i].y = GFX_CY;
        s.conf[i].vx = cosf(a) * spd;
        s.conf[i].vy = sinf(a) * spd - 60.0f;
        s.conf[i].life = 1.6f + frand01() * 0.8f;
        s.conf[i].col = gfx_hsv(frand01() * 360.0f, 0.90f, 1.0f);
    }
    audio_play_sfx(SFX_SUCCESS, 1.05f, 0.95f);
    audio_play_sfx(SFX_DING, 1.25f, 0.7f);
}

static void loader_create(void)
{
    memset(&s, 0, sizeof(s));
    s.spin_vel = 3.2f;
}

static void loader_tick(float dt, const bog_input_t *in)
{
    /* Drag speeds up spinner & nudges bar */
    if (in->touch_down) {
        float drag_spd = hypotf(in->touch_vx, in->touch_vy);
        s.spin_vel += (drag_spd * 0.018f + 4.5f - s.spin_vel) * dt * 6.0f;
        if (s.state == 0) s.progress += dt * 0.35f;
    } else {
        s.spin_vel += (3.0f - s.spin_vel) * dt * 2.5f;
    }
    s.spin_ang += s.spin_vel * dt;

    if (s.state == 0) {
        s.progress += dt * (0.28f + 0.15f * (1.0f - s.progress));
        if (s.progress >= 0.93f) {
            s.progress = 0.93f;
            s.state = 1;
            s.wobble_t = 0.0f;
            s.state_timer = 1.15f;
            /* Unresolved tiny ding (slightly flat!) */
            audio_play_sfx(SFX_DING, 0.94f, 0.65f);
        }
    } else if (s.state == 1) {
        s.wobble_t += dt;
        s.state_timer -= dt;
        s.progress = 0.93f + sinf(s.wobble_t * 24.0f) * 0.025f;
        if (s.state_timer <= 0.0f) {
            s.attempts++;
            /* Resolves 1 time in 20! */
            if ((s.attempts % 20 == 0) || (rand() % 20 == 0)) {
                s.progress = 1.0f;
                s.state = 2;
                s.state_timer = 2.2f;
                trigger_confetti();
            } else {
                s.progress = 0.0f;
                s.state = 0;
                audio_play_sfx(SFX_POP, 0.68f, 0.55f);
            }
        }
    } else if (s.state == 2) {
        s.state_timer -= dt;
        for (int i = 0; i < MAX_CONFETTI; i++) {
            if (s.conf[i].life > 0.0f) {
                s.conf[i].life -= dt;
                s.conf[i].vy += 260.0f * dt;
                s.conf[i].x += s.conf[i].vx * dt;
                s.conf[i].y += s.conf[i].vy * dt;
            }
        }
        if (s.state_timer <= 0.0f) {
            s.progress = 0.0f;
            s.state = 0;
        }
    }
}

static void loader_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x070B14));

    /* Spinning circular loader ring */
    float scy = 172.0f;
    gfx_ring(g, GFX_CX, scy, 58.0f, 12.0f, gfx_hex(0x1E293B), 220);
    gfx_arc(g, GFX_CX, scy, 58.0f, s.spin_ang, s.spin_ang + 2.4f, 12.0f,
            (s.state == 2) ? gfx_hex(0x34D399) : gfx_hex(0x38BDF8), 255);

    /* Horizontal loading bar */
    float bx = 88.0f, by = 286.0f, bw = 290.0f, bh = 36.0f;
    float jx = (s.state == 1) ? sinf(s.wobble_t * 48.0f) * 4.0f : 0.0f;
    gfx_fill_rrect(g, bx + jx, by, bw, bh, 18.0f, gfx_hex(0x1E293B));
    float fw = (bw - 8.0f) * s.progress;
    if (fw > 12.0f) {
        gfx_color_t fc = (s.state == 2) ? gfx_hex(0x34D399) :
                         (s.state == 1 ? gfx_hex(0xFBBF24) : gfx_hex(0x00F5D4));
        gfx_fill_rrect(g, bx + 4.0f + jx, by + 4.0f, fw, bh - 8.0f, 14.0f, fc);
    }

    /* Confetti burst */
    if (s.state == 2) {
        for (int i = 0; i < MAX_CONFETTI; i++) {
            if (s.conf[i].life > 0.0f) {
                gfx_fill_circle(g, s.conf[i].x, s.conf[i].y, 6.0f, s.conf[i].col);
            }
        }
    }
}

static void loader_destroy(void) {}

const fidget_desc_t g_fidget_loader = {
    .name = "Loader",
    .icon_glyph = "%",
    .accent_hex = 0x38BDF8,
    .create = loader_create,
    .tick = loader_tick,
    .render = loader_render,
    .destroy = loader_destroy,
};
