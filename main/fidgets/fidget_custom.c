/* Procedural Custom Fidget Engine — 8 interactive tactile engines driven by bog_custom_fidget_t specs */
#include "fidgets/fidget_custom.h"
#include "fidgets/fidget_v2.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "audio/audio_engine.h"
#include "esp_attr.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CUSTOM_MAX_PARTICLES 48
#define CUSTOM_MAX_RIPPLES   20
#define CUSTOM_MAX_POPS      36
#define CUSTOM_MAX_TRAIL     96
#define CUSTOM_MAX_STRINGS   12
#define TWO_PI               6.2831853f

static const float s_pentatonic[10] = {
    0.500f, 0.562f, 0.630f, 0.750f, 0.841f, 1.000f, 1.122f, 1.260f, 1.500f, 1.682f
};

typedef struct {
    float x, y, vx, vy;
    float orbit_r, orbit_a, orbit_spd;
    float phase, size_mul, excite;
    float prev_x, prev_y;
    uint8_t color_idx;
} c_part_t;

typedef struct {
    float x, y, r, max_r, life, max_life;
    uint8_t color_idx;
} c_ripple_t;

typedef struct {
    float x, y, base_r;
    float pop_t;    /* 0 = inflated, 1 = just popped, counts down to 0 */
    float anim;     /* pop burst scale */
    uint8_t color_idx;
} c_pop_t;

typedef struct {
    float x0, y0, x1, y1;
    float life, max_life;
    uint8_t color_idx;
} c_trail_t;

typedef struct {
    float y, x0, x1;
    float disp, vel;
    float phase;
    uint8_t color_idx;
} c_string_t;

static EXT_RAM_BSS_ATTR struct {
    int slot;
    bog_custom_fidget_t spec;
    gfx_color_t c1, c2, bg;
    float time_s;
    float sfx_cd;

    /* Orbit / Swarm */
    c_part_t parts[CUSTOM_MAX_PARTICLES];
    int part_count;

    /* Ripples */
    c_ripple_t ripples[CUSTOM_MAX_RIPPLES];
    int ripple_head;
    float drag_cd;

    /* Pop board */
    c_pop_t pops[CUSTOM_MAX_POPS];
    int pop_count;

    /* Spring blob */
    float sp_x, sp_y, sp_vx, sp_vy;
    bool sp_grabbed;
    float sp_sat_x[8], sp_sat_y[8], sp_sat_vx[8], sp_sat_vy[8];
    int sp_sat_count;

    /* Trail mandala */
    c_trail_t trails[CUSTOM_MAX_TRAIL];
    int trail_head;
    float last_tx, last_ty;
    bool trail_active;
    uint32_t trail_step;

    /* Rotary dial */
    float dial_angle;
    float dial_vel;
    int dial_detent;
    int dial_detents;
    float dial_prev_a;
    bool dial_grabbed;
    float dial_jolt;

    /* Strum harp */
    c_string_t strings[CUSTOM_MAX_STRINGS];
    int string_count;
} s;

static char s_names[BOG_MAX_CUSTOM][16];

static float frand01(void)
{
    return (float)(rand() & 0x7FFF) / 32767.0f;
}

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void play_custom_sfx(uint8_t sound, float pitch, float vol)
{
    switch (sound) {
    case CUSTOM_SOUND_CHIME:  audio_play_sfx(SFX_PLINK,        pitch, vol); break;
    case CUSTOM_SOUND_POP:    audio_play_sfx(SFX_POP,          pitch, vol); break;
    case CUSTOM_SOUND_CLICK:  audio_play_sfx(SFX_DETENT_CLACK, pitch, vol); break;
    case CUSTOM_SOUND_BOING:  audio_play_sfx(SFX_BOING,        pitch, vol); break;
    case CUSTOM_SOUND_ZAP:    audio_play_sfx(SFX_ZAP,          pitch, vol); break;
    case CUSTOM_SOUND_PLUCK:  audio_play_sfx(SFX_PLUCK,        pitch, vol); break;
    case CUSTOM_SOUND_SILENT:
    default:
        break;
    }
    if (s.spec.haptic != HAPTIC_NONE) {
        haptics_play((HapticEffect)s.spec.haptic);
    }
}

static void draw_custom_shape(gfx_ctx_t *g, uint8_t shape, float x, float y,
                              float r, float rot, gfx_color_t col, uint8_t alpha)
{
    if (alpha < 6 || r < 0.8f) return;

    if (s.spec.glow > 20) {
        uint8_t ga = (uint8_t)((float)alpha * ((float)s.spec.glow / 100.0f) * 0.28f);
        if (ga > 4) {
            gfx_fill_circle_a(g, x, y, r * (1.55f + (float)s.spec.glow * 0.008f), col, ga);
        }
    }

    switch (shape) {
    case CUSTOM_SHAPE_DIAMOND: {
        float ca = cosf(rot), sa = sinf(rot);
        float rx = r * 1.15f, ry = r * 1.15f;
        float xs[4] = { x + ca * rx, x - sa * ry, x - ca * rx, x + sa * ry };
        float ys[4] = { y + sa * rx, y + ca * ry, y - sa * rx, y - ca * ry };
        gfx_color_t solid = gfx_blend(s.bg, col, alpha);
        gfx_fill_poly(g, xs, ys, 4, solid);
        break;
    }
    case CUSTOM_SHAPE_SQUARE: {
        float sz = r * 1.75f;
        float cr = r * 0.35f;
        gfx_fill_rrect_a(g, x - sz * 0.5f, y - sz * 0.5f, sz, sz, cr, col, alpha);
        break;
    }
    case CUSTOM_SHAPE_STAR: {
        gfx_color_t solid = gfx_blend(s.bg, col, alpha);
        gfx_draw_star(g, x, y, r * 1.25f, r * 0.52f, rot, solid);
        break;
    }
    case CUSTOM_SHAPE_RING: {
        float th = clampf(r * 0.32f, 2.0f, 8.0f);
        gfx_ring(g, x, y, r, th, col, alpha);
        break;
    }
    case CUSTOM_SHAPE_CIRCLE:
    default:
        gfx_fill_circle_a(g, x, y, r, col, alpha);
        break;
    }
}

