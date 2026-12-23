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

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static const char *TAG = "bog_audio";

#define AUDIO_SR          22050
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

static float s_sine_lut[SINE_LUT_SIZE + 1];
static synth_voice_t s_voices[SYNTH_MAX_VOICES];
static SemaphoreHandle_t s_lock = NULL;
static esp_codec_dev_handle_t s_spk = NULL;
static volatile bool s_muted = false;
static volatile bool s_find_boost = false;
static volatile int s_volume = 68;
static volatile float s_master_gain = 0.68f;
static uint32_t s_rng = 0x12345678U;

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
                    if (freq > 8000.0f) freq = 8000.0f;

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

                if (muted) mix = 0.0f;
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

    xTaskCreatePinnedToCore(audio_task, "bog_audio", 4096, NULL, 6, NULL, 0);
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
