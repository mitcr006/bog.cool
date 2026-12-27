/* Pool — minimal black & white glowing pocket billiards fidget with slingshot controls */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define POOL_NUM_BALLS       8       /* 0 = cue ball, 1..7 = monochrome rack balls */
#define POOL_NUM_POCKETS     6       /* 0, 60, 120, 180, 240, 300 deg */
#define POOL_TABLE_R         206.0f  /* playing arena radius */
#define POOL_POCKET_RING_R   210.0f  /* pocket centres slightly overlapping rim */
#define POOL_POCKET_DRAW_R   22.0f
#define POOL_POCKET_CAP_R    21.5f
#define POOL_BALL_R          13.5f
#define POOL_SPR_SZ          42      /* pre-rendered ball + soft glow sprite (px) */
#define POOL_SPR_HALF        21

#define POOL_CUE_START_X     ((float)GFX_CX)
#define POOL_CUE_START_Y     ((float)GFX_CY + 106.0f)
#define POOL_RACK_CX         ((float)GFX_CX)
#define POOL_RACK_CY         ((float)GFX_CY - 62.0f)

#define POOL_FIXED_DT        (1.0f / 120.0f)
#define POOL_RESTITUTION_BB  0.95f
#define POOL_RESTITUTION_RIM 0.80f
#define POOL_STOP_SPEED      7.5f
#define POOL_DRAG_MIN_PX     14.0f
#define POOL_DRAG_MAX_PX     156.0f
#define POOL_SHOT_MIN_SPD    155.0f
#define POOL_SHOT_MAX_SPD    1180.0f
#define POOL_POT_ANIM_S      0.22f
#define POOL_RERACK_PAUSE_S  0.75f

typedef enum {
    BSTATE_ACTIVE = 0,
    BSTATE_POTTING,
    BSTATE_POTTED
} ball_state_t;

typedef struct {
    float x, y;
    float vx, vy;
    ball_state_t st;
    float pot_t;
    float pot_x0, pot_y0;
    float pot_px, pot_py;
} pool_ball_t;

typedef struct {
    uint16_t rgb[POOL_SPR_SZ * POOL_SPR_SZ];
    uint8_t  alpha[POOL_SPR_SZ * POOL_SPR_SZ];
} ball_sprite_t;

/* Sprite variants: 0 = bright glowing white cue, 1 = glowing silver-white ball, 2 = black-core white-ringed centre ball */
#define POOL_SPR_COUNT 3

/* Session-persistent table state (survives swapping away and back; fresh rack on cold boot) */
static struct {
    bool initialized;
    pool_ball_t b[POOL_NUM_BALLS];
    float pocket_x[POOL_NUM_POCKETS];
    float pocket_y[POOL_NUM_POCKETS];

    bool  is_first_shot;
    bool  break_contact_done;
    bool  cue_needs_respot;
    bool  reracking;
    float rerack_timer;

    bool  dragging;
    float drag_x0, drag_y0;
    float drag_x, drag_y;

    float phys_accum;
    float sfx_cd_bb;
    float sfx_cd_rim;
    float hap_cd;
} s;

/* Pre-rendered PSRAM buffers (allocated on create, freed on destroy) */
static uint16_t      *s_table_bg     = NULL;
static ball_sprite_t *s_ball_sprites = NULL;

