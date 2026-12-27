#include "audio/audio_engine.h"
#include "bsp/esp-bsp.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <math.h>
#include <string.h>
#include <strings.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static const char *TAG = "bog_audio";

#define AUDIO_SR          16000
#define AUDIO_CHUNK       256
#define SYNTH_MAX_VOICES  6
#define SINE_LUT_SIZE     256

typedef enum {
    WAVE_SINE = 0,
    WAVE_TRI,
    WAVE_SQUARE,
    WAVE_NOISE
} wave_type_t;

typedef struct {
    wave_type_t wave;
    float freq_start;
    float freq_end;
    float attack_s;
    float decay_s;
    float sustain_lvl;
    float sustain_s;
    float release_s;
    float lpf_alpha;
    float gain;
    uint8_t repeats;
    float repeat_gap_s;
    float repeat_pitch_mul;
} sfx_patch_t;

static const sfx_patch_t s_patches[SFX_COUNT] = {
    [SFX_CLICK]        = { WAVE_TRI,    1400,  500, 0.001f, 0.018f, 0.0f, 0.000f, 0.005f, 0.75f, 0.45f, 1, 0, 1.0f },
    [SFX_DETENT_CLACK] = { WAVE_SQUARE, 1200,  340, 0.001f, 0.022f, 0.0f, 0.000f, 0.006f, 0.40f, 0.42f, 1, 0, 1.0f },
    [SFX_DETENT_THUNK] = { WAVE_SINE,    260,   90, 0.002f, 0.055f, 0.0f, 0.000f, 0.015f, 0.35f, 0.60f, 1, 0, 1.0f },
    [SFX_RATCHET_CW]   = { WAVE_SQUARE, 1600,  520, 0.001f, 0.016f, 0.0f, 0.000f, 0.005f, 0.45f, 0.38f, 1, 0, 1.0f },
    [SFX_RATCHET_CCW]  = { WAVE_TRI,    1050,  420, 0.001f, 0.020f, 0.0f, 0.000f, 0.006f, 0.40f, 0.40f, 1, 0, 1.0f },
    [SFX_POP]          = { WAVE_SINE,    240,  780, 0.002f, 0.045f, 0.0f, 0.000f, 0.012f, 0.90f, 0.55f, 1, 0, 1.0f },
    [SFX_PLUCK]        = { WAVE_TRI,     440,  432, 0.002f, 0.160f, 0.0f, 0.000f, 0.040f, 0.55f, 0.50f, 1, 0, 1.0f },
    [SFX_BOING]        = { WAVE_SINE,    190,  520, 0.003f, 0.240f, 0.15f,0.030f, 0.080f, 0.85f, 0.55f, 1, 0, 1.0f },
    [SFX_BOUNCE]       = { WAVE_SINE,    320,  140, 0.002f, 0.070f, 0.0f, 0.000f, 0.015f, 0.80f, 0.55f, 1, 0, 1.0f },
    [SFX_GLASS_CRACK]  = { WAVE_NOISE,  3000, 1200, 0.001f, 0.032f, 0.0f, 0.000f, 0.012f, 0.78f, 0.50f, 3, 0.024f, 1.15f },
    [SFX_ZIP_OPEN]     = { WAVE_NOISE,  2400, 3600, 0.002f, 0.040f, 0.2f, 0.015f, 0.015f, 0.50f, 0.32f, 1, 0, 1.0f },
    [SFX_ZIP_CLOSE]    = { WAVE_NOISE,  3200, 1800, 0.002f, 0.040f, 0.2f, 0.015f, 0.015f, 0.35f, 0.32f, 1, 0, 1.0f },
    [SFX_SPARK]        = { WAVE_NOISE,  4500, 1600, 0.001f, 0.045f, 0.0f, 0.000f, 0.015f, 0.85f, 0.52f, 2, 0.022f, 1.2f },
    [SFX_ZAP]          = { WAVE_SQUARE,  180,  420, 0.002f, 0.040f, 0.25f,0.010f, 0.015f, 0.55f, 0.28f, 1, 0, 1.0f },
    [SFX_DING]         = { WAVE_SINE,   1046, 1046, 0.002f, 0.220f, 0.0f, 0.000f, 0.060f, 0.95f, 0.45f, 1, 0, 1.0f },
    [SFX_GIGGLE]       = { WAVE_SINE,    520,  760, 0.004f, 0.055f, 0.0f, 0.000f, 0.015f, 0.90f, 0.48f, 3, 0.075f, 1.16f },
    [SFX_SURPRISED]    = { WAVE_SINE,    380,  860, 0.004f, 0.110f, 0.0f, 0.000f, 0.030f, 0.95f, 0.50f, 1, 0, 1.0f },
    [SFX_YAWN]         = { WAVE_SINE,    420,  195, 0.040f, 0.320f, 0.2f, 0.080f, 0.120f, 0.70f, 0.36f, 1, 0, 1.0f },
    [SFX_SUCCESS]      = { WAVE_SINE,    660,  660, 0.003f, 0.120f, 0.0f, 0.000f, 0.040f, 0.95f, 0.48f, 2, 0.110f, 1.333f },
    [SFX_ERROR]        = { WAVE_TRI,     210,  135, 0.005f, 0.140f, 0.0f, 0.000f, 0.040f, 0.45f, 0.50f, 2, 0.130f, 0.85f },
    [SFX_READY]        = { WAVE_SINE,    587,  880, 0.003f, 0.095f, 0.0f, 0.000f, 0.025f, 0.95f, 0.42f, 1, 0, 1.0f },
    [SFX_SAND]         = { WAVE_NOISE,  1800, 1500, 0.005f, 0.045f, 0.1f, 0.010f, 0.015f, 0.24f, 0.22f, 1, 0, 1.0f },
    [SFX_FLAME]        = { WAVE_NOISE,   500,  350, 0.010f, 0.070f, 0.15f,0.020f, 0.030f, 0.10f, 0.18f, 1, 0, 1.0f },
    [SFX_WHIR]         = { WAVE_TRI,     280,  220, 0.002f, 0.025f, 0.0f, 0.000f, 0.008f, 0.30f, 0.22f, 1, 0, 1.0f },
    [SFX_HUM]          = { WAVE_SINE,    300,  310, 0.008f, 0.065f, 0.15f,0.015f, 0.025f, 0.75f, 0.22f, 1, 0, 1.0f },
    [SFX_CLACK]        = { WAVE_TRI,    1850,  620, 0.001f, 0.024f, 0.0f, 0.000f, 0.006f, 0.65f, 0.52f, 1, 0, 1.0f },
    [SFX_PLINK]        = { WAVE_SINE,    523,  523, 0.002f, 0.260f, 0.0f, 0.000f, 0.070f, 0.92f, 0.42f, 1, 0, 1.0f },
    [SFX_FLAP]         = { WAVE_SINE,    290,  520, 0.002f, 0.055f, 0.0f, 0.000f, 0.015f, 0.85f, 0.42f, 1, 0, 1.0f },
    [SFX_SPLAT]        = { WAVE_NOISE,   800,  160, 0.002f, 0.140f, 0.0f, 0.000f, 0.040f, 0.28f, 0.55f, 1, 0, 1.0f },
    [SFX_DIZZY]        = { WAVE_SINE,    640,  260, 0.005f, 0.160f, 0.0f, 0.000f, 0.030f, 0.85f, 0.40f, 3, 0.120f, 0.90f },
};

