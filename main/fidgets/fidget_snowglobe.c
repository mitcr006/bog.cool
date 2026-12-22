/* 26. Snow Globe — shake harder for a longer swirling snowstorm over a tiny winter cabin */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FLAKES 130
#define GLOBE_R    214.0f
#define GROUND_Y   344.0f

typedef struct {
    float x, y, vx, vy, r, phase;
    bool settled;
} flake_t;

static struct {
    flake_t f[MAX_FLAKES];
    float storm_energy; /* 0..1 */
    float time_s;
    float sfx_cd;
} s;

static float frand01(void) { return (float)(rand() & 0x7FFF) / 32767.0f; }

static void kick_storm(float strength)
{
    s.storm_energy += strength;
    if (s.storm_energy > 2.2f) s.storm_energy = 2.2f;
    for (int i = 0; i < MAX_FLAKES; i++) {
        float a = frand01() * 6.28318f;
        float spd = (120.0f + frand01() * 260.0f) * strength;
        s.f[i].settled = false;
        s.f[i].vx += cosf(a) * spd;
        s.f[i].vy -= (80.0f + frand01() * 220.0f) * strength;
    }
    audio_play_sfx(SFX_PLINK, 1.35f, 0.55f);
    audio_play_sfx(SFX_SAND,  1.20f, 0.50f);
}

static void snowglobe_create(void)
{
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < MAX_FLAKES; i++) {
        float a = frand01() * 6.28318f;
        float d = sqrtf(frand01()) * 185.0f;
        s.f[i].x = GFX_CX + cosf(a) * d;
        s.f[i].y = GFX_CY + sinf(a) * d * 0.85f - 20.0f;
        s.f[i].r = 2.0f + frand01() * 3.0f;
        s.f[i].phase = frand01() * 6.28f;
    }
    kick_storm(0.9f);
}

static void snowglobe_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    if (s.sfx_cd > 0.0f) s.sfx_cd -= dt;

    /* Measure actual shake acceleration magnitude: harder shake = longer storm! */
    float amag = sqrtf(in->accel_x * in->accel_x + in->accel_y * in->accel_y + in->accel_z * in->accel_z);
    if (in->shake_event || amag > 17.5f) {
        float power = (amag - 12.0f) / 14.0f;
        if (power < 0.45f) power = 0.45f;
        if (power > 1.35f) power = 1.35f;
        if (s.sfx_cd <= 0.0f) {
            kick_storm(power);
            s.sfx_cd = 0.25f;
        }
    }
    /* Tap also gives a gentle swirl */
    if (in->tap) {
        kick_storm(0.65f);
    }

    s.storm_energy *= powf(0.985f, dt * 60.0f);
    if (s.storm_energy < 0.02f) s.storm_energy = 0.0f;

    for (int i = 0; i < MAX_FLAKES; i++) {
        flake_t *fl = &s.f[i];
        if (fl->settled) continue;

        /* Swirling vortex + gentle gravity + IMU tilt */
        float dx = fl->x - GFX_CX, dy = fl->y - GFX_CY;
        if (s.storm_energy > 0.08f) {
            fl->vx += (-dy * 0.9f + sinf(s.time_s * 3.0f + fl->phase) * 90.0f) * s.storm_energy * dt;
            fl->vy += ( dx * 0.5f - 45.0f) * s.storm_energy * dt;
        }
        fl->vx += (in->tilt_x * 95.0f + sinf(s.time_s * 1.8f + fl->phase) * 22.0f) * dt;
        fl->vy += (36.0f + fl->r * 8.0f) * dt;

        fl->vx *= powf(0.965f, dt * 60.0f);
        fl->vy *= powf(0.965f, dt * 60.0f);

        fl->x += fl->vx * dt;
        fl->y += fl->vy * dt;

        /* Keep inside glass dome */
        dx = fl->x - GFX_CX;
        dy = fl->y - GFX_CY;
        float dist = hypotf(dx, dy);
        if (dist > GLOBE_R - 6.0f && dist > 1.0f) {
            float nx = dx / dist, ny = dy / dist;
            fl->x = GFX_CX + nx * (GLOBE_R - 6.0f);
            fl->y = GFX_CY + ny * (GLOBE_R - 6.0f);
            fl->vx *= -0.45f;
            fl->vy *= -0.45f;
        }

        /* Settle onto snowy ground when storm calms */
        float hill_y = GROUND_Y + (fl->x - GFX_CX) * (fl->x - GFX_CX) * 0.0005f;
        if (fl->y >= hill_y && s.storm_energy < 0.15f) {
            fl->y = hill_y;
            fl->vx = fl->vy = 0.0f;
            fl->settled = true;
        }
    }
}