static inline float clampf(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline uint8_t clamp_u8(int v)
{
    return (v < 0) ? 0 : ((v > 255) ? 255 : (uint8_t)v);
}

static void init_pockets(void)
{
    for (int i = 0; i < POOL_NUM_POCKETS; i++) {
        float ang = (float)i * (M_PI / 3.0f); /* 0, 60, 120, 180, 240, 300 deg */
        s.pocket_x[i] = (float)GFX_CX + cosf(ang) * POOL_POCKET_RING_R;
        s.pocket_y[i] = (float)GFX_CY + sinf(ang) * POOL_POCKET_RING_R;
    }
}

static void rack_fresh(void)
{
    memset(s.b, 0, sizeof(s.b));
    s.is_first_shot      = true;
    s.break_contact_done = false;
    s.cue_needs_respot   = false;
    s.reracking          = false;
    s.rerack_timer       = 0.0f;
    s.dragging           = false;
    s.phys_accum         = 0.0f;

    /* Cue ball opposite the rack */
    s.b[0].x  = POOL_CUE_START_X;
    s.b[0].y  = POOL_CUE_START_Y;
    s.b[0].st = BSTATE_ACTIVE;

    /* Tight 7-ball rack pointing toward the cue ball (6 around 1 centre ball) */
    const float sp = POOL_BALL_R * 2.0f + 0.8f;
    const float sx = sp * 0.8660254f;

    static const float off[7][2] = {
        {  0.0f,  1.0f }, /* 1: front apex */
        { -1.0f,  0.5f }, /* 2: row 2 left */
        {  1.0f,  0.5f }, /* 3: row 2 right */
        { -1.0f, -0.5f }, /* 4: row 3 left */
        {  1.0f, -0.5f }, /* 5: row 3 right */
        {  0.0f, -1.0f }, /* 6: back apex */
        {  0.0f,  0.0f }, /* 7: centre ball */
    };

    for (int i = 0; i < 7; i++) {
        int bi = i + 1;
        s.b[bi].x  = POOL_RACK_CX + off[i][0] * sx;
        s.b[bi].y  = POOL_RACK_CY + off[i][1] * sp;
        s.b[bi].st = BSTATE_ACTIVE;
    }
    s.initialized = true;
}

static bool all_balls_at_rest(void)
{
    for (int i = 0; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st == BSTATE_POTTING) return false;
        if (s.b[i].st == BSTATE_ACTIVE) {
            if ((s.b[i].vx * s.b[i].vx + s.b[i].vy * s.b[i].vy) > 0.25f) return false;
        }
    }
    return true;
}

static int count_remaining_rack_balls(void)
{
    int rem = 0;
    for (int i = 1; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st != BSTATE_POTTED) rem++;
    }
    return rem;
}

static void respot_cue_ball(void)
{
    float cx = POOL_CUE_START_X;
    float cy = POOL_CUE_START_Y;
    const float min_d = POOL_BALL_R * 2.0f + 2.5f;

    for (int tries = 0; tries < 24; tries++) {
        float cand_y = cy - (float)(tries / 2) * 14.0f * ((tries & 1) ? -1.0f : 1.0f);
        if (fabsf(cand_y - (float)GFX_CY) > POOL_TABLE_R - POOL_BALL_R - 14.0f) continue;
        bool overlap = false;
        for (int i = 1; i < POOL_NUM_BALLS; i++) {
            if (s.b[i].st != BSTATE_ACTIVE) continue;
            float dx = s.b[i].x - cx;
            float dy = s.b[i].y - cand_y;
            if (dx * dx + dy * dy < min_d * min_d) {
                overlap = true;
                break;
            }
        }
        if (!overlap) {
            cy = cand_y;
            break;
        }
    }

    s.b[0].x  = cx;
    s.b[0].y  = cy;
    s.b[0].vx = 0.0f;
    s.b[0].vy = 0.0f;
    s.b[0].st = BSTATE_ACTIVE;
    s.cue_needs_respot = false;
    audio_play_sfx(SFX_POP, 1.05f, 0.42f);
}

/* ---------- Pre-rendered Minimal Black & White Table + Glowing Ball Sprites ---------- */