typedef struct {
    bool active;
    sfx_patch_t patch;
    float pitch_scale;
    float vol_scale;
    float phase;
    float age;
    float lpf_state;
    uint8_t rep_left;
    float rep_delay;
} synth_voice_t;

/* Multi-note polyphonic chime sequencer for Bog personality boot chimes & shake peeps */
#define CHIME_MAX_NOTES 8

typedef struct {
    float delay_s;     /* onset time from chime start */
    wave_type_t wave;
    float freq_start;
    float freq_end;
    float attack_s;
    float decay_s;
    float sustain_lvl;
    float sustain_s;
    float release_s;
    float lpf_alpha;
    float gain;
    float vib_hz;      /* optional vibrato LFO rate (Hz), 0 = off */
    float vib_depth;   /* fractional pitch depth (e.g. 0.018 = +-1.8%) */
} chime_note_def_t;

typedef struct {
    bool active;
    chime_note_def_t def;
    float phase;
    float vib_phase;
    float age;
    float lpf_state;
} chime_voice_t;

static float s_sine_lut[SINE_LUT_SIZE + 1];
static synth_voice_t s_voices[SYNTH_MAX_VOICES];
static chime_voice_t s_chime_voices[CHIME_MAX_NOTES];
static bool s_chime_active = false;
static float s_chime_clock = 0.0f;
static SemaphoreHandle_t s_lock = NULL;
static esp_codec_dev_handle_t s_spk = NULL;
static esp_codec_dev_handle_t s_mic = NULL;
static volatile bool s_muted = false;
static volatile bool s_find_boost = false;
static volatile bool s_voice_duck = false;
static volatile int s_volume = 68;
static volatile float s_master_gain = 0.68f;
static uint32_t s_rng = 0x12345678U;
static float s_dc_prev_in = 0.0f;
static float s_dc_prev_out = 0.0f;

static inline float fast_noise(void)
{
    uint32_t x = s_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_rng = x;
    return ((float)(int32_t)x) * (1.0f / 2147483648.0f);
}

