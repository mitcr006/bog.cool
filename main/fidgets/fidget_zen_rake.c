/* 32. Zen Rake (Calm) — night-time zen sand garden, 3-tine rake, smooth stones
 *
 * Performance-first design:
 *  - Fixed-size 2,000-segment ring buffer in PSRAM (zero heap allocs, zero NVS).
 *  - Integer Bresenham groove rasterizer with direct RGB565 writes for full-age
 *    segments and alpha-blend only on the fading tail / shake-erase transition.
 *  - No particles, no physics solver, no full-screen post-processing.
 */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "esp_attr.h"
#include "esp_random.h"
#include <math.h>
#include <string.h>

#define ZEN_MAX_SEGS      2000
#define ZEN_FADE_TAIL     260
#define ZEN_NUM_STONES    3
#define ZEN_NUM_TINES     3
#define ZEN_TINE_SPACING  13.0f
#define ZEN_MAX_RIPPLES   4
#define ZEN_BOWL_RADIUS   216.0f
#define ZEN_IDLE_SHOW_S   10.0f
#define ZEN_ERASE_DUR_S   0.42f
#define ZEN_RIPPLE_DUR_S  1.00f

/* Night-time charcoal sand & pale groove palette */
#define ZEN_COL_SAND_BG   0x14181F
#define ZEN_COL_RIM       0x1F2631
#define ZEN_COL_RIM_IN    0x0D1016
#define ZEN_COL_GROOVE_HI 0x848E9E
#define ZEN_COL_GROOVE_LO 0x090C11
#define ZEN_COL_RIPPLE    0x9AA5B8

typedef struct {
    int16_t x0, y0;
    int16_t x1, y1;
} zen_seg_t;

typedef struct {
    float cx, cy;
    float rx, ry;
    float angle;
    float cos_a, sin_a;
} zen_stone_t;

typedef struct {
    float x, y;
    float age;
    bool  active;
} zen_ripple_t;

static EXT_RAM_BSS_ATTR struct {
    zen_seg_t    segs[ZEN_MAX_SEGS];
    uint16_t     head;
    uint16_t     count;

    zen_stone_t  stones[ZEN_NUM_STONES];
    zen_ripple_t ripples[ZEN_MAX_RIPPLES];
    uint8_t      ripple_head;

    /* Rake stroke tracking */
    bool  dragging;
    bool  has_dir;
    float last_fx, last_fy;
    float dir_x, dir_y;
    float prev_tx[ZEN_NUM_TINES];
    float prev_ty[ZEN_NUM_TINES];
    bool  tine_valid[ZEN_NUM_TINES];
    float smooth_speed;

    /* Shake-to-smooth fade */
    bool  erasing;
    float erase_t;
    float shake_cd;

    /* Audio & haptic throttles */
    float sfx_cd;
    float hap_cd;

    /* Idle sleepy Bog face */
    float idle_s;
    float face_alpha;
    float face_x, face_y;
    float time_s;
} s;

static float rand01(void)
{
    return (float)(esp_random() & 0xFFFFU) / 65535.0f;
}

/* Normalized squared distance to stone ellipse (padded by `pad` px).
 * <= 1.0f means inside the stone boundary. */
static float stone_dist2(const zen_stone_t *st, float x, float y, float pad,
                         float *out_lx, float *out_ly)
{
    float dx = x - st->cx;
    float dy = y - st->cy;
    float lx =  dx * st->cos_a + dy * st->sin_a;
    float ly = -dx * st->sin_a + dy * st->cos_a;
    if (out_lx) *out_lx = lx;
    if (out_ly) *out_ly = ly;
    float rx = st->rx + pad;
    float ry = st->ry + pad;
    float nx = lx / rx;
    float ny = ly / ry;
    return nx * nx + ny * ny;
}

static bool point_inside_any_stone(float x, float y, float pad)
{
    for (int i = 0; i < ZEN_NUM_STONES; i++) {
        if (stone_dist2(&s.stones[i], x, y, pad, NULL, NULL) <= 1.0f) {
            return true;
        }
    }
    return false;
}

/* Clip rake point at stone edges and gently bend tines that skim the stone halo.
 * Returns false if the point is inside a stone or outside the sand bowl. */