static void draw_symmetric_shape(gfx_ctx_t *g, uint8_t shape, float x, float y,
                                 float r, float rot, gfx_color_t col, uint8_t alpha)
{
    int sym = s.spec.symmetry;
    if (sym <= 1) {
        draw_custom_shape(g, shape, x, y, r, rot, col, alpha);
        return;
    }
    float dx = x - GFX_CX;
    float dy = y - GFX_CY;
    float step = TWO_PI / (float)sym;
    for (int k = 0; k < sym; k++) {
        float a = step * (float)k;
        float ca = cosf(a), sa = sinf(a);
        float px = GFX_CX + dx * ca - dy * sa;
        float py = GFX_CY + dx * sa + dy * ca;
        draw_custom_shape(g, shape, px, py, r, rot + a, col, alpha);
    }
}

static void draw_symmetric_capsule(gfx_ctx_t *g, float x0, float y0, float x1, float y1,
                                   float rad, gfx_color_t col, uint8_t alpha)
{
    int sym = s.spec.symmetry;
    if (sym < 1) sym = 1;
    float dx0 = x0 - GFX_CX, dy0 = y0 - GFX_CY;
    float dx1 = x1 - GFX_CX, dy1 = y1 - GFX_CY;
    float step = TWO_PI / (float)sym;
    for (int k = 0; k < sym; k++) {
        float a = step * (float)k;
        float ca = cosf(a), sa = sinf(a);
        float ax = GFX_CX + dx0 * ca - dy0 * sa;
        float ay = GFX_CY + dx0 * sa + dy0 * ca;
        float bx = GFX_CX + dx1 * ca - dy1 * sa;
        float by = GFX_CY + dx1 * sa + dy1 * ca;
        gfx_capsule(g, ax, ay, bx, by, rad, col, alpha);
    }
}

static void spawn_ripple_at(float x, float y, bool with_sound)
{
    c_ripple_t *rp = &s.ripples[s.ripple_head];
    s.ripple_head = (s.ripple_head + 1) % CUSTOM_MAX_RIPPLES;
    float spd_mul = 0.55f + (float)s.spec.speed / 100.0f * 1.15f;
    rp->x = x;
    rp->y = y;
    rp->r = 6.0f;
    rp->max_r = 95.0f + (float)s.spec.size * 1.25f + frand01() * 30.0f;
    rp->max_life = (1.9f / spd_mul) + frand01() * 0.45f;
    rp->life = rp->max_life;
    rp->color_idx = (uint8_t)(rand() & 1);

    if (with_sound && s.sfx_cd <= 0.0f) {
        s.sfx_cd = 0.09f;
        play_custom_sfx(s.spec.sound, s_pentatonic[rand() % 10], 0.55f);
    }
}

static void apply_touch_force(c_part_t *p, float dt, const bog_input_t *in, float spd_mul)
{
    if (!in->touch_down) return;
    float dx = p->x - in->touch_x;
    float dy = p->y - in->touch_y;
    float dist = hypotf(dx, dy) + 1.0f;
    float nx = dx / dist, ny = dy / dist;

    switch (s.spec.touch_mode) {
    case CUSTOM_TOUCH_ATTRACT:
        if (dist < 220.0f) {
            float f = (380.0f * spd_mul) * (1.0f - dist / 260.0f);
            p->vx -= nx * f * dt;
            p->vy -= ny * f * dt;
            p->excite = 1.0f;
        }
        break;
    case CUSTOM_TOUCH_REPEL:
        if (dist < 135.0f) {
            float f = (620.0f * spd_mul) * (1.0f - dist / 135.0f);
            p->vx += nx * f * dt;
            p->vy += ny * f * dt;
            p->excite = 1.0f;
        }
        break;
    case CUSTOM_TOUCH_SPAWN:
        if (dist < 90.0f || in->touch_just_pressed) {
            float ang = frand01() * TWO_PI;
            float kick = (110.0f + frand01() * 140.0f) * spd_mul;
            p->x = in->touch_x + cosf(ang) * (8.0f + frand01() * 18.0f);
            p->y = in->touch_y + sinf(ang) * (8.0f + frand01() * 18.0f);
            p->vx = cosf(ang) * kick;
            p->vy = sinf(ang) * kick;
            p->excite = 1.0f;
        }
        break;
    case CUSTOM_TOUCH_SWIRL:
    default:
        if (dist < 175.0f) {
            float f = (500.0f * spd_mul) * (1.0f - dist / 175.0f);
            p->vx += (-ny * f - nx * f * 0.25f) * dt;
            p->vy += ( nx * f - ny * f * 0.25f) * dt;
            p->excite = 1.0f;
        }
        break;
    }
}

