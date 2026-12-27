#pragma once

#include "fidgets/fidget.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include "face/face_engine.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Hard Budgets (1:1 parity with off-device validator) ---------- */

#define BOG_V2_MAX_SLOTS              BOG_MAX_CUSTOM
#define BOG_V2_MAX_ACTORS             16
#define BOG_V2_MAX_PARTICLES          64
#define BOG_V2_MAX_EMITTERS           4
#define BOG_V2_MAX_METERS             4
#define BOG_V2_MAX_COUNTERS           4
#define BOG_V2_MAX_QUIET_TOTAL        6
#define BOG_V2_MAX_GESTURES           12
#define BOG_V2_MAX_EVENTS             12
#define BOG_V2_MAX_ACTIONS_PER_RULE   8
#define BOG_V2_MAX_TOTAL_ACTIONS      96
#define BOG_V2_MAX_BINDINGS_PER_ACTOR 4
#define BOG_V2_MIN_REPEAT_COOLDOWN_MS 40
#define BOG_V2_NAME_MAX               25
#define BOG_V2_PROMPT_MAX             161

/* ---------- Closed Enum Vocabularies ---------- */

typedef enum {
    V2_BG_SOLID = 0,
    V2_BG_RADIAL_GRADIENT,
    V2_BG_VIGNETTE,
    V2_BG_COUNT
} v2_bg_type_t;

typedef enum {
    V2_RIM_BOUNCE = 0,
    V2_RIM_WRAP,
    V2_RIM_ABSORB,
    V2_RIM_POCKETS,
    V2_RIM_COUNT
} v2_rim_behavior_t;

typedef enum {
    V2_GRAV_NONE = 0,
    V2_GRAV_DOWN,
    V2_GRAV_TILT,
    V2_GRAV_RADIAL_IN,
    V2_GRAV_RADIAL_OUT,
    V2_GRAV_COUNT
} v2_gravity_mode_t;

typedef enum {
    V2_SHAPE_CIRCLE = 0,
    V2_SHAPE_RING,
    V2_SHAPE_ELLIPSE,
    V2_SHAPE_ROUNDED_RECT,
    V2_SHAPE_SQUARE,
    V2_SHAPE_DIAMOND,
    V2_SHAPE_TRIANGLE,
    V2_SHAPE_STAR,
    V2_SHAPE_HEART,
    V2_SHAPE_CAPSULE,
    V2_SHAPE_ARC,
    V2_SHAPE_TEARDROP,
    V2_SHAPE_COUNT
} v2_shape_t;

typedef enum {
    V2_STYLE_SOLID = 0,
    V2_STYLE_OUTLINE,
    V2_STYLE_GLOSSY,
    V2_STYLE_BUBBLE,
    V2_STYLE_GLOW,
    V2_STYLE_COUNT
} v2_actor_style_t;

typedef enum {
    V2_MOTION_STATIC = 0,
    V2_MOTION_DYNAMIC,
    V2_MOTION_SPRING_ANCHOR,
    V2_MOTION_ORBIT,
    V2_MOTION_PENDULUM,
    V2_MOTION_BOB,
    V2_MOTION_COUNT
} v2_actor_motion_t;

typedef enum {
    V2_BIND_SCALE = 0,
    V2_BIND_ALPHA,
    V2_BIND_GLOW,
    V2_BIND_WOBBLE,
    V2_BIND_COLOR_MIX,
    V2_BIND_Y_OFFSET_PX,
    V2_BIND_COUNT
} v2_bind_prop_t;

typedef enum {
    V2_CURVE_LINEAR = 0,
    V2_CURVE_EASE_IN,
    V2_CURVE_EASE_OUT,
    V2_CURVE_SMOOTHSTEP,
    V2_CURVE_COUNT
} v2_curve_t;

typedef enum {
    V2_MDISP_NONE = 0,
    V2_MDISP_RIM_ARC,
    V2_MDISP_SOFT_GLOW,
    V2_MDISP_COUNT
} v2_meter_display_t;

typedef enum {
    V2_CDISP_NONE = 0,
    V2_CDISP_SUBTLE_DOTS,
    V2_CDISP_CORNER_TALLY,
    V2_CDISP_COUNT
} v2_counter_display_t;

typedef enum {
    V2_FACE_NONE = 0,
    V2_FACE_PEEK_TOP,
    V2_FACE_OVERLAY_TOP,
    V2_FACE_OVERLAY_CENTER,
    V2_FACE_OVERLAY_BOTTOM,
    V2_FACE_MODE_COUNT
} v2_face_mode_t;

typedef enum {
    V2_LOOK_NONE = 0,
    V2_LOOK_TOUCH,
    V2_LOOK_TILT,
    V2_LOOK_PRIMARY_ACTOR,
    V2_LOOK_COUNT
} v2_face_look_t;

typedef enum {
    V2_GEST_TAP = 0,
    V2_GEST_DRAG,
    V2_GEST_FLICK,
    V2_GEST_HOLD,
    V2_GEST_SHAKE,
    V2_GEST_TILT,
    V2_GEST_RELEASE,
    V2_GEST_COUNT
} v2_gesture_type_t;

