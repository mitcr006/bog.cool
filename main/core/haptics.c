#include "core/haptics.h"
#include "core/storage.h"
#include "core/power.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <string.h>
#include <strings.h>

#define HAPTICS_GPIO          GPIO_NUM_17
#define HAPTICS_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define HAPTICS_LEDC_TIMER    LEDC_TIMER_0
#define HAPTICS_LEDC_CHANNEL  LEDC_CHANNEL_0
#define HAPTICS_LEDC_RES      LEDC_TIMER_8_BIT
#define HAPTICS_PWM_FREQ_HZ   20000
#define HAPTICS_QUEUE_DEPTH   8
#define HAPTICS_MAX_ON_MS     500
#define HAPTICS_FAILSAFE_US   600000ULL
#define HAPTICS_CHG_CAP_PCT   70.0f
#define HAPTICS_SLICE_MS      5

static const char *TAG = "bog_hap";

typedef struct {
    HapticEffect effect;
    float scale;
} haptic_req_t;

typedef struct {
    uint16_t ms;
    float duty_pct; /* 0..100 */
} haptic_step_t;

static volatile bool s_enabled = false;
static volatile uint8_t s_intensity = 80;
static volatile bool s_cancel = false;
static bool s_ledc_inited = false;
static bool s_task_inited = false;
static QueueHandle_t s_queue = NULL;
static esp_timer_handle_t s_failsafe = NULL;
static int64_t s_on_start_us = 0;

static const char *const s_names[HAPTIC_COUNT] = {
    [HAPTIC_NONE]      = "none",
    [HAPTIC_TICK]      = "tick",
    [HAPTIC_CLICK]     = "click",
    [HAPTIC_CLACK]     = "clack",
    [HAPTIC_POP]       = "pop",
    [HAPTIC_DOUBLE]    = "double",
    [HAPTIC_SUCCESS]   = "success",
    [HAPTIC_ERROR]     = "error",
    [HAPTIC_ALARM]     = "alarm",
    [HAPTIC_HEARTBEAT] = "heartbeat",
};

static bool is_low_batt_lockout(const bog_power_status_t *pwr)
{
    return pwr->battery_present && !pwr->charging &&
           pwr->battery_pct >= 0 && pwr->battery_pct < 10;
}

static bool haptics_blocked(void)
{
    if (!s_enabled || s_intensity == 0) return true;
    const bog_power_status_t *pwr = power_get_status();
    if (pwr->sleep_state == PWR_DISPLAY_OFF) return true;
    if (is_low_batt_lockout(pwr)) return true;
    return false;
}

static void hw_force_zero(void)
{
    if (s_ledc_inited) {
        ledc_set_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL, 0);
        ledc_update_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL);
    }
    s_on_start_us = 0;
    if (s_failsafe) {
        esp_timer_stop(s_failsafe);
    }
}

static void failsafe_cb(void *arg)
{
    (void)arg;
    s_cancel = true;
    if (s_ledc_inited) {
        ledc_set_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL, 0);
        ledc_update_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL);
    }
    s_on_start_us = 0;
    ESP_LOGW(TAG, "600 ms failsafe tripped — motor cut to 0");
}

static void set_motor_pct(float pct, float scale)
{
    if (!s_ledc_inited) return;

    float out_pct = pct * scale * ((float)s_intensity * 0.01f);
    if (out_pct < 0.0f) out_pct = 0.0f;
    if (out_pct > 100.0f) out_pct = 100.0f;

    /* Cap duty at 70% during USB-C charging for rail headroom */
    if (power_get_status()->charging && out_pct > HAPTICS_CHG_CAP_PCT) {
        out_pct = HAPTICS_CHG_CAP_PCT;
    }

    uint32_t duty = (uint32_t)(out_pct * 2.55f + 0.5f);
    if (duty > 255) duty = 255;

    if (duty == 0) {
        hw_force_zero();
        return;
    }

    /* Enforce 500 ms max continuous motor-on time */
    int64_t now = esp_timer_get_time();
    if (s_on_start_us == 0) {
        s_on_start_us = now;
        if (s_failsafe) {
            esp_timer_stop(s_failsafe);
            esp_timer_start_once(s_failsafe, HAPTICS_FAILSAFE_US);
        }
    } else if ((now - s_on_start_us) >= (int64_t)HAPTICS_MAX_ON_MS * 1000LL) {
        hw_force_zero();
        return;
    }

    ledc_set_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL, duty);
    ledc_update_duty(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL);
}