static void init_engine_state(void)
{
    int cnt = (int)s.spec.count;
    if (cnt < 4) cnt = 4;
    if (cnt > CUSTOM_MAX_PARTICLES) cnt = CUSTOM_MAX_PARTICLES;

    switch (s.spec.engine) {
    case CUSTOM_ENGINE_ORBIT: {
        s.part_count = cnt;
        for (int i = 0; i < cnt; i++) {
            float frac = (float)(i + 1) / (float)cnt;
            c_part_t *p = &s.parts[i];
            p->orbit_r = 34.0f + frac * 158.0f;
            p->orbit_a = frand01() * TWO_PI;
            p->orbit_spd = (0.45f + (1.0f - frac) * 1.15f) * ((i & 1) ? 1.0f : -1.0f);
            p->x = GFX_CX + cosf(p->orbit_a) * p->orbit_r;
            p->y = GFX_CY + sinf(p->orbit_a) * p->orbit_r;
            p->prev_x = p->x;
            p->prev_y = p->y;
            p->size_mul = 0.65f + frand01() * 0.70f;
            p->phase = frand01() * TWO_PI;
            p->color_idx = (uint8_t)(i & 1);
        }
        break;
    }
    case CUSTOM_ENGINE_RIPPLE: {
        int dots = cnt;
        if (dots > 32) dots = 32;
        s.part_count = dots;
        for (int i = 0; i < dots; i++) {
            float a = frand01() * TWO_PI;
            float r = sqrtf(frand01()) * 185.0f;
            c_part_t *p = &s.parts[i];
            p->x = GFX_CX + cosf(a) * r;
            p->y = GFX_CY + sinf(a) * r;
            p->vx = (frand01() - 0.5f) * 22.0f;
            p->vy = (frand01() - 0.5f) * 22.0f;
            p->size_mul = 0.55f + frand01() * 0.75f;
            p->phase = frand01() * TWO_PI;
            p->color_idx = (uint8_t)(i & 1);
        }
        spawn_ripple_at(GFX_CX, GFX_CY, false);
        break;
    }
    case CUSTOM_ENGINE_POP: {
        int target = (int)s.spec.count;
        if (target < 6) target = 6;
        if (target > CUSTOM_MAX_POPS) target = CUSTOM_MAX_POPS;
        float base_r = clampf(16.0f + (float)s.spec.size * 0.24f - (float)target * 0.22f, 12.0f, 34.0f);
        int idx = 0;
        /* Center bubble */
        s.pops[idx].x = GFX_CX;
        s.pops[idx].y = GFX_CY;
        s.pops[idx].base_r = base_r;
        s.pops[idx].color_idx = 0;
        idx++;
        /* Concentric rings packing up to target */
        float ring_r = base_r * 2.55f;
        int ring = 1;
        while (idx < target && ring_r < 192.0f) {
            int cap = (int)(TWO_PI * ring_r / (base_r * 2.35f));
            if (cap < 5) cap = 5;
            if (idx + cap > target) cap = target - idx;
            for (int k = 0; k < cap && idx < target; k++) {
                float a = (TWO_PI * (float)k / (float)cap) + (float)ring * 0.35f;
                s.pops[idx].x = GFX_CX + cosf(a) * ring_r;
                s.pops[idx].y = GFX_CY + sinf(a) * ring_r;
                s.pops[idx].base_r = base_r;
                s.pops[idx].color_idx = (uint8_t)((ring + k) & 1);
                idx++;
            }
            ring_r += base_r * 2.45f;
            ring++;
        }
        s.pop_count = idx;
        break;
    }
    case CUSTOM_ENGINE_SPRING: {
        s.sp_x = GFX_CX;
        s.sp_y = GFX_CY;
        int sc = (int)s.spec.symmetry;
        if (sc < 4) sc = 4;
        if (sc > 8) sc = 8;
        s.sp_sat_count = sc;
        for (int i = 0; i < sc; i++) {
            float a = TWO_PI * (float)i / (float)sc;
            s.sp_sat_x[i] = GFX_CX + cosf(a) * 110.0f;
            s.sp_sat_y[i] = GFX_CY + sinf(a) * 110.0f;
        }
        break;
    }
    case CUSTOM_ENGINE_TRAIL: {
        /* Seed a welcoming starter swirl */
        for (int i = 0; i < 20; i++) {
            float t0 = (float)i * 0.25f;
            float t1 = (float)(i + 1) * 0.25f;
            c_trail_t *tr = &s.trails[s.trail_head];
            s.trail_head = (s.trail_head + 1) % CUSTOM_MAX_TRAIL;
            tr->x0 = GFX_CX + cosf(t0) * (35.0f + (float)i * 5.0f);
            tr->y0 = GFX_CY + sinf(t0) * (35.0f + (float)i * 5.0f);
            tr->x1 = GFX_CX + cosf(t1) * (35.0f + (float)(i + 1) * 5.0f);
            tr->y1 = GFX_CY + sinf(t1) * (35.0f + (float)(i + 1) * 5.0f);
            tr->max_life = 4.0f;
            tr->life = 4.0f;
            tr->color_idx = (uint8_t)(i & 1);
        }
        break;
    }
    case CUSTOM_ENGINE_DIAL: {
        int d = (int)s.spec.count;
        if (d < 6) d = 6;
        if (d > 36) d = 36;
        s.dial_detents = d;
        s.dial_angle = -1.5708f;
        s.dial_detent = 0;
        break;
    }
    case CUSTOM_ENGINE_SWARM: {
        s.part_count = cnt;
        for (int i = 0; i < cnt; i++) {
            float a = frand01() * TWO_PI;
            float r = sqrtf(frand01()) * 175.0f;
            c_part_t *p = &s.parts[i];
            p->x = GFX_CX + cosf(a) * r;
            p->y = GFX_CY + sinf(a) * r;
            p->prev_x = p->x;
            p->prev_y = p->y;
            p->vx = (frand01() - 0.5f) * 70.0f;
            p->vy = (frand01() - 0.5f) * 70.0f;
            p->phase = frand01() * TWO_PI;
            p->size_mul = 0.65f + frand01() * 0.70f;
            p->color_idx = (uint8_t)(i & 1);
        }
        break;
    }
    case CUSTOM_ENGINE_STRUM: {
        int n = 5 + (int)s.spec.count / 6;
        if (n < 5) n = 5;
        if (n > CUSTOM_MAX_STRINGS) n = CUSTOM_MAX_STRINGS;
        s.string_count = n;
        float top_y = GFX_CY - 145.0f;
        float span_y = 290.0f;
        for (int i = 0; i < n; i++) {
            float y = top_y + span_y * ((float)i / (float)(n - 1));
            float dy = y - GFX_CY;
            float half_w = sqrtf(fmaxf(0.0f, 200.0f * 200.0f - dy * dy));
            s.strings[i].y = y;
            s.strings[i].x0 = GFX_CX - half_w;
            s.strings[i].x1 = GFX_CX + half_w;
            s.strings[i].disp = 0.0f;
            s.strings[i].vel = 0.0f;
            s.strings[i].phase = (float)i * 0.7f;
            s.strings[i].color_idx = (uint8_t)(i & 1);
        }
        break;
    }
    default:
        break;
    }
}

static void custom_create_slot(int slot)
{
    memset(&s, 0, sizeof(s));
    s.slot = slot;
    const bog_config_t *cfg = storage_get();
    if (slot >= 0 && slot < BOG_MAX_CUSTOM && cfg->custom[slot].used) {
        s.spec = cfg->custom[slot];
    } else {
        strlcpy(s.spec.name, "Custom", sizeof(s.spec.name));
        s.spec.engine = CUSTOM_ENGINE_ORBIT;
        s.spec.shape = CUSTOM_SHAPE_CIRCLE;
        s.spec.sound = CUSTOM_SOUND_CHIME;
        s.spec.touch_mode = CUSTOM_TOUCH_ATTRACT;
        s.spec.color1 = 0x00F5D4;
        s.spec.color2 = 0xA78BFA;
        s.spec.bg_hex = 0x050914;
        s.spec.count = 18;
        s.spec.speed = 55;
        s.spec.size = 50;
        s.spec.symmetry = 1;
        s.spec.tilt_react = 50;
        s.spec.glow = 65;
    }
    s.c1 = gfx_hex(s.spec.color1);
    s.c2 = gfx_hex(s.spec.color2);
    s.bg = gfx_hex(s.spec.bg_hex);
    init_engine_state();
}

