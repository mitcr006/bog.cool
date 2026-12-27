#include "face/face_engine.h"
#include "audio/audio_engine.h"
#include "core/haptics.h"
#include "core/storage.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

typedef struct {
    float val;
    float vel;
    float target;
} spring_t;

static inline void spring_init(spring_t *s, float v)
{
    s->val = v;
    s->vel = 0.0f;
    s->target = v;
}

static inline void spring_step(spring_t *s, float dt, float omega, float zeta)
{
    if (dt > 0.05f) dt = 0.05f;
    while (dt > 0.0f) {
        float h = (dt > 0.008f) ? 0.008f : dt;
        float f = omega * omega * (s->target - s->val) - 2.0f * zeta * omega * s->vel;
        s->vel += f * h;
        s->val += s->vel * h;
        dt -= h;
    }
}

typedef enum {
    MOUTH_SMILE = 0,
    MOUTH_GRIN,
    MOUTH_FLAT,
    MOUTH_SMALL_O,
    MOUTH_FROWN,
    MOUTH_SMIRK
} mouth_style_t;

typedef struct {
    float eye_open_l;
    float eye_open_r;
    float eye_scale;
    float pupil_scale;
    float brow_y_l;
    float brow_y_r;
    float brow_ang_l; /* radians: positive tilts inner down (angry) */
    float brow_ang_r;
    float mouth_curve; /* +1 smile, -1 frown */
    float mouth_open;  /* 0..1 */
    float mouth_width; /* 0.3..1.3 */
    float mouth_skew;  /* asymmetric smirk */
    mouth_style_t mouth_style;
    uint32_t accent_hex;
} expr_preset_t;

static const expr_preset_t s_presets[FACE_EXPR_COUNT] = {
    [FACE_NEUTRAL]     = { 1.00f, 1.00f, 1.00f, 1.00f, -68, -68,  0.00f,  0.00f,  0.45f, 0.00f, 0.85f,  0.00f, MOUTH_SMILE,     0x00F5D4 },
    [FACE_HAPPY]       = { 0.82f, 0.82f, 1.04f, 1.08f, -74, -74, -0.10f, -0.10f,  0.95f, 0.25f, 1.05f,  0.00f, MOUTH_SMILE,     0x00F5D4 },
    [FACE_VERY_HAPPY]  = { 0.72f, 0.72f, 1.08f, 1.15f, -78, -78, -0.15f, -0.15f,  1.00f, 0.78f, 1.18f,  0.00f, MOUTH_GRIN,      0x34F5C5 },
    [FACE_SURPRISED]   = { 1.18f, 1.18f, 1.14f, 0.80f, -86, -86, -0.22f, -0.22f,  0.00f, 0.70f, 0.42f,  0.00f, MOUTH_SMALL_O,   0x38BDF8 },
    [FACE_ANGRY]       = { 0.75f, 0.75f, 0.96f, 0.86f, -56, -56,  0.42f,  0.42f, -0.85f, 0.25f, 0.88f,  0.00f, MOUTH_FROWN,     0xFF4D6D },
    [FACE_ANNOYED]     = { 0.78f, 0.78f, 0.98f, 0.92f, -60, -64,  0.22f,  0.14f, -0.25f, 0.00f, 0.75f,  0.30f, MOUTH_FLAT,      0xFF8C42 },
    [FACE_SLEEPY]      = { 0.34f, 0.34f, 0.95f, 0.92f, -62, -62, -0.12f, -0.12f, -0.05f, 0.12f, 0.55f,  0.00f, MOUTH_FLAT,      0x818CF8 },
    [FACE_DIZZY]       = { 1.06f, 1.06f, 1.06f, 1.00f, -74, -70, -0.15f,  0.20f, -0.20f, 0.45f, 0.52f,  0.15f, MOUTH_SMALL_O,   0xC084FC },
    [FACE_STAR_EYES]   = { 1.10f, 1.10f, 1.10f, 1.15f, -80, -80, -0.18f, -0.18f,  1.00f, 0.65f, 1.12f,  0.00f, MOUTH_GRIN,      0xFFD166 },
    [FACE_LOVE_HEARTS] = { 1.04f, 1.04f, 1.08f, 1.15f, -76, -76, -0.14f, -0.14f,  0.90f, 0.35f, 1.00f,  0.00f, MOUTH_SMILE,     0xFF5C8A },
    [FACE_THINKING]    = { 0.92f, 0.78f, 1.00f, 0.95f, -76, -60, -0.18f,  0.18f,  0.05f, 0.00f, 0.62f,  0.50f, MOUTH_SMIRK,     0xA78BFA },
    [FACE_CONFUSED]    = { 1.05f, 0.76f, 1.00f, 0.92f, -80, -58, -0.22f,  0.28f, -0.35f, 0.10f, 0.70f, -0.45f, MOUTH_SMIRK,     0xFBBF24 },
    [FACE_PROUD]       = { 0.72f, 0.72f, 1.04f, 1.05f, -76, -76,  0.08f,  0.08f,  0.85f, 0.15f, 0.98f,  0.35f, MOUTH_SMIRK,     0xFFD166 },
    [FACE_CONTENT]     = { 0.12f, 0.12f, 1.00f, 0.95f, -66, -66, -0.08f, -0.08f,  0.72f, 0.00f, 0.86f,  0.00f, MOUTH_SMILE,     0x00F5D4 },
};

typedef struct {
    float x, y, vx, vy, life, max_life, r;
    gfx_color_t color;
} sparkle_t;

#define MAX_SPARKLES 16

static struct {
    face_expr_t expr;
    face_expr_t base_expr;
    float expr_timer;
    bool sleepy_mode;

    /* Springs */
    spring_t eye_open_l, eye_open_r;
    spring_t eye_scale;
    spring_t pupil_x, pupil_y, pupil_scale;
    spring_t brow_y_l, brow_y_r, brow_ang_l, brow_ang_r;
    spring_t mouth_curve, mouth_open, mouth_width, mouth_skew;
    spring_t squash_x, squash_y;
    spring_t head_x, head_y;

    /* Blink state */
    float blink_countdown;
    float blink_phase;   /* > 0 while blinking */
    bool blink_active;
    bool blink_double_pending;

    /* Saccade & micro-behaviour */
    float saccade_timer;
    float look_tx, look_ty;
    float micro_timer;
    float time_s;

    /* Poke / wake sequence */
    int eye_poke_count;
    float eye_poke_window;
    int wake_stage;
    float wake_timer;

    /* Overlay glyph */
    face_glyph_t glyph;
    float glyph_timer;
    int glyph_param;

    /* Sparkle particles (haptic substitute) */
    sparkle_t sparkles[MAX_SPARKLES];
} s_face;

static float frand01(void)
{
    return (float)(rand() & 0x7FFF) / 32767.0f;
}