static void prerender_table_bg(uint16_t *bg)
{
    const float r_play  = POOL_TABLE_R;
    const float pr_hole = POOL_POCKET_DRAW_R;
    const float pr_rim  = POOL_POCKET_DRAW_R + 3.0f;

    for (int y = 0; y < GFX_H; y++) {
        int x0, x1;
        gfx_row_bounds(y, &x0, &x1);
        uint16_t *row = bg + (size_t)y * GFX_W;
        if (x0 > 0) memset(row, 0, (size_t)x0 * sizeof(uint16_t));
        if (x1 + 1 < GFX_W) memset(row + x1 + 1, 0, (size_t)(GFX_W - 1 - x1) * sizeof(uint16_t));

        float dy = (float)y + 0.5f - (float)GFX_CY;
        float dy2 = dy * dy;

        for (int x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - (float)GFX_CX;
            float d2 = dx * dx + dy2;
            float d  = sqrtf(d2);

            /* Pure minimal AMOLED black canvas with subtle crisp monochrome cushion ring */
            int cr = 4, cg = 6, cb = 10;
            if (d <= r_play) {
                /* Faint subtle centre spots (head & foot) */
                float drx = (float)x + 0.5f - POOL_RACK_CX;
                float dry = (float)y + 0.5f - POOL_RACK_CY;
                float dcx = (float)x + 0.5f - POOL_CUE_START_X;
                float dcy = (float)y + 0.5f - POOL_CUE_START_Y;
                if (drx * drx + dry * dry <= 6.25f || dcx * dcx + dcy * dcy <= 6.25f) {
                    cr = 34; cg = 40; cb = 52;
                }
                /* Soft glow on inner edge of the circular arena ring */
                float drim = r_play - d;
                if (drim < 3.5f) {
                    float glow = (1.0f - drim / 3.5f);
                    cr += (int)(glow * 52.0f);
                    cg += (int)(glow * 58.0f);
                    cb += (int)(glow * 68.0f);
                }
            } else if (d <= r_play + 3.0f) {
                /* Crisp bright monochrome arena boundary ring */
                float t = 1.0f - fabsf(d - (r_play + 1.2f)) / 2.2f;
                if (t < 0.0f) t = 0.0f;
                int v = (int)(32.0f + 98.0f * t);
                cr = v; cg = v + 4; cb = v + 10;
            } else {
                /* Dark bezel exterior */
                cr = 2; cg = 3; cb = 5;
            }

            /* Six minimalist black pocket voids framed by crisp subtle glowing arcs */
            for (int p = 0; p < POOL_NUM_POCKETS; p++) {
                float pdx = (float)x + 0.5f - s.pocket_x[p];
                float pdy = (float)y + 0.5f - s.pocket_y[p];
                float pd2 = pdx * pdx + pdy * pdy;
                if (pd2 <= pr_rim * pr_rim) {
                    float pd = sqrtf(pd2);
                    if (pd <= pr_hole - 1.5f) {
                        /* True pure AMOLED black pocket void */
                        cr = 0; cg = 0; cb = 0;
                    } else if (pd <= pr_rim) {
                        /* Clean crisp silver-white pocket rim */
                        float t = 1.0f - fabsf(pd - (pr_hole + 0.4f)) / 2.4f;
                        if (t < 0.0f) t = 0.0f;
                        int v = (int)(12.0f + 135.0f * t);
                        cr = v; cg = v + 4; cb = v + 10;
                    }
                    break;
                }
            }

            row[x] = gfx_rgb(clamp_u8(cr), clamp_u8(cg), clamp_u8(cb));
        }
    }
}

static void prerender_ball_sprites(ball_sprite_t *sprs)
{
    const float r      = POOL_BALL_R;
    const float glow_r = (float)POOL_SPR_HALF - 0.5f;
    const float cx     = (float)POOL_SPR_HALF;
    const float cy     = (float)POOL_SPR_HALF;

    for (int variant = 0; variant < POOL_SPR_COUNT; variant++) {
        for (int y = 0; y < POOL_SPR_SZ; y++) {
            for (int x = 0; x < POOL_SPR_SZ; x++) {
                float dx = ((float)x + 0.5f) - cx;
                float dy = ((float)y + 0.5f) - cy;
                float d  = sqrtf(dx * dx + dy * dy);
                int idx  = y * POOL_SPR_SZ + x;

                if (d >= glow_r) {
                    sprs[variant].rgb[idx]   = 0;
                    sprs[variant].alpha[idx] = 0;
                    continue;
                }

                if (d > r + 0.5f) {
                    /* Soft luminous outer glow halo */
                    float u = 1.0f - (d - r) / (glow_r - r);
                    float g_str = (variant == 0) ? 0.58f : ((variant == 2) ? 0.42f : 0.44f);
                    uint8_t a = (uint8_t)(u * u * g_str * 255.0f);
                    sprs[variant].rgb[idx]   = gfx_rgb(245, 248, 255);
                    sprs[variant].alpha[idx] = a;
                    continue;
                }

                /* Inside ball sphere: crisp anti-aliased edge + glowing monochrome finish */
                float cov = clampf(r + 0.5f - d, 0.0f, 1.0f);
                float nx = dx / r;
                float ny = dy / r;
                float nz2 = 1.0f - nx * nx - ny * ny;
                float nz = (nz2 > 0.0f) ? sqrtf(nz2) : 0.0f;

                float ndotl = clampf(-0.40f * nx - 0.45f * ny + 0.80f * nz, 0.0f, 1.0f);
                float hdx = nx + 0.34f, hdy = ny + 0.36f;
                float spec = expf(-(hdx * hdx + hdy * hdy) * 20.0f);
                float rim  = (nz < 0.38f) ? (1.0f - nz / 0.38f) : 0.0f;

                float v = 0.0f;
                if (variant == 0) {
                    /* Cue ball: pure radiant white */
                    v = 205.0f + 50.0f * ndotl + 40.0f * spec;
                } else if (variant == 1) {
                    /* Rack balls: glowing frosted silver-white with bright luminous edge */
                    v = 115.0f + 100.0f * ndotl + 80.0f * spec + 48.0f * rim;
                } else {
                    /* Centre ball: deep obsidian core with crisp glowing white ring + highlight */
                    float ring = (d >= r - 2.6f) ? 1.0f : 0.0f;
                    v = 16.0f + 22.0f * ndotl + 170.0f * spec + 225.0f * ring;
                }

                uint8_t c = clamp_u8((int)v);
                sprs[variant].rgb[idx] = gfx_rgb(c, c, clamp_u8((int)c + 4));

                /* Smoothly blend outer anti-aliased edge into the halo */
                float halo_a = (variant == 0) ? 0.58f : 0.44f;
                float final_a = cov + (1.0f - cov) * halo_a;
                sprs[variant].alpha[idx] = clamp_u8((int)(final_a * 255.0f + 0.5f));
            }
        }
    }
}

