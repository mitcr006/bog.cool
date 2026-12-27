#include "core/egg.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include "face/face_engine.h"
#include "esp_random.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static const char *TAG = "bog_egg";

#define EGG_CX          233.0f
#define EGG_CY          220.0f
#define EGG_RX           86.0f
#define EGG_RY          114.0f
#define EGG_TAP_HATCH     5
#define EGG_HATCH_DUR   3.20f
#define EGG_MAX_PARTS    24

typedef struct {
    float x, y;
    float vx, vy;
    float r;
    float life;
    float max_life;
    gfx_color_t color;
    bool is_star;
} egg_part_t;

static struct {
    uint8_t personality;    /* 1..7 (starts BOG_PERS_CLASSIC = 1) */
    uint8_t cracks;         /* 0..4 (5th tap hatches) */
    uint32_t shake_count;
    bool gold_seen;         /* once seen from shake 11+, stays in session cycle */
    bool hatching;
    float hatch_t;
    float time_s;
    float shake_cd;

    /* Bounce/settle spring on shake */
    float scale_x, scale_y;
    float vel_sx, vel_sy;
    float hop_y, vel_hy;
    float ripple_t;         /* 0..1 colour-change aura ring */

    /* Shell wobble on crack tap */
    float wobble_amp;
    float wobble_phase;

    /* Sparkle / shell chip particles */
    egg_part_t parts[EGG_MAX_PARTS];
} s_egg;

static float frand01(void)
{
    return (float)(esp_random() & 0xFFFFU) / 65535.0f;
}