static void apply_preset_targets(face_expr_t e)
{
    if (e < 0 || e >= FACE_EXPR_COUNT) e = FACE_NEUTRAL;
    const expr_preset_t *p = &s_presets[e];
    s_face.eye_open_l.target  = p->eye_open_l;
    s_face.eye_open_r.target  = p->eye_open_r;
    s_face.eye_scale.target   = p->eye_scale;
    s_face.pupil_scale.target = p->pupil_scale;
    s_face.brow_y_l.target    = p->brow_y_l;
    s_face.brow_y_r.target    = p->brow_y_r;
    s_face.brow_ang_l.target  = p->brow_ang_l;
    s_face.brow_ang_r.target  = p->brow_ang_r;
    s_face.mouth_curve.target = p->mouth_curve;
    s_face.mouth_open.target  = p->mouth_open;
    s_face.mouth_width.target = p->mouth_width;
    s_face.mouth_skew.target  = p->mouth_skew;
}

void face_init(void)
{
    memset(&s_face, 0, sizeof(s_face));
    s_face.expr = FACE_NEUTRAL;
    s_face.base_expr = FACE_NEUTRAL;
    const expr_preset_t *p = &s_presets[FACE_NEUTRAL];
    spring_init(&s_face.eye_open_l, p->eye_open_l);
    spring_init(&s_face.eye_open_r, p->eye_open_r);
    spring_init(&s_face.eye_scale, p->eye_scale);
    spring_init(&s_face.pupil_x, 0.0f);
    spring_init(&s_face.pupil_y, 0.0f);
    spring_init(&s_face.pupil_scale, p->pupil_scale);
    spring_init(&s_face.brow_y_l, p->brow_y_l);
    spring_init(&s_face.brow_y_r, p->brow_y_r);
    spring_init(&s_face.brow_ang_l, p->brow_ang_l);
    spring_init(&s_face.brow_ang_r, p->brow_ang_r);
    spring_init(&s_face.mouth_curve, p->mouth_curve);
    spring_init(&s_face.mouth_open, p->mouth_open);
    spring_init(&s_face.mouth_width, p->mouth_width);
    spring_init(&s_face.mouth_skew, p->mouth_skew);
    spring_init(&s_face.squash_x, 1.0f);
    spring_init(&s_face.squash_y, 1.0f);
    spring_init(&s_face.head_x, 0.0f);
    spring_init(&s_face.head_y, 0.0f);

    s_face.blink_countdown = 2.8f;
    s_face.saccade_timer = 1.6f;
    s_face.micro_timer = 7.5f;
}

static uint32_t expr_accent_hex(face_expr_t e)
{
    switch (e) {
        case FACE_NEUTRAL:
        case FACE_HAPPY:
        case FACE_VERY_HAPPY:
        case FACE_CONTENT:
            return storage_get_accent_hex();
        default:
            return s_presets[e].accent_hex;
    }
}

void face_impulse(float sx, float sy, bool spawn_sparkles)
{
    s_face.squash_x.val = sx;
    s_face.squash_y.val = sy;
    s_face.squash_x.vel = 0.0f;
    s_face.squash_y.vel = 0.0f;

    if (spawn_sparkles) {
        gfx_color_t c = gfx_hex(expr_accent_hex(s_face.expr));
        for (int i = 0; i < MAX_SPARKLES; i++) {
            float a = frand01() * 2.0f * M_PI;
            float spd = 85.0f + frand01() * 140.0f;
            s_face.sparkles[i].x = GFX_CX + cosf(a) * 75.0f;
            s_face.sparkles[i].y = GFX_CY + sinf(a) * 65.0f;
            s_face.sparkles[i].vx = cosf(a) * spd;
            s_face.sparkles[i].vy = sinf(a) * spd;
            s_face.sparkles[i].max_life = 0.25f + frand01() * 0.30f;
            s_face.sparkles[i].life = s_face.sparkles[i].max_life;
            s_face.sparkles[i].r = 3.0f + frand01() * 4.5f;
            s_face.sparkles[i].color = (i & 1) ? gfx_hex(0xFFFFFF) : c;
        }
    }
}

void face_poke(void)
{
    bool star_unlocked = storage_has_unlock(BOG_UNLOCK_STAR_FACE);
    face_expr_t joy = (star_unlocked && (rand() % 4 == 0)) ? FACE_STAR_EYES : FACE_VERY_HAPPY;
    face_set_expr(joy, 1.6f);
    face_impulse(1.12f, 0.88f, true);
    audio_play_sfx(SFX_GIGGLE, 1.0f, 0.85f);
    haptics_play(HAPTIC_POP);
}

void face_set_expr(face_expr_t expr, float hold_seconds)
{
    if (expr < 0 || expr >= FACE_EXPR_COUNT) expr = FACE_NEUTRAL;
    s_face.expr = expr;
    s_face.expr_timer = hold_seconds;
    apply_preset_targets(expr);
}

face_expr_t face_get_expr(void)
{
    return s_face.expr;
}

face_expr_t face_get_resting_expr(void)
{
    return s_face.base_expr;
}

void face_set_resting_expr(face_expr_t expr)
{
    if (expr < 0 || expr >= FACE_EXPR_COUNT) expr = FACE_NEUTRAL;
    if (s_face.base_expr == expr) return;
    face_expr_t prev = s_face.base_expr;
    s_face.base_expr = expr;
    if (s_face.expr_timer <= 0.0f || s_face.expr == prev) {
        s_face.expr = expr;
        s_face.expr_timer = 0.0f;
        apply_preset_targets(expr);
    }
}

void face_set_sleepy_mode(bool sleepy)
{
    if (s_face.sleepy_mode == sleepy) return;
    s_face.sleepy_mode = sleepy;
    if (sleepy) {
        face_set_resting_expr(FACE_SLEEPY);
        audio_play_sfx(SFX_YAWN, 1.0f, 0.8f);
        haptics_play(HAPTIC_HEARTBEAT);
    }
}

void face_trigger_wake_sequence(void)
{
    s_face.sleepy_mode = false;
    s_face.base_expr = FACE_NEUTRAL;
    s_face.wake_stage = 1;
    s_face.wake_timer = 0.45f;
    face_set_expr(FACE_SURPRISED, 0.5f);
    face_impulse(0.90f, 1.12f, false);
    audio_play_sfx(SFX_SURPRISED, 1.05f, 0.8f);
}

void face_trigger_bogpass_awake(void)
{
    /* Surprised -> delighted 2-stage BogPass meeting moment */
    s_face.sleepy_mode = false;
    s_face.wake_stage = 2;
    s_face.wake_timer = 0.55f;
    face_set_expr(FACE_SURPRISED, 0.65f);
    face_impulse(0.88f, 1.15f, true);
    face_show_glyph(FACE_GLYPH_MET_BOG, 3.4f, 0);
}