static inline int sprite_variant_for_ball(int bi)
{
    if (bi == 0) return 0; /* Cue ball */
    if (bi == 7) return 2; /* Centre dark-core glowing-ring ball */
    return 1;              /* Glowing silver-white rack balls */
}

/* ---------- Fast Pre-Rendered Sprite Blitting ---------- */

static void blit_ball_1to1(gfx_ctx_t *g, int bi, float fx, float fy)
{
    if (!s_ball_sprites) return;
    const ball_sprite_t *sp = &s_ball_sprites[sprite_variant_for_ball(bi)];
    int ox = (int)roundf(fx) - POOL_SPR_HALF + g->offset_x;
    int oy = (int)roundf(fy) - POOL_SPR_HALF + g->offset_y;

    for (int y = 0; y < POOL_SPR_SZ; y++) {
        int dy = oy + y;
        if ((unsigned)dy >= GFX_H) continue;
        int xmin, xmax;
        gfx_row_bounds(dy, &xmin, &xmax);
        uint16_t *dst = g->fb + (size_t)dy * GFX_W;
        const uint16_t *srgb = sp->rgb   + y * POOL_SPR_SZ;
        const uint8_t  *salp = sp->alpha + y * POOL_SPR_SZ;

        for (int x = 0; x < POOL_SPR_SZ; x++) {
            uint8_t a = salp[x];
            if (a <= 3) continue;
            int dx = ox + x;
            if (dx < xmin || dx > xmax) continue;
            dst[dx] = (a >= 252) ? srgb[x] : gfx_blend(dst[dx], srgb[x], a);
        }
    }
}

static void blit_ball_scaled(gfx_ctx_t *g, int bi, float fx, float fy, float scale, uint8_t alpha_mul)
{
    if (!s_ball_sprites || scale <= 0.08f || alpha_mul <= 3) return;
    const ball_sprite_t *sp = &s_ball_sprites[sprite_variant_for_ball(bi)];
    int dst_sz = (int)roundf((float)POOL_SPR_SZ * scale);
    if (dst_sz < 2) return;
    int ox = (int)roundf(fx) - dst_sz / 2 + g->offset_x;
    int oy = (int)roundf(fy) - dst_sz / 2 + g->offset_y;
    uint32_t step = ((uint32_t)POOL_SPR_SZ << 16) / (uint32_t)dst_sz;

    uint32_t sy_fp = step >> 1;
    for (int y = 0; y < dst_sz; y++) {
        int dy = oy + y;
        int sy = (int)(sy_fp >> 16);
        sy_fp += step;
        if ((unsigned)dy >= GFX_H || sy >= POOL_SPR_SZ) continue;
        int xmin, xmax;
        gfx_row_bounds(dy, &xmin, &xmax);
        uint16_t *dst = g->fb + (size_t)dy * GFX_W;
        const uint16_t *srgb = sp->rgb   + sy * POOL_SPR_SZ;
        const uint8_t  *salp = sp->alpha + sy * POOL_SPR_SZ;

        uint32_t sx_fp = step >> 1;
        for (int x = 0; x < dst_sz; x++) {
            int sx = (int)(sx_fp >> 16);
            sx_fp += step;
            if (sx >= POOL_SPR_SZ) continue;
            uint8_t a = (uint8_t)(((int)salp[sx] * (int)alpha_mul) >> 8);
            if (a <= 3) continue;
            int dx = ox + x;
            if (dx < xmin || dx > xmax) continue;
            dst[dx] = (a >= 252) ? srgb[sx] : gfx_blend(dst[dx], srgb[sx], a);
        }
    }
}

