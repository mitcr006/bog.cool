#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SFX_CLICK = 0,
    SFX_DETENT_CLACK,
    SFX_DETENT_THUNK,
    SFX_RATCHET_CW,
    SFX_RATCHET_CCW,
    SFX_POP,
    SFX_PLUCK,
    SFX_BOING,
    SFX_BOUNCE,
    SFX_GLASS_CRACK,
    SFX_ZIP_OPEN,
    SFX_ZIP_CLOSE,
    SFX_SPARK,
    SFX_ZAP,
    SFX_DING,
    SFX_GIGGLE,
    SFX_SURPRISED,
    SFX_YAWN,
    SFX_SUCCESS,
    SFX_ERROR,
    SFX_READY,
    SFX_SAND,
    SFX_FLAME,
    SFX_WHIR,
    SFX_HUM,
    SFX_CLACK,
    SFX_PLINK,
    SFX_FLAP,
    SFX_SPLAT,
    SFX_DIZZY,
    SFX_COUNT
} sfx_id_t;

void audio_init(void);
void audio_set_volume(int vol_0_to_100);
void audio_set_muted(bool muted);
bool audio_is_muted(void);
void audio_set_find_boost(bool active);

/* Trigger a synthesized SFX patch (non-blocking, thread-safe) */
void audio_play_sfx(sfx_id_t id, float pitch_scale, float vol_scale);

#ifdef __cplusplus
}
#endif