void face_trigger_bogpass_wake(void)
{
    /* Wake-from-sleep reveal: delighted expression + "met a Bog!" glyph banner */
    s_face.sleepy_mode = false;
    s_face.wake_stage = 0;
    s_face.wake_timer = 0.0f;
    face_set_expr(FACE_VERY_HAPPY, 3.0f);
    face_impulse(1.12f, 0.89f, true);
    face_show_glyph(FACE_GLYPH_MET_BOG, 3.8f, 0);
}

void face_show_glyph(face_glyph_t glyph, float duration_s, int param)
{
    s_face.glyph = glyph;
    s_face.glyph_timer = duration_s;
    s_face.glyph_param = param;
}

void face_tick(float dt, const bog_input_t *in, bool allow_touch_reactions)
{
    s_face.time_s += dt;

    /* Wake / BogPass 2-stage sequences */
    if (s_face.wake_stage == 1) {
        s_face.wake_timer -= dt;
        if (s_face.wake_timer <= 0.0f) {
            s_face.wake_stage = 0;
            face_set_expr(FACE_HAPPY, 1.4f);
            face_impulse(1.08f, 0.94f, true);
        }
    } else if (s_face.wake_stage == 2) {
        s_face.wake_timer -= dt;
        if (s_face.wake_timer <= 0.0f) {
            s_face.wake_stage = 0;
            face_set_expr(FACE_VERY_HAPPY, 2.6f);
            face_impulse(1.14f, 0.88f, true);
        }
    }

    /* Timed expression return */
    if (s_face.expr_timer > 0.0f) {
        s_face.expr_timer -= dt;
        if (s_face.expr_timer <= 0.0f) {
            s_face.expr_timer = 0.0f;
            s_face.expr = s_face.base_expr;
            apply_preset_targets(s_face.expr);
        }
    }

    if (s_face.glyph_timer > 0.0f) {
        s_face.glyph_timer -= dt;
        if (s_face.glyph_timer <= 0.0f) s_face.glyph = FACE_GLYPH_NONE;
    }

    if (s_face.eye_poke_window > 0.0f) {
        s_face.eye_poke_window -= dt;
        if (s_face.eye_poke_window <= 0.0f) s_face.eye_poke_count = 0;
    }

    /* Shake reaction */
    if (allow_touch_reactions && in && in->shake_event) {
        face_set_expr(FACE_DIZZY, 1.6f);
        face_impulse(1.14f, 0.88f, true);
        audio_play_sfx(SFX_DIZZY, 1.0f, 0.9f);
        haptics_play_scaled(HAPTIC_ERROR, 0.55f);
    }

    /* Tap reactions on eyes, mouth, or elsewhere */
    if (allow_touch_reactions && in && in->tap) {
        float lx = 154.0f + s_face.head_x.val, ly = 198.0f + s_face.head_y.val;
        float rx = 312.0f + s_face.head_x.val, ry = 198.0f + s_face.head_y.val;
        float mx = 233.0f + s_face.head_x.val, my = 318.0f + s_face.head_y.val;

        float dl = hypotf(in->touch_x - lx, in->touch_y - ly);
        float dr = hypotf(in->touch_x - rx, in->touch_y - ry);
        float dm = hypotf(in->touch_x - mx, in->touch_y - my);

        if (dl < 66.0f || dr < 66.0f) {
            s_face.eye_poke_count++;
            s_face.eye_poke_window = 4.0f;
            if (s_face.eye_poke_count >= 3) {
                face_set_expr(FACE_ANGRY, 2.2f);
                face_impulse(1.12f, 0.90f, false);
                audio_play_sfx(SFX_ERROR, 1.15f, 0.95f);
                haptics_play(HAPTIC_ERROR);
                s_face.eye_poke_count = 0;
            } else {
                face_set_expr(FACE_ANNOYED, 1.1f);
                if (dl < dr) s_face.eye_open_l.target = 0.08f;
                else         s_face.eye_open_r.target = 0.08f;
                face_impulse(1.06f, 0.95f, false);
                audio_play_sfx(SFX_CLICK, 0.75f, 0.9f);
                haptics_play(HAPTIC_POP);
            }
        } else if (dm < 76.0f) {
            bool star_unlocked = storage_has_unlock(BOG_UNLOCK_STAR_FACE);
            face_expr_t joy = (star_unlocked && (rand() % 4 == 0)) ? FACE_STAR_EYES : FACE_VERY_HAPPY;
            face_set_expr(joy, 1.6f);
            face_impulse(1.12f, 0.88f, true);
            audio_play_sfx(SFX_GIGGLE, 1.0f, 0.95f);
            haptics_play(HAPTIC_POP);
        } else {
            face_set_expr(FACE_SURPRISED, 0.95f);
            face_impulse(0.91f, 1.11f, true);
            audio_play_sfx(SFX_SURPRISED, 1.0f, 0.85f);
            haptics_play(HAPTIC_POP);
        }
    }

    /* Blink scheduler (slower and gentler when sleepy; skipped for dizzy/content) */
    if (!s_face.blink_active) {
        s_face.blink_countdown -= dt;
        if (s_face.blink_countdown <= 0.0f &&
            s_face.expr != FACE_DIZZY &&
            s_face.expr != FACE_CONTENT) {
            s_face.blink_active = true;
            s_face.blink_phase = 0.0f;
            bool is_sleepy = (s_face.expr == FACE_SLEEPY);
            s_face.blink_double_pending = (!is_sleepy && frand01() < 0.18f);
            s_face.blink_countdown = is_sleepy
                ? (4.0f + frand01() * 3.5f)
                : (2.4f + frand01() * 2.8f);
        }
    } else {
        float blink_dur = (s_face.expr == FACE_SLEEPY) ? 0.26f : 0.12f;
        s_face.blink_phase += dt / blink_dur;
        if (s_face.blink_phase >= 1.0f) {
            if (s_face.blink_double_pending) {
                s_face.blink_double_pending = false;
                s_face.blink_phase = -0.35f; /* tiny 42 ms open gap before 2nd blink */
            } else {
                s_face.blink_active = false;
                s_face.blink_phase = 0.0f;
            }
        }
    }

    /* Pupil saccades */
    if (in && in->touch_down && allow_touch_reactions) {
        /* Track finger playfully */
        float nx = (in->touch_x - GFX_CX) / 170.0f;
        float ny = (in->touch_y - GFX_CY) / 170.0f;
        if (nx < -1.0f) nx = -1.0f;
        if (nx > 1.0f)  nx = 1.0f;
        if (ny < -1.0f) ny = -1.0f;
        if (ny > 1.0f)  ny = 1.0f;
        s_face.look_tx = nx * 16.0f;
        s_face.look_ty = ny * 14.0f;
    } else {
        s_face.saccade_timer -= dt;
        if (s_face.saccade_timer <= 0.0f) {
            s_face.saccade_timer = 1.1f + frand01() * 2.4f;
            if (frand01() < 0.35f) {
                s_face.look_tx = 0.0f;
                s_face.look_ty = 0.0f;
            } else {
                s_face.look_tx = (frand01() * 2.0f - 1.0f) * 14.0f;
                s_face.look_ty = (frand01() * 2.0f - 1.0f) * 10.0f;
            }
        }
    }

    /* Micro-behaviours every 6 - 15 s when idle neutral */
    if (s_face.expr == FACE_NEUTRAL && s_face.base_expr == FACE_NEUTRAL && !s_face.sleepy_mode) {
        s_face.micro_timer -= dt;
        if (s_face.micro_timer <= 0.0f) {
            s_face.micro_timer = 6.0f + frand01() * 9.0f;
            bool star_unlocked = storage_has_unlock(BOG_UNLOCK_STAR_FACE);
            int pick = rand() % (star_unlocked ? 5 : 4);
            if (pick == 0) {
                /* Curious eyebrow raise */
                s_face.brow_y_l.target = -82.0f;
                s_face.look_tx = (frand01() < 0.5f) ? -14.0f : 14.0f;
            } else if (pick == 1) {
                /* Small sigh */
                face_set_expr(FACE_SLEEPY, 0.7f);
            } else if (pick == 2) {
                /* Cheeky grin */
                face_set_expr(FACE_HAPPY, 1.3f);
            } else if (pick == 3) {
                /* Quick curious glance */
                face_set_expr(FACE_THINKING, 1.1f);
            } else {
                /* Unlocked Star-Eyes party expression! */
                face_set_expr(FACE_STAR_EYES, 1.9f);
                face_impulse(1.06f, 0.95f, true);
            }
        }
    }

    /* IMU head-tilt shift */
    float htx = in ? (in->tilt_x * 22.0f) : 0.0f;
    float hty = in ? (in->tilt_y * 18.0f) : 0.0f;
    if (s_face.expr == FACE_DIZZY) {
        htx += cosf(s_face.time_s * 11.0f) * 14.0f;
        hty += sinf(s_face.time_s * 9.5f) * 10.0f;
    }
    s_face.head_x.target = htx;
    s_face.head_y.target = hty;

    s_face.pupil_x.target = s_face.look_tx;
    s_face.pupil_y.target = s_face.look_ty;
    s_face.squash_x.target = 1.0f;
    s_face.squash_y.target = 1.0f;

    /* Step all springs (bouncy yet clean!) */
    const float w_fast = 24.0f, z_fast = 0.62f;
    const float w_med  = 16.0f, z_med  = 0.72f;
    const float w_head = 10.0f, z_head = 0.80f;

    spring_step(&s_face.eye_open_l,  dt, w_fast, z_fast);
    spring_step(&s_face.eye_open_r,  dt, w_fast, z_fast);
    spring_step(&s_face.eye_scale,   dt, w_med,  z_med);
    spring_step(&s_face.pupil_x,     dt, w_fast, 0.78f);
    spring_step(&s_face.pupil_y,     dt, w_fast, 0.78f);
    spring_step(&s_face.pupil_scale, dt, w_med,  z_med);
    spring_step(&s_face.brow_y_l,    dt, w_med,  z_med);
    spring_step(&s_face.brow_y_r,    dt, w_med,  z_med);
    spring_step(&s_face.brow_ang_l,  dt, w_med,  z_med);
    spring_step(&s_face.brow_ang_r,  dt, w_med,  z_med);
    spring_step(&s_face.mouth_curve, dt, w_med,  z_med);
    spring_step(&s_face.mouth_open,  dt, w_fast, 0.75f);
    spring_step(&s_face.mouth_width, dt, w_med,  z_med);
    spring_step(&s_face.mouth_skew,  dt, w_med,  z_med);
    spring_step(&s_face.squash_x,    dt, 22.0f,  0.48f);
    spring_step(&s_face.squash_y,    dt, 22.0f,  0.48f);
    spring_step(&s_face.head_x,      dt, w_head, z_head);
    spring_step(&s_face.head_y,      dt, w_head, z_head);

    /* Update sparkles */
    for (int i = 0; i < MAX_SPARKLES; i++) {
        if (s_face.sparkles[i].life > 0.0f) {
            s_face.sparkles[i].life -= dt;
            s_face.sparkles[i].x += s_face.sparkles[i].vx * dt;
            s_face.sparkles[i].y += s_face.sparkles[i].vy * dt;
            s_face.sparkles[i].vx *= 0.94f;
            s_face.sparkles[i].vy *= 0.94f;
        }
    }
}