static uint32_t lerp_rgb888(uint32_t a, uint32_t b, float t)
{
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    int r = ar + (int)((float)(br - ar) * t);
    int g = ag + (int)((float)(bg - ag) * t);
    int bl = ab + (int)((float)(bb - ab) * t);
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (bl < 0) bl = 0; else if (bl > 255) bl = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

static void spawn_particles(float cx, float cy, int count, uint32_t hex_a, uint32_t hex_b,
                            float spd_min, float spd_max, bool stars)
{
    int spawned = 0;
    for (int i = 0; i < EGG_MAX_PARTS && spawned < count; i++) {
        if (s_egg.parts[i].life > 0.0f) continue;
        float ang = frand01() * 2.0f * (float)M_PI;
        float spd = spd_min + frand01() * (spd_max - spd_min);
        s_egg.parts[i].x = cx + cosf(ang) * (8.0f + frand01() * 34.0f);
        s_egg.parts[i].y = cy + sinf(ang) * (8.0f + frand01() * 34.0f);
        s_egg.parts[i].vx = cosf(ang) * spd;
        s_egg.parts[i].vy = sinf(ang) * spd - 45.0f;
        s_egg.parts[i].r = 3.0f + frand01() * 4.5f;
        s_egg.parts[i].max_life = 0.42f + frand01() * 0.48f;
        s_egg.parts[i].life = s_egg.parts[i].max_life;
        s_egg.parts[i].color = gfx_hex((spawned & 1) ? hex_a : hex_b);
        s_egg.parts[i].is_star = stars && ((spawned & 1) == 0);
        spawned++;
    }
}

void egg_enter(void)
{
    memset(&s_egg, 0, sizeof(s_egg));
    s_egg.personality = BOG_PERS_CLASSIC;
    s_egg.scale_x = 1.0f;
    s_egg.scale_y = 1.0f;
    s_egg.ripple_t = 1.0f;
    s_egg.shake_cd = 0.45f;
    ESP_LOGI(TAG, "Entered Egg screen (unhatched Bog, starting Classic green)");
}

static void handle_shake(void)
{
    s_egg.shake_count++;
    s_egg.shake_cd = 0.28f;

    if (!s_egg.gold_seen) {
        /* Rare Gold rule: never in first 10 shakes; from shake 11+, 1-in-16 chance */
        if (s_egg.shake_count >= 11 && (esp_random() & 15U) == 0U) {
            s_egg.gold_seen = true;
            s_egg.personality = BOG_PERS_GOLD;
        } else {
            s_egg.personality = (uint8_t)((s_egg.personality % BOG_PERS_STANDARD_COUNT) + 1);
        }
    } else {
        /* Once Gold has been seen in this hatching session, keep it in the cycle */
        s_egg.personality = (uint8_t)((s_egg.personality % BOG_PERS_MAX) + 1);
    }

    const bog_personality_info_t *info = storage_personality_info(s_egg.personality);
    /* Bounce / settle impulse */
    s_egg.scale_x = 1.15f;
    s_egg.scale_y = 0.86f;
    s_egg.vel_sx = 0.0f;
    s_egg.vel_sy = 0.0f;
    s_egg.vel_hy = -175.0f;
    s_egg.ripple_t = 0.0f;

    spawn_particles(EGG_CX, EGG_CY, info->is_rare ? 14 : 7,
                    info->accent_hex, 0xFFFFFF, 70.0f, 170.0f, info->is_rare);

    audio_play_personality_chime(s_egg.personality, true);
    haptics_play(HAPTIC_TICK);

    ESP_LOGI(TAG, "Egg shake #%lu -> personality %u (%s%s), cracks=%u",
             (unsigned long)s_egg.shake_count, (unsigned)s_egg.personality,
             info->name, info->is_rare ? " RARE!" : "", (unsigned)s_egg.cracks);
}

static void handle_tap(void)
{
    const bog_personality_info_t *info = storage_personality_info(s_egg.personality);

    if (s_egg.cracks + 1 < EGG_TAP_HATCH) {
        s_egg.cracks++;
        s_egg.wobble_amp = 10.0f + (float)s_egg.cracks * 2.5f;
        s_egg.wobble_phase = 0.0f;
        s_egg.scale_x = 1.07f;
        s_egg.scale_y = 0.93f;

        /* Dry tick SFX + TICK haptic + tiny shell flecks */
        audio_play_sfx(SFX_DETENT_CLACK, 1.05f + (float)s_egg.cracks * 0.12f, 0.78f);
        haptics_play(HAPTIC_TICK);
        spawn_particles(EGG_CX + (s_egg.cracks & 1 ? 18.0f : -18.0f),
                        EGG_CY - 12.0f + (float)s_egg.cracks * 8.0f,
                        5, info->shell_hi, 0xFFFFFF, 50.0f, 130.0f, false);
        ESP_LOGI(TAG, "Egg tap -> crack %u/4", (unsigned)s_egg.cracks);
    } else {
        /* 5th tap: HATCH! Commit identity immediately & launch reveal animation */
        s_egg.cracks = 4;
        s_egg.hatching = true;
        s_egg.hatch_t = 0.0f;
        s_egg.wobble_amp = 0.0f;

        storage_set_hatched(s_egg.personality);

        /* Reveal Bog wearing the personality's accent with happy expression for ~3s */
        face_set_resting_expr(FACE_NEUTRAL);
        face_set_expr(FACE_HAPPY, 3.6f);
        face_impulse(1.06f, 0.95f, false);

        /* Full personality chime always plays on hatch (respects volume/mute) */
        audio_play_personality_chime(s_egg.personality, false);
        haptics_play(HAPTIC_SUCCESS);

        spawn_particles(EGG_CX, EGG_CY, 22, info->accent_hex, 0xFFFFFF,
                        110.0f, 260.0f, true);
        ESP_LOGI(TAG, "Egg HATCHED -> %s (%s egg)", info->name, info->egg_colour);
    }
}

egg_action_t egg_tick(float dt, const bog_input_t *in)
{
    if (dt > 0.05f) dt = 0.05f;
    s_egg.time_s += dt;
    if (s_egg.shake_cd > 0.0f) s_egg.shake_cd -= dt;

    /* Update burst particles */
    for (int i = 0; i < EGG_MAX_PARTS; i++) {
        egg_part_t *p = &s_egg.parts[i];
        if (p->life <= 0.0f) continue;
        p->life -= dt;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->vy += 260.0f * dt;
    }

    if (s_egg.hatching) {
        /* Rapid taps during hatch animation are ignored */
        s_egg.hatch_t += dt;
        face_tick(dt, NULL, false);
        if (s_egg.hatch_t >= EGG_HATCH_DUR) {
            return EGG_ACT_HATCHED;
        }
        return EGG_ACT_NONE;
    }

    /* Spring physics for bounce/settle */
    const float k = 190.0f, d = 14.0f;
    s_egg.vel_sx += ((1.0f - s_egg.scale_x) * k - s_egg.vel_sx * d) * dt;
    s_egg.vel_sy += ((1.0f - s_egg.scale_y) * k - s_egg.vel_sy * d) * dt;
    s_egg.scale_x += s_egg.vel_sx * dt;
    s_egg.scale_y += s_egg.vel_sy * dt;

    /* Vertical hop & gravity settle */
    s_egg.hop_y += s_egg.vel_hy * dt;
    s_egg.vel_hy += 920.0f * dt;
    if (s_egg.hop_y > 0.0f) {
        s_egg.hop_y = 0.0f;
        if (s_egg.vel_hy > 40.0f) {
            s_egg.vel_hy = -s_egg.vel_hy * 0.25f;
            s_egg.scale_x = 1.06f;
            s_egg.scale_y = 0.94f;
        } else {
            s_egg.vel_hy = 0.0f;
        }
    }

    if (s_egg.ripple_t < 1.0f) {
        s_egg.ripple_t += dt * 2.2f;
        if (s_egg.ripple_t > 1.0f) s_egg.ripple_t = 1.0f;
    }

    /* Damped shell wobble */
    if (s_egg.wobble_amp > 0.1f) {
        s_egg.wobble_phase += dt * 36.0f;
        s_egg.wobble_amp *= powf(0.84f, dt * 60.0f);
    } else {
        s_egg.wobble_amp = 0.0f;
    }

    /* Ambient gold sparkles when previewing rare Gold shell */
    if (s_egg.personality == BOG_PERS_GOLD && frand01() < dt * 7.0f) {
        spawn_particles(EGG_CX, EGG_CY - 10.0f, 1, 0xFFD700, 0xFFF7CC, 25.0f, 65.0f, true);
    }

    if (in) {
        /* Reuse existing IMU shake gesture directly */
        if (in->shake_event && s_egg.shake_cd <= 0.0f) {
            handle_shake();
        } else if (in->tap) {
            /* Generous tap target around the centered egg */
            float dx = (in->touch_x - EGG_CX) / (EGG_RX * 1.45f);
            float dy = (in->touch_y - EGG_CY) / (EGG_RY * 1.35f);
            if (dx * dx + dy * dy <= 1.25f) {
                handle_tap();
            }
        }
    }

    return EGG_ACT_NONE;
}

/* Evaluate egg half-width at normalized vertical position ny in [-1, 1] */
static inline float egg_half_width(float ny, float rx)
{
    if (ny <= -1.0f || ny >= 1.0f) return 0.0f;
    float taper = 1.0f + 0.19f * ny; /* gently narrower top, fuller bottom */
    return rx * taper * sqrtf(1.0f - ny * ny);
}

/* Jagged equatorial zig-zag line y-offset (in normalized ny units) as a function of nx in [-1, 1] */
static inline float hatch_zigzag_ny(float nx)
{
    /* 4 crisp teeth across the shell waist */
    float p = (nx + 1.0f) * 2.5f; /* 0..5 */
    int seg = (int)floorf(p);
    float f = p - (float)seg;
    float tri = (seg & 1) ? (1.0f - f) : f;
    return -0.05f + (tri - 0.5f) * 0.22f;
}

/* Render either the whole egg (half_mode=0), top split half (half_mode=1), or bottom half (half_mode=2) */
static void draw_egg_body(gfx_ctx_t *g, float cx, float cy, float rx, float ry,
                          const bog_personality_info_t *info, float shimmer_t,
                          int half_mode, uint8_t alpha)
{
    if (alpha < 6) return;

    int y0 = (int)floorf(cy - ry);
    int y1 = (int)ceilf(cy + ry);
    if (y0 < 0) y0 = 0;
    if (y1 >= GFX_H) y1 = GFX_H - 1;

    bool is_gold = info->is_rare;

    for (int py = y0; py <= y1; py++) {
        float ny = ((float)py - cy) / ry;
        if (ny <= -1.0f || ny >= 1.0f) continue;
        /* Fast reject rows completely outside the requested split half (zigzag is in [-0.16, +0.06]) */
        if (half_mode == 1 && ny > 0.07f) continue;
        if (half_mode == 2 && ny < -0.17f) continue;

        float hw = egg_half_width(ny, rx);
        if (hw < 1.0f) continue;

        /* Vertical gradient base color */
        float vt = (ny + 1.0f) * 0.5f; /* 0 at top, 1 at bottom */
        uint32_t row_hex;
        if (is_gold) {
            /* Rich multi-stop metallic gold gradient with gentle moving sheen */
            float sheen = 0.5f + 0.5f * sinf(vt * 4.2f - shimmer_t * 2.8f);
            if (vt < 0.45f) {
                row_hex = lerp_rgb888(info->shell_hi, info->shell_hex, vt / 0.45f);
            } else {
                row_hex = lerp_rgb888(info->shell_hex, info->shell_lo, (vt - 0.45f) / 0.55f);
            }
            if (sheen > 0.72f) {
                row_hex = lerp_rgb888(row_hex, 0xFFFDF0, (sheen - 0.72f) * 1.4f);
            }
        } else {
            if (vt < 0.38f) {
                row_hex = lerp_rgb888(info->shell_hi, info->shell_hex, vt / 0.38f);
            } else {
                row_hex = lerp_rgb888(info->shell_hex, info->shell_lo, (vt - 0.38f) / 0.62f * 0.72f);
            }
        }
        gfx_color_t col = gfx_hex(row_hex);

        int x_l = (int)ceilf(cx - hw);
        int x_r = (int)floorf(cx + hw);

        bool full_row = (half_mode == 0) ||
                        (half_mode == 1 && ny < -0.17f) ||
                        (half_mode == 2 && ny > 0.07f);
        if (full_row) {
            if (alpha >= 250) {
                gfx_hline(g, x_l, x_r, py, col);
            } else {
                gfx_hline_a(g, x_l, x_r, py, col, alpha);
            }
        } else {
            /* Split shell seam band: clip scanline against jagged equatorial zig-zag */
            int seg_start = -1;
            float inv_hw = 1.0f / hw;
            for (int px = x_l; px <= x_r; px++) {
                float nx = ((float)px - cx) * inv_hw;
                float cut = hatch_zigzag_ny(nx);
                bool keep = (half_mode == 1) ? (ny <= cut) : (ny >= cut);
                if (keep) {
                    if (seg_start < 0) seg_start = px;
                } else if (seg_start >= 0) {
                    if (alpha >= 250) gfx_hline(g, seg_start, px - 1, py, col);
                    else              gfx_hline_a(g, seg_start, px - 1, py, col, alpha);
                    seg_start = -1;
                }
            }
            if (seg_start >= 0) {
                if (alpha >= 250) gfx_hline(g, seg_start, x_r, py, col);
                else              gfx_hline_a(g, seg_start, x_r, py, col, alpha);
            }
        }
    }

    /* Subtle dinosaur-egg shell spots & upper-left glossy specular highlight */
    if (half_mode == 0 || half_mode == 1) {
        gfx_color_t spot = gfx_hex(info->shell_lo);
        gfx_fill_ellipse_rot_a(g, cx + rx * 0.36f, cy - ry * 0.24f,
                               rx * 0.16f, ry * 0.13f, 0.35f, spot, (uint8_t)(alpha * 55 / 255));
        gfx_fill_ellipse_rot_a(g, cx - rx * 0.34f, cy - ry * 0.42f,
                               rx * 0.15f, ry * 0.23f, -0.42f, gfx_hex(0xFFFFFF), (uint8_t)(alpha * 95 / 255));
        gfx_fill_circle_a(g, cx - rx * 0.44f, cy - ry * 0.14f,
                          rx * 0.06f, gfx_hex(0xFFFFFF), (uint8_t)(alpha * 70 / 255));
    }
    if (half_mode == 0 || half_mode == 2) {
        gfx_color_t spot = gfx_hex(info->shell_lo);
        gfx_fill_ellipse_rot_a(g, cx - rx * 0.36f, cy + ry * 0.36f,
                               rx * 0.20f, ry * 0.14f, -0.25f, spot, (uint8_t)(alpha * 60 / 255));
        gfx_fill_ellipse_rot_a(g, cx + rx * 0.26f, cy + ry * 0.50f,
                               rx * 0.13f, ry * 0.10f, 0.2f, spot, (uint8_t)(alpha * 50 / 255));
    }
}

static void draw_crack_seg(gfx_ctx_t *g, float cx, float cy, float rx, float ry,
                           float x0, float y0, float x1, float y1,
                           float w, gfx_color_t dark, gfx_color_t glow, uint8_t glow_a)
{
    float ax = cx + x0 * rx, ay = cy + y0 * ry;
    float bx = cx + x1 * rx, by = cy + y1 * ry;
    if (glow_a > 0) {
        gfx_capsule(g, ax, ay, bx, by, w + 2.4f, glow, glow_a);
    }
    gfx_capsule(g, ax, ay, bx, by, w, dark, 245);
}

static void draw_cracks(gfx_ctx_t *g, float cx, float cy, float rx, float ry,
                        uint8_t cracks, const bog_personality_info_t *info)
{
    if (cracks == 0) return;
    gfx_color_t dark = gfx_hex(0x090D16);
    gfx_color_t glow = gfx_hex(info->accent_hex);
    float pulse = 0.5f + 0.5f * sinf(s_egg.time_s * 6.5f);
    uint8_t ga = (cracks >= 3) ? (uint8_t)((cracks == 4 ? 110 : 55) + pulse * 75.0f) : 0;

    /* Crack stage 1: upper-right hairline fissure */
    draw_crack_seg(g, cx, cy, rx, ry,  0.54f, -0.26f,  0.30f, -0.14f, 2.3f, dark, glow, ga);
    draw_crack_seg(g, cx, cy, rx, ry,  0.30f, -0.14f,  0.16f, -0.26f, 2.0f, dark, glow, ga);
    draw_crack_seg(g, cx, cy, rx, ry,  0.30f, -0.14f,  0.18f, -0.02f, 1.8f, dark, glow, ga);

    if (cracks >= 2) {
        /* Crack stage 2: expands toward centre-left */
        draw_crack_seg(g, cx, cy, rx, ry,  0.18f, -0.02f, -0.06f, -0.10f, 2.5f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry, -0.06f, -0.10f, -0.24f,  0.04f, 2.3f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry, -0.06f, -0.10f, -0.14f, -0.30f, 1.8f, dark, glow, ga);
    }

    if (cracks >= 3) {
        /* Crack stage 3: bold equatorial zig-zag spanning both edges */
        draw_crack_seg(g, cx, cy, rx, ry, -0.24f,  0.04f, -0.48f, -0.08f, 2.7f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry, -0.48f, -0.08f, -0.78f,  0.05f, 2.6f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry,  0.54f, -0.26f,  0.76f, -0.12f, 2.5f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry,  0.18f, -0.02f,  0.36f,  0.16f, 2.2f, dark, glow, ga);
    }

    if (cracks >= 4) {
        /* Crack stage 4: spiderweb branches ready to burst with glowing core light */
        draw_crack_seg(g, cx, cy, rx, ry, -0.24f,  0.04f, -0.10f,  0.26f, 2.6f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry, -0.10f,  0.26f,  0.14f,  0.34f, 2.2f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry, -0.48f, -0.08f, -0.38f, -0.34f, 2.0f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry,  0.36f,  0.16f,  0.66f,  0.22f, 2.4f, dark, glow, ga);
        draw_crack_seg(g, cx, cy, rx, ry,  0.16f, -0.26f,  0.04f, -0.52f, 2.0f, dark, glow, ga);
        gfx_glow_circle(g, cx, cy - 4.0f, 10.0f, 52.0f, glow, (uint8_t)(48 + pulse * 48.0f));
    }
}

void egg_render(gfx_ctx_t *g)
{
    const bog_personality_info_t *info = storage_personality_info(s_egg.personality);
    gfx_color_t accent = gfx_hex(info->accent_hex);

    if (s_egg.hatching) {
        /* Render Bog's happy face underneath the splitting shell */
        face_render(g);

        /* Split shell halves drop away during first 0.78s of hatch */
        if (s_egg.hatch_t < 0.80f) {
            float u = s_egg.hatch_t / 0.80f;
            float fade = 1.0f - (u * u);
            uint8_t alpha = (uint8_t)(fade * 255.0f);

            /* Top half pops up briefly then tumbles up-left & drops */
            float top_dx = -u * 95.0f;
            float top_dy = -42.0f * sinf(u * 2.1f) + u * u * 165.0f;
            draw_egg_body(g, EGG_CX + top_dx, EGG_CY + top_dy, EGG_RX, EGG_RY,
                          info, s_egg.time_s, 1, alpha);

            /* Bottom half separates and drops down-right */
            float bot_dx = u * 62.0f;
            float bot_dy = 22.0f * u + u * u * 210.0f;
            draw_egg_body(g, EGG_CX + bot_dx, EGG_CY + bot_dy, EGG_RX, EGG_RY,
                          info, s_egg.time_s, 2, alpha);
        }

        /* Celebratory hatch burst ring */
        if (s_egg.hatch_t < 0.55f) {
            float ru = s_egg.hatch_t / 0.55f;
            gfx_ring(g, EGG_CX, EGG_CY, 60.0f + ru * 168.0f, 8.0f * (1.0f - ru) + 2.0f,
                     accent, (uint8_t)((1.0f - ru) * 220.0f));
        }

        /* Celebratory sparkles */
        for (int i = 0; i < EGG_MAX_PARTS; i++) {
            egg_part_t *p = &s_egg.parts[i];
            if (p->life <= 0.0f) continue;
            float a = p->life / p->max_life;
            if (p->is_star) {
                gfx_draw_star(g, p->x, p->y, p->r * 1.9f * a, p->r * 0.85f * a,
                              s_egg.time_s * 4.0f + (float)i, p->color);
            } else {
                gfx_fill_circle_a(g, p->x, p->y, p->r * a, p->color, (uint8_t)(a * 245.0f));
            }
        }
        return;
    }

    /* Standard dark background */
    gfx_clear(g, gfx_hex(0x060911));

    /* Subtle ambient rim aura matching shell personality */
    float breath = sinf(s_egg.time_s * 2.2f);
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, accent, (uint8_t)(42 + (int)(breath * 12.0f)));

    /* Colour-change ripple ring on shake */
    if (s_egg.ripple_t < 1.0f) {
        float rr = 92.0f + s_egg.ripple_t * 130.0f;
        uint8_t ra = (uint8_t)((1.0f - s_egg.ripple_t) * 165.0f);
        gfx_ring(g, EGG_CX, EGG_CY, rr, 6.0f * (1.0f - s_egg.ripple_t) + 1.5f, accent, ra);
    }

    /* Soft glow halo behind the egg */
    gfx_glow_circle(g, EGG_CX, EGG_CY + 6.0f, 70.0f, 152.0f, accent,
                    info->is_rare ? 92 : 54);

    /* Soft ground shadow beneath the egg */
    float shadow_scale = 1.0f + s_egg.hop_y * 0.008f;
    if (shadow_scale < 0.55f) shadow_scale = 0.55f;
    gfx_fill_ellipse_rot_a(g, EGG_CX, EGG_CY + EGG_RY + 10.0f,
                           66.0f * shadow_scale, 13.0f * shadow_scale, 0.0f,
                           gfx_hex(0x000000), 170);

    /* Compute egg centre + squash/stretch + wobble */
    float wob_x = sinf(s_egg.wobble_phase) * s_egg.wobble_amp;
    float cx = EGG_CX + wob_x;
    float cy = EGG_CY + s_egg.hop_y + breath * 2.5f;
    float rx = EGG_RX * s_egg.scale_x;
    float ry = EGG_RY * s_egg.scale_y;

    /* Draw egg shell + cumulative crack decals */
    draw_egg_body(g, cx, cy, rx, ry, info, s_egg.time_s, 0, 255);
    draw_cracks(g, cx, cy, rx, ry, s_egg.cracks, info);

    /* Particles (shake flecks, crack chips, gold shimmer stars) */
    for (int i = 0; i < EGG_MAX_PARTS; i++) {
        egg_part_t *p = &s_egg.parts[i];
        if (p->life <= 0.0f) continue;
        float a = p->life / p->max_life;
        if (p->is_star) {
            gfx_draw_star(g, p->x, p->y, p->r * 1.7f * a, p->r * 0.75f * a,
                          s_egg.time_s * 3.5f + (float)i, p->color);
        } else {
            gfx_fill_circle_a(g, p->x, p->y, p->r * a, p->color, (uint8_t)(a * 235.0f));
        }
    }

    /* Soft prompt line beneath the egg */
    const char *prompt = (s_egg.shake_count == 0) ? "SHAKE ME" : "TAP TO HATCH";
    int tw = (int)strlen(prompt) * 12;
    uint8_t pa = (uint8_t)(165 + (int)(sinf(s_egg.time_s * 2.8f) * 55.0f));
    gfx_draw_text_a(g, GFX_CX - tw / 2, 376, prompt, 2, gfx_hex(0xE2E8F0), pa);
}
