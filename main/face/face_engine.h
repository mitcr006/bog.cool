#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FACE_NEUTRAL = 0,
    FACE_HAPPY,
    FACE_VERY_HAPPY,
    FACE_SURPRISED,
    FACE_ANGRY,
    FACE_ANNOYED,
    FACE_SLEEPY,
    FACE_DIZZY,
    FACE_STAR_EYES,
    FACE_LOVE_HEARTS,
    FACE_THINKING,
    FACE_CONFUSED,
    FACE_PROUD,
    FACE_CONTENT,
    FACE_EXPR_COUNT
} face_expr_t;

typedef enum {
    FACE_GLYPH_NONE = 0,
    FACE_GLYPH_LOW_BATTERY,
    FACE_GLYPH_ZZZ,
    FACE_GLYPH_MET_BOG
} face_glyph_t;

void face_init(void);
void face_set_expr(face_expr_t expr, float hold_seconds);
void face_set_resting_expr(face_expr_t expr);
face_expr_t face_get_expr(void);
face_expr_t face_get_resting_expr(void);

/* Visual haptic-substitute micro-reaction (squash + sparkle particles) */
void face_impulse(float squash_x, float squash_y, bool spawn_sparkles);
void face_poke(void);

/* Sleep / wake / battery / BogPass hooks */
void face_set_sleepy_mode(bool sleepy);
void face_trigger_wake_sequence(void);
void face_trigger_bogpass_awake(void);
void face_trigger_bogpass_wake(void);
void face_show_glyph(face_glyph_t glyph, float duration_s, int param);

/* Per-frame update & draw */
void face_tick(float dt, const bog_input_t *in, bool allow_touch_reactions);
void face_render(gfx_ctx_t *g);

/* Additive V2 hooks: name lookup, look-target steering, and transparent scaled overlay render */
bool face_expr_from_name(const char *name, face_expr_t *out_expr);
const char *face_expr_name(face_expr_t expr);
void face_set_look_target(float nx, float ny);
void face_render_scaled(gfx_ctx_t *g, float cx, float cy, float scale,
                        bool use_tint, uint32_t tint_hex, bool allow_zzz_only);

#ifdef __cplusplus
}
#endif
