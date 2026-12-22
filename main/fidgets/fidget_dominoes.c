/* 25. Dominoes — drag to lay a curving line of tiles, tap an end to topple the chain! */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define MAX_DOMINOES 36

typedef struct {
    float x, y;
    float ang;       /* direction of travel along chain */
    float fall;      /* 0=standing, 1=flat */
    bool falling;
    int dir;         /* +1 or -1 fall direction */
    float hue;
} domino_t;

static struct {
    domino_t d[MAX_DOMINOES];
    int count;
    bool drawing;
    bool toppling;
    bool all_fallen;
} s;

static void seed_default_curve(void)
{
    s.count = 0;
    s.toppling = false;
    s.all_fallen = false;
    const int n = 22;
    for (int i = 0; i < n; i++) {
        float t = (float)i / (float)(n - 1);
        float a = -2.4f + t * 4.8f;
        float r = 152.0f - t * 48.0f;
        domino_t *dm = &s.d[s.count++];
        dm->x = GFX_CX + cosf(a) * r;
        dm->y = GFX_CY + sinf(a) * r;
        dm->ang = a + M_PI * 0.5f;
        dm->fall = 0.0f;
        dm->falling = false;
        dm->dir = 1;
        dm->hue = 165.0f + t * 170.0f;
    }
}

static void dominoes_create(void)
{
    memset(&s, 0, sizeof(s));
    seed_default_curve();
}

static void dominoes_tick(float dt, const bog_input_t *in)
{
    if (in->shake_event) {
        seed_default_curve();
        audio_play_sfx(SFX_POP, 1.10f, 0.70f);
        return;
    }

    /* Tap first or last domino to kick off topple (or tap anywhere once all fallen to reset) */
    if (in->tap) {
        if (s.all_fallen) {
            for (int i = 0; i < s.count; i++) {
                s.d[i].fall = 0.0f;
                s.d[i].falling = false;
            }
            s.toppling = false;
            s.all_fallen = false;
            audio_play_sfx(SFX_POP, 1.15f, 0.75f);
            return;
        }
        if (s.count >= 2 && !s.toppling) {
            float d0 = hypotf(in->touch_x - s.d[0].x, in->touch_y - s.d[0].y);
            float d1 = hypotf(in->touch_x - s.d[s.count - 1].x, in->touch_y - s.d[s.count - 1].y);
            if (d0 <= d1 && d0 < 90.0f) {
                s.d[0].falling = true;
                s.d[0].dir = 1;
                s.toppling = true;
                audio_play_sfx(SFX_CLACK, 0.90f, 0.85f);
                return;
            } else if (d1 < 90.0f) {
                s.d[s.count - 1].falling = true;
                s.d[s.count - 1].dir = -1;
                s.toppling = true;
                audio_play_sfx(SFX_CLACK, 0.90f, 0.85f);
                return;
            }
        }
    }

    /* Drag to draw a fresh custom curve of dominoes! */
    if (in->touch_just_pressed && !s.toppling) {
        /* Only start drawing if touch moves > 18 px */
        s.drawing = false;
    }
    if (in->touch_down && !s.toppling) {
        if (!s.drawing && hypotf(in->touch_x - in->touch_start_x, in->touch_y - in->touch_start_y) > 22.0f) {
            s.drawing = true;
            s.count = 0;
            s.all_fallen = false;
        }
        if (s.drawing && s.count < MAX_DOMINOES) {
            bool place = (s.count == 0);
            float ang = 0.0f;
            if (!place) {
                float dx = in->touch_x - s.d[s.count - 1].x;
                float dy = in->touch_y - s.d[s.count - 1].y;
                if (hypotf(dx, dy) >= 28.0f) {
                    place = true;
                    ang = atan2f(dy, dx);
                    s.d[s.count - 1].ang = ang;
                }
            }
            if (place && hypotf(in->touch_x - GFX_CX, in->touch_y - GFX_CY) < 196.0f) {
                domino_t *dm = &s.d[s.count++];
                dm->x = in->touch_x;
                dm->y = in->touch_y;
                dm->ang = ang;
                dm->fall = 0.0f;
                dm->falling = false;
                dm->dir = 1;
                dm->hue = 150.0f + (float)s.count * 7.5f;
                audio_play_sfx(SFX_CLICK, 0.85f + (float)s.count * 0.02f, 0.60f);
            }
        }
    } else {
        s.drawing = false;
    }

    /* Cascade physics */
    if (s.toppling) {
        int fallen_cnt = 0;
        for (int i = 0; i < s.count; i++) {
            domino_t *dm = &s.d[i];
            if (!dm->falling) continue;
            if (dm->fall < 1.0f) {
                float prev = dm->fall;
                dm->fall += dt * 5.8f;
                if (dm->fall > 1.0f) dm->fall = 1.0f;
                /* Knock over neighbour at 42% tilt */
                if (prev < 0.42f && dm->fall >= 0.42f) {
                    int nxt = i + dm->dir;
                    if (nxt >= 0 && nxt < s.count && !s.d[nxt].falling) {
                        s.d[nxt].falling = true;
                        s.d[nxt].dir = dm->dir;
                        float pitch = 0.85f + ((float)nxt / (float)s.count) * 0.55f;
                        audio_play_sfx(SFX_CLACK, pitch, 0.78f);
                    }
                }
            } else {
                fallen_cnt++;
            }
        }
        if (fallen_cnt == s.count && s.count > 0) {
            s.toppling = false;
            s.all_fallen = true;
            audio_play_sfx(SFX_SUCCESS, 1.05f, 0.75f);
        }
    }
}

static void dominoes_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x0A0D15));
    gfx_ring(g, GFX_CX, GFX_CY, 214.0f, 3.0f, gfx_hex(0x1E293B), 200);

    for (int i = 0; i < s.count; i++) {
        const domino_t *dm = &s.d[i];
        float ca = cosf(dm->ang), sa = sinf(dm->ang);
        float nx = -sa, ny = ca; /* tile face width direction */
        float shift = dm->fall * 22.0f * (float)dm->dir;
        float tx = dm->x + ca * shift;
        float ty = dm->y + sa * shift;
        float half_w = 13.0f;
        float thick  = 4.5f + dm->fall * 4.5f;

        gfx_color_t col = gfx_hsv(dm->hue, 0.78f, dm->fall > 0.5f ? 0.65f : 0.96f);
        /* Fallen tile body extending from base to tip */
        if (dm->fall > 0.05f) {
            gfx_capsule(g, dm->x, dm->y, tx, ty, 9.0f, col, 215);
        }
        /* Standing edge bar */
        gfx_capsule(g, tx - nx * half_w, ty - ny * half_w, tx + nx * half_w, ty + ny * half_w,
                    thick, (dm->fall < 0.2f) ? gfx_hex(0xF8FAFC) : col, 255);
    }

    /* Highlight first domino with subtle pulsing target ring when ready */
    if (!s.toppling && !s.all_fallen && s.count >= 2) {
        gfx_ring(g, s.d[0].x, s.d[0].y, 20.0f, 3.0f, gfx_hex(0x00F5D4), 190);
    }
}

static void dominoes_destroy(void) {}

const fidget_desc_t g_fidget_dominoes = {
    .name = "Dominoes",
    .icon_glyph = "=",
    .accent_hex = 0x34D399,
    .create = dominoes_create,
    .tick = dominoes_tick,
    .render = dominoes_render,
    .destroy = dominoes_destroy,
};