static bool rake_map_point(float x, float y, float *out_x, float *out_y)
{
    float cx = x, cy = y;

    for (int i = 0; i < ZEN_NUM_STONES; i++) {
        const zen_stone_t *st = &s.stones[i];
        float lx, ly;
        float d2 = stone_dist2(st, cx, cy, 4.0f, &lx, &ly);
        if (d2 <= 1.0f) {
            return false; /* Strictly clipped at stone boundary */
        }
        if (d2 < 1.85f) {
            /* Gentle outward deflection so grooves curve softly around stones */
            float d = sqrtf(d2);
            float t = (1.85f - d2) / 0.85f; /* 1 at edge -> 0 at outer halo */
            float push = t * t * 5.5f;
            float rx = st->rx + 4.0f;
            float ry = st->ry + 4.0f;
            float gnx = (lx / (rx * rx));
            float gny = (ly / (ry * ry));
            float glen = hypotf(gnx, gny);
            if (glen > 1e-4f) {
                gnx /= glen;
                gny /= glen;
                /* Rotate local normal back to screen space */
                float wx = gnx * st->cos_a - gny * st->sin_a;
                float wy = gnx * st->sin_a + gny * st->cos_a;
                cx += wx * push;
                cy += wy * push;
            }
            (void)d;
        }
    }

    /* Re-verify deflected point is neither inside another stone nor outside bowl */
    if (point_inside_any_stone(cx, cy, 3.0f)) {
        return false;
    }
    float bdx = cx - (float)GFX_CX;
    float bdy = cy - (float)GFX_CY;
    if (bdx * bdx + bdy * bdy > ZEN_BOWL_RADIUS * ZEN_BOWL_RADIUS) {
        return false;
    }

    *out_x = cx;
    *out_y = cy;
    return true;
}

static void push_seg(float x0, float y0, float x1, float y1)
{
    /* Reject any segment whose midpoint cuts across a stone */
    float mx = 0.5f * (x0 + x1);
    float my = 0.5f * (y0 + y1);
    if (point_inside_any_stone(mx, my, 2.5f)) {
        return;
    }

    zen_seg_t *seg = &s.segs[s.head];
    seg->x0 = (int16_t)lroundf(x0);
    seg->y0 = (int16_t)lroundf(y0);
    seg->x1 = (int16_t)lroundf(x1);
    seg->y1 = (int16_t)lroundf(y1);

    s.head = (uint16_t)((s.head + 1U) % ZEN_MAX_SEGS);
    if (s.count < ZEN_MAX_SEGS) {
        s.count++;
    }
}

static void place_stones_and_idle_spot(void)
{
    /* Place 3 smooth stones in non-overlapping randomised positions inside safe bowl */
    for (int i = 0; i < ZEN_NUM_STONES; i++) {
        bool placed = false;
        for (int tries = 0; tries < 140; tries++) {
            float ang = rand01() * 6.2831853f;
            float rad = 36.0f + sqrtf(rand01()) * 108.0f;
            float cx = (float)GFX_CX + cosf(ang) * rad;
            float cy = (float)GFX_CY + sinf(ang) * rad;
            float rx = 26.0f + rand01() * 12.0f;
            float ry = 18.0f + rand01() * 9.0f;

            bool ok = true;
            for (int j = 0; j < i; j++) {
                float d = hypotf(cx - s.stones[j].cx, cy - s.stones[j].cy);
                float min_d = rx + s.stones[j].rx + 46.0f;
                if (d < min_d) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                float rot = rand01() * 3.1415926f;
                s.stones[i].cx = cx;
                s.stones[i].cy = cy;
                s.stones[i].rx = rx;
                s.stones[i].ry = ry;
                s.stones[i].angle = rot;
                s.stones[i].cos_a = cosf(rot);
                s.stones[i].sin_a = sinf(rot);
                placed = true;
                break;
            }
        }
        if (!placed) {
            /* Clean balanced triangle fallback */
            float base_a = (float)i * 2.0943951f + 0.45f;
            float rot = base_a + 0.6f;
            s.stones[i].cx = (float)GFX_CX + cosf(base_a) * 96.0f;
            s.stones[i].cy = (float)GFX_CY + sinf(base_a) * 96.0f;
            s.stones[i].rx = 31.0f;
            s.stones[i].ry = 22.0f;
            s.stones[i].angle = rot;
            s.stones[i].cos_a = cosf(rot);
            s.stones[i].sin_a = sinf(rot);
        }
    }

    /* Find the most open empty patch for the gentle idle Bog face */
    float best_score = -1.0f;
    float best_x = (float)GFX_CX;
    float best_y = (float)GFX_CY;
    for (int gy = -96; gy <= 96; gy += 16) {
        for (int gx = -96; gx <= 96; gx += 16) {
            if (gx * gx + gy * gy > 102 * 102) continue;
            float px = (float)GFX_CX + (float)gx;
            float py = (float)GFX_CY + (float)gy;
            float min_clear = 999.0f;
            for (int i = 0; i < ZEN_NUM_STONES; i++) {
                float d = hypotf(px - s.stones[i].cx, py - s.stones[i].cy) - s.stones[i].rx;
                if (d < min_clear) min_clear = d;
            }
            if (min_clear > best_score) {
                best_score = min_clear;
                best_x = px;
                best_y = py;
            }
        }
    }
    s.face_x = best_x;
    s.face_y = best_y;
}

