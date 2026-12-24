#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HAPTIC_NONE = 0,
    HAPTIC_TICK,      /* 12 ms @ 45% */
    HAPTIC_CLICK,     /* 25 ms @ 75% */
    HAPTIC_CLACK,     /* 18 ms @ 90% */
    HAPTIC_POP,       /* 30 ms ramp 0->85% then cut */
    HAPTIC_DOUBLE,    /* 2 x 25 ms @ 80%, 70 ms gap */
    HAPTIC_SUCCESS,   /* 3 rising pulses (40/65/90%) */
    HAPTIC_ERROR,     /* 120 ms @ 60%, slight sag */
    HAPTIC_ALARM,     /* repeating SUCCESS x3, 150 ms gaps */
    HAPTIC_HEARTBEAT, /* 2 soft pulses @ 35% */
    HAPTIC_COUNT
} HapticEffect;

void haptics_init(void);                      /* call once at boot, after NVS load */
bool haptics_is_fitted(void);                 /* true on Pulse units (motor fitted), false on Classic */
bool haptics_available(void);                 /* true only if enabled in settings */
void haptics_play(HapticEffect e);            /* fire-and-forget, queued, non-blocking */
void haptics_play_scaled(HapticEffect e, float scale); /* impact-velocity scaled variant */
void haptics_play_test_click(void);           /* fire one CLICK pulse (e.g. onboarding "Try it") */
void haptics_stop(void);                      /* cut any running effect immediately */
void haptics_set_intensity(uint8_t pct);      /* 0-100, user setting, persisted */
void haptics_set_enabled(bool enabled, bool play_test_click);

HapticEffect haptics_effect_from_name(const char *name);
const char *haptics_effect_name(HapticEffect e);

#ifdef __cplusplus
}
#endif
