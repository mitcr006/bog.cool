#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_STATE_LOADING = 0,     /* MultiNet 7 loading from flash in background */
    VOICE_STATE_IDLE,            /* Ready; sleeping at 0% CPU until PTT held */
    VOICE_STATE_LISTENING,       /* Bottom button held: streaming ES7210 mic -> MultiNet */
    VOICE_STATE_THINKING,        /* Button released: flushing trailing audio frames */
    VOICE_STATE_UNAVAILABLE      /* Mic or model partition missing */
} voice_state_t;

typedef struct {
    bool  recognized;
    int   command_id;
    float confidence;
    char  phrase[64];
    char  raw_phonemes[96];
} voice_result_t;

/* Start background loading of esp-sr MultiNet 7 English from the "model" partition. */
void voice_init(void);

voice_state_t voice_get_state(void);
bool voice_is_ready(void);
bool voice_is_active(void);

/* Smoothed 0..1 microphone RMS level for live visual soundwave ring while listening. */
float voice_get_level(void);

/* Push-to-talk controls called from nav_tick() on bottom-button hold/release. */
void voice_ptt_begin(void);
void voice_ptt_end(void);

/* Poll completed voice recognition result from main UI thread (returns true once per session). */
bool voice_poll_result(voice_result_t *out);

#ifdef __cplusplus
}
#endif