static void spawn_ripple(float x, float y)
{
    zen_ripple_t *r = &s.ripples[s.ripple_head];
    s.ripple_head = (uint8_t)((s.ripple_head + 1U) % ZEN_MAX_RIPPLES);
    r->x = x;
    r->y = y;
    r->age = 0.0f;
    r->active = true;
}

static void zen_rake_create(void)
{
    memset(&s, 0, sizeof(s));
    place_stones_and_idle_spot();
}

static void zen_rake_destroy(void)
{
    /* Session-only: nothing persisted to NVS */
}

static void zen_rake_tick(float dt, const bog_input_t *in)
{
    if (dt <= 0.0f) dt = 0.016f;
    if (dt > 0.1f)  dt = 0.1f;
    s.time_s += dt;

    if (s.sfx_cd   > 0.0f) s.sfx_cd   -= dt;
    if (s.hap_cd   > 0.0f) s.hap_cd   -= dt;
    if (s.shake_cd > 0.0f) s.shake_cd -= dt;

    /* Shake smooths the sand flat with a quick soft fade; stones stay */
    if (in->shake_event && s.shake_cd <= 0.0f) {
        s.shake_cd = 0.45f;
        s.idle_s = 0.0f;
        if (s.count > 0 && !s.erasing) {
            s.erasing = true;
            s.erase_t = 0.0f;
        }
        audio_play_sfx(SFX_SAND, 0.80f, 0.65f);
        if (haptics_available()) {
            haptics_play_scaled(HAPTIC_CLICK, 0.65f);
        }
    }

    if (s.erasing) {
        s.erase_t += dt;
        if (s.erase_t >= ZEN_ERASE_DUR_S) {
            s.erasing = false;
            s.erase_t = 0.0f;
            s.count = 0;
            s.head = 0;
        }
    }

    /* Touch & rake handling */
    if (in->touch_just_pressed) {
        s.idle_s = 0.0f;
        if (s.erasing) {
            /* Starting a new stroke during fade finishes clearing cleanly */
            s.erasing = false;
            s.erase_t = 0.0f;
            s.count = 0;
            s.head = 0;
        }
        s.dragging = true;
        s.has_dir = false;
        s.last_fx = in->touch_x;
        s.last_fy = in->touch_y;
        s.smooth_speed = 0.0f;
        for (int t = 0; t < ZEN_NUM_TINES; t++) {
            s.tine_valid[t] = false;
        }
    }

    if (in->touch_down && s.dragging) {
        s.idle_s = 0.0f;
        float dx = in->touch_x - s.last_fx;
        float dy = in->touch_y - s.last_fy;
        float dist = hypotf(dx, dy);
        float inst_spd = dist / dt;
        s.smooth_speed = s.smooth_speed * 0.65f + inst_spd * 0.35f;

        if (dist >= 5.0f) {
            float ux = dx / dist;
            float uy = dy / dist;

            if (!s.has_dir) {
                s.dir_x = ux;
                s.dir_y = uy;
                s.has_dir = true;
                float px = -s.dir_y;
                float py =  s.dir_x;
                for (int t = 0; t < ZEN_NUM_TINES; t++) {
                    float off = ((float)t - 1.0f) * ZEN_TINE_SPACING;
                    float mx, my;
                    if (rake_map_point(s.last_fx + px * off, s.last_fy + py * off, &mx, &my)) {
                        s.prev_tx[t] = mx;
                        s.prev_ty[t] = my;
                        s.tine_valid[t] = true;
                    } else {
                        s.tine_valid[t] = false;
                    }
                }
            } else {
                /* Smooth rake heading so parallel tines turn gracefully */
                float nx = s.dir_x * 0.55f + ux * 0.45f;
                float ny = s.dir_y * 0.55f + uy * 0.45f;
                float nlen = hypotf(nx, ny);
                if (nlen > 1e-4f) {
                    s.dir_x = nx / nlen;
                    s.dir_y = ny / nlen;
                }
            }

            float px = -s.dir_y;
            float py =  s.dir_x;

            /* Subdivide fast drags into <=12 px steps for smooth curves & crisp stone clips */
            int steps = (int)ceilf(dist / 12.0f);
            if (steps < 1) steps = 1;
            if (steps > 10) steps = 10;

            for (int st = 1; st <= steps; st++) {
                float f = (float)st / (float)steps;
                float sx = s.last_fx + dx * f;
                float sy = s.last_fy + dy * f;

                for (int t = 0; t < ZEN_NUM_TINES; t++) {
                    float off = ((float)t - 1.0f) * ZEN_TINE_SPACING;
                    float mx, my;
                    if (rake_map_point(sx + px * off, sy + py * off, &mx, &my)) {
                        if (s.tine_valid[t]) {
                            float seg_d = hypotf(mx - s.prev_tx[t], my - s.prev_ty[t]);
                            if (seg_d >= 2.0f && seg_d <= 32.0f) {
                                push_seg(s.prev_tx[t], s.prev_ty[t], mx, my);
                            }
                        }
                        s.prev_tx[t] = mx;
                        s.prev_ty[t] = my;
                        s.tine_valid[t] = true;
                    } else {
                        s.tine_valid[t] = false;
                    }
                }
            }

            s.last_fx = in->touch_x;
            s.last_fy = in->touch_y;
        } else {
            /* Finger still: decay speed quickly so sand sound goes silent */
            s.smooth_speed *= 0.60f;
        }

        /* Soft filtered-noise sand sound tied to drag speed; silent when still */
        if (s.smooth_speed > 26.0f && s.sfx_cd <= 0.0f) {
            float norm = (s.smooth_speed - 26.0f) / 560.0f;
            if (norm > 1.0f) norm = 1.0f;
            float vol = 0.16f + norm * 0.44f;
            float pitch = 0.78f + norm * 0.28f;
            audio_play_sfx(SFX_SAND, pitch, vol);
            s.sfx_cd = 0.075f;
        }

        /* Lightest TICK haptic while raking, throttled <= every 80 ms */
        if (s.smooth_speed > 26.0f && s.hap_cd <= 0.0f && haptics_available()) {
            haptics_play_scaled(HAPTIC_TICK, 0.40f);
            s.hap_cd = 0.085f;
        }
    } else {
        s.dragging = false;
        s.smooth_speed = 0.0f;
        for (int t = 0; t < ZEN_NUM_TINES; t++) {
            s.tine_valid[t] = false;
        }
    }

    /* Tap spawns a small fingertip ripple in the sand (fades in ~1s, no other effect) */
    if (in->tap) {
        s.idle_s = 0.0f;
        if (!point_inside_any_stone(in->touch_x, in->touch_y, 2.0f)) {
            spawn_ripple(in->touch_x, in->touch_y);
        }
    }

    /* Advance active tap ripples */
    for (int i = 0; i < ZEN_MAX_RIPPLES; i++) {
        if (!s.ripples[i].active) continue;
        s.ripples[i].age += dt;
        if (s.ripples[i].age >= ZEN_RIPPLE_DUR_S) {
            s.ripples[i].active = false;
        }
    }

    /* Idle ~10s sleepy Bog face fade-in; fades out immediately on touch */
    if (!in->touch_down && !in->touch_just_pressed && !in->tap && !in->shake_event) {
        s.idle_s += dt;
    }
    if (s.idle_s >= ZEN_IDLE_SHOW_S) {
        s.face_alpha += dt * 0.55f;
        if (s.face_alpha > 1.0f) s.face_alpha = 1.0f;
    } else if (s.face_alpha > 0.0f) {
        s.face_alpha -= dt * 4.5f;
        if (s.face_alpha < 0.0f) s.face_alpha = 0.0f;
    }
}