static void tick_orbit(float dt, const bog_input_t *in, float spd_mul, float tilt_mul)
{
    if (in->shake_event) {
        for (int i = 0; i < s.part_count; i++) {
            float a = frand01() * TWO_PI;
            s.parts[i].vx += cosf(a) * 260.0f;
            s.parts[i].vy += sinf(a) * 260.0f;
            s.parts[i].excite = 1.0f;
        }
        play_custom_sfx(s.spec.sound, 1.35f, 0.65f);
    }

    float cx = GFX_CX + in->tilt_x * 42.0f * tilt_mul;
    float cy = GFX_CY + in->tilt_y * 42.0f * tilt_mul;
    int touched = 0;

    for (int i = 0; i < s.part_count; i++) {
        c_part_t *p = &s.parts[i];
        p->prev_x = p->x;
        p->prev_y = p->y;
        p->excite *= powf(0.96f, dt * 60.0f);

        p->orbit_a += p->orbit_spd * spd_mul * dt;
        float tx = cx + cosf(p->orbit_a) * p->orbit_r;
        float ty = cy + sinf(p->orbit_a) * p->orbit_r;

        p->vx += (tx - p->x) * (10.0f * spd_mul) * dt;
        p->vy += (ty - p->y) * (10.0f * spd_mul) * dt;

        if (in->touch_down) {
            float old_e = p->excite;
            apply_touch_force(p, dt, in, spd_mul);
            if (p->excite > old_e + 0.05f) touched++;
        }

        p->vx *= powf(0.92f, dt * 60.0f);
        p->vy *= powf(0.92f, dt * 60.0f);
        p->x += p->vx * dt;
        p->y += p->vy * dt;

        float rx = p->x - GFX_CX, ry = p->y - GFX_CY;
        float dist = hypotf(rx, ry);
        if (dist > 205.0f) {
            p->x = GFX_CX + rx / dist * 205.0f;
            p->y = GFX_CY + ry / dist * 205.0f;
            p->vx *= -0.55f;
            p->vy *= -0.55f;
        }
    }

    if ((in->touch_just_pressed || touched > 3) && s.sfx_cd <= 0.0f) {
        s.sfx_cd = 0.22f;
        play_custom_sfx(s.spec.sound, s_pentatonic[rand() % 10], 0.42f);
    }
}

static void tick_ripple(float dt, const bog_input_t *in, float spd_mul, float tilt_mul)
{
    if (s.drag_cd > 0.0f) s.drag_cd -= dt;

    if (in->shake_event) {
        spawn_ripple_at(GFX_CX, GFX_CY, true);
        spawn_ripple_at(GFX_CX + 40.0f, GFX_CY - 20.0f, false);
        spawn_ripple_at(GFX_CX - 40.0f, GFX_CY + 20.0f, false);
    }

    if (in->touch_just_pressed) {
        spawn_ripple_at(in->touch_x, in->touch_y, true);
        s.drag_cd = 0.13f;
    } else if (in->touch_down && s.drag_cd <= 0.0f && hypotf(in->touch_dx, in->touch_dy) > 5.0f) {
        spawn_ripple_at(in->touch_x, in->touch_y, true);
        s.drag_cd = 0.15f;
    }

    for (int i = 0; i < CUSTOM_MAX_RIPPLES; i++) {
        c_ripple_t *rp = &s.ripples[i];
        if (rp->life > 0.0f) {
            rp->life -= dt;
            float t = 1.0f - (rp->life / rp->max_life);
            rp->r = 6.0f + (rp->max_r - 6.0f) * (1.0f - (1.0f - t) * (1.0f - t));
        }
    }

    for (int i = 0; i < s.part_count; i++) {
        c_part_t *p = &s.parts[i];
        p->vx += (in->tilt_x * 65.0f * tilt_mul + cosf(s.time_s * 0.8f + p->phase) * 8.0f * spd_mul) * dt;
        p->vy += (in->tilt_y * 65.0f * tilt_mul + sinf(s.time_s * 0.7f + p->phase) * 8.0f * spd_mul) * dt;
        p->vx *= powf(0.975f, dt * 60.0f);
        p->vy *= powf(0.975f, dt * 60.0f);
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        float dx = p->x - GFX_CX, dy = p->y - GFX_CY;
        float d = hypotf(dx, dy);
        if (d > 202.0f) {
            p->x = GFX_CX + dx / d * 202.0f;
            p->y = GFX_CY + dy / d * 202.0f;
            p->vx *= -0.6f;
            p->vy *= -0.6f;
        }
    }
}

static void tick_pop(float dt, const bog_input_t *in, float spd_mul)
{
    if (in->shake_event) {
        for (int i = 0; i < s.pop_count; i++) {
            s.pops[i].pop_t = 0.0f;
            s.pops[i].anim = 0.75f;
        }
        play_custom_sfx(s.spec.sound, 1.4f, 0.70f);
    }

    float reinflate_rate = 0.16f + spd_mul * 0.12f;
    for (int i = 0; i < s.pop_count; i++) {
        c_pop_t *pp = &s.pops[i];
        if (pp->anim > 0.0f) {
            pp->anim -= dt * 4.5f;
            if (pp->anim < 0.0f) pp->anim = 0.0f;
        }
        if (pp->pop_t > 0.0f) {
            pp->pop_t -= dt * reinflate_rate;
            if (pp->pop_t < 0.0f) pp->pop_t = 0.0f;
        }
        if (in->touch_down && pp->pop_t < 0.25f) {
            float d = hypotf(in->touch_x - pp->x, in->touch_y - pp->y);
            if (d < pp->base_r * 1.18f) {
                pp->pop_t = 1.0f;
                pp->anim = 1.0f;
                float pitch = 0.85f + (float)(i % 8) * 0.09f;
                play_custom_sfx(s.spec.sound, pitch, 0.70f);
            }
        }
    }
}