static inline float fast_sine(float phase01)
{
    float idx = phase01 * (float)SINE_LUT_SIZE;
    int i = (int)idx & (SINE_LUT_SIZE - 1);
    float frac = idx - (int)idx;
    return s_sine_lut[i] + (s_sine_lut[i + 1] - s_sine_lut[i]) * frac;
}

static float eval_adsr(const sfx_patch_t *p, float t, float *total_dur)
{
    float d1 = p->attack_s;
    float d2 = d1 + p->decay_s;
    float d3 = d2 + p->sustain_s;
    float d4 = d3 + p->release_s;
    *total_dur = d4;
    if (t < 0.0f || t >= d4) return 0.0f;
    if (t < d1) return (d1 > 0.0001f) ? (t / d1) : 1.0f;
    if (t < d2) {
        float u = (p->decay_s > 0.0001f) ? ((t - d1) / p->decay_s) : 1.0f;
        return 1.0f + (p->sustain_lvl - 1.0f) * u;
    }
    if (t < d3) return p->sustain_lvl;
    float u = (p->release_s > 0.0001f) ? ((t - d3) / p->release_s) : 1.0f;
    return p->sustain_lvl * (1.0f - u);
}

static void audio_task(void *arg)
{
    int16_t out_stereo[AUDIO_CHUNK * 2];
    const float dt = 1.0f / (float)AUDIO_SR;

    while (1) {
        bool muted = s_muted;

        if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) == pdTRUE) {
            for (int i = 0; i < AUDIO_CHUNK; i++) {
                float mix = 0.0f;
                for (int v = 0; v < SYNTH_MAX_VOICES; v++) {
                    synth_voice_t *vc = &s_voices[v];
                    if (!vc->active) continue;
                    if (vc->rep_delay > 0.0f) { vc->rep_delay -= dt; continue; }

                    float dur = 0.05f;
                    float env = eval_adsr(&vc->patch, vc->age, &dur);
                    if (vc->age >= dur) {
                        if (vc->rep_left > 1) {
                            vc->rep_left--;
                            vc->age = 0.0f;
                            vc->rep_delay = vc->patch.repeat_gap_s;
                            vc->pitch_scale *= vc->patch.repeat_pitch_mul;
                        } else {
                            vc->active = false;
                        }
                        continue;
                    }

                    float frac = (dur > 0.001f) ? (vc->age / dur) : 0.0f;
                    if (frac > 1.0f) frac = 1.0f;
                    float freq = (vc->patch.freq_start + (vc->patch.freq_end - vc->patch.freq_start) * frac) * vc->pitch_scale;
                    if (freq < 30.0f) freq = 30.0f;
                    if (freq > 7200.0f) freq = 7200.0f;

                    vc->phase += freq * dt;
                    if (vc->phase >= 1.0f) vc->phase -= floorf(vc->phase);

                    float s = 0.0f;
                    switch (vc->patch.wave) {
                        case WAVE_SINE:   s = fast_sine(vc->phase); break;
                        case WAVE_TRI:    s = (vc->phase < 0.5f) ? (4.0f * vc->phase - 1.0f) : (3.0f - 4.0f * vc->phase); break;
                        case WAVE_SQUARE: s = (vc->phase < 0.5f) ? 0.7f : -0.7f; break;
                        case WAVE_NOISE:  s = fast_noise(); break;
                    }
                    vc->lpf_state += vc->patch.lpf_alpha * (s - vc->lpf_state);
                    mix += vc->lpf_state * env * vc->patch.gain * vc->vol_scale;
                    vc->age += dt;
                }

                /* Personality chime sequencer */
                if (s_chime_active) {
                    bool any_left = false;
                    for (int c = 0; c < CHIME_MAX_NOTES; c++) {
                        chime_voice_t *cv = &s_chime_voices[c];
                        if (!cv->active) continue;
                        any_left = true;
                        if (s_chime_clock < cv->def.delay_s) continue;

                        float d1 = cv->def.attack_s;
                        float d2 = d1 + cv->def.decay_s;
                        float d3 = d2 + cv->def.sustain_s;
                        float d4 = d3 + cv->def.release_s;
                        if (cv->age >= d4) {
                            cv->active = false;
                            continue;
                        }
                        float env = 0.0f;
                        if (cv->age < d1) {
                            env = (d1 > 0.0001f) ? (cv->age / d1) : 1.0f;
                        } else if (cv->age < d2) {
                            float u = (cv->def.decay_s > 0.0001f) ? ((cv->age - d1) / cv->def.decay_s) : 1.0f;
                            env = 1.0f + (cv->def.sustain_lvl - 1.0f) * u;
                        } else if (cv->age < d3) {
                            env = cv->def.sustain_lvl;
                        } else {
                            float u = (cv->def.release_s > 0.0001f) ? ((cv->age - d3) / cv->def.release_s) : 1.0f;
                            env = cv->def.sustain_lvl * (1.0f - u);
                        }

                        float frac = (d4 > 0.001f) ? (cv->age / d4) : 0.0f;
                        if (frac > 1.0f) frac = 1.0f;
                        float freq = cv->def.freq_start + (cv->def.freq_end - cv->def.freq_start) * frac;
                        if (cv->def.vib_hz > 0.0f && cv->def.vib_depth > 0.0f) {
                            cv->vib_phase += cv->def.vib_hz * dt;
                            if (cv->vib_phase >= 1.0f) cv->vib_phase -= floorf(cv->vib_phase);
                            freq *= (1.0f + cv->def.vib_depth * fast_sine(cv->vib_phase));
                        }
                        if (freq < 40.0f) freq = 40.0f;
                        if (freq > 7200.0f) freq = 7200.0f;

                        cv->phase += freq * dt;
                        if (cv->phase >= 1.0f) cv->phase -= floorf(cv->phase);

                        float s = 0.0f;
                        switch (cv->def.wave) {
                            case WAVE_SINE:   s = fast_sine(cv->phase); break;
                            case WAVE_TRI:    s = (cv->phase < 0.5f) ? (4.0f * cv->phase - 1.0f) : (3.0f - 4.0f * cv->phase); break;
                            case WAVE_SQUARE: s = (cv->phase < 0.5f) ? 0.65f : -0.65f; break;
                            case WAVE_NOISE:  s = fast_noise(); break;
                        }
                        cv->lpf_state += cv->def.lpf_alpha * (s - cv->lpf_state);
                        mix += cv->lpf_state * env * cv->def.gain;
                        cv->age += dt;
                    }
                    s_chime_clock += dt;
                    if (!any_left) {
                        s_chime_active = false;
                    }
                }

                if (muted || s_voice_duck) mix = 0.0f;
                else mix *= (s_find_boost ? 1.0f : s_master_gain);
                if (mix > 0.95f) mix = 0.95f;
                else if (mix < -0.95f) mix = -0.95f;
                int16_t pcm = (int16_t)(mix * 28000.0f);
                out_stereo[i * 2]     = pcm;
                out_stereo[i * 2 + 1] = pcm;
            }
            xSemaphoreGive(s_lock);
        } else {
            memset(out_stereo, 0, sizeof(out_stereo));
        }

        if (s_spk) {
            esp_codec_dev_write(s_spk, out_stereo, sizeof(out_stereo));
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

void audio_init(void)
{
    for (int i = 0; i <= SINE_LUT_SIZE; i++) {
        s_sine_lut[i] = sinf(2.0f * M_PI * (float)i / (float)SINE_LUT_SIZE);
    }
    s_lock = xSemaphoreCreateMutex();

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SR),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCLK,
            .bclk = BSP_I2S_SCLK,
            .ws   = BSP_I2S_LCLK,
            .dout = BSP_I2S_DOUT,
            .din  = BSP_I2S_DSIN,
            .invert_flags = { false, false, false },
        },
    };
    esp_err_t ret = bsp_audio_init(&std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "bsp_audio_init returned %s", esp_err_to_name(ret));
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .channel_mask = 0x03,
        .sample_rate = AUDIO_SR,
    };

    s_spk = bsp_audio_codec_speaker_init();
    if (s_spk) {
        esp_codec_dev_set_out_vol(s_spk, 78);
        esp_codec_dev_open(s_spk, &fs);
        ESP_LOGI(TAG, "ES8311 synth audio ready (%d Hz)", AUDIO_SR);
    }

    s_mic = bsp_audio_codec_microphone_init();
    if (s_mic) {
        esp_codec_dev_set_in_gain(s_mic, 24.0f);
        esp_err_t mic_err = esp_codec_dev_open(s_mic, &fs);
        if (mic_err == ESP_OK) {
            ESP_LOGI(TAG, "ES7210 microphone ready (%d Hz)", AUDIO_SR);
        } else {
            ESP_LOGW(TAG, "ES7210 open failed: %s", esp_err_to_name(mic_err));
            s_mic = NULL;
        }
    }

    xTaskCreatePinnedToCore(audio_task, "bog_audio", 4096, NULL, 6, NULL, 0);
}