static void draw_eye(gfx_ctx_t *g, float cx, float cy, float open, float scale,
                     float px_off, float py_off, float pscale,
                     float brow_y, float brow_ang, bool is_right, gfx_color_t accent)
{
    /* Peaceful closed-eye happy arc for FACE_CONTENT (charging / cozy rest) */
    if (s_face.expr == FACE_CONTENT && open < 0.28f) {
        float hw = 42.0f * scale * s_face.squash_x.val;
        float arch = 22.0f * scale * s_face.squash_y.val;
        float x0 = cx - hw, y0 = cy + 6.0f;
        float x1 = cx,      y1 = cy - arch;
        float x2 = cx + hw, y2 = cy + 6.0f;
        /* Pass 1: Soft accent halo behind closed arc */
        float px = x0, py = y0;
        for (int i = 1; i <= 12; i++) {
            float t = (float)i / 12.0f, u = 1.0f - t;
            float nx = u * u * x0 + 2.0f * u * t * x1 + t * t * x2;
            float ny = u * u * y0 + 2.0f * u * t * y1 + t * t * y2;
            gfx_capsule(g, px, py, nx, ny, 10.5f, accent, 55);
            px = nx; py = ny;
        }
        /* Pass 2: Smooth solid crisp white closed eye arc */
        px = x0; py = y0;
        for (int i = 1; i <= 12; i++) {
            float t = (float)i / 12.0f, u = 1.0f - t;
            float nx = u * u * x0 + 2.0f * u * t * x1 + t * t * x2;
            float ny = u * u * y0 + 2.0f * u * t * y1 + t * t * y2;
            gfx_capsule(g, px, py, nx, ny, 6.5f, gfx_hex(0xF6FAFF), 255);
            px = nx; py = ny;
        }
        /* Relaxed eyebrow capsule */
        float by = cy + brow_y * scale;
        float ang = is_right ? -brow_ang : brow_ang;
        float half_w = 32.0f * scale;
        float dx = cosf(ang) * half_w, dy = sinf(ang) * half_w;
        gfx_capsule(g, cx - dx, by - dy, cx + dx, by + dy, 5.0f, accent, 210);
        return;
    }

    /* Apply blink multiplier */
    float blink_mul = 1.0f;
    if (s_face.blink_active && s_face.blink_phase >= 0.0f) {
        /* 0->0.5 closes sharply, 0.5->1.0 opens */
        float b = (s_face.blink_phase < 0.5f)
                  ? (1.0f - s_face.blink_phase * 2.0f)
                  : ((s_face.blink_phase - 0.5f) * 2.0f);
        blink_mul = b * b;
    }
    float eff_open = open * blink_mul;
    if (eff_open < 0.04f) eff_open = 0.04f;

    float ew = 96.0f * scale * s_face.squash_x.val;
    float eh = 114.0f * scale * s_face.squash_y.val * eff_open;
    if (eh < 8.0f) eh = 8.0f;

    /* Subtle accent rim glow behind eye */
    gfx_fill_rrect_a(g, cx - ew * 0.5f - 4, cy - eh * 0.5f - 4, ew + 8, eh + 8,
                     (ew < eh ? ew : eh) * 0.48f, accent, 38);

    /* Main crisp white sclera */
    float rad = (ew < eh ? ew : eh) * 0.46f;
    gfx_fill_rrect(g, cx - ew * 0.5f, cy - eh * 0.5f, ew, eh, rad, gfx_hex(0xF6FAFF));

    /* Pupil / special glyph when eye is open enough */
    if (eff_open > 0.22f) {
        float pcx = cx + px_off;
        float pcy = cy + py_off * eff_open;
        if (s_face.expr == FACE_STAR_EYES) {
            float sr = 30.0f * pscale * (eff_open < 1.0f ? eff_open : 1.0f);
            gfx_draw_star(g, pcx, pcy, sr, sr * 0.45f, s_face.time_s * 1.8f, gfx_hex(0xFFB703));
            gfx_draw_star(g, pcx, pcy, sr * 0.55f, sr * 0.25f, s_face.time_s * 1.8f, gfx_hex(0xFFF3B0));
        } else if (s_face.expr == FACE_LOVE_HEARTS) {
            float pulse = 1.0f + 0.08f * sinf(s_face.time_s * 7.0f);
            gfx_draw_heart(g, pcx, pcy + 2.0f, 52.0f * pscale * pulse * (eff_open < 1.0f ? eff_open : 1.0f), gfx_hex(0xFF477E));
        } else if (s_face.expr == FACE_DIZZY) {
            float dir = is_right ? -1.0f : 1.0f;
            gfx_draw_spiral(g, pcx, pcy, 29.0f * pscale, 2.3f, dir * s_face.time_s * 7.5f, 5.5f, gfx_hex(0x161B2E));
        } else {
            float pr = 25.0f * pscale * scale;
            if (pr > eh * 0.42f) pr = eh * 0.42f;
            gfx_fill_circle(g, pcx, pcy, pr, gfx_hex(0x0B0F1A));
            /* Accent iris rim tint */
            gfx_ring(g, pcx, pcy, pr - 1.5f, 2.5f, accent, 95);
            /* Dual lively catchlights */
            if (pr > 9.0f) {
                gfx_fill_circle(g, pcx - pr * 0.34f, pcy - pr * 0.34f, pr * 0.28f, gfx_hex(0xFFFFFF));
                gfx_fill_circle(g, pcx + pr * 0.26f, pcy + pr * 0.28f, pr * 0.13f, gfx_hex(0xE0FBFC));
            }
        }
    }

    /* Happy cheek curve masking bottom of eye for smiling eyes */
    if ((s_face.expr == FACE_HAPPY || s_face.expr == FACE_VERY_HAPPY || s_face.expr == FACE_PROUD) && eff_open > 0.3f) {
        gfx_fill_ellipse(g, cx, cy + eh * 0.56f + 16.0f, ew * 0.62f, 28.0f, gfx_hex(0x060911));
    }

    /* Eyebrow capsule */
    float bx = cx;
    float by = cy + brow_y * scale;
    float ang = is_right ? -brow_ang : brow_ang;
    float half_w = 34.0f * scale;
    float dx = cosf(ang) * half_w;
    float dy = sinf(ang) * half_w;
    gfx_capsule(g, bx - dx, by - dy, bx + dx, by + dy, 5.5f, accent, 235);
}