/* Fast integer Bresenham groove segment with 1px trough shadow + 1px pale ridge */
static inline void plot_opaque(uint16_t *fb, int x, int y, gfx_color_t col)
{
    if ((unsigned)y >= GFX_H) return;
    int xmin, xmax;
    gfx_row_bounds(y, &xmin, &xmax);
    if (x >= xmin && x <= xmax) {
        fb[y * GFX_W + x] = col;
    }
}

static inline void plot_alpha(uint16_t *fb, int x, int y, gfx_color_t col, uint8_t a)
{
    if ((unsigned)y >= GFX_H) return;
    int xmin, xmax;
    gfx_row_bounds(y, &xmin, &xmax);
    if (x >= xmin && x <= xmax) {
        uint16_t *p = &fb[y * GFX_W + x];
        *p = gfx_blend(*p, col, a);
    }
}

static void draw_groove_seg(gfx_ctx_t *g, int x0, int y0, int x1, int y1,
                            gfx_color_t col_hi, gfx_color_t col_lo, uint8_t alpha)
{
    if (alpha <= 3) return;
    uint16_t *fb = g->fb;
    x0 += g->offset_x;
    y0 += g->offset_y;
    x1 += g->offset_x;
    y1 += g->offset_y;

    int dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    if (alpha >= 248) {
        /* Hot path: direct RGB565 writes (no blending overhead) */
        for (;;) {
            plot_opaque(fb, x0 + 1, y0 + 1, col_lo);
            plot_opaque(fb, x0,     y0,     col_hi);
            if (x0 == x1 && y0 == y1) break;
            int e2 = err << 1;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 <  dx) { err += dx; y0 += sy; }
        }
    } else {
        uint8_t lo_a = (uint8_t)((alpha * 3U) >> 2);
        for (;;) {
            plot_alpha(fb, x0 + 1, y0 + 1, col_lo, lo_a);
            plot_alpha(fb, x0,     y0,     col_hi, alpha);
            if (x0 == x1 && y0 == y1) break;
            int e2 = err << 1;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 <  dx) { err += dx; y0 += sy; }
        }
    }
}