static bool play_steps(const haptic_step_t *steps, int n, float scale)
{
    for (int i = 0; i < n; i++) {
        int rem = (int)steps[i].ms;
        float d = steps[i].duty_pct;
        while (rem > 0) {
            if (s_cancel || haptics_blocked()) {
                hw_force_zero();
                return false;
            }
            set_motor_pct(d, scale);
            int wait_ms = (rem > HAPTICS_SLICE_MS) ? HAPTICS_SLICE_MS : rem;
            vTaskDelay(pdMS_TO_TICKS(wait_ms));
            rem -= wait_ms;
        }
    }
    hw_force_zero();
    return true;
}

static void play_effect(HapticEffect e, float scale)
{
    static const haptic_step_t st_tick[]      = { { 12, 45.0f } };
    static const haptic_step_t st_click[]     = { { 25, 75.0f } };
    static const haptic_step_t st_clack[]     = { { 18, 90.0f } };
    static const haptic_step_t st_pop[]       = {
        { 5, 15.0f }, { 5, 30.0f }, { 5, 45.0f },
        { 5, 60.0f }, { 5, 75.0f }, { 5, 85.0f }
    };
    static const haptic_step_t st_double[]    = { { 25, 80.0f }, { 70, 0.0f }, { 25, 80.0f } };
    static const haptic_step_t st_success[]   = {
        { 35, 40.0f }, { 40, 0.0f },
        { 40, 65.0f }, { 40, 0.0f },
        { 55, 90.0f }
    };
    static const haptic_step_t st_error[]     = { { 40, 65.0f }, { 40, 58.0f }, { 40, 50.0f } };
    static const haptic_step_t st_heartbeat[] = { { 45, 35.0f }, { 90, 0.0f }, { 65, 30.0f } };
    static const haptic_step_t st_gap150[]    = { { 150, 0.0f } };

    switch (e) {
    case HAPTIC_TICK:      play_steps(st_tick, 1, scale); break;
    case HAPTIC_CLICK:     play_steps(st_click, 1, scale); break;
    case HAPTIC_CLACK:     play_steps(st_clack, 1, scale); break;
    case HAPTIC_POP:       play_steps(st_pop, 6, scale); break;
    case HAPTIC_DOUBLE:    play_steps(st_double, 3, scale); break;
    case HAPTIC_SUCCESS:   play_steps(st_success, 5, scale); break;
    case HAPTIC_ERROR:     play_steps(st_error, 3, scale); break;
    case HAPTIC_HEARTBEAT: play_steps(st_heartbeat, 3, scale); break;
    case HAPTIC_ALARM:
        for (int r = 0; r < 3; r++) {
            if (!play_steps(st_success, 5, scale)) break;
            if (r < 2 && !play_steps(st_gap150, 1, scale)) break;
        }
        break;
    default:
        break;
    }
    hw_force_zero();
}