static void draw_mouth(gfx_ctx_t *g, float cx, float cy, gfx_color_t accent)
{
    float w = 52.0f * s_face.mouth_width.val * s_face.squash_x.val;
    float open = s_face.mouth_open.val;
    float curve = s_face.mouth_curve.val;
    float skew = s_face.mouth_skew.val;

    if (open > 0.14f) {
        /* Open mouth: either small "o" or happy filled grin */
        bool is_o = (s_presets[s_face.expr].mouth_style == MOUTH_SMALL_O);
        if (is_o || curve < 0.2f) {
            float rx = w * (0.45f + open * 0.35f);
            float ry = 10.0f + open * 36.0f * s_face.squash_y.val;
            if (rx < 12.0f) rx = 12.0f;
            /* Outer lip glow */
            gfx_fill_ellipse(g, cx, cy, rx + 5.0f, ry + 5.0f, accent);
            gfx_fill_ellipse(g, cx, cy, rx, ry, gfx_hex(0x140D1E));
            /* Cute tongue hint when wide open */
            if (ry > 18.0f) {
                gfx_fill_ellipse(g, cx, cy + ry * 0.45f, rx * 0.65f, ry * 0.36f, gfx_hex(0xFF6B8B));
            }
        } else {
            /* Filled happy grin (D-shape) */
            float rx = w * 0.95f;
            float ry = 16.0f + open * 34.0f * s_face.squash_y.val;
            float top_y = cy - ry * 0.32f;
            int y0 = (int)floorf(top_y);
            int y1 = (int)ceilf(cy + ry * 0.72f);
            for (int py = y0; py <= y1; py++) {
                float t = ((float)py - top_y) / (ry * 1.04f);
                if (t < 0.0f || t > 1.0f) continue;
                float span = rx * sqrtf(1.0f - t * t);
                gfx_hline(g, (int)(cx - span), (int)(cx + span), py, gfx_hex(0xF6FAFF));
                /* Dark interior + teeth band at top */
                if (t > 0.24f && t < 0.88f) {
                    float ispan = span - 5.0f;
                    if (ispan > 2.0f) {
                        gfx_color_t c = (t > 0.62f) ? gfx_hex(0xFF6B8B) : gfx_hex(0x161B2E);
                        gfx_hline(g, (int)(cx - ispan), (int)(cx + ispan), py, c);
                    }
                }
            }
            /* Crisp upper lip cap */
            gfx_capsule(g, cx - rx, top_y, cx + rx, top_y, 4.5f, gfx_hex(0xF6FAFF), 255);
        }
    } else {
        /* Closed / expressive curve stroke using quadratic Bezier segments */
        float x0 = cx - w;
        float y0 = cy - curve * 14.0f - skew * 10.0f;
        float x2 = cx + w;
        float y2 = cy - curve * 14.0f + skew * 10.0f;
        float x1 = cx + skew * 14.0f;
        float y1 = cy + curve * 28.0f;

        const int segs = 14;
        float px = x0, py = y0;
        for (int i = 1; i <= segs; i++) {
            float t = (float)i / (float)segs;
            float u = 1.0f - t;
            float nx = u * u * x0 + 2.0f * u * t * x1 + t * t * x2;
            float ny = u * u * y0 + 2.0f * u * t * y1 + t * t * y2;
            gfx_capsule(g, px, py, nx, ny, 6.0f, gfx_hex(0xF6FAFF), 255);
            px = nx;
            py = ny;
        }
    }
}