static void draw_pine(gfx_ctx_t *g, float cx, float base_y, float scale)
{
    gfx_fill_rect(g, (int)(cx - 5 * scale), (int)(base_y - 16 * scale), (int)(10 * scale), (int)(18 * scale), gfx_hex(0x78350F));
    for (int t = 0; t < 3; t++) {
        float w = (32.0f - (float)t * 7.0f) * scale;
        float y = base_y - (14.0f + (float)t * 18.0f) * scale;
        gfx_fill_triangle(g, cx - w, y, cx + w, y, cx, y - 28.0f * scale, gfx_hex(0x065F46));
        gfx_fill_triangle(g, cx - w * 0.55f, y - 12 * scale, cx + w * 0.55f, y - 12 * scale, cx, y - 28.0f * scale, gfx_hex(0xE0F2FE));
    }
}

static void snowglobe_render(gfx_ctx_t *g)
{
    /* Midnight winter sky */
    gfx_clear(g, gfx_hex(0x061024));

    /* Crescent moon */
    gfx_fill_circle(g, 146, 124, 20.0f, gfx_hex(0xFEF3C7));
    gfx_fill_circle(g, 154, 118, 17.0f, gfx_hex(0x061024));

    /* Snowy ground hill */
    gfx_fill_ellipse(g, GFX_CX, 405, 220, 74, gfx_hex(0xE2E8F0));
    gfx_fill_ellipse(g, GFX_CX, 412, 210, 62, gfx_hex(0xF8FAFC));

    /* Pine trees */
    draw_pine(g, 144, 344, 1.10f);
    draw_pine(g, 326, 344, 0.95f);
    draw_pine(g, 108, 352, 0.72f);

    /* Cozy cabin with glowing amber windows */
    gfx_fill_rrect(g, 198, 286, 74, 58, 4, gfx_hex(0x7C2D12));
    gfx_fill_triangle(g, 186, 290, 284, 290, 235, 244, gfx_hex(0xE2E8F0));
    gfx_fill_rrect(g, 210, 304, 18, 18, 3, gfx_hex(0xFBBF24));
    gfx_fill_rrect(g, 242, 304, 18, 18, 3, gfx_hex(0xFBBF24));
    gfx_glow_circle(g, 235, 313, 18, 52, gfx_hex(0xF59E0B), 70);

    /* Snowflakes */
    for (int i = 0; i < MAX_FLAKES; i++) {
        gfx_fill_circle(g, s.f[i].x, s.f[i].y, s.f[i].r, gfx_hex(0xFFFFFF));
    }

    /* Glass globe rim + curved specular sheen */
    gfx_ring(g, GFX_CX, GFX_CY, GLOBE_R, 5.0f, gfx_hex(0x7DD3FC), 130);
    gfx_arc(g, GFX_CX, GFX_CY, 198.0f, -2.55f, -1.75f, 8.0f, gfx_hex(0xFFFFFF), 90);
}

static void snowglobe_destroy(void) {}

const fidget_desc_t g_fidget_snowglobe = {
    .name = "SnowGlobe",
    .icon_glyph = "*",
    .accent_hex = 0xBAE6FD,
    .create = snowglobe_create,
    .tick = snowglobe_tick,
    .render = snowglobe_render,
    .destroy = snowglobe_destroy,
};
