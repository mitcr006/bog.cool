#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"

#include "core/display_hw.h"
#include "core/gfx.h"
#include "core/input.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/auth.h"
#include "core/nav.h"
#include "face/face_engine.h"
#include "audio/audio_engine.h"
#include "web/wifi_prov.h"
#include "web/ota_mgr.h"

static const char *TAG = "bog_main";

static uint16_t *s_fb[2] = { NULL, NULL };
static SemaphoreHandle_t s_blit_ready = NULL;
static SemaphoreHandle_t s_blit_done  = NULL;
static volatile int s_front_idx = 0;
static volatile int s_pending_brightness = -1;

void display_request_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_pending_brightness = pct;
}

/* Core 0 dedicated 80MHz QSPI DMA presenter: sole owner of SPI2_HOST! */
static void bog_present_task(void *arg)
{
    while (1) {
        if (xSemaphoreTake(s_blit_ready, pdMS_TO_TICKS(50)) == pdTRUE) {
            int pb = s_pending_brightness;
            if (pb >= 0) {
                s_pending_brightness = -1;
                display_hw_set_brightness(pb);
            }
            int idx = s_front_idx;
            display_hw_blit_full(s_fb[idx]);
            xSemaphoreGive(s_blit_done);
        } else {
            int pb = s_pending_brightness;
            if (pb >= 0) {
                s_pending_brightness = -1;
                display_hw_set_brightness(pb);
            }
        }
    }
}

/* Core 1 simulation + procedural vector renderer */
static void bog_render_task(void *arg)
{
    int back_idx = 1;
    int64_t last_us = esp_timer_get_time();
    int64_t fps_t0  = last_us;
    int fps_frames  = 0;
    bog_input_t input;

    while (1) {
        int64_t now = esp_timer_get_time();
        float dt = (float)(now - last_us) * 1e-6f;
        last_us = now;
        if (dt < 0.001f) dt = 0.001f;
        if (dt > 0.050f) dt = 0.050f;

        /* 1. Poll touch, IMU, BOOT, and power key */
        input_poll(dt, &input);

        /* 2. Update power / sleep / battery state */
        power_tick(dt, input.any_activity, input.face_down);

        const bog_power_status_t *pwr = power_get_status();
        if (pwr->sleep_state == PWR_DISPLAY_OFF) {
            vTaskDelay(pdMS_TO_TICKS(50));
            last_us = esp_timer_get_time();
            continue;
        }

        /* 3. Tick active mode (Face / Fidget / Settings / Wi-Fi / OTA) */
        nav_tick(dt, &input);

        /* 4. Render procedurally into PSRAM backbuffer while Core 0 DMAs previous frame */
        int64_t r0 = esp_timer_get_time();
        gfx_ctx_t g = {
            .fb = s_fb[back_idx],
            .offset_x = 0,
            .offset_y = 0,
        };
        nav_render(&g);
        int64_t r_us = esp_timer_get_time() - r0;

        /* 5. Wait for previous QSPI DMA to complete, swap buffers, trigger next full-frame DMA */
        xSemaphoreTake(s_blit_done, portMAX_DELAY);
        s_front_idx = back_idx;
        back_idx ^= 1;
        xSemaphoreGive(s_blit_ready);

        fps_frames++;
        if (now - fps_t0 >= 5000000) {
            float fps = (float)fps_frames / ((float)(now - fps_t0) * 1e-6f);
            ESP_LOGI(TAG, "Bog running: %.1f FPS (render=%.1f ms, TE=%lu) | mode=%d | batt=%d%% | wifi=%d",
                     fps, (float)r_us * 0.001f, (unsigned long)display_hw_get_te_count(),
                     (int)nav_get_mode(), pwr->battery_pct, wifi_is_connected() ? 1 : 0);
            fps_frames = 0;
            fps_t0 = now;
        }

        int64_t frame_us = esp_timer_get_time() - now;
        if (ota_mgr_is_active()) {
            vTaskDelay(pdMS_TO_TICKS(50));
        } else if (frame_us < 15500) {
            vTaskDelay(pdMS_TO_TICKS((15500 - frame_us) / 1000));
        } else {
            vTaskDelay(1);
        }
    }
}

void app_main(void)
{
    int64_t boot_t0 = esp_timer_get_time();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND ||
        ret == ESP_ERR_NVS_INVALID_STATE ||
        ret == ESP_ERR_NVS_CORRUPT_KEY_PART) {
        ESP_LOGW(TAG, "Resetting NVS (%s) for clean encrypted init", esp_err_to_name(ret));
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
#ifdef CONFIG_NVS_ENCRYPTION
    ESP_LOGI(TAG, "NVS initialized with hardware-backed AES-256-XTS encryption");
#else
    ESP_LOGW(TAG, "NVS initialized WITHOUT encryption");
#endif

    storage_init();
    auth_init();
    gfx_init();

    /* Two full-screen 466x466 RGB565 framebuffers in PSRAM */
    size_t fb_bytes = GFX_W * GFX_H * sizeof(uint16_t);
    s_fb[0] = heap_caps_calloc(1, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fb[1] = heap_caps_calloc(1, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb[0] || !s_fb[1]) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM double buffers!");
        return;
    }

    /* Bring up CO5300 at 80 MHz QSPI + GPIO13 TE + CST9217 touch (no LVGL white screen!) */
    ESP_ERROR_CHECK(display_hw_init());

    /* Render & blit initial Bog face BEFORE turning brightness on (zero flash, < 1.2s boot!) */
    face_init();
    face_set_expr(FACE_HAPPY, 1.4f);
    gfx_ctx_t init_g = { .fb = s_fb[0], .offset_x = 0, .offset_y = 0 };
    face_render(&init_g);
    display_hw_blit_full(s_fb[0]);
    display_hw_set_brightness(storage_get()->brightness);

    ESP_LOGI(TAG, "Face visible in %lld ms", (esp_timer_get_time() - boot_t0) / 1000);

    /* Bring up remaining hardware & subsystems */
    power_init();
    input_init();
    audio_init();
    audio_set_volume(storage_get()->volume);
    audio_set_muted(storage_get()->muted);
    haptics_init();
    nav_init();
    wifi_prov_init();
    ota_mgr_confirm_boot();

    audio_play_sfx(SFX_READY, 1.0f, 0.70f);

    s_blit_ready = xSemaphoreCreateBinary();
    s_blit_done  = xSemaphoreCreateBinary();
    xSemaphoreGive(s_blit_done);

    xTaskCreatePinnedToCore(bog_present_task, "bog_present", 4096, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(bog_render_task,  "bog_render",  8192, NULL, 5, NULL, 1);
}
