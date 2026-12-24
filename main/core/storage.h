#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOG_BASE_ACCENT_COUNT   6
#define BOG_ACCENT_GOLD_IDX     6
#define BOG_ACCENT_COUNT        7

#define BOG_BUILTIN_FIDGETS     32
#define BOG_MAX_CUSTOM          8
#define BOG_GOLD_BUBBLES_ID     (BOG_BUILTIN_FIDGETS + BOG_MAX_CUSTOM)     /* 40 */
#define BOG_MAX_FIDGETS         (BOG_BUILTIN_FIDGETS + BOG_MAX_CUSTOM + 1) /* 41 */
#define BOG_MAX_FAVOURITES      12
#define BOGPASS_NICK_MAX        16

#define BOG_UNLOCK_STAR_FACE    (1U << 0)  /* 1,000 total taps */
#define BOG_UNLOCK_GOLD_BUBBLES (1U << 1)  /* 5,000 total taps */
#define BOG_UNLOCK_GOLD_ACCENT  (1U << 2)  /* 7 distinct days used */

#define BOG_TAPS_STAR_FACE      1000U
#define BOG_TAPS_GOLD_BUBBLES   5000U
#define BOG_DAYS_GOLD_ACCENT    7U

typedef enum {
    CUSTOM_ENGINE_ORBIT  = 0,
    CUSTOM_ENGINE_RIPPLE = 1,
    CUSTOM_ENGINE_POP    = 2,
    CUSTOM_ENGINE_SPRING = 3,
    CUSTOM_ENGINE_TRAIL  = 4,
    CUSTOM_ENGINE_DIAL   = 5,
    CUSTOM_ENGINE_SWARM  = 6,
    CUSTOM_ENGINE_STRUM  = 7,
    CUSTOM_ENGINE_COUNT  = 8
} custom_engine_t;

typedef enum {
    CUSTOM_SHAPE_CIRCLE  = 0,
    CUSTOM_SHAPE_DIAMOND = 1,
    CUSTOM_SHAPE_SQUARE  = 2,
    CUSTOM_SHAPE_STAR    = 3,
    CUSTOM_SHAPE_RING    = 4,
    CUSTOM_SHAPE_COUNT   = 5
} custom_shape_t;

typedef enum {
    CUSTOM_SOUND_CHIME   = 0,
    CUSTOM_SOUND_POP     = 1,
    CUSTOM_SOUND_CLICK   = 2,
    CUSTOM_SOUND_BOING   = 3,
    CUSTOM_SOUND_ZAP     = 4,
    CUSTOM_SOUND_PLUCK   = 5,
    CUSTOM_SOUND_SILENT  = 6,
    CUSTOM_SOUND_COUNT   = 7
} custom_sound_t;

typedef enum {
    CUSTOM_TOUCH_ATTRACT = 0,
    CUSTOM_TOUCH_REPEL   = 1,
    CUSTOM_TOUCH_SPAWN   = 2,
    CUSTOM_TOUCH_SWIRL   = 3,
    CUSTOM_TOUCH_COUNT   = 4
} custom_touch_t;

typedef struct {
    uint8_t  used;
    char     name[16]; 
    char     prompt[64];
    uint8_t  engine;
    uint8_t  shape;
    uint8_t  sound;
    uint8_t  touch_mode;
    uint32_t color1;
    uint32_t color2;
    uint32_t bg_hex;
    uint8_t  count;
    uint8_t  speed;
    uint8_t  size;
    uint8_t  symmetry;
    uint8_t  tilt_react;
    uint8_t  glow;
    uint8_t  haptic;
} bog_custom_fidget_t;

_Static_assert(sizeof(bog_custom_fidget_t) == 108, "bog_custom_fidget_t NVS size changed");

typedef struct {
    int32_t last_fidget;
    int32_t flappy_best;
    uint32_t total_fidgets;
    uint32_t total_taps;
    uint32_t last_used_day;
    uint32_t streak_days;
    uint32_t unlock_flags;
    char wifi_ssid[64];
    char wifi_pass[64];

    uint8_t volume;
    uint8_t brightness;
    uint8_t accent_idx;
    bool muted;
    uint8_t sleep_mode;

    bool haptics_enabled;
    uint8_t haptics_intensity;
    bool button_control;
    bool onboarding_done;
    bool device_tour_done;
    bool bogpass_enabled;
    uint8_t bog_id[16];
    char bogpass_nick[BOGPASS_NICK_MAX + 1];
    uint8_t fidget_order[BOG_MAX_FIDGETS];
    uint64_t fidget_enabled_mask;
    uint64_t fidget_fav_mask;
    uint16_t fidget_plays[BOG_MAX_FIDGETS];

    bog_custom_fidget_t custom[BOG_MAX_CUSTOM];
} bog_config_t;

void storage_init(void);
const bog_config_t *storage_get(void);
uint32_t storage_get_accent_hex(void);
uint32_t storage_accent_hex_for(uint8_t idx);

void storage_set_last_fidget(int32_t idx);
void storage_set_flappy_best(int32_t best);
uint32_t storage_inc_total_fidgets(void);
void storage_record_fidget_play(int canonical_id);
int  storage_get_most_played_fidget_id(void);

bool     storage_has_unlock(uint32_t flag);
uint32_t storage_record_interaction(uint32_t current_day);
void     storage_tick_flush(float dt);
void     storage_flush_stats(void);

void storage_set_prefs(uint8_t volume, uint8_t brightness, uint8_t accent_idx, bool muted, uint8_t sleep_mode);
void storage_set_haptics(bool enabled, uint8_t intensity);
void storage_set_button_control(bool enabled);
void storage_set_onboarding_done(bool done);
void storage_set_device_tour_done(bool done);
bool storage_seed_default_favourites_if_empty(void);
void storage_set_bogpass_enabled(bool enabled);
bool storage_validate_bogpass_nick(const char *nick, char *err_buf, size_t err_sz);
bool storage_set_bogpass_nick(const char *nick);
void storage_regen_bog_id(void);
void storage_set_fidget_layout(const uint8_t *order, int count, uint64_t enabled_mask);
void storage_set_fidget_layout_ex(const uint8_t *order, int count, uint64_t enabled_mask,
                                  bool has_fav_mask, uint64_t fav_mask);
void storage_reset_fidget_layout(void);

void storage_clamp_custom(bog_custom_fidget_t *c);
int  storage_save_custom_fidget(int slot, const bog_custom_fidget_t *spec);
bool storage_delete_custom_fidget(int slot);
int  storage_custom_count(void);

void storage_apply_design(const uint8_t *order, int order_count, uint64_t enabled_mask,
                          const bog_custom_fidget_t customs[BOG_MAX_CUSTOM],
                          uint8_t volume, uint8_t brightness, uint8_t accent_idx,
                          bool muted, uint8_t sleep_mode,
                          bool haptics_enabled, uint8_t haptics_intensity);

void storage_set_wifi(const char *ssid, const char *pass);
void storage_clear_net(void);

#ifdef __cplusplus
}
#endif