static void tick_spring(float dt, const bog_input_t *in, float spd_mul, float tilt_mul)
{
    float rest_x = GFX_CX + in->tilt_x * 65.0f * tilt_mul;
    float rest_y = GFX_CY + in->tilt_y * 65.0f * tilt_mul;
    float k = 68.0f * (0.65f + spd_mul * 0.75f);

    if (in->touch_just_pressed) {
        s.sp_grabbed = true;
    }
    if (!in->touch_down && s.sp_grabbed) {
        s.sp_grabbed = false;
        play_custom_sfx(s.spec.sound, 0.95f + frand01() * 0.35f, 0.75f);
    }
    if (in->shake_event) {
        float a = frand01() * TWO_PI;
        s.sp_vx += cosf(a) * 650.0f;
        s.sp_vy += sinf(a) * 650.0f;
        play_custom_sfx(s.spec.sound, 1.25f, 0.75f);
    }

    if (s.sp_grabbed && in->touch_down) {
        float tx = clampf(in->touch_x, GFX_CX - 175.0f, GFX_CX + 175.0f);
        float ty = clampf(in->touch_y, GFX_CY - 175.0f, GFX_CY + 175.0f);
        s.sp_vx = (tx - s.sp_x) * 20.0f;
        s.sp_vy = (ty - s.sp_y) * 20.0f;
        s.sp_x = tx;
        s.sp_y = ty;
    } else {
        s.sp_vx += (rest_x - s.sp_x) * k * dt;
        s.sp_vy += (rest_y - s.sp_y) * k * dt;
        s.sp_vx *= powf(0.92f, dt * 60.0f);
        s.sp_vy *= powf(0.92f, dt * 60.0f);
        s.sp_x += s.sp_vx * dt;
        s.sp_y += s.sp_vy * dt;
    }

    float base_r = 92.0f + (float)s.spec.size * 0.45f;
    for (int i = 0; i < s.sp_sat_count; i++) {
        float a = TWO_PI * (float)i / (float)s.sp_sat_count + s.time_s * 0.35f * spd_mul;
        float tx = s.sp_x + cosf(a) * base_r;
        float ty = s.sp_y + sinf(a) * base_r;
        s.sp_sat_vx[i] += (tx - s.sp_sat_x[i]) * (42.0f * spd_mul) * dt;
        s.sp_sat_vy[i] += (ty - s.sp_sat_y[i]) * (42.0f * spd_mul) * dt;
        s.sp_sat_vx[i] *= powf(0.89f, dt * 60.0f);
        s.sp_sat_vy[i] *= powf(0.89f, dt * 60.0f);
        s.sp_sat_x[i] += s.sp_sat_vx[i] * dt;
        s.sp_sat_y[i] += s.sp_sat_vy[i] * dt;
    }
}

static void tick_trail(float dt, const bog_input_t *in)
{
    if (in->shake_event) {
        memset(s.trails, 0, sizeof(s.trails));
        play_custom_sfx(s.spec.sound, 1.45f, 0.70f);
    }

    for (int i = 0; i < CUSTOM_MAX_TRAIL; i++) {
        if (s.trails[i].life > 0.0f) {
            s.trails[i].life -= dt;
        }
    }

    float max_life = 1.6f + (float)s.spec.glow / 100.0f * 4.4f;
    if (in->touch_just_pressed) {
        s.last_tx = in->touch_x;
        s.last_ty = in->touch_y;
        s.trail_active = true;
        play_custom_sfx(s.spec.sound, s_pentatonic[s.trail_step % 10], 0.45f);
    } else if (in->touch_down && s.trail_active) {
        if (hypotf(in->touch_x - s.last_tx, in->touch_y - s.last_ty) > 4.0f) {
            c_trail_t *tr = &s.trails[s.trail_head];
            s.trail_head = (s.trail_head + 1) % CUSTOM_MAX_TRAIL;
            tr->x0 = s.last_tx;
            tr->y0 = s.last_ty;
            tr->x1 = in->touch_x;
            tr->y1 = in->touch_y;
            tr->max_life = max_life;
            tr->life = max_life;
            tr->color_idx = (uint8_t)(s.trail_step & 1);
            s.trail_step++;
            s.last_tx = in->touch_x;
            s.last_ty = in->touch_y;
            if (s.sfx_cd <= 0.0f) {
                s.sfx_cd = 0.14f;
                play_custom_sfx(s.spec.sound, s_pentatonic[s.trail_step % 10], 0.32f);
            }
        }
    } else {
        s.trail_active = false;
    }
}

static void tick_dial(float dt, const bog_input_t *in, float spd_mul, float tilt_mul)
{
    s.dial_jolt *= powf(0.80f, dt * 60.0f);

    if (in->shake_event) {
        s.dial_vel += (frand01() > 0.5f ? 1.0f : -1.0f) * 14.0f * spd_mul;
    }

    if (in->touch_just_pressed) {
        s.dial_grabbed = true;
        s.dial_prev_a = atan2f(in->touch_y - GFX_CY, in->touch_x - GFX_CX);
    }
    if (in->touch_down && s.dial_grabbed) {
        float cur_a = atan2f(in->touch_y - GFX_CY, in->touch_x - GFX_CX);
        float da = cur_a - s.dial_prev_a;
        while (da > 3.14159f) da -= TWO_PI;
        while (da < -3.14159f) da += TWO_PI;
        s.dial_angle += da;
        s.dial_vel = da / fmaxf(dt, 0.008f);
        s.dial_prev_a = cur_a;
    } else {
        s.dial_grabbed = false;
        s.dial_vel += in->tilt_x * 6.5f * tilt_mul * dt;
        float step = TWO_PI / (float)s.dial_detents;
        float nearest = roundf(s.dial_angle / step) * step;
        if (fabsf(s.dial_vel) < 3.5f) {
            s.dial_vel += (nearest - s.dial_angle) * 28.0f * dt;
        }
        s.dial_vel *= powf(0.955f, dt * 60.0f);
        s.dial_angle += s.dial_vel * dt;
    }

    int cur_det = (int)floorf(s.dial_angle / (TWO_PI / (float)s.dial_detents));
    if (cur_det != s.dial_detent) {
        int dir = (cur_det > s.dial_detent) ? 1 : -1;
        s.dial_detent = cur_det;
        s.dial_jolt = (float)dir * 3.0f;
        play_custom_sfx(s.spec.sound, (dir > 0) ? 1.08f : 0.92f, 0.72f);
    }
}