typedef enum {
    V2_TGT_STAGE = 0,
    V2_TGT_ANY_ACTOR,
    V2_TGT_ACTOR_IDX
} v2_gesture_target_t;

typedef enum {
    V2_ATGT_TOUCHED = 0,
    V2_ATGT_ALL_DYNAMIC,
    V2_ATGT_ACTOR_IDX
} v2_action_target_t;

typedef enum {
    V2_EV_ACTOR_COLLIDE = 0,
    V2_EV_RIM_COLLIDE,
    V2_EV_POCKET_ENTER,
    V2_EV_METER_GTE,
    V2_EV_METER_LTE,
    V2_EV_COUNT
} v2_event_trigger_t;

typedef enum {
    V2_ACT_SPAWN_PARTICLES = 0,
    V2_ACT_METER_DELTA,
    V2_ACT_METER_SET,
    V2_ACT_INC_COUNTER,
    V2_ACT_ACTOR_IMPULSE,
    V2_ACT_ACTOR_RESPAWN,
    V2_ACT_PLAY_SOUND,
    V2_ACT_PLAY_HAPTIC,
    V2_ACT_FACE_REACT,
    V2_ACT_COUNT
} v2_action_kind_t;

typedef enum {
    V2_SPAWN_TOUCH = 0,
    V2_SPAWN_ACTOR,
    V2_SPAWN_CENTER,
    V2_SPAWN_COLLISION,
    V2_SPAWN_COUNT
} v2_spawn_at_t;

typedef enum {
    V2_IMP_RADIAL_OUT = 0,
    V2_IMP_RADIAL_IN,
    V2_IMP_FLICK_VEL,
    V2_IMP_SCATTER,
    V2_IMP_NUDGE_UP,
    V2_IMP_WOBBLE,
    V2_IMP_GRAB_DRAG,
    V2_IMP_COUNT
} v2_impulse_mode_t;

typedef enum {
    V2_IDLE_NONE = 0,
    V2_IDLE_GENTLE_BREATHE,
    V2_IDLE_SLOW_DRIFT,
    V2_IDLE_FLICKER,
    V2_IDLE_SETTLE,
    V2_IDLE_COUNT
} v2_idle_motion_t;

/* ---------- Compiled In-Memory Spec (~3.9 KB in PSRAM; packed <1 KB in NVS) ---------- */

typedef struct {
    uint8_t meter_idx;
    uint8_t property;
    uint8_t curve;
    uint8_t _pad;
    float   at_min;
    float   at_max;
} v2_meter_binding_t;

typedef struct {
    uint8_t  shape;
    uint8_t  style;
    uint8_t  alpha;
    uint8_t  glow;
    uint8_t  layer;
    uint8_t  motion;
    uint8_t  flags; /* bit0: collidable, bit1: draggable, bit2: has_color_alt */
    uint8_t  binding_count;
    uint32_t color;
    uint32_t color_alt;
    float    x;
    float    y;
    float    radius_px;
    float    aspect;
    float    rotation_deg;
    float    mass;
    float    motion_speed;
    float    motion_amplitude_px;
    v2_meter_binding_t bindings[BOG_V2_MAX_BINDINGS_PER_ACTOR];
} v2_actor_spec_t;

#define V2_ACTOR_FLAG_COLLIDABLE    (1U << 0)
#define V2_ACTOR_FLAG_DRAGGABLE     (1U << 1)
#define V2_ACTOR_FLAG_HAS_COLOR_ALT (1U << 2)

typedef struct {
    uint8_t  shape;
    uint8_t  max_particles;
    uint8_t  glow;
    int8_t   ambient_meter_idx; /* -1 if none */
    int8_t   anchor_actor_idx;  /* -1 if none */
    uint8_t  _pad[3];
    uint32_t color_start;
    uint32_t color_end;
    float    size_min;
    float    size_max;
    float    life_min;
    float    life_max;
    float    speed_min;
    float    speed_max;
    float    angle_deg;
    float    spread_deg;
    float    gravity_y;
    float    drag;
    float    ambient_rate_per_s;
} v2_emitter_spec_t;

typedef struct {
    float    initial;
    float    min_val;
    float    max_val;
    float    decay_per_s;
    float    recover_per_s;
    float    rest_value;
    uint8_t  display;
    uint8_t  has_color;
    uint8_t  _pad[2];
    uint32_t display_color;
} v2_meter_spec_t;

typedef struct {
    uint8_t  wrap_at;
    uint8_t  display;
    uint8_t  has_color;
    uint8_t  _pad;
    uint32_t display_color;
} v2_counter_spec_t;

typedef struct {
    uint8_t kind;
    uint8_t u8_a;   /* emitter_idx / meter_idx / counter_idx / target_kind / sound_id / haptic_eff / face_expr */
    uint8_t u8_b;   /* count / by / impulse_mode / spawn_at / glyph / flags */
    int8_t  i8_c;   /* actor_idx (-1 if none) / pitch_by_meter (-1 if none) */
    float   f_a;    /* delta / value / strength / delay_s / pitch / haptic_scale / hold_s */
    float   f_b;    /* pitch_jitter / squash */
    float   f_c;    /* volume */
} v2_action_spec_t;