static void haptics_task(void *arg)
{
    (void)arg;
    haptic_req_t req;
    while (1) {
        if (xQueueReceive(s_queue, &req, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (s_cancel || haptics_blocked()) {
                hw_force_zero();
                s_cancel = false;
                continue;
            }
            s_cancel = false;
            play_effect(req.effect, req.scale);
        } else {
            /* Safety idle guard */
            if (s_on_start_us != 0) hw_force_zero();
        }
    }
}

static void ensure_hw_ready(void)
{
    if (!s_ledc_inited) {
        ledc_timer_config_t tcfg = {
            .speed_mode      = HAPTICS_LEDC_MODE,
            .duty_resolution = HAPTICS_LEDC_RES,
            .timer_num       = HAPTICS_LEDC_TIMER,
            .freq_hz         = HAPTICS_PWM_FREQ_HZ,
            .clk_cfg         = LEDC_AUTO_CLK,
        };
        if (ledc_timer_config(&tcfg) != ESP_OK) {
            ESP_LOGE(TAG, "LEDC timer config failed");
            return;
        }

        ledc_channel_config_t ccfg = {
            .gpio_num   = HAPTICS_GPIO,
            .speed_mode = HAPTICS_LEDC_MODE,
            .channel    = HAPTICS_LEDC_CHANNEL,
            .intr_type  = LEDC_INTR_DISABLE,
            .timer_sel  = HAPTICS_LEDC_TIMER,
            .duty       = 0,
            .hpoint     = 0,
        };
        if (ledc_channel_config(&ccfg) != ESP_OK) {
            ESP_LOGE(TAG, "LEDC channel config failed");
            return;
        }
        s_ledc_inited = true;
        ESP_LOGI(TAG, "LEDC ready on GPIO%d @ %d Hz (8-bit)", (int)HAPTICS_GPIO, HAPTICS_PWM_FREQ_HZ);
    }

    if (!s_failsafe) {
        esp_timer_create_args_t args = {
            .callback = failsafe_cb,
            .name = "bog_hap_fs",
        };
        esp_timer_create(&args, &s_failsafe);
    }

    if (!s_task_inited) {
        s_queue = xQueueCreate(HAPTICS_QUEUE_DEPTH, sizeof(haptic_req_t));
        if (s_queue && xTaskCreatePinnedToCore(haptics_task, "bog_hap", 3072, NULL, 4, NULL, 0) == pdPASS) {
            s_task_inited = true;
        } else {
            ESP_LOGE(TAG, "Failed to start haptics task");
        }
    }
}

void haptics_init(void)
{
    const bog_config_t *cfg = storage_get();
    s_intensity = (cfg->haptics_intensity <= 100) ? cfg->haptics_intensity : 80;
    s_enabled = cfg->haptics_enabled;

    if (!s_enabled) {
        /* Default OFF: do NOT initialize LEDC or touch GPIO17 at all */
        ESP_LOGI(TAG, "Haptics disabled (GPIO17 untouched, intensity=%u%%)", s_intensity);
        return;
    }

    ensure_hw_ready();
}

bool haptics_is_fitted(void)
{
#ifdef CONFIG_BOG_PULSE_HARDWARE
    return true;
#else
    return false;
#endif
}

bool haptics_available(void)
{
    return s_enabled;
}

void haptics_play_test_click(void)
{
    if (!haptics_is_fitted() && !s_enabled) return;
    ensure_hw_ready();
    bool was_enabled = s_enabled;
    s_enabled = true;
    haptics_play(HAPTIC_CLICK);
    if (!was_enabled) {
        /* Leave user toggle state intact if they only tapped "Try it" before toggling on */
        vTaskDelay(pdMS_TO_TICKS(45));
        s_enabled = false;
    }
}

void haptics_play_scaled(HapticEffect e, float scale)
{
    if (!s_enabled || !s_task_inited || !s_queue) return;
    if (e <= HAPTIC_NONE || e >= HAPTIC_COUNT) return;
    if (haptics_blocked()) return;
    if (scale < 0.15f) scale = 0.15f;
    if (scale > 1.0f)  scale = 1.0f;

    s_cancel = false;
    haptic_req_t req = { .effect = e, .scale = scale };
    /* Non-blocking: drop if queue is full */
    (void)xQueueSend(s_queue, &req, 0);
}

void haptics_play(HapticEffect e)
{
    haptics_play_scaled(e, 1.0f);
}

void haptics_stop(void)
{
    s_cancel = true;
    if (s_queue) {
        xQueueReset(s_queue);
    }
    hw_force_zero();
}

void haptics_set_intensity(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_intensity = pct;
    storage_set_haptics(s_enabled, s_intensity);
}

void haptics_set_enabled(bool enabled, bool play_test_click)
{
    bool was_on = s_enabled;
    s_enabled = enabled;
    storage_set_haptics(s_enabled, s_intensity);

    if (enabled) {
        ensure_hw_ready();
        if (play_test_click && !was_on) {
            haptics_play(HAPTIC_CLICK);
        }
    } else {
        haptics_stop();
        if (s_ledc_inited) {
            ledc_stop(HAPTICS_LEDC_MODE, HAPTICS_LEDC_CHANNEL, 0);
        }
    }
}

HapticEffect haptics_effect_from_name(const char *name)
{
    if (!name || name[0] == '\0') return HAPTIC_NONE;
    for (int i = 0; i < HAPTIC_COUNT; i++) {
        if (strcasecmp(name, s_names[i]) == 0) {
            return (HapticEffect)i;
        }
    }
    return HAPTIC_NONE;
}

const char *haptics_effect_name(HapticEffect e)
{
    if (e < HAPTIC_NONE || e >= HAPTIC_COUNT) return "none";
    return s_names[e];
}