static void tick_swarm(float dt, const bog_input_t *in, float spd_mul, float tilt_mul)
{
    if (in->shake_event) {
        for (int i = 0; i < s.part_count; i++) {
            float a = frand01() * TWO_PI;
            s.parts[i].vx += cosf(a) * 260.0f;
            s.parts[i].vy += sinf(a) * 260.0f;
            s.parts[i].excite = 1.0f;
        }
        play_custom_sfx(s.spec.sound, 1.38f, 0.55f);
    }

    int excited = 0;
    for (int i = 0; i < s.part_count; i++) {
        c_part_t *p = &s.parts[i];
        p->prev_x = p->x;
        p->prev_y = p->y;
        p->excite *= powf(0.97f, dt * 60.0f);

        if (in->touch_down) {
            float old_e = p->excite;
            apply_touch_force(p, dt, in, spd_mul);
            if (p->excite > old_e + 0.05f) excited++;
        } else {
            float gx = GFX_CX + sinf(s.time_s * 0.45f) * 35.0f;
            float gy = GFX_CY + cosf(s.time_s * 0.38f) * 35.0f;
            p->vx += (gx - p->x) * 0.55f * dt;
            p->vy += (gy - p->y) * 0.55f * dt;
        }

        p->vx += (cosf(s.time_s * 1.5f + p->phase * 2.0f) * 42.0f * spd_mul + in->tilt_x * 160.0f * tilt_mul) * dt;
        p->vy += (sinf(s.time_s * 1.3f + p->phase * 3.0f) * 42.0f * spd_mul + in->tilt_y * 160.0f * tilt_mul) * dt;

        p->vx *= powf(0.96f, dt * 60.0f);
        p->vy *= powf(0.96f, dt * 60.0f);
        p->x += p->vx * dt;
        p->y += p->vy * dt;

        float rx = p->x - GFX_CX, ry = p->y - GFX_CY;
        float dist = hypotf(rx, ry);
        if (dist > 202.0f) {
            p->x = GFX_CX + rx / dist * 202.0f;
            p->y = GFX_CY + ry / dist * 202.0f;
            p->vx *= -0.7f;
            p->vy *= -0.7f;
        }
    }

    if (excited > 0 && s.sfx_cd <= 0.0f) {
        s.sfx_cd = 0.22f;
        play_custom_sfx(s.spec.sound, s_pentatonic[rand() % 10], 0.38f);
    }
}

static void tick_strum(float dt, const bog_input_t *in, float spd_mul)
{
    if (in->shake_event) {
        for (int i = 0; i < s.string_count; i++) {
            s.strings[i].vel = (i & 1 ? 1.0f : -1.0f) * 360.0f;
        }
        play_custom_sfx(s.spec.sound, 1.0f, 0.55f);
        play_custom_sfx(s.spec.sound, 1.26f, 0.45f);
    }

    float prev_y = in->touch_y - in->touch_dy;
    for (int i = 0; i < s.string_count; i++) {
        c_string_t *st = &s.strings[i];
        st->vel += (-st->disp * (210.0f * spd_mul)) * dt;
        st->vel *= powf(0.92f, dt * 60.0f);
        st->disp += st->vel * dt;

        if (in->touch_down) {
            bool crossed = (prev_y <= st->y && in->touch_y >= st->y) ||
                           (prev_y >= st->y && in->touch_y <= st->y) ||
                           (in->touch_just_pressed && fabsf(in->touch_y - st->y) < 16.0f);
            if (crossed && in->touch_x >= st->x0 && in->touch_x <= st->x1) {
                st->vel = (in->touch_dy >= 0.0f ? 1.0f : -1.0f) * clampf(fabsf(in->touch_vy) * 0.55f + 240.0f, 220.0f, 520.0f);
                play_custom_sfx(s.spec.sound, s_pentatonic[i % 10], 0.65f);
            }
        }
    }
}

static void custom_tick_impl(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    if (s.sfx_cd > 0.0f) s.sfx_cd -= dt;

    float spd_mul = 0.45f + (float)s.spec.speed / 100.0f * 1.35f;
    float tilt_mul = (float)s.spec.tilt_react / 100.0f;

    switch (s.spec.engine) {
    case CUSTOM_ENGINE_ORBIT:  tick_orbit(dt, in, spd_mul, tilt_mul);  break;
    case CUSTOM_ENGINE_RIPPLE: tick_ripple(dt, in, spd_mul, tilt_mul); break;
    case CUSTOM_ENGINE_POP:    tick_pop(dt, in, spd_mul);              break;
    case CUSTOM_ENGINE_SPRING: tick_spring(dt, in, spd_mul, tilt_mul); break;
    case CUSTOM_ENGINE_TRAIL:  tick_trail(dt, in);                     break;
    case CUSTOM_ENGINE_DIAL:   tick_dial(dt, in, spd_mul, tilt_mul);   break;
    case CUSTOM_ENGINE_SWARM:  tick_swarm(dt, in, spd_mul, tilt_mul);  break;
    case CUSTOM_ENGINE_STRUM:  tick_strum(dt, in, spd_mul);            break;
    default: break;
    }
}

static void render_orbit(gfx_ctx_t *g, float sz_base)
{
    /* Faint concentric guide rings */
    gfx_ring(g, GFX_CX, GFX_CY, 90.0f,  1.5f, s.c1, 28);
    gfx_ring(g, GFX_CX, GFX_CY, 155.0f, 1.5f, s.c2, 24);
    gfx_glow_circle(g, GFX_CX, GFX_CY, 8.0f, 38.0f, s.c1, (uint8_t)(80 + s.spec.glow));
    gfx_fill_circle(g, GFX_CX, GFX_CY, 10.0f, gfx_hex(0xFFFFFF));

    for (int i = 0; i < s.part_count; i++) {
        const c_part_t *p = &s.parts[i];
        gfx_color_t col = p->color_idx ? s.c2 : s.c1;
        if (s.spec.glow > 15) {
            uint8_t ta = (uint8_t)(30 + s.spec.glow * 0.65f);
            draw_symmetric_capsule(g, p->prev_x, p->prev_y, p->x, p->y, sz_base * 0.35f, col, ta);
        }
        float r = sz_base * p->size_mul * (1.0f + p->excite * 0.32f);
        draw_symmetric_shape(g, s.spec.shape, p->x, p->y, r, s.time_s * 1.4f + p->phase, col, 230);
    }
}