/* ---------- Physics Step (120 Hz fixed timestep) ---------- */

static void trigger_pot(int bi, int pi)
{
    s.b[bi].st     = BSTATE_POTTING;
    s.b[bi].vx     = 0.0f;
    s.b[bi].vy     = 0.0f;
    s.b[bi].pot_t  = 0.0f;
    s.b[bi].pot_x0 = s.b[bi].x;
    s.b[bi].pot_y0 = s.b[bi].y;
    s.b[bi].pot_px = s.pocket_x[pi];
    s.b[bi].pot_py = s.pocket_y[pi];

    if (bi == 0) {
        s.cue_needs_respot = true;
    }

    audio_play_sfx(SFX_DETENT_THUNK, (bi == 0) ? 0.78f : 0.92f, 0.78f);
    if (haptics_available()) {
        haptics_play(HAPTIC_POP);
        s.hap_cd = 0.045f;
    }
}

static bool near_pocket_mouth(float bx, float by)
{
    for (int p = 0; p < POOL_NUM_POCKETS; p++) {
        float dx = bx - s.pocket_x[p];
        float dy = by - s.pocket_y[p];
        if (dx * dx + dy * dy <= (POOL_POCKET_CAP_R + 7.0f) * (POOL_POCKET_CAP_R + 7.0f)) {
            return true;
        }
    }
    return false;
}