/* Action flags in u8_b for sound / haptic / meter_delta / face_react */
#define V2_ACT_FLAG_CONTINUOUS      (1U << 0)
#define V2_ACT_FLAG_SCALE_BY_IMPACT (1U << 1)
#define V2_ACT_FLAG_SOUND_SILENT    (1U << 2)
#define V2_ACT_FLAG_SPARKLES        (1U << 3)
#define V2_ACT_FLAG_GLYPH_ZZZ       (1U << 4)

typedef struct {
    uint8_t  type;
    uint8_t  target_kind;
    int8_t   target_actor_idx;
    uint8_t  action_start;
    uint8_t  action_count;
    uint8_t  _pad;
    uint16_t cooldown_ms;
    float    hold_min_s;
} v2_gesture_spec_t;

typedef struct {
    uint8_t  trigger;
    int8_t   actor_idx; /* -1 for any */
    int8_t   meter_idx; /* -1 if n/a */
    uint8_t  edge_only;
    uint8_t  action_start;
    uint8_t  action_count;
    uint16_t cooldown_ms;
    float    threshold_or_speed;
} v2_event_spec_t;

typedef struct {
    uint8_t  used;
    uint8_t  bg_type;
    uint8_t  rim_behavior;
    uint8_t  pocket_count;
    uint8_t  pocket_radius_px;
    uint8_t  rim_ring_alpha;
    uint8_t  has_rim_ring_color;
    uint8_t  gravity_mode;

    uint16_t arena_radius_px;
    uint8_t  actor_collisions;
    uint8_t  particle_budget;

    uint8_t  actor_count;
    uint8_t  emitter_count;
    uint8_t  meter_count;
    uint8_t  counter_count;

    uint8_t  gesture_count;
    uint8_t  event_count;
    uint8_t  action_count;
    uint8_t  face_mode;

    uint8_t  face_default_expr;
    uint8_t  face_look_at;
    uint8_t  face_has_tint;
    uint8_t  idle_enabled;

    uint8_t  idle_motion;
    int8_t   idle_face_expr; /* -1 if unset */
    uint8_t  idle_face_glyph;
    uint8_t  idle_sound;     /* sfx_id_t */
    uint8_t  idle_sound_silent;
    uint8_t  _pad[3];

    char     name[BOG_V2_NAME_MAX];
    char     prompt[BOG_V2_PROMPT_MAX];

    uint32_t accent_color;
    uint32_t bg_color;
    uint32_t bg_edge_color;
    uint32_t rim_ring_color;
    uint32_t face_tint_color;

    float    rim_restitution;
    float    gravity_strength;
    float    tilt_strength;
    float    damping;
    float    max_speed_px_s;
    float    actor_restitution;
    float    spring_stiffness;
    float    spring_damping;
    float    face_scale;
    float    idle_after_s;
    float    idle_strength;
    float    idle_dim_factor;

    v2_actor_spec_t   actors[BOG_V2_MAX_ACTORS];
    v2_emitter_spec_t emitters[BOG_V2_MAX_EMITTERS];
    v2_meter_spec_t   meters[BOG_V2_MAX_METERS];
    v2_counter_spec_t counters[BOG_V2_MAX_COUNTERS];
    v2_gesture_spec_t gestures[BOG_V2_MAX_GESTURES];
    v2_event_spec_t   events[BOG_V2_MAX_EVENTS];
    v2_action_spec_t  actions[BOG_V2_MAX_TOTAL_ACTIONS];
} bog_fidget_v2_spec_t;

/* ---------- Lifecycle, Storage & Catalogue Integration ---------- */

/* Load all persisted V2 slots from NVS namespace "bog_v2" into PSRAM. Safe if empty/corrupt. */
void fidget_v2_init(void);

/* Slot inspection */
bool fidget_v2_slot_used(int slot);
int  fidget_v2_used_count(void);
const bog_fidget_v2_spec_t *fidget_v2_get_spec(int slot);

/* Save or clear individual slot in PSRAM + "bog_v2" NVS namespace (returns false if NVS full/error). */
bool fidget_v2_save_slot(int slot, const bog_fidget_v2_spec_t *spec);
void fidget_v2_clear_slot(int slot);
void fidget_v2_clear_all(void);

/* Atomic multi-slot replace/merge for design_io v2 import (clears slots marked replace_mask). */
bool fidget_v2_commit_slots(const bog_fidget_v2_spec_t *specs_by_slot,
                            const bool has_slot[BOG_V2_MAX_SLOTS],
                            bool clear_others,
                            char *err_msg, size_t err_sz);

/* Descriptor lookup & metadata sync for fidget_custom.c / fidget_catalogue.c */
void fidget_v2_sync_descs(void);
const fidget_desc_t *fidget_v2_get_desc(int slot);

#ifdef __cplusplus
}
#endif