void face_render(gfx_ctx_t *g)
{
    gfx_color_t bg = gfx_hex(0x060911);
    gfx_clear(g, bg);

    gfx_color_t accent = gfx_hex(expr_accent_hex(s_face.expr));

    /* Subtle breathing animation */
    float breath = 1.0f + 0.018f * sinf(s_face.time_s * 2.1f);
    float hx = s_face.head_x.val;
    float hy = s_face.head_y.val + sinf(s_face.time_s * 2.1f) * 3.0f;

    /* Ambient rim aura */
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 6.0f, accent, s_face.sleepy_mode ? 24 : 52);

    /* Eyes */
    float eye_sep = 78.0f * s_face.squash_x.val * breath;
    float eye_y   = 198.0f + hy;
    draw_eye(g, GFX_CX - eye_sep + hx, eye_y,
             s_face.eye_open_l.val, s_face.eye_scale.val * breath,
             s_face.pupil_x.val, s_face.pupil_y.val, s_face.pupil_scale.val,
             s_face.brow_y_l.val, s_face.brow_ang_l.val, false, accent);

    draw_eye(g, GFX_CX + eye_sep + hx, eye_y,
             s_face.eye_open_r.val, s_face.eye_scale.val * breath,
             s_face.pupil_x.val, s_face.pupil_y.val, s_face.pupil_scale.val,
             s_face.brow_y_r.val, s_face.brow_ang_r.val, true, accent);

    /* Cheek accent blushes — subtly tinted by Bog's hatched personality */
    if (s_face.expr == FACE_LOVE_HEARTS) {
        gfx_fill_circle_a(g, GFX_CX - 120.0f + hx, 272.0f + hy, 22.0f, gfx_hex(0xFF5C8A), 68);
        gfx_fill_circle_a(g, GFX_CX + 120.0f + hx, 272.0f + hy, 22.0f, gfx_hex(0xFF5C8A), 68);
    } else if (s_face.expr == FACE_HAPPY || s_face.expr == FACE_VERY_HAPPY ||
               s_face.expr == FACE_PROUD || s_face.expr == FACE_CONTENT) {
        gfx_color_t cheek = storage_get()->hatched ? gfx_hex(storage_get_personality_accent_hex())
                                                   : gfx_hex(0xFF5C8A);
        gfx_fill_circle_a(g, GFX_CX - 120.0f + hx, 272.0f + hy, 22.0f, cheek, 68);
        gfx_fill_circle_a(g, GFX_CX + 120.0f + hx, 272.0f + hy, 22.0f, cheek, 68);
    } else if (s_face.expr == FACE_NEUTRAL && storage_get()->hatched) {
        gfx_color_t cheek = gfx_hex(storage_get_personality_accent_hex());
        gfx_fill_circle_a(g, GFX_CX - 120.0f + hx, 272.0f + hy, 18.0f, cheek, 34);
        gfx_fill_circle_a(g, GFX_CX + 120.0f + hx, 272.0f + hy, 18.0f, cheek, 34);
    }

    /* Mouth */
    draw_mouth(g, GFX_CX + hx, 318.0f + hy, accent);

    /* Sparkle particles */
    for (int i = 0; i < MAX_SPARKLES; i++) {
        sparkle_t *sp = &s_face.sparkles[i];
        if (sp->life > 0.0f) {
            float a = sp->life / sp->max_life;
            gfx_fill_circle_a(g, sp->x, sp->y, sp->r * a, sp->color, (uint8_t)(a * 240.0f));
        }
    }

    /* Optional subtle bottom glyph (low battery / pre-shutdown Zzz) */
    if (s_face.glyph == FACE_GLYPH_LOW_BATTERY) {
        gfx_draw_battery_low(g, GFX_CX, 398.0f, s_face.glyph_param, gfx_hex(0xFF4D6D));
    } else if (s_face.glyph == FACE_GLYPH_ZZZ) {
        float bob = sinf(s_face.time_s * 3.2f) * 5.0f;
        gfx_draw_text(g, (int)(GFX_CX + 86.0f + hx), (int)(116.0f + hy + bob), "Z", 3, gfx_hex(0x818CF8));
        gfx_draw_text(g, (int)(GFX_CX + 112.0f + hx), (int)(96.0f + hy - bob * 0.8f), "Z", 2, gfx_hex(0xA5B4FC));
        gfx_draw_text(g, (int)(GFX_CX + 128.0f + hx), (int)(82.0f + hy + bob * 0.6f), "Z", 2, gfx_hex(0xC7D2FE));
        int dots = 1 + ((int)(s_face.time_s * 2.5f) % 3);
        const char *el = (dots == 1) ? "." : (dots == 2 ? ".." : "...");
        gfx_draw_text(g, GFX_CX - (int)strlen(el) * 9, 390, el, 3, gfx_hex(0x818CF8));
    } else if (s_face.glyph == FACE_GLYPH_MET_BOG) {
        const char *msg = "MET A BOG!";
        int tw = (int)strlen(msg) * 12;
        int bw = tw + 30;
        gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, 382.0f, (float)bw, 32.0f, 16.0f, gfx_hex(0x0D1726), 235);
        gfx_draw_text(g, GFX_CX - tw / 2, 391, msg, 2, accent);
    }
}

/* ---------- Additive V2 Face Overlay & Lookup Hooks (V1 face_render untouched) ---------- */