static void physics_step(float dt)
{
    const float exp_damp = powf(0.9885f, dt * 60.0f);
    const float lin_drag = 32.0f * dt;

    for (int i = 0; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st == BSTATE_POTTING) {
            s.b[i].pot_t += dt / POOL_POT_ANIM_S;
            if (s.b[i].pot_t >= 1.0f) {
                s.b[i].pot_t = 1.0f;
                s.b[i].st = BSTATE_POTTED;
            }
            continue;
        }
        if (s.b[i].st != BSTATE_ACTIVE) continue;

        s.b[i].x += s.b[i].vx * dt;
        s.b[i].y += s.b[i].vy * dt;

        s.b[i].vx *= exp_damp;
        s.b[i].vy *= exp_damp;
        float spd = hypotf(s.b[i].vx, s.b[i].vy);
        if (spd <= POOL_STOP_SPEED) {
            s.b[i].vx = 0.0f;
            s.b[i].vy = 0.0f;
        } else if (spd > lin_drag) {
            float ns = (spd - lin_drag) / spd;
            s.b[i].vx *= ns;
            s.b[i].vy *= ns;
        }
    }

    /* Ball-ball elastic collisions (equal mass, restitution = 0.95) */
    const float min_dist  = POOL_BALL_R * 2.0f;
    const float min_dist2 = min_dist * min_dist;

    for (int i = 0; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st != BSTATE_ACTIVE) continue;
        for (int j = i + 1; j < POOL_NUM_BALLS; j++) {
            if (s.b[j].st != BSTATE_ACTIVE) continue;

            float dx = s.b[j].x - s.b[i].x;
            float dy = s.b[j].y - s.b[i].y;
            float d2 = dx * dx + dy * dy;
            if (d2 >= min_dist2 || d2 < 1e-6f) continue;

            float d = sqrtf(d2);
            float nx = dx / d;
            float ny = dy / d;

            float overlap = 0.5f * (min_dist - d) + 0.02f;
            s.b[i].x -= nx * overlap;
            s.b[i].y -= ny * overlap;
            s.b[j].x += nx * overlap;
            s.b[j].y += ny * overlap;

            float rvx = s.b[j].vx - s.b[i].vx;
            float rvy = s.b[j].vy - s.b[i].vy;
            float vn  = rvx * nx + rvy * ny;
            if (vn < 0.0f) {
                float imp = -0.5f * (1.0f + POOL_RESTITUTION_BB) * vn;
                s.b[i].vx -= imp * nx;
                s.b[i].vy -= imp * ny;
                s.b[j].vx += imp * nx;
                s.b[j].vy += imp * ny;

                float hit_spd = -vn;
                if (hit_spd > 28.0f) {
                    float norm = clampf(hit_spd / 720.0f, 0.0f, 1.0f);
                    if (s.sfx_cd_bb <= 0.0f) {
                        audio_play_sfx(SFX_CLACK, 0.92f + norm * 0.42f, 0.20f + norm * 0.58f);
                        s.sfx_cd_bb = 0.028f;
                    }
                    if (s.is_first_shot && !s.break_contact_done) {
                        s.break_contact_done = true;
                        if (haptics_available()) {
                            haptics_play(HAPTIC_TICK);
                            s.hap_cd = 0.035f;
                        }
                    } else if (s.hap_cd <= 0.0f && hit_spd > 85.0f && haptics_available()) {
                        haptics_play_scaled(HAPTIC_TICK, 0.25f + norm * 0.70f);
                        s.hap_cd = 0.040f;
                    }
                }
            }
        }
    }

    /* Pocket capture & circular rim cushion bounce (restitution = 0.80) */
    const float max_r  = POOL_TABLE_R - POOL_BALL_R;
    const float cap_r2 = POOL_POCKET_CAP_R * POOL_POCKET_CAP_R;

    for (int i = 0; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st != BSTATE_ACTIVE) continue;

        bool potted = false;
        for (int p = 0; p < POOL_NUM_POCKETS; p++) {
            float pdx = s.b[i].x - s.pocket_x[p];
            float pdy = s.b[i].y - s.pocket_y[p];
            if (pdx * pdx + pdy * pdy <= cap_r2) {
                trigger_pot(i, p);
                potted = true;
                break;
            }
        }
        if (potted) continue;

        float dx = s.b[i].x - (float)GFX_CX;
        float dy = s.b[i].y - (float)GFX_CY;
        float d  = hypotf(dx, dy);
        if (d > max_r && d > 0.01f) {
            if (near_pocket_mouth(s.b[i].x, s.b[i].y)) {
                int best_p = 0;
                float best_d2 = 1e9f;
                for (int p = 0; p < POOL_NUM_POCKETS; p++) {
                    float pdx = s.b[i].x - s.pocket_x[p];
                    float pdy = s.b[i].y - s.pocket_y[p];
                    float pd2 = pdx * pdx + pdy * pdy;
                    if (pd2 < best_d2) { best_d2 = pd2; best_p = p; }
                }
                if (d > POOL_TABLE_R - 4.0f) {
                    trigger_pot(i, best_p);
                }
                continue;
            }

            float nx = dx / d;
            float ny = dy / d;
            s.b[i].x = (float)GFX_CX + nx * max_r;
            s.b[i].y = (float)GFX_CY + ny * max_r;
            float vn = s.b[i].vx * nx + s.b[i].vy * ny;
            if (vn > 0.0f) {
                s.b[i].vx -= (1.0f + POOL_RESTITUTION_RIM) * vn * nx;
                s.b[i].vy -= (1.0f + POOL_RESTITUTION_RIM) * vn * ny;
                if (vn > 36.0f && s.sfx_cd_rim <= 0.0f) {
                    float norm = clampf(vn / 700.0f, 0.0f, 1.0f);
                    audio_play_sfx(SFX_CLICK, 0.72f + norm * 0.28f, 0.14f + norm * 0.32f);
                    s.sfx_cd_rim = 0.035f;
                }
            }
        }
    }
}

/* ---------- Lifecycle & Tick ---------- */