void audio_set_voice_duck(bool active)
{
    s_voice_duck = active;
}

bool audio_mic_is_ready(void)
{
    return s_mic != NULL;
}

int audio_mic_read_mono(int16_t *out_mono, int num_samples)
{
    if (!s_mic || !out_mono || num_samples <= 0) return 0;

    /* Read stereo 16-bit PCM frames in bounded chunks and mix L+R to mono with DC block */
    int16_t stereo_buf[512]; /* 256 stereo frames */
    int produced = 0;

    while (produced < num_samples) {
        int chunk = num_samples - produced;
        if (chunk > 256) chunk = 256;
        int bytes = chunk * 2 * (int)sizeof(int16_t);
        int ret = esp_codec_dev_read(s_mic, stereo_buf, bytes);
        if (ret != ESP_CODEC_DEV_OK) {
            break;
        }
        for (int i = 0; i < chunk; i++) {
            int32_t l = stereo_buf[i * 2];
            int32_t r = stereo_buf[i * 2 + 1];
            /* Average both MEMS channels, then apply a gentle ~12 Hz DC blocker */
            float x = (float)((l + r) >> 1);
            float y = x - s_dc_prev_in + 0.995f * s_dc_prev_out;
            s_dc_prev_in = x;
            s_dc_prev_out = y;
            if (y > 32767.0f) y = 32767.0f;
            else if (y < -32768.0f) y = -32768.0f;
            out_mono[produced + i] = (int16_t)y;
        }
        produced += chunk;
    }
    return produced;
}