static const char *const s_expr_names[FACE_EXPR_COUNT] = {
    [FACE_NEUTRAL]     = "neutral",
    [FACE_HAPPY]       = "happy",
    [FACE_VERY_HAPPY]  = "very_happy",
    [FACE_SURPRISED]   = "surprised",
    [FACE_ANGRY]       = "angry",
    [FACE_ANNOYED]     = "annoyed",
    [FACE_SLEEPY]      = "sleepy",
    [FACE_DIZZY]       = "dizzy",
    [FACE_STAR_EYES]   = "star_eyes",
    [FACE_LOVE_HEARTS] = "love_hearts",
    [FACE_THINKING]    = "thinking",
    [FACE_CONFUSED]    = "confused",
    [FACE_PROUD]       = "proud",
    [FACE_CONTENT]     = "content",
};

bool face_expr_from_name(const char *name, face_expr_t *out_expr)
{
    if (!name || name[0] == '\0') return false;
    for (int i = 0; i < FACE_EXPR_COUNT; i++) {
        if (s_expr_names[i] && strcasecmp(name, s_expr_names[i]) == 0) {
            if (out_expr) *out_expr = (face_expr_t)i;
            return true;
        }
    }
    return false;
}

const char *face_expr_name(face_expr_t expr)
{
    if (expr < 0 || expr >= FACE_EXPR_COUNT || !s_expr_names[expr]) return "neutral";
    return s_expr_names[expr];
}

void face_set_look_target(float nx, float ny)
{
    if (nx < -1.0f) nx = -1.0f;
    if (nx >  1.0f) nx =  1.0f;
    if (ny < -1.0f) ny = -1.0f;
    if (ny >  1.0f) ny =  1.0f;
    s_face.look_tx = nx * 16.0f;
    s_face.look_ty = ny * 12.0f;
    s_face.saccade_timer = 0.8f;
}

static void draw_eye_scaled(gfx_ctx_t *g, float cx, float cy, float open, float scale,
                            float px_off, float py_off, float pscale,
                            float brow_y, float brow_ang, bool is_right,
                            gfx_color_t accent, float s)
{
    if (s_face.expr == FACE_CONTENT && open < 0.28f) {
        float hw = 42.0f * scale * s_face.squash_x.val * s;
        float arch = 22.0f * scale * s_face.squash_y.val * s;
        float x0 = cx - hw, y0 = cy + 6.0f * s;
        float x1 = cx,      y1 = cy - arch;
        float x2 = cx + hw, y2 = cy + 6.0f * s;
        float px = x0, py = y0;
        for (int i = 1; i <= 10; i++) {
            float t = (float)i / 10.0f, u = 1.0f - t;
            float nx = u * u * x0 + 2.0f * u * t * x1 + t * t * x2;
            float ny = u * u * y0 + 2.0f * u * t * y1 + t * t * y2;
            gfx_capsule(g, px, py, nx, ny, 9.5f * s, accent, 55);
            gfx_capsule(g, px, py, nx, ny, 5.8f * s, gfx_hex(0xF6FAFF), 255);
            px = nx; py = ny;
        }
        float by = cy + brow_y * scale * s;
        float ang = is_right ? -brow_ang : brow_ang;
        float half_w = 32.0f * scale * s;
        float dx = cosf(ang) * half_w, dy = sinf(ang) * half_w;
        gfx_capsule(g, cx - dx, by - dy, cx + dx, by + dy, 4.8f * s, accent, 210);
        return;
    }

    float blink_mul = 1.0f;
    if (s_face.blink_active && s_face.blink_phase >= 0.0f) {
        float b = (s_face.blink_phase < 0.5f)
                  ? (1.0f - s_face.blink_phase * 2.0f)
                  : ((s_face.blink_phase - 0.5f) * 2.0f);
        blink_mul = b * b;
    }
    float eff_open = open * blink_mul;
    if (eff_open < 0.05f) eff_open = 0.05f;

    float ew = 96.0f * scale * s_face.squash_x.val * s;
    float eh = 114.0f * scale * s_face.squash_y.val * eff_open * s;
    if (eh < 5.0f * s) eh = 5.0f * s;

    float pad = 4.0f * s;
    gfx_fill_rrect_a(g, cx - ew * 0.5f - pad, cy - eh * 0.5f - pad, ew + pad * 2.0f, eh + pad * 2.0f,
                     (ew < eh ? ew : eh) * 0.48f, accent, 42);

    float rad = (ew < eh ? ew : eh) * 0.46f;
    gfx_fill_rrect(g, cx - ew * 0.5f, cy - eh * 0.5f, ew, eh, rad, gfx_hex(0xF6FAFF));

    if (eff_open > 0.22f) {
        float pcx = cx + px_off * s;
        float pcy = cy + py_off * eff_open * s;
        if (s_face.expr == FACE_STAR_EYES) {
            float sr = 30.0f * pscale * s * (eff_open < 1.0f ? eff_open : 1.0f);
            gfx_draw_star(g, pcx, pcy, sr, sr * 0.45f, s_face.time_s * 1.8f, gfx_hex(0xFFB703));
            gfx_draw_star(g, pcx, pcy, sr * 0.55f, sr * 0.25f, s_face.time_s * 1.8f, gfx_hex(0xFFF3B0));
        } else if (s_face.expr == FACE_LOVE_HEARTS) {
            float pulse = 1.0f + 0.08f * sinf(s_face.time_s * 7.0f);
            gfx_draw_heart(g, pcx, pcy + 2.0f * s, 52.0f * pscale * pulse * s * (eff_open < 1.0f ? eff_open : 1.0f), gfx_hex(0xFF477E));
        } else if (s_face.expr == FACE_DIZZY) {
            float dir = is_right ? -1.0f : 1.0f;
            gfx_draw_spiral(g, pcx, pcy, 29.0f * pscale * s, 2.2f, dir * s_face.time_s * 7.5f, 4.8f * s, gfx_hex(0x161B2E));
        } else {
            float pr = 25.0f * pscale * scale * s;
            if (pr > eh * 0.42f) pr = eh * 0.42f;
            gfx_fill_circle(g, pcx, pcy, pr, gfx_hex(0x0B0F1A));
            if (pr > 4.0f) {
                gfx_ring(g, pcx, pcy, pr - 1.2f * s, 2.2f * s, accent, 95);
                gfx_fill_circle(g, pcx - pr * 0.34f, pcy - pr * 0.34f, pr * 0.28f, gfx_hex(0xFFFFFF));
            }
        }
    }

    float by = cy + brow_y * scale * s;
    float ang = is_right ? -brow_ang : brow_ang;
    float half_w = 34.0f * scale * s;
    float dx = cosf(ang) * half_w, dy = sinf(ang) * half_w;
    gfx_capsule(g, cx - dx, by - dy, cx + dx, by + dy, 5.0f * s, accent, 230);
}