static void pool_create(void)
{
    init_pockets();
    if (!s.initialized) {
        rack_fresh();
    } else {
        s.dragging   = false;
        s.phys_accum = 0.0f;
    }

    if (!s_table_bg) {
        s_table_bg = heap_caps_malloc((size_t)GFX_W * GFX_H * sizeof(uint16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_table_bg) {
        prerender_table_bg(s_table_bg);
    }

    if (!s_ball_sprites) {
        s_ball_sprites = heap_caps_malloc(POOL_SPR_COUNT * sizeof(ball_sprite_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_ball_sprites) {
            s_ball_sprites = malloc(POOL_SPR_COUNT * sizeof(ball_sprite_t));
        }
    }
    if (s_ball_sprites) {
        prerender_ball_sprites(s_ball_sprites);
    }
}

static void pool_destroy(void)
{
    s.dragging = false;
    free(s_table_bg);
    s_table_bg = NULL;
    free(s_ball_sprites);
    s_ball_sprites = NULL;
}

static void pool_tick(float dt, const bog_input_t *in)
{
    if (s.sfx_cd_bb  > 0.0f) s.sfx_cd_bb  -= dt;
    if (s.sfx_cd_rim > 0.0f) s.sfx_cd_rim -= dt;
    if (s.hap_cd     > 0.0f) s.hap_cd     -= dt;

    /* Shake device to re-rack balls immediately */
    if (in->shake_event) {
        rack_fresh();
        audio_play_sfx(SFX_POP, 1.15f, 0.60f);
        if (haptics_available()) {
            haptics_play(HAPTIC_DOUBLE);
        }
        return;
    }

    /* Brief quiet pause before silently re-racking an empty table */
    if (s.reracking) {
        s.rerack_timer -= dt;
        if (s.rerack_timer <= 0.0f) {
            rack_fresh();
            audio_play_sfx(SFX_POP, 1.12f, 0.48f);
            if (haptics_available()) {
                haptics_play(HAPTIC_POP);
            }
        }
        return;
    }

    float clamped_dt = (dt > 0.05f) ? 0.05f : dt;
    s.phys_accum += clamped_dt;
    while (s.phys_accum >= POOL_FIXED_DT) {
        physics_step(POOL_FIXED_DT);
        s.phys_accum -= POOL_FIXED_DT;
    }

    bool resting = all_balls_at_rest();

    /* Quietly re-rack once all 7 rack balls are potted (pure endless fidget, no score/win screen) */
    if (resting && count_remaining_rack_balls() == 0) {
        s.reracking    = true;
        s.rerack_timer = POOL_RERACK_PAUSE_S;
        s.dragging     = false;
        return;
    }

    /* Respot cue ball once everything stops */
    if (resting && (s.cue_needs_respot || s.b[0].st == BSTATE_POTTED)) {
        respot_cue_ball();
    }

    /* Slingshot input: only allowed when all balls are at rest */
    if (!resting || s.b[0].st != BSTATE_ACTIVE) {
        s.dragging = false;
        return;
    }

    if (in->touch_just_pressed) {
        s.dragging = true;
        s.drag_x0  = in->touch_x;
        s.drag_y0  = in->touch_y;
        s.drag_x   = in->touch_x;
        s.drag_y   = in->touch_y;
    } else if (s.dragging && in->touch_down) {
        s.drag_x = in->touch_x;
        s.drag_y = in->touch_y;
    } else if (s.dragging && in->touch_just_released) {
        s.dragging = false;
        float vx = s.drag_x0 - s.drag_x;
        float vy = s.drag_y0 - s.drag_y;
        float dist = hypotf(vx, vy);
        if (dist >= POOL_DRAG_MIN_PX) {
            float power = clampf((dist - POOL_DRAG_MIN_PX) / (POOL_DRAG_MAX_PX - POOL_DRAG_MIN_PX), 0.0f, 1.0f);
            float spd   = POOL_SHOT_MIN_SPD + power * (POOL_SHOT_MAX_SPD - POOL_SHOT_MIN_SPD);
            s.b[0].vx = (vx / dist) * spd;
            s.b[0].vy = (vy / dist) * spd;
            if (!s.is_first_shot) {
                s.break_contact_done = true;
            }
            s.is_first_shot = false;
            audio_play_sfx(SFX_CLICK, 1.05f + power * 0.35f, 0.30f + power * 0.45f);
            if (haptics_available()) {
                haptics_play_scaled(HAPTIC_TICK, 0.35f + power * 0.55f);
            }
        }
    } else if (!in->touch_down) {
        s.dragging = false;
    }
}

/* ---------- Aim Line Raycast & Rendering ---------- */

static float raycast_aim_dist(float ox, float oy, float dx, float dy)
{
    const float R = POOL_TABLE_R - POOL_BALL_R;
    float cx = ox - (float)GFX_CX;
    float cy = oy - (float)GFX_CY;
    float b  = cx * dx + cy * dy;
    float c  = cx * cx + cy * cy - R * R;
    float disc = b * b - c;
    float best_t = 220.0f;
    if (disc > 0.0f) {
        float t_rim = -b + sqrtf(disc);
        if (t_rim > 0.0f && t_rim < best_t) best_t = t_rim;
    }

    const float r2 = (POOL_BALL_R * 2.0f) * (POOL_BALL_R * 2.0f);
    for (int i = 1; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st != BSTATE_ACTIVE) continue;
        float mx = ox - s.b[i].x;
        float my = oy - s.b[i].y;
        float bb = mx * dx + my * dy;
        float cc = mx * mx + my * my - r2;
        if (cc > 0.0f && bb > 0.0f) continue;
        float dd = bb * bb - cc;
        if (dd >= 0.0f) {
            float t_hit = -bb - sqrtf(dd);
            if (t_hit > 0.0f && t_hit < best_t) best_t = t_hit;
        }
    }
    return best_t;
}

static void pool_render(gfx_ctx_t *g)
{
    /* 1. Fast pre-rendered monochrome dark table blit */
    if (s_table_bg && g->offset_x == 0 && g->offset_y == 0) {
        memcpy(g->fb, s_table_bg, (size_t)GFX_W * GFX_H * sizeof(uint16_t));
    } else {
        gfx_clear(g, gfx_hex(0x04060A));
        gfx_ring(g, GFX_CX, GFX_CY, POOL_TABLE_R + 1.5f, 3.0f, gfx_hex(0x64748B), 220);
        for (int p = 0; p < POOL_NUM_POCKETS; p++) {
            gfx_fill_circle(g, s.pocket_x[p], s.pocket_y[p], POOL_POCKET_DRAW_R, gfx_hex(0x000000));
            gfx_ring(g, s.pocket_x[p], s.pocket_y[p], POOL_POCKET_DRAW_R + 0.5f, 2.2f, gfx_hex(0x94A3B8), 180);
        }
    }

    /* 2. Crisp monochrome glowing aim line + power arc around cue ball */
    if (s.dragging && s.b[0].st == BSTATE_ACTIVE) {
        float vx = s.drag_x0 - s.drag_x;
        float vy = s.drag_y0 - s.drag_y;
        float dist = hypotf(vx, vy);
        if (dist >= POOL_DRAG_MIN_PX) {
            float dir_x = vx / dist;
            float dir_y = vy / dist;
            float power = clampf((dist - POOL_DRAG_MIN_PX) / (POOL_DRAG_MAX_PX - POOL_DRAG_MIN_PX), 0.0f, 1.0f);

            float aim_ang = atan2f(dir_y, dir_x);
            float half_span = 0.25f + power * (M_PI - 0.25f);
            gfx_arc(g, s.b[0].x, s.b[0].y, POOL_BALL_R + 8.5f,
                    aim_ang - half_span, aim_ang + half_span, 3.8f, gfx_hex(0xFFFFFF),
                    (uint8_t)(135.0f + power * 115.0f));

            float aim_len = raycast_aim_dist(s.b[0].x, s.b[0].y, dir_x, dir_y);
            float draw_len = aim_len;
            float max_preview = 90.0f + power * 230.0f;
            if (draw_len > max_preview) draw_len = max_preview;

            for (float d = POOL_BALL_R + 14.0f; d < draw_len - 4.0f; d += 14.0f) {
                float frac = d / draw_len;
                uint8_t a = (uint8_t)(215.0f * (1.0f - 0.60f * frac));
                gfx_fill_circle_a(g, s.b[0].x + dir_x * d, s.b[0].y + dir_y * d, 2.4f, gfx_hex(0xFFFFFF), a);
            }
            if (aim_len <= max_preview + 2.0f) {
                gfx_ring(g, s.b[0].x + dir_x * aim_len, s.b[0].y + dir_y * aim_len,
                         POOL_BALL_R * 0.72f, 2.0f, gfx_hex(0xFFFFFF), 130);
            }
        }
    }

    /* 3. Potting shrink-and-drop animations */
    for (int i = 0; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st != BSTATE_POTTING) continue;
        float t = clampf(s.b[i].pot_t, 0.0f, 1.0f);
        float ease = t * t;
        float bx = s.b[i].pot_x0 + (s.b[i].pot_px - s.b[i].pot_x0) * ease;
        float by = s.b[i].pot_y0 + (s.b[i].pot_py - s.b[i].pot_y0) * ease;
        float sc = 1.0f - 0.82f * ease;
        uint8_t al = (uint8_t)((1.0f - 0.80f * ease) * 255.0f);
        blit_ball_scaled(g, i, bx, by, sc, al);
    }

    /* 4. Active glowing monochrome balls */
    for (int i = 1; i < POOL_NUM_BALLS; i++) {
        if (s.b[i].st == BSTATE_ACTIVE) {
            blit_ball_1to1(g, i, s.b[i].x, s.b[i].y);
        }
    }
    if (s.b[0].st == BSTATE_ACTIVE) {
        blit_ball_1to1(g, 0, s.b[0].x, s.b[0].y);
    }
}

const fidget_desc_t g_fidget_pool = {
    .name       = "Pool",
    .icon_glyph = "8",
    .accent_hex = 0xE2E8F0,
    .create     = pool_create,
    .tick       = pool_tick,
    .render     = pool_render,
    .destroy    = pool_destroy,
};