static void draw_stone(gfx_ctx_t *g, const zen_stone_t *st)
{
    /* Recessed sand halo around stone base */
    gfx_fill_ellipse_rot_a(g, st->cx, st->cy, st->rx + 5.5f, st->ry + 5.5f,
                           st->angle, gfx_hex(0x0B0E14), 145);
    /* Soft directional ground shadow */
    gfx_fill_ellipse_rot_a(g, st->cx + 4.0f, st->cy + 5.0f, st->rx + 1.5f, st->ry + 1.5f,
                           st->angle, gfx_hex(0x05070B), 180);
    /* Smooth cool-grey river stone body */
    gfx_fill_ellipse_rot(g, st->cx, st->cy, st->rx, st->ry,
                         st->angle, gfx_hex(0x4E5766));
    /* Upper-left soft dome shading */
    gfx_fill_ellipse_rot_a(g, st->cx - 2.5f, st->cy - 3.0f, st->rx * 0.80f, st->ry * 0.76f,
                           st->angle, gfx_hex(0x697485), 165);
    /* Subtle moonlit highlight */
    gfx_fill_ellipse_rot_a(g, st->cx - st->rx * 0.26f, st->cy - st->ry * 0.28f,
                           st->rx * 0.36f, st->ry * 0.22f,
                           st->angle, gfx_hex(0xB8C5D6), 120);
}