void audio_set_volume(int vol_0_to_100)
{
    if (vol_0_to_100 < 0) vol_0_to_100 = 0;
    if (vol_0_to_100 > 100) vol_0_to_100 = 100;
    s_volume = vol_0_to_100;
    s_master_gain = (float)vol_0_to_100 * 0.01f;
}

void audio_set_muted(bool muted)
{
    s_muted = muted;
}

bool audio_is_muted(void)
{
    return s_muted;
}

void audio_set_find_boost(bool active)
{
    s_find_boost = active;
}

void audio_play_sfx(sfx_id_t id, float pitch_scale, float vol_scale)
{
    if (id < 0 || id >= SFX_COUNT || s_muted || !s_lock) return;
    if (pitch_scale < 0.25f) pitch_scale = 0.25f;
    if (pitch_scale > 4.0f)  pitch_scale = 4.0f;
    if (vol_scale < 0.05f)   vol_scale = 0.05f;
    if (vol_scale > 1.5f)    vol_scale = 1.5f;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) == pdTRUE) {
        int slot = -1;
        float oldest_age = -1.0f;
        for (int i = 0; i < SYNTH_MAX_VOICES; i++) {
            if (!s_voices[i].active) { slot = i; break; }
            if (s_voices[i].age > oldest_age) { oldest_age = s_voices[i].age; slot = i; }
        }
        if (slot >= 0) {
            synth_voice_t *vc = &s_voices[slot];
            vc->active = true;
            vc->patch = s_patches[id];
            vc->pitch_scale = pitch_scale;
            vc->vol_scale = vol_scale;
            vc->phase = 0.0f;
            vc->age = 0.0f;
            vc->lpf_state = 0.0f;
            vc->rep_left = vc->patch.repeats ? vc->patch.repeats : 1;
            vc->rep_delay = 0.0f;
        }
        xSemaphoreGive(s_lock);
    }
}

/* ---------- Bog Personality Chimes (<= 1.5s) & 2-Note Shake Preview Peeps ---------- */
typedef struct {
    const chime_note_def_t *notes;
    int count;
} chime_seq_t;

