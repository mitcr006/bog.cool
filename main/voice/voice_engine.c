#include "voice/voice_engine.h"
#include "voice/voice_commands.h"
#include "audio/audio_engine.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"
#include <math.h>
#include <string.h>

static const char *TAG = "bog_voice";

#define VOICE_MAX_LISTEN_MS    5500
#define VOICE_TAIL_CHUNKS      24   /* ~768 ms trailing silence flush (~150 ms CPU) */
#define VOICE_DET_THRESHOLD    0.25f

static TaskHandle_t s_task = NULL;
static SemaphoreHandle_t s_res_lock = NULL;

static volatile voice_state_t s_state = VOICE_STATE_LOADING;
static volatile bool s_ptt_held = false;
static volatile float s_mic_level = 0.0f;

static bool s_has_result = false;
static voice_result_t s_pending_result;

static srmodel_list_t *s_models = NULL;
static const esp_mn_iface_t *s_mn = NULL;
static model_iface_data_t *s_mn_data = NULL;
static int s_chunk_samples = 512;

static void publish_result(bool recognized, int cmd_id, float prob,
                           const char *phrase, const char *raw_phonemes)
{
    if (!s_res_lock) return;
    if (xSemaphoreTake(s_res_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_pending_result.recognized = recognized;
        s_pending_result.command_id = cmd_id;
        s_pending_result.confidence = prob;
        if (phrase) {
            strlcpy(s_pending_result.phrase, phrase, sizeof(s_pending_result.phrase));
        } else {
            s_pending_result.phrase[0] = '\0';
        }
        if (raw_phonemes) {
            strlcpy(s_pending_result.raw_phonemes, raw_phonemes, sizeof(s_pending_result.raw_phonemes));
        } else {
            s_pending_result.raw_phonemes[0] = '\0';
        }
        s_has_result = true;
        xSemaphoreGive(s_res_lock);
    }
}

static bool init_multinet(void)
{
    if (!audio_mic_is_ready()) {
        ESP_LOGW(TAG, "ES7210 microphone not ready; disabling voice commands");
        return false;
    }

    if (!s_models) {
        ESP_LOGE(TAG, "srmodels not mapped from 'model' partition");
        return false;
    }

    char *mn_name = esp_srmodel_filter(s_models, ESP_MN_PREFIX, ESP_MN_ENGLISH);
    if (!mn_name) {
        ESP_LOGE(TAG, "No English MultiNet model found in 'model' partition");
        return false;
    }

    s_mn = esp_mn_handle_from_name(mn_name);
    if (!s_mn) {
        ESP_LOGE(TAG, "esp_mn_handle_from_name('%s') returned NULL", mn_name);
        return false;
    }

    s_mn_data = s_mn->create(mn_name, VOICE_MAX_LISTEN_MS + 1000);
    if (!s_mn_data) {
        ESP_LOGE(TAG, "Failed to create MultiNet instance for '%s'", mn_name);
        return false;
    }

    s_mn->set_det_threshold(s_mn_data, VOICE_DET_THRESHOLD);
    s_chunk_samples = s_mn->get_samp_chunksize(s_mn_data);
    if (s_chunk_samples <= 0 || s_chunk_samples > 2048) {
        s_chunk_samples = 512;
    }

    esp_mn_commands_alloc(s_mn, s_mn_data);
    esp_mn_commands_clear();

    int count = 0;
    const voice_phrase_entry_t *tbl = voice_commands_table(&count);
    int added = 0;
    for (int i = 0; i < count; i++) {
        if (esp_mn_commands_add(tbl[i].cmd_id, tbl[i].phrase) == ESP_OK) {
            added++;
        } else {
            ESP_LOGW(TAG, "Rejected voice phrase [%d]: '%s'", tbl[i].cmd_id, tbl[i].phrase);
        }
    }

    esp_mn_error_t *err = esp_mn_commands_update();
    if (err && err->num > 0) {
        ESP_LOGW(TAG, "MultiNet update reported %d invalid phrases", err->num);
    }

    voice_commands_init_phonemes();

    ESP_LOGI(TAG, "On-device voice ready: model='%s', %d/%d phrases, chunk=%d @ %d Hz (int=%u KB, psram=%u KB)",
             mn_name, added, count, s_chunk_samples, s_mn->get_samp_rate(s_mn_data),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return true;
}

static float compute_rms_norm(const int16_t *pcm, int n)
{
    if (!pcm || n <= 0) return 0.0f;
    double sum_sq = 0.0;
    for (int i = 0; i < n; i++) {
        double s = (double)pcm[i] / 32768.0;
        sum_sq += s * s;
    }
    float rms = (float)sqrt(sum_sq / (double)n);
    /* Boost speech range (~0.01..0.25) into a lively 0..1 ring meter */
    float norm = rms * 7.5f;
    if (norm > 1.0f) norm = 1.0f;
    return norm;
}

static void run_ptt_session(int16_t *pcm_buf)
{
    /* Wait briefly for the short SFX_READY acknowledgement chirp to finish before opening mic */
    vTaskDelay(pdMS_TO_TICKS(85));
    audio_set_voice_duck(true);

    /* Discard 2 stale I2S DMA chunks (~64 ms) before starting recognition */
    for (int i = 0; i < 2; i++) {
        audio_mic_read_mono(pcm_buf, s_chunk_samples);
    }

    s_mn->clean(s_mn_data);
    s_mic_level = 0.0f;

    int64_t start_ms = esp_timer_get_time() / 1000LL;
    bool detected = false;
    int detected_cmd = -1;
    float detected_prob = 0.0f;
    char detected_str[64] = "";
    char detected_raw[96] = "";
    int chunks_fed = 0;
    int peak_abs = 0;
    float max_rms = 0.0f;

    ESP_LOGI(TAG, "PTT start (chunk=%d)", s_chunk_samples);

    /* Phase 1: Stream live mic chunks while the bottom button is held */
    while (s_ptt_held) {
        int64_t elapsed_ms = (esp_timer_get_time() / 1000LL) - start_ms;
        if (elapsed_ms >= VOICE_MAX_LISTEN_MS) {
            break;
        }

        int got = audio_mic_read_mono(pcm_buf, s_chunk_samples);
        if (got < s_chunk_samples) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        for (int i = 0; i < s_chunk_samples; i++) {
            int a = pcm_buf[i] < 0 ? -pcm_buf[i] : pcm_buf[i];
            if (a > peak_abs) peak_abs = a;
        }
        float lvl = compute_rms_norm(pcm_buf, s_chunk_samples);
        if (lvl > max_rms) max_rms = lvl;
        s_mic_level = s_mic_level * 0.65f + lvl * 0.35f;
        chunks_fed++;

        esp_mn_state_t st = s_mn->detect(s_mn_data, pcm_buf);
        if (st == ESP_MN_STATE_DETECTED) {
            esp_mn_results_t *res = s_mn->get_results(s_mn_data);
            if (res && res->num > 0) {
                detected = true;
                detected_cmd = res->command_id[0];
                detected_prob = res->prob[0];
                strlcpy(detected_str, res->string, sizeof(detected_str));
                strlcpy(detected_raw, res->raw_string, sizeof(detected_raw));
                ESP_LOGI(TAG, "Detected (live): id=%d prob=%.2f str='%s' raw='%s'",
                         detected_cmd, detected_prob, detected_str, res->raw_string);
            }
            break;
        } else if (st == ESP_MN_STATE_TIMEOUT) {
            break;
        }
    }

    ESP_LOGI(TAG, "PTT phase1 end: chunks=%d peak=%d max_rms=%.2f detected=%d",
             chunks_fed, peak_abs, max_rms, (int)detected);

    /* Phase 2: Button released before instant trigger — feed short trailing silence so
     * MultiNet flushes the final word at the end of the user's utterance. */
    if (!detected) {
        s_state = VOICE_STATE_THINKING;
        memset(pcm_buf, 0, (size_t)s_chunk_samples * sizeof(int16_t));
        for (int i = 0; i < VOICE_TAIL_CHUNKS; i++) {
            esp_mn_state_t st = s_mn->detect(s_mn_data, pcm_buf);
            if ((i & 3) == 3) {
                vTaskDelay(1);
            }
            if (st == ESP_MN_STATE_DETECTED) {
                esp_mn_results_t *res = s_mn->get_results(s_mn_data);
                if (res && res->num > 0) {
                    detected = true;
                    detected_cmd = res->command_id[0];
                    detected_prob = res->prob[0];
                    strlcpy(detected_str, res->string, sizeof(detected_str));
                    strlcpy(detected_raw, res->raw_string, sizeof(detected_raw));
                    ESP_LOGI(TAG, "Detected (tail): id=%d prob=%.2f str='%s' raw='%s'",
                             detected_cmd, detected_prob, detected_str, res->raw_string);
                }
                break;
            }
            if (st == ESP_MN_STATE_TIMEOUT) {
                break;
            }
        }
        if (!detected) {
            esp_mn_results_t *res = s_mn->get_results(s_mn_data);
            if (res) {
                strlcpy(detected_raw, res->raw_string, sizeof(detected_raw));
                ESP_LOGI(TAG, "No exact FST match: state=%d num=%d raw='%s'",
                         (int)res->state, res->num, res->raw_string);
            }
        }
    }

    s_mic_level = 0.0f;
    s_ptt_held = false;
    audio_set_voice_duck(false);
    s_state = VOICE_STATE_IDLE;

    publish_result(detected, detected_cmd, detected_prob, detected_str, detected_raw);
}

static void voice_task(void *arg)
{
    (void)arg;

    /* Give Wi-Fi & NimBLE BLE controller ~200 ms to finish reserving internal DMA buffers */
    vTaskDelay(pdMS_TO_TICKS(200));

    if (!init_multinet()) {
        s_state = VOICE_STATE_UNAVAILABLE;
        vTaskDelete(NULL);
        return;
    }

    int16_t *pcm_buf = (int16_t *)heap_caps_calloc(
        (size_t)s_chunk_samples, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm_buf) {
        pcm_buf = (int16_t *)calloc((size_t)s_chunk_samples, sizeof(int16_t));
    }
    if (!pcm_buf) {
        ESP_LOGE(TAG, "Out of memory allocating PCM buffer");
        s_state = VOICE_STATE_UNAVAILABLE;
        vTaskDelete(NULL);
        return;
    }

    s_state = VOICE_STATE_IDLE;

    while (1) {
        /* Sleep at 0% CPU until bottom-button push-to-talk wakes us */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_ptt_held && s_state == VOICE_STATE_LISTENING) {
            run_ptt_session(pcm_buf);
        }
    }
}

void voice_init(void)
{
    if (s_task) return;
    if (!audio_mic_is_ready()) {
        ESP_LOGW(TAG, "ES7210 microphone not ready; voice disabled");
        s_state = VOICE_STATE_UNAVAILABLE;
        return;
    }

    /* Map the 'model' partition on the caller's internal-SRAM stack (~1 ms),
     * because esp_partition_mmap briefly freezes SPI cache and requires an internal stack. */
    s_models = esp_srmodel_init("model");
    if (!s_models) {
        ESP_LOGE(TAG, "Failed to map 'model' partition for esp-sr");
        s_state = VOICE_STATE_UNAVAILABLE;
        return;
    }

    s_res_lock = xSemaphoreCreateMutex();
    s_state = VOICE_STATE_LOADING;
    /* Run MultiNet loading + PTT inference on Core 0 with PSRAM stack so internal SRAM stays free */
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        voice_task, "bog_voice", 8192, NULL, 4, &s_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "PSRAM stack alloc failed for bog_voice; falling back to internal RAM");
        ok = xTaskCreatePinnedToCore(voice_task, "bog_voice", 6144, NULL, 4, &s_task, 0);
    }
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create bog_voice task");
        s_state = VOICE_STATE_UNAVAILABLE;
    }
}

voice_state_t voice_get_state(void)
{
    return s_state;
}

bool voice_is_ready(void)
{
    return s_state == VOICE_STATE_IDLE ||
           s_state == VOICE_STATE_LISTENING ||
           s_state == VOICE_STATE_THINKING;
}

bool voice_is_active(void)
{
    voice_state_t st = s_state;
    return st == VOICE_STATE_LISTENING || st == VOICE_STATE_THINKING;
}

float voice_get_level(void)
{
    return s_mic_level;
}

void voice_ptt_begin(void)
{
    if (s_state != VOICE_STATE_IDLE || !s_task) return;
    s_ptt_held = true;
    s_state = VOICE_STATE_LISTENING;
    xTaskNotifyGive(s_task);
}

void voice_ptt_end(void)
{
    s_ptt_held = false;
}

bool voice_poll_result(voice_result_t *out)
{
    if (!s_res_lock || !s_has_result) return false;
    bool got = false;
    if (xSemaphoreTake(s_res_lock, 0) == pdTRUE) {
        if (s_has_result) {
            if (out) *out = s_pending_result;
            s_has_result = false;
            got = true;
        }
        xSemaphoreGive(s_res_lock);
    }
    return got;
}