static void draw_mouth_scaled(gfx_ctx_t *g, float cx, float cy, gfx_color_t accent, float s)
{
    float w = 52.0f * s_face.mouth_width.val * s_face.squash_x.val * s;
    float open = s_face.mouth_open.val;
    float curve = s_face.mouth_curve.val;
    float skew = s_face.mouth_skew.val;

    if (open > 0.14f) {
        bool is_o = (s_presets[s_face.expr].mouth_style == MOUTH_SMALL_O);
        if (is_o || curve < 0.2f) {
            float rx = w * (0.45f + open * 0.35f);
            float ry = (10.0f + open * 36.0f * s_face.squash_y.val) * s;
            if (rx < 7.0f * s) rx = 7.0f * s;
            gfx_fill_ellipse(g, cx, cy, rx + 3.5f * s, ry + 3.5f * s, accent);
            gfx_fill_ellipse(g, cx, cy, rx, ry, gfx_hex(0x140D1E));
            if (ry > 10.0f * s) {
                gfx_fill_ellipse(g, cx, cy + ry * 0.45f, rx * 0.65f, ry * 0.36f, gfx_hex(0xFF6B8B));
            }
        } else {
            float rx = w * 0.92f;
            float ry = (15.0f + open * 32.0f * s_face.squash_y.val) * s;
            float top_y = cy - ry * 0.32f;
            int y0 = (int)floorf(top_y);
            int y1 = (int)ceilf(cy + ry * 0.72f);
            for (int py = y0; py <= y1; py++) {
                float t = ((float)py - top_y) / (ry * 1.04f);
                if (t < 0.0f || t > 1.0f) continue;
                float span = rx * sqrtf(1.0f - t * t);
                gfx_hline(g, (int)(cx - span), (int)(cx + span), py, gfx_hex(0xF6FAFF));
                if (t > 0.24f && t < 0.88f) {
                    float ispan = span - 3.5f * s;
                    if (ispan > 1.5f) {
                        gfx_color_t c = (t > 0.62f) ? gfx_hex(0xFF6B8B) : gfx_hex(0x161B2E);
                        gfx_hline(g, (int)(cx - ispan), (int)(cx + ispan), py, c);
                    }
                }
            }
            gfx_capsule(g, cx - rx, top_y, cx + rx, top_y, 3.8f * s, gfx_hex(0xF6FAFF), 255);
        }
    } else {
        float x0 = cx - w;
        float y0 = cy - (curve * 14.0f + skew * 10.0f) * s;
        float x2 = cx + w;
        float y2 = cy - (curve * 14.0f - skew * 10.0f) * s;
        float x1 = cx + skew * 14.0f * s;
        float y1 = cy + curve * 28.0f * s;
        const int segs = 10;
        float px = x0, py = y0;
        for (int i = 1; i <= segs; i++) {
            float t = (float)i / (float)segs;
            float u = 1.0f - t;
            float nx = u * u * x0 + 2.0f * u * t * x1 + t * t * x2;
            float ny = u * u * y0 + 2.0f * u * t * y1 + t * t * y2;
            gfx_capsule(g, px, py, nx, ny, 5.2f * s, gfx_hex(0xF6FAFF), 255);
            px = nx; py = ny;
        }
    }
}

void face_render_scaled(gfx_ctx_t *g, float cx, float cy, float scale,
                        bool use_tint, uint32_t tint_hex, bool allow_zzz_only)
{
    if (scale < 0.30f) scale = 0.30f;
    if (scale > 1.00f) scale = 1.00f;

    gfx_color_t accent = gfx_hex(use_tint ? tint_hex : expr_accent_hex(s_face.expr));
    float breath = 1.0f + 0.018f * sinf(s_face.time_s * 2.1f);
    float hx = s_face.head_x.val * scale * 0.65f;
    float hy = (s_face.head_y.val + sinf(s_face.time_s * 2.1f) * 3.0f) * scale * 0.65f;

    float eye_sep = 78.0f * s_face.squash_x.val * breath * scale;
    float eye_y   = cy - 35.0f * scale + hy;

    draw_eye_scaled(g, cx - eye_sep + hx, eye_y,
                    s_face.eye_open_l.val, s_face.eye_scale.val * breath,
                    s_face.pupil_x.val, s_face.pupil_y.val, s_face.pupil_scale.val,
                    s_face.brow_y_l.val, s_face.brow_ang_l.val, false, accent, scale);

    draw_eye_scaled(g, cx + eye_sep + hx, eye_y,
                    s_face.eye_open_r.val, s_face.eye_scale.val * breath,
                    s_face.pupil_x.val, s_face.pupil_y.val, s_face.pupil_scale.val,
                    s_face.brow_y_r.val, s_face.brow_ang_r.val, true, accent, scale);

    if (s_face.expr == FACE_HAPPY || s_face.expr == FACE_VERY_HAPPY ||
        s_face.expr == FACE_LOVE_HEARTS || s_face.expr == FACE_PROUD ||
        s_face.expr == FACE_CONTENT) {
        gfx_fill_circle_a(g, cx - 118.0f * scale + hx, cy + 32.0f * scale + hy, 20.0f * scale, gfx_hex(0xFF5C8A), 55);
        gfx_fill_circle_a(g, cx + 118.0f * scale + hx, cy + 32.0f * scale + hy, 20.0f * scale, gfx_hex(0xFF5C8A), 55);
    }

    draw_mouth_scaled(g, cx + hx, cy + 72.0f * scale + hy, accent, scale);

    for (int i = 0; i < MAX_SPARKLES; i++) {
        sparkle_t *sp = &s_face.sparkles[i];
        if (sp->life > 0.0f) {
            float a = sp->life / sp->max_life;
            float sx = cx + (sp->x - GFX_CX) * scale;
            float sy = cy + (sp->y - GFX_CY) * scale;
            gfx_fill_circle_a(g, sx, sy, sp->r * a * scale, sp->color, (uint8_t)(a * 235.0f));
        }
    }

    if (s_face.glyph == FACE_GLYPH_ZZZ) {
        float bob = sinf(s_face.time_s * 3.2f) * 4.5f * scale;
        int ts = (scale >= 0.65f) ? 2 : 1;
        gfx_draw_text(g, (int)(cx + 90.0f * scale + hx), (int)(cy - 64.0f * scale + hy + bob), "Z", ts + 1, gfx_hex(0x818CF8));
        gfx_draw_text(g, (int)(cx + 112.0f * scale + hx), (int)(cy - 82.0f * scale + hy - bob * 0.8f), "Z", ts, gfx_hex(0xA5B4FC));
        gfx_draw_text(g, (int)(cx + 128.0f * scale + hx), (int)(cy - 94.0f * scale + hy + bob * 0.6f), "Z", ts, gfx_hex(0xC7D2FE));
    } else if (!allow_zzz_only && s_face.glyph == FACE_GLYPH_LOW_BATTERY) {
        gfx_draw_battery_low(g, cx, cy + 120.0f * scale, s_face.glyph_param, gfx_hex(0xFF4D6D));
    }
}