/* Gentle, low-opacity sleepy/content Bog face shown in an open patch after ~10s idle */
static void draw_idle_bog_face(gfx_ctx_t *g)
{
    if (s.face_alpha <= 0.01f) return;

    float bob = sinf(s.time_s * 1.4f) * 2.0f;
    float cx = s.face_x;
    float cy = s.face_y + bob;

    uint8_t a_main  = (uint8_t)(s.face_alpha * 82.0f);  /* subtle ~32% max opacity */
    uint8_t a_cheek = (uint8_t)(s.face_alpha * 54.0f);
    gfx_color_t line_col  = gfx_hex(0xCBD5E1);
    gfx_color_t cheek_col = gfx_hex(storage_get_personality_accent_hex());

    /* Soft content/sleepy closed-eye arcs (happy crescent curves) */
    gfx_arc(g, cx - 22.0f, cy - 2.0f, 11.0f, 3.55f, 5.87f, 3.0f, line_col, a_main);
    gfx_arc(g, cx + 22.0f, cy - 2.0f, 11.0f, 3.55f, 5.87f, 3.0f, line_col, a_main);

    /* Subtle personality-tinted cheeks */
    gfx_fill_circle_a(g, cx - 32.0f, cy + 8.0f, 7.5f, cheek_col, a_cheek);
    gfx_fill_circle_a(g, cx + 32.0f, cy + 8.0f, 7.5f, cheek_col, a_cheek);

    /* Gentle peaceful smile */
    gfx_arc(g, cx, cy + 6.0f, 11.0f, 0.45f, 2.69f, 2.6f, line_col, a_main);
}

static void zen_rake_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(ZEN_COL_SAND_BG));

    /* Subtle night garden wooden/slate border ring */
    gfx_ring(g, (float)GFX_CX, (float)GFX_CY, 226.0f, 7.0f, gfx_hex(ZEN_COL_RIM), 210);
    gfx_ring(g, (float)GFX_CX, (float)GFX_CY, 219.5f, 2.0f, gfx_hex(ZEN_COL_RIM_IN), 180);

    /* Draw persisted raked grooves from oldest -> newest */
    if (s.count > 0) {
        gfx_color_t col_hi = gfx_hex(ZEN_COL_GROOVE_HI);
        gfx_color_t col_lo = gfx_hex(ZEN_COL_GROOVE_LO);

        uint8_t global_a = 255;
        if (s.erasing) {
            float rem = 1.0f - (s.erase_t / ZEN_ERASE_DUR_S);
            if (rem < 0.0f) rem = 0.0f;
            global_a = (uint8_t)(rem * rem * 255.0f);
        }

        uint16_t start = (uint16_t)((s.head + ZEN_MAX_SEGS - s.count) % ZEN_MAX_SEGS);
        bool at_cap = (s.count >= ZEN_MAX_SEGS);

        for (uint16_t i = 0; i < s.count; i++) {
            uint16_t idx = (uint16_t)((start + i) % ZEN_MAX_SEGS);
            uint8_t a = global_a;
            if (at_cap && i < ZEN_FADE_TAIL) {
                uint32_t tail_a = ((uint32_t)i * (uint32_t)global_a) / ZEN_FADE_TAIL;
                a = (uint8_t)tail_a;
            }
            const zen_seg_t *seg = &s.segs[idx];
            draw_groove_seg(g, seg->x0, seg->y0, seg->x1, seg->y1, col_hi, col_lo, a);
        }
    }

    /* Tap fingertip ripples */
    gfx_color_t rip_col = gfx_hex(ZEN_COL_RIPPLE);
    for (int i = 0; i < ZEN_MAX_RIPPLES; i++) {
        if (!s.ripples[i].active) continue;
        float t = s.ripples[i].age / ZEN_RIPPLE_DUR_S;
        if (t > 1.0f) t = 1.0f;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        float r = 6.0f + ease * 32.0f;
        uint8_t a = (uint8_t)((1.0f - t) * (1.0f - t) * 165.0f);
        gfx_ring(g, s.ripples[i].x, s.ripples[i].y, r, 2.2f, rip_col, a);
    }

    /* Smooth stones sit firmly above the sand grooves */
    for (int i = 0; i < ZEN_NUM_STONES; i++) {
        draw_stone(g, &s.stones[i]);
    }

    /* Occasional low-opacity sleepy Bog face after ~10s idle */
    draw_idle_bog_face(g);
}

const fidget_desc_t g_fidget_zen_rake = {
    .name       = "Zen Rake",
    .icon_glyph = "~",
    .accent_hex = 0x94A3B8,
    .create     = zen_rake_create,
    .tick       = zen_rake_tick,
    .render     = zen_rake_render,
    .destroy    = zen_rake_destroy,
};