static void render_ripple(gfx_ctx_t *g, float sz_base)
{
    for (int i = 0; i < s.part_count; i++) {
        const c_part_t *p = &s.parts[i];
        gfx_color_t col = p->color_idx ? s.c2 : s.c1;
        float pulse = 0.55f + 0.45f * sinf(s.time_s * 1.8f + p->phase);
        draw_custom_shape(g, s.spec.shape, p->x, p->y, sz_base * 0.45f * p->size_mul,
                          s.time_s + p->phase, col, (uint8_t)(100.0f + pulse * 100.0f));
    }
    for (int i = 0; i < CUSTOM_MAX_RIPPLES; i++) {
        const c_ripple_t *rp = &s.ripples[i];
        if (rp->life <= 0.0f) continue;
        float frac = rp->life / rp->max_life;
        gfx_color_t col = rp->color_idx ? s.c2 : s.c1;
        uint8_t a = (uint8_t)(frac * 225.0f);
        int sym = s.spec.symmetry;
        if (sym <= 1) {
            gfx_ring(g, rp->x, rp->y, rp->r, 2.5f + frac * 4.5f, col, a);
        } else {
            float dx = rp->x - GFX_CX, dy = rp->y - GFX_CY;
            float step = TWO_PI / (float)sym;
            for (int k = 0; k < sym; k++) {
                float ang = step * (float)k;
                float px = GFX_CX + dx * cosf(ang) - dy * sinf(ang);
                float py = GFX_CY + dx * sinf(ang) + dy * cosf(ang);
                gfx_ring(g, px, py, rp->r, 2.0f + frac * 3.5f, col, a);
            }
        }
    }
}

static void render_pop(gfx_ctx_t *g)
{
    for (int i = 0; i < s.pop_count; i++) {
        const c_pop_t *pp = &s.pops[i];
        gfx_color_t col = pp->color_idx ? s.c2 : s.c1;
        float r = pp->base_r * (1.0f - pp->pop_t * 0.42f + pp->anim * 0.25f);
        if (pp->pop_t > 0.3f) {
            /* Popped dimple */
            gfx_ring(g, pp->x, pp->y, pp->base_r * 0.85f, 2.5f, col, 85);
            draw_custom_shape(g, s.spec.shape, pp->x, pp->y, r * 0.55f, 0.0f, col, 70);
        } else {
            draw_custom_shape(g, s.spec.shape, pp->x, pp->y, r, s.time_s * 0.3f, col, 225);
            gfx_fill_circle_a(g, pp->x - r * 0.28f, pp->y - r * 0.28f, r * 0.24f, gfx_hex(0xFFFFFF), 120);
        }
    }
}

static void render_spring(gfx_ctx_t *g, float sz_base)
{
    for (int i = 0; i < s.sp_sat_count; i++) {
        gfx_color_t col = (i & 1) ? s.c2 : s.c1;
        gfx_capsule(g, s.sp_x, s.sp_y, s.sp_sat_x[i], s.sp_sat_y[i], 4.5f, col, 165);
        int nxt = (i + 1) % s.sp_sat_count;
        gfx_capsule(g, s.sp_sat_x[i], s.sp_sat_y[i], s.sp_sat_x[nxt], s.sp_sat_y[nxt], 3.0f, s.c2, 115);
        draw_custom_shape(g, s.spec.shape, s.sp_sat_x[i], s.sp_sat_y[i], sz_base * 0.95f,
                          s.time_s * 0.9f + (float)i, col, 235);
    }
    gfx_capsule(g, GFX_CX, GFX_CY, s.sp_x, s.sp_y, 3.0f, gfx_hex(0xFFFFFF), 70);
    draw_custom_shape(g, s.spec.shape, s.sp_x, s.sp_y, sz_base * 2.15f + 10.0f,
                      s.time_s * 0.5f, s.c1, 245);
    gfx_fill_circle_a(g, s.sp_x - 7.0f, s.sp_y - 7.0f, 8.0f, gfx_hex(0xFFFFFF), 130);
}

static void render_trail(gfx_ctx_t *g, float sz_base)
{
    gfx_ring(g, GFX_CX, GFX_CY, 206.0f, 2.0f, s.c1, 45);
    float rad = clampf(sz_base * 0.42f, 2.5f, 10.0f);
    for (int i = 0; i < CUSTOM_MAX_TRAIL; i++) {
        const c_trail_t *tr = &s.trails[i];
        if (tr->life <= 0.0f) continue;
        float frac = tr->life / tr->max_life;
        gfx_color_t col = tr->color_idx ? s.c2 : s.c1;
        uint8_t a = (uint8_t)(frac * 240.0f);
        draw_symmetric_capsule(g, tr->x0, tr->y0, tr->x1, tr->y1, rad * (0.45f + 0.55f * frac), col, a);
    }
}

static void render_dial(gfx_ctx_t *g, float sz_base)
{
    gfx_ring(g, GFX_CX, GFX_CY, 172.0f, 6.0f, s.c1, 70);
    gfx_ring(g, GFX_CX, GFX_CY, 128.0f, 2.0f, s.c2, 45);

    float step = TWO_PI / (float)s.dial_detents;
    for (int i = 0; i < s.dial_detents; i++) {
        float a = step * (float)i - 1.5708f;
        float x0 = GFX_CX + cosf(a) * 150.0f;
        float y0 = GFX_CY + sinf(a) * 150.0f;
        float x1 = GFX_CX + cosf(a) * 170.0f;
        float y1 = GFX_CY + sinf(a) * 170.0f;
        bool is_hi = (((i - s.dial_detent) % s.dial_detents + s.dial_detents) % s.dial_detents) == 0;
        gfx_capsule(g, x0, y0, x1, y1, is_hi ? 4.5f : 2.5f, is_hi ? s.c2 : s.c1, is_hi ? 245 : 105);
    }

    float kx = GFX_CX + cosf(s.dial_angle) * 112.0f;
    float ky = GFX_CY + sinf(s.dial_angle) * 112.0f;
    gfx_capsule(g, GFX_CX, GFX_CY, kx, ky, 5.0f, s.c1, 140);
    draw_custom_shape(g, s.spec.shape, kx, ky, clampf(sz_base * 1.4f + 8.0f, 14.0f, 34.0f),
                      s.dial_angle, s.c2, 245);
    draw_custom_shape(g, s.spec.shape, GFX_CX, GFX_CY, 22.0f, s.dial_angle * 0.5f, s.c1, 220);
}