/* 1. Classic (Bog Green): Bright, quick C-major arpeggio C5 -> E5 -> G5 -> C6 (~0.62s) */
static const chime_note_def_t s_chime_classic_full[] = {
    { 0.000f, WAVE_TRI,  523.25f,  523.25f, 0.004f, 0.110f, 0.15f, 0.020f, 0.070f, 0.85f, 0.34f, 0.0f, 0.0f },
    { 0.080f, WAVE_TRI,  659.25f,  659.25f, 0.004f, 0.110f, 0.15f, 0.020f, 0.070f, 0.85f, 0.34f, 0.0f, 0.0f },
    { 0.160f, WAVE_TRI,  783.99f,  783.99f, 0.004f, 0.120f, 0.18f, 0.025f, 0.090f, 0.88f, 0.36f, 0.0f, 0.0f },
    { 0.240f, WAVE_SINE,1046.50f, 1046.50f, 0.004f, 0.180f, 0.22f, 0.060f, 0.140f, 0.96f, 0.38f, 0.0f, 0.0f },
    { 0.240f, WAVE_SINE, 523.25f,  523.25f, 0.008f, 0.160f, 0.18f, 0.050f, 0.140f, 0.85f, 0.18f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_classic_peep[] = {
    { 0.000f, WAVE_TRI,  523.25f,  523.25f, 0.004f, 0.075f, 0.05f, 0.000f, 0.045f, 0.85f, 0.30f, 0.0f, 0.0f },
    { 0.075f, WAVE_SINE, 783.99f,  783.99f, 0.004f, 0.110f, 0.08f, 0.015f, 0.070f, 0.92f, 0.32f, 0.0f, 0.0f },
};

/* 2. Berry (Pink): Soft, high, twinkly two-note A5 -> E6 (~0.66s) */
static const chime_note_def_t s_chime_berry_full[] = {
    { 0.000f, WAVE_SINE, 880.00f,  880.00f, 0.008f, 0.170f, 0.18f, 0.040f, 0.130f, 0.94f, 0.32f, 0.0f, 0.0f },
    { 0.140f, WAVE_SINE,1318.51f, 1318.51f, 0.008f, 0.240f, 0.20f, 0.060f, 0.210f, 0.96f, 0.34f, 0.0f, 0.0f },
    { 0.140f, WAVE_SINE, 659.25f,  659.25f, 0.014f, 0.200f, 0.14f, 0.050f, 0.180f, 0.85f, 0.14f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_berry_peep[] = {
    { 0.000f, WAVE_SINE, 880.00f,  880.00f, 0.006f, 0.095f, 0.08f, 0.010f, 0.065f, 0.94f, 0.28f, 0.0f, 0.0f },
    { 0.095f, WAVE_SINE,1318.51f, 1318.51f, 0.006f, 0.135f, 0.10f, 0.020f, 0.095f, 0.96f, 0.30f, 0.0f, 0.0f },
};

/* 3. Ocean (Blue/Cyan): Calm, slow, descending G5 -> E5 -> D5 -> C5 (~1.18s) */
static const chime_note_def_t s_chime_ocean_full[] = {
    { 0.000f, WAVE_SINE, 783.99f,  783.99f, 0.024f, 0.180f, 0.22f, 0.050f, 0.180f, 0.65f, 0.30f, 0.0f, 0.0f },
    { 0.220f, WAVE_SINE, 659.25f,  659.25f, 0.024f, 0.180f, 0.22f, 0.050f, 0.180f, 0.62f, 0.30f, 0.0f, 0.0f },
    { 0.440f, WAVE_SINE, 587.33f,  587.33f, 0.024f, 0.180f, 0.22f, 0.050f, 0.190f, 0.60f, 0.30f, 0.0f, 0.0f },
    { 0.660f, WAVE_SINE, 523.25f,  523.25f, 0.028f, 0.220f, 0.24f, 0.070f, 0.200f, 0.58f, 0.34f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_ocean_peep[] = {
    { 0.000f, WAVE_SINE, 783.99f,  783.99f, 0.018f, 0.110f, 0.14f, 0.020f, 0.095f, 0.65f, 0.28f, 0.0f, 0.0f },
    { 0.145f, WAVE_SINE, 659.25f,  659.25f, 0.018f, 0.135f, 0.16f, 0.030f, 0.110f, 0.62f, 0.28f, 0.0f, 0.0f },
};

/* 4. Sunset (Orange): Bouncy, warm two-note hop D5 -> A5 (~0.56s) */
static const chime_note_def_t s_chime_sunset_full[] = {
    { 0.000f, WAVE_TRI,  570.00f,  600.00f, 0.004f, 0.085f, 0.08f, 0.010f, 0.045f, 0.72f, 0.36f, 0.0f, 0.0f },
    { 0.125f, WAVE_TRI,  860.00f,  880.00f, 0.005f, 0.180f, 0.20f, 0.060f, 0.180f, 0.78f, 0.36f, 0.0f, 0.0f },
    { 0.125f, WAVE_SINE, 440.00f,  440.00f, 0.010f, 0.160f, 0.16f, 0.050f, 0.170f, 0.70f, 0.18f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_sunset_peep[] = {
    { 0.000f, WAVE_TRI,  575.00f,  595.00f, 0.004f, 0.065f, 0.05f, 0.000f, 0.035f, 0.72f, 0.30f, 0.0f, 0.0f },
    { 0.095f, WAVE_TRI,  865.00f,  880.00f, 0.004f, 0.110f, 0.10f, 0.020f, 0.080f, 0.78f, 0.32f, 0.0f, 0.0f },
};

/* 5. Grape (Purple): Dreamy, slow, slightly wobbly with 5.5 Hz vibrato F5 -> A5 -> C6 (~1.26s) */
static const chime_note_def_t s_chime_grape_full[] = {
    { 0.000f, WAVE_SINE, 698.46f,  698.46f, 0.035f, 0.220f, 0.26f, 0.080f, 0.220f, 0.72f, 0.30f, 5.5f, 0.018f },
    { 0.270f, WAVE_SINE, 880.00f,  880.00f, 0.035f, 0.240f, 0.26f, 0.090f, 0.240f, 0.74f, 0.30f, 5.5f, 0.020f },
    { 0.550f, WAVE_SINE,1046.50f, 1046.50f, 0.040f, 0.280f, 0.28f, 0.120f, 0.270f, 0.76f, 0.32f, 5.8f, 0.022f },
};
static const chime_note_def_t s_chime_grape_peep[] = {
    { 0.000f, WAVE_SINE, 698.46f,  698.46f, 0.022f, 0.115f, 0.16f, 0.030f, 0.100f, 0.72f, 0.28f, 5.5f, 0.018f },
    { 0.150f, WAVE_SINE, 880.00f,  880.00f, 0.022f, 0.140f, 0.18f, 0.040f, 0.120f, 0.74f, 0.28f, 5.8f, 0.020f },
};

/* 6. Sunny (Yellow): Fast, chirpy, three-note E5 -> G#5 -> B5-chirp (~0.46s) */
static const chime_note_def_t s_chime_sunny_full[] = {
    { 0.000f, WAVE_TRI,  659.25f,  680.00f, 0.003f, 0.060f, 0.06f, 0.005f, 0.035f, 0.90f, 0.34f, 0.0f, 0.0f },
    { 0.072f, WAVE_TRI,  830.61f,  855.00f, 0.003f, 0.060f, 0.06f, 0.005f, 0.035f, 0.92f, 0.34f, 0.0f, 0.0f },
    { 0.144f, WAVE_SINE, 987.77f, 1046.50f, 0.003f, 0.150f, 0.14f, 0.035f, 0.125f, 0.96f, 0.38f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_sunny_peep[] = {
    { 0.000f, WAVE_TRI,  659.25f,  680.00f, 0.003f, 0.055f, 0.05f, 0.000f, 0.030f, 0.90f, 0.30f, 0.0f, 0.0f },
    { 0.070f, WAVE_SINE, 987.77f, 1035.00f, 0.003f, 0.095f, 0.08f, 0.015f, 0.065f, 0.95f, 0.32f, 0.0f, 0.0f },
};

/* 7. Gold (Rare): Little shimmering fanfare G5 -> B5 -> D6 -> G6 chord (~1.12s) */
static const chime_note_def_t s_chime_gold_full[] = {
    { 0.000f, WAVE_TRI,  783.99f,  783.99f, 0.004f, 0.100f, 0.16f, 0.020f, 0.070f, 0.90f, 0.30f, 0.0f, 0.0f },
    { 0.105f, WAVE_TRI,  987.77f,  987.77f, 0.004f, 0.100f, 0.16f, 0.020f, 0.070f, 0.92f, 0.30f, 0.0f, 0.0f },
    { 0.210f, WAVE_TRI, 1174.66f, 1174.66f, 0.004f, 0.120f, 0.18f, 0.030f, 0.090f, 0.94f, 0.32f, 0.0f, 0.0f },
    { 0.340f, WAVE_SINE,1567.98f, 1567.98f, 0.006f, 0.320f, 0.24f, 0.140f, 0.300f, 0.98f, 0.32f, 6.2f, 0.008f },
    { 0.340f, WAVE_SINE,1174.66f, 1174.66f, 0.008f, 0.300f, 0.20f, 0.120f, 0.280f, 0.92f, 0.22f, 0.0f, 0.0f },
    { 0.340f, WAVE_SINE, 783.99f,  783.99f, 0.010f, 0.280f, 0.18f, 0.120f, 0.260f, 0.85f, 0.20f, 0.0f, 0.0f },
};
static const chime_note_def_t s_chime_gold_peep[] = {
    { 0.000f, WAVE_TRI, 1174.66f, 1174.66f, 0.004f, 0.085f, 0.10f, 0.015f, 0.055f, 0.94f, 0.30f, 0.0f, 0.0f },
    { 0.090f, WAVE_SINE,1567.98f, 1567.98f, 0.005f, 0.145f, 0.12f, 0.030f, 0.110f, 0.98f, 0.32f, 6.2f, 0.008f },
};

static const chime_seq_t s_chimes_full[7] = {
    { s_chime_classic_full, (int)(sizeof(s_chime_classic_full) / sizeof(s_chime_classic_full[0])) },
    { s_chime_berry_full,   (int)(sizeof(s_chime_berry_full)   / sizeof(s_chime_berry_full[0])) },
    { s_chime_ocean_full,   (int)(sizeof(s_chime_ocean_full)   / sizeof(s_chime_ocean_full[0])) },
    { s_chime_sunset_full,  (int)(sizeof(s_chime_sunset_full)  / sizeof(s_chime_sunset_full[0])) },
    { s_chime_grape_full,   (int)(sizeof(s_chime_grape_full)   / sizeof(s_chime_grape_full[0])) },
    { s_chime_sunny_full,   (int)(sizeof(s_chime_sunny_full)   / sizeof(s_chime_sunny_full[0])) },
    { s_chime_gold_full,    (int)(sizeof(s_chime_gold_full)    / sizeof(s_chime_gold_full[0])) },
};

static const chime_seq_t s_chimes_peep[7] = {
    { s_chime_classic_peep, (int)(sizeof(s_chime_classic_peep) / sizeof(s_chime_classic_peep[0])) },
    { s_chime_berry_peep,   (int)(sizeof(s_chime_berry_peep)   / sizeof(s_chime_berry_peep[0])) },
    { s_chime_ocean_peep,   (int)(sizeof(s_chime_ocean_peep)   / sizeof(s_chime_ocean_peep[0])) },
    { s_chime_sunset_peep,  (int)(sizeof(s_chime_sunset_peep)  / sizeof(s_chime_sunset_peep[0])) },
    { s_chime_grape_peep,   (int)(sizeof(s_chime_grape_peep)   / sizeof(s_chime_grape_peep[0])) },
    { s_chime_sunny_peep,   (int)(sizeof(s_chime_sunny_peep)   / sizeof(s_chime_sunny_peep[0])) },
    { s_chime_gold_peep,    (int)(sizeof(s_chime_gold_peep)    / sizeof(s_chime_gold_peep[0])) },
};

void audio_stop_chime(void)
{
    if (!s_lock) return;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) == pdTRUE) {
        s_chime_active = false;
        memset(s_chime_voices, 0, sizeof(s_chime_voices));
        xSemaphoreGive(s_lock);
    }
}

void audio_play_personality_chime(uint8_t personality, bool preview)
{
    if (s_muted || !s_lock) return;
    if (personality < 1 || personality > 7) personality = 1;
    const chime_seq_t *seq = preview ? &s_chimes_peep[personality - 1]
                                     : &s_chimes_full[personality - 1];
    int n = seq->count;
    if (n > CHIME_MAX_NOTES) n = CHIME_MAX_NOTES;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) == pdTRUE) {
        memset(s_chime_voices, 0, sizeof(s_chime_voices));
        for (int i = 0; i < n; i++) {
            s_chime_voices[i].active = true;
            s_chime_voices[i].def = seq->notes[i];
            s_chime_voices[i].phase = 0.0f;
            s_chime_voices[i].vib_phase = 0.0f;
            s_chime_voices[i].age = 0.0f;
            s_chime_voices[i].lpf_state = 0.0f;
        }
        s_chime_clock = 0.0f;
        s_chime_active = (n > 0);
        xSemaphoreGive(s_lock);
    }
}

static const char *const s_sfx_names[SFX_COUNT] = {
    [SFX_CLICK]        = "click",
    [SFX_DETENT_CLACK] = "detent_clack",
    [SFX_DETENT_THUNK] = "detent_thunk",
    [SFX_RATCHET_CW]   = "ratchet_cw",
    [SFX_RATCHET_CCW]  = "ratchet_ccw",
    [SFX_POP]          = "pop",
    [SFX_PLUCK]        = "pluck",
    [SFX_BOING]        = "boing",
    [SFX_BOUNCE]       = "bounce",
    [SFX_GLASS_CRACK]  = "glass_crack",
    [SFX_ZIP_OPEN]     = "zip_open",
    [SFX_ZIP_CLOSE]    = "zip_close",
    [SFX_SPARK]        = "spark",
    [SFX_ZAP]          = "zap",
    [SFX_DING]         = "ding",
    [SFX_GIGGLE]       = "giggle",
    [SFX_SURPRISED]    = "surprised",
    [SFX_YAWN]         = "yawn",
    [SFX_SUCCESS]      = "success",
    [SFX_ERROR]        = "error",
    [SFX_READY]        = "ready",
    [SFX_SAND]         = "sand",
    [SFX_FLAME]        = "flame",
    [SFX_WHIR]         = "whir",
    [SFX_HUM]          = "hum",
    [SFX_CLACK]        = "clack",
    [SFX_PLINK]        = "plink",
    [SFX_FLAP]         = "flap",
    [SFX_SPLAT]        = "splat",
    [SFX_DIZZY]        = "dizzy",
};

bool audio_sfx_from_name(const char *name, sfx_id_t *out_id, bool *out_is_silent)
{
    if (!name || name[0] == '\0') return false;
    if (strcasecmp(name, "silent") == 0) {
        if (out_is_silent) *out_is_silent = true;
        if (out_id) *out_id = SFX_CLICK;
        return true;
    }
    for (int i = 0; i < SFX_COUNT; i++) {
        if (s_sfx_names[i] && strcasecmp(name, s_sfx_names[i]) == 0) {
            if (out_is_silent) *out_is_silent = false;
            if (out_id) *out_id = (sfx_id_t)i;
            return true;
        }
    }
    return false;
}

const char *audio_sfx_name(sfx_id_t id)
{
    if (id < 0 || id >= SFX_COUNT || !s_sfx_names[id]) return "silent";
    return s_sfx_names[id];
}