static void render_swarm(gfx_ctx_t *g, float sz_base)
{
    for (int i = 0; i < s.part_count; i++) {
        const c_part_t *p = &s.parts[i];
        gfx_color_t col = p->color_idx ? s.c2 : s.c1;
        float pulse = 0.55f + 0.45f * sinf(s.time_s * (2.2f + p->excite * 5.0f) + p->phase);
        if (s.spec.glow > 15) {
            draw_symmetric_capsule(g, p->prev_x, p->prev_y, p->x, p->y, sz_base * 0.30f, col, (uint8_t)(40 + s.spec.glow * 0.6f));
        }
        float r = sz_base * p->size_mul * (0.75f + 0.40f * pulse);
        draw_symmetric_shape(g, s.spec.shape, p->x, p->y, r, s.time_s * 1.6f + p->phase, col, (uint8_t)(165.0f + pulse * 85.0f));
    }
}

static void render_strum(gfx_ctx_t *g, float sz_base)
{
    const int segs = 10;
    float base_th = clampf(sz_base * 0.25f + 1.8f, 2.0f, 6.0f);
    for (int i = 0; i < s.string_count; i++) {
        const c_string_t *st = &s.strings[i];
        gfx_color_t col = st->color_idx ? s.c2 : s.c1;
        float vibe = fabsf(st->disp) / 28.0f;
        if (vibe > 1.0f) vibe = 1.0f;
        uint8_t alpha = (uint8_t)(155.0f + vibe * 95.0f);
        float px = st->x0, py = st->y;
        for (int k = 1; k <= segs; k++) {
            float t = (float)k / (float)segs;
            float nx = st->x0 + (st->x1 - st->x0) * t;
            float ny = st->y + sinf(t * 3.14159f) * st->disp;
            gfx_capsule(g, px, py, nx, ny, base_th + vibe * 2.0f, col, alpha);
            px = nx;
            py = ny;
        }
        /* Peg dots on rim */
        gfx_fill_circle(g, st->x0 + 4.0f, st->y, 4.5f, col);
        gfx_fill_circle(g, st->x1 - 4.0f, st->y, 4.5f, col);
    }
}

static void custom_render_impl(gfx_ctx_t *g)
{
    gfx_clear(g, s.bg);
    gfx_ring(g, GFX_CX, GFX_CY, 218.0f, 3.0f, s.c1, (uint8_t)(38 + s.spec.glow / 2));

    int16_t saved_ox = g->offset_x;
    if (s.spec.engine == CUSTOM_ENGINE_DIAL) {
        g->offset_x = (int16_t)(saved_ox + (int16_t)s.dial_jolt);
    }

    float sz_base = 4.5f + (float)s.spec.size / 100.0f * 11.5f;

    switch (s.spec.engine) {
    case CUSTOM_ENGINE_ORBIT:  render_orbit(g, sz_base);  break;
    case CUSTOM_ENGINE_RIPPLE: render_ripple(g, sz_base); break;
    case CUSTOM_ENGINE_POP:    render_pop(g);             break;
    case CUSTOM_ENGINE_SPRING: render_spring(g, sz_base); break;
    case CUSTOM_ENGINE_TRAIL:  render_trail(g, sz_base);  break;
    case CUSTOM_ENGINE_DIAL:   render_dial(g, sz_base);   break;
    case CUSTOM_ENGINE_SWARM:  render_swarm(g, sz_base);  break;
    case CUSTOM_ENGINE_STRUM:  render_strum(g, sz_base);  break;
    default: break;
    }

    g->offset_x = saved_ox;
}

static void custom_destroy_impl(void)
{
    s.sp_grabbed = false;
    s.dial_grabbed = false;
    s.trail_active = false;
}

#define DEFINE_CUSTOM_SLOT(N)                                         \
    static void custom_create_##N(void) { custom_create_slot(N); }    \
    static void custom_tick_##N(float dt, const bog_input_t *in) { custom_tick_impl(dt, in); } \
    static void custom_render_##N(gfx_ctx_t *g) { custom_render_impl(g); } \
    static void custom_destroy_##N(void) { custom_destroy_impl(); }

DEFINE_CUSTOM_SLOT(0)
DEFINE_CUSTOM_SLOT(1)
DEFINE_CUSTOM_SLOT(2)
DEFINE_CUSTOM_SLOT(3)
DEFINE_CUSTOM_SLOT(4)
DEFINE_CUSTOM_SLOT(5)
DEFINE_CUSTOM_SLOT(6)
DEFINE_CUSTOM_SLOT(7)

static fidget_desc_t s_descs[BOG_MAX_CUSTOM] = {
    { "Custom 1", "*", 0x00F5D4, custom_create_0, custom_tick_0, custom_render_0, custom_destroy_0 },
    { "Custom 2", "*", 0x00F5D4, custom_create_1, custom_tick_1, custom_render_1, custom_destroy_1 },
    { "Custom 3", "*", 0x00F5D4, custom_create_2, custom_tick_2, custom_render_2, custom_destroy_2 },
    { "Custom 4", "*", 0x00F5D4, custom_create_3, custom_tick_3, custom_render_3, custom_destroy_3 },
    { "Custom 5", "*", 0x00F5D4, custom_create_4, custom_tick_4, custom_render_4, custom_destroy_4 },
    { "Custom 6", "*", 0x00F5D4, custom_create_5, custom_tick_5, custom_render_5, custom_destroy_5 },
    { "Custom 7", "*", 0x00F5D4, custom_create_6, custom_tick_6, custom_render_6, custom_destroy_6 },
    { "Custom 8", "*", 0x00F5D4, custom_create_7, custom_tick_7, custom_render_7, custom_destroy_7 },
};

void fidget_custom_sync_descs(void)
{
    fidget_v2_sync_descs();
    const bog_config_t *cfg = storage_get();
    for (int i = 0; i < BOG_MAX_CUSTOM; i++) {
        if (cfg->custom[i].used && cfg->custom[i].name[0] != '\0') {
            strlcpy(s_names[i], cfg->custom[i].name, sizeof(s_names[i]));
        } else {
            strlcpy(s_names[i], "Custom", sizeof(s_names[i]));
        }
        s_descs[i].name = s_names[i];
        s_descs[i].icon_glyph = "*";
        s_descs[i].accent_hex = cfg->custom[i].used ? cfg->custom[i].color1 : 0x00F5D4;
    }
}

const fidget_desc_t *fidget_custom_get_desc(int slot)
{
    if (slot < 0 || slot >= BOG_MAX_CUSTOM) return NULL;
    if (fidget_v2_slot_used(slot)) {
        return fidget_v2_get_desc(slot);
    }
    if (!storage_get()->custom[slot].used) return NULL;
    return &s_descs[slot];
}
