#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"

#include "core/display_hw.h"
#include "core/gfx.h"
#include "core/input.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/auth.h"
#include "core/nav.h"
#include "core/egg.h"
#include "face/face_engine.h"
#include "audio/audio_engine.h"
#include "voice/voice_engine.h"
#include "web/wifi_prov.h"
#include "web/ota_mgr.h"
#include "core/usb_cap.h"
#include "core/bogpass.h"
#include "core/boot_logo.h"

static const char *TAG = "bog_main";

static uint16_t *s_fb[2] = { NULL, NULL };
static SemaphoreHandle_t s_blit_ready = NULL;
static SemaphoreHandle_t s_blit_done  = NULL;
static SemaphoreHandle_t s_cap_req_mtx = NULL;
static SemaphoreHandle_t s_cap_lock    = NULL;
static SemaphoreHandle_t s_cap_done    = NULL;
static uint16_t *volatile s_cap_dst    = NULL;
static volatile int s_cap_dst_sz       = GFX_W;
static volatile int s_front_idx = 0;
static volatile int s_pending_brightness = -1;
static volatile float s_last_fps = 0.0f;
static volatile float s_last_render_ms = 0.0f;

void bog_get_perf_stats(float *out_fps, float *out_render_ms)
{
    if (out_fps) *out_fps = s_last_fps;
    if (out_render_ms) *out_render_ms = s_last_render_ms;
}

static int      s_mask_sz = 0;
static uint16_t s_mask_x0[GFX_H];
static uint16_t s_mask_x1[GFX_H];

static void ensure_circle_mask(int sz)
{
    if (s_mask_sz == sz) return;
    const float r  = 0.5f * (float)sz;
    const float r2 = r * r;
    for (int y = 0; y < sz; y++) {
        float dy = ((float)y + 0.5f) - r;
        float inside = r2 - dy * dy;
        if (inside <= 0.0f) {
            s_mask_x0[y] = (uint16_t)sz;
            s_mask_x1[y] = 0;
        } else {
            float dx = sqrtf(inside);
            int x0 = (int)ceilf(r - dx - 0.5f);
            int x1 = (int)floorf(r + dx - 0.5f);
            if (x0 < 0) x0 = 0;
            if (x1 >= sz) x1 = sz - 1;
            s_mask_x0[y] = (uint16_t)x0;
            s_mask_x1[y] = (uint16_t)x1;
        }
    }
    s_mask_sz = sz;
}

static void copy_or_downscale_fb(const uint16_t *src, uint16_t *dst, int dst_sz)
{
    ensure_circle_mask(dst_sz);

    if (dst_sz == GFX_W) {
        for (int y = 0; y < GFX_H; y++) {
            uint16_t *drow = dst + (size_t)y * GFX_W;
            int x0 = s_mask_x0[y];
            int x1 = s_mask_x1[y];
            if (x0 > x1) {
                memset(drow, 0, (size_t)GFX_W * sizeof(uint16_t));
                continue;
            }
            if (x0 > 0) memset(drow, 0, (size_t)x0 * sizeof(uint16_t));
            const uint16_t *srow = src + (size_t)y * GFX_W;
            memcpy(drow + x0, srow + x0, (size_t)(x1 - x0 + 1) * sizeof(uint16_t));
            if (x1 + 1 < GFX_W) memset(drow + x1 + 1, 0, (size_t)(GFX_W - 1 - x1) * sizeof(uint16_t));
        }
        return;
    }

    uint32_t step = ((uint32_t)GFX_W << 16) / (uint32_t)dst_sz;
    uint32_t sy_fp = step >> 1;
    for (int y = 0; y < dst_sz; y++) {
        uint16_t *drow = dst + (size_t)y * (size_t)dst_sz;
        int sy = (int)(sy_fp >> 16);
        if (sy >= GFX_H) sy = GFX_H - 1;
        sy_fp += step;

        int x0 = s_mask_x0[y];
        int x1 = s_mask_x1[y];
        if (x0 > x1) {
            memset(drow, 0, (size_t)dst_sz * sizeof(uint16_t));
            continue;
        }
        if (x0 > 0) memset(drow, 0, (size_t)x0 * sizeof(uint16_t));
        const uint16_t *srow = src + (size_t)sy * GFX_W;
        uint32_t sx_fp = (step >> 1) + (uint32_t)x0 * step;
        for (int x = x0; x <= x1; x++) {
            drow[x] = srow[sx_fp >> 16];
            sx_fp += step;
        }
        if (x1 + 1 < dst_sz) memset(drow + x1 + 1, 0, (size_t)(dst_sz - 1 - x1) * sizeof(uint16_t));
    }
}

bool bog_capture_frame_rgb565_scaled(uint16_t *dst_rgb565, int dst_sz, uint32_t timeout_ms)
{
    if (!dst_rgb565 || dst_sz <= 0 || dst_sz > GFX_W ||
        !s_fb[0] || !s_fb[1] || !s_cap_req_mtx || !s_cap_lock || !s_cap_done) {
        return false;
    }
    if (xSemaphoreTake(s_cap_req_mtx, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }

    bool captured = false;
    const bog_power_status_t *pwr = power_get_status();
    if (pwr->sleep_state == PWR_DISPLAY_OFF) {
        copy_or_downscale_fb(s_fb[s_front_idx], dst_rgb565, dst_sz);
        captured = true;
    } else {
        xSemaphoreTake(s_cap_done, 0); /* drain any stale token */
        if (xSemaphoreTake(s_cap_lock, pdMS_TO_TICKS(30)) == pdTRUE) {
            s_cap_dst = dst_rgb565;
            s_cap_dst_sz = dst_sz;
            xSemaphoreGive(s_cap_lock);

            if (xSemaphoreTake(s_cap_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
                captured = true;
            }
            if (xSemaphoreTake(s_cap_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (!captured && s_cap_dst != NULL) {
                    copy_or_downscale_fb(s_fb[s_front_idx], dst_rgb565, dst_sz);
                    captured = true;
                }
                s_cap_dst = NULL;
                xSemaphoreGive(s_cap_lock);
            }
        }
    }

    xSemaphoreGive(s_cap_req_mtx);
    return captured;
}

bool bog_capture_frame_rgb565(uint16_t *dst_rgb565, uint32_t timeout_ms)
{
    return bog_capture_frame_rgb565_scaled(dst_rgb565, GFX_W, timeout_ms);
}

void display_request_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_pending_brightness = pct;
}

/* Core 1 high-priority 80MHz QSPI DMA presenter: isolated from Core 0 Wi-Fi/BLE/httpd, sole owner of SPI2_HOST */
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
    uint32_t prev_te_count = display_hw_get_te_count();
    uint32_t prev_te_timeouts = display_hw_get_te_timeout_count();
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
            vTaskDelay(pdMS_TO_TICKS(15));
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

        /* 4b. Tear-free snapshot hook (zero overhead when idle) */
        if (s_cap_dst != NULL && xSemaphoreTake(s_cap_lock, 0) == pdTRUE) {
            if (s_cap_dst != NULL) {
                copy_or_downscale_fb(s_fb[back_idx], s_cap_dst, s_cap_dst_sz);
                s_cap_dst = NULL;
                xSemaphoreGive(s_cap_done);
            }
            xSemaphoreGive(s_cap_lock);
        }

        /* 5. Wait for previous QSPI DMA to complete, swap buffers, trigger next full-frame DMA */
        xSemaphoreTake(s_blit_done, portMAX_DELAY);
        s_front_idx = back_idx;
        back_idx ^= 1;
        xSemaphoreGive(s_blit_ready);

        fps_frames++;
        s_last_render_ms = (float)r_us * 0.001f;
        if (now - fps_t0 >= 2000000) {
            float win_s = (float)(now - fps_t0) * 1e-6f;
            float fps = (float)fps_frames / win_s;
            s_last_fps = fps;
            display_hw_diag_t diag;
            display_hw_consume_diag(&diag);
            float te_hz = (float)(diag.te_count - prev_te_count) / win_s;
            uint32_t te_to_delta = diag.te_timeouts - prev_te_timeouts;
            float te_to_rate = (float)te_to_delta / win_s;
            prev_te_count = diag.te_count;
            prev_te_timeouts = diag.te_timeouts;
            float blit_min_ms = (float)diag.blit_min_us * 0.001f;
            float blit_avg_ms = (diag.blit_count > 0) ? ((float)(diag.blit_sum_us / diag.blit_count) * 0.001f) : 0.0f;
            float blit_max_ms = (float)diag.blit_max_us * 0.001f;
            float wait_avg_ms = (diag.blit_count > 0) ? ((float)(diag.wait_sum_us / diag.blit_count) * 0.001f) : 0.0f;
            float wait_max_ms = (float)diag.wait_max_us * 0.001f;
            ESP_LOGI(TAG, "Bog running: %.1f FPS (render=%.1f ms, TE=%.1f Hz cnt=%lu to=%lu [%.2f/s], blit=%.1f/%.1f/%.1f ms, wait=%.1f/%.1f ms) | mode=%d | id=%d | dram=%u | psram=%u",
                     fps, (float)r_us * 0.001f,
                     te_hz, (unsigned long)diag.te_count, (unsigned long)diag.te_timeouts, te_to_rate,
                     blit_min_ms, blit_avg_ms, blit_max_ms,
                     wait_avg_ms, wait_max_ms,
                     (int)nav_get_mode(), nav_get_current_id(),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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

static void render_boot_logo(uint16_t *fb)
{
    memset(fb, 0, (size_t)GFX_W * GFX_H * sizeof(uint16_t));
    const int ox = (GFX_W - BOOT_LOGO_W) / 2;
    const int oy = (GFX_H - BOOT_LOGO_H) / 2 - 4;
    const uint8_t gr = (BOOT_LOGO_GREEN_HEX >> 16) & 0xFF;
    const uint8_t gg = (BOOT_LOGO_GREEN_HEX >> 8) & 0xFF;
    const uint8_t gb = BOOT_LOGO_GREEN_HEX & 0xFF;

    for (int y = 0; y < BOOT_LOGO_H; y++) {
        uint16_t *dst = fb + (size_t)(oy + y) * GFX_W + ox;
        const uint8_t *src = s_boot_logo_data + (size_t)y * BOOT_LOGO_W;
        for (int x = 0; x < BOOT_LOGO_W; x++) {
            uint8_t v = src[x];
            uint8_t a = v & 0x7F;
            if (a == 0) continue;
            if (v & 0x80) {
                dst[x] = gfx_rgb((uint8_t)((gr * a) / 127),
                                 (uint8_t)((gg * a) / 127),
                                 (uint8_t)((gb * a) / 127));
            } else {
                uint8_t c = (uint8_t)((255 * a) / 127);
                dst[x] = gfx_rgb(c, c, c);
            }
        }
    }

    /* Small subtle firmware version tag centered near bottom of bezel */
    const esp_app_desc_t *app = esp_app_get_description();
    char ver_str[40];
    if (app && app->version[0]) {
        if (app->version[0] == 'V' || app->version[0] == 'v') {
            snprintf(ver_str, sizeof(ver_str), "%.31s", app->version);
        } else {
            snprintf(ver_str, sizeof(ver_str), "V%.31s", app->version);
        }
    } else {
        snprintf(ver_str, sizeof(ver_str), "V1.2.0");
    }
    gfx_ctx_t g = { .fb = fb, .offset_x = 0, .offset_y = 0 };
    int scale = 2;
    int tw = (int)strlen(ver_str) * 6 * scale - scale;
    gfx_draw_text(&g, GFX_CX - tw / 2, 396, ver_str, scale, gfx_hex(0x64748B));
}

static void ramp_brightness(int from_pct, int to_pct, int steps, int step_ms)
{
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float e = t * t * (3.0f - 2.0f * t);
        int b = (int)lroundf((float)from_pct + (float)(to_pct - from_pct) * e);
        display_hw_set_brightness(b);
        vTaskDelay(pdMS_TO_TICKS(step_ms));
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

    /* Show crisp 'bog.' boot logo immediately while brightness ramps smoothly from 0 */
    int target_bright = storage_get()->brightness;
    render_boot_logo(s_fb[0]);
    display_hw_blit_full(s_fb[0]);
    ramp_brightness(0, target_bright, 18, 20);
    int64_t logo_shown_us = esp_timer_get_time();
    ESP_LOGI(TAG, "Boot logo visible in %lld ms", (logo_shown_us - boot_t0) / 1000);

    /* Bring up remaining hardware & subsystems while the boot logo is on screen */
    face_init();
    power_init();
    input_init();
    audio_init();
    audio_set_volume(storage_get()->volume);
    audio_set_muted(storage_get()->muted);
    haptics_init();
    nav_init();
    wifi_prov_init();
    bogpass_init();
    ota_mgr_confirm_boot();

    /* Keep boot logo up for ~3.5 s total (artificial splash hold including init time) */
    const int64_t hold_us = 3500000LL;
    int64_t elapsed_us = esp_timer_get_time() - logo_shown_us;
    if (elapsed_us < hold_us) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)((hold_us - elapsed_us) / 1000LL)));
    }

    /* Smooth fade out -> swap to Egg (first boot) or happy Bog face -> fade in */
    ramp_brightness(target_bright, 0, 14, 20);
    gfx_ctx_t init_g = { .fb = s_fb[0], .offset_x = 0, .offset_y = 0 };
    if (!storage_get()->hatched) {
        egg_render(&init_g);
        display_hw_blit_full(s_fb[0]);
        ramp_brightness(0, target_bright, 12, 18);
        ESP_LOGI(TAG, "Egg screen visible in %lld ms", (esp_timer_get_time() - boot_t0) / 1000);
    } else {
        face_set_expr(FACE_HAPPY, 1.4f);
        face_render(&init_g);
        display_hw_blit_full(s_fb[0]);
        if (storage_get()->boot_sound_enabled) {
            audio_play_personality_chime(storage_get()->personality, false);
        }
        ramp_brightness(0, target_bright, 12, 18);
        ESP_LOGI(TAG, "Face visible in %lld ms (personality=%u)",
                 (esp_timer_get_time() - boot_t0) / 1000,
                 (unsigned)storage_get()->personality);
    }

    s_blit_ready  = xSemaphoreCreateBinary();
    s_blit_done   = xSemaphoreCreateBinary();
    s_cap_req_mtx = xSemaphoreCreateMutex();
    s_cap_lock    = xSemaphoreCreateMutex();
    s_cap_done    = xSemaphoreCreateBinary();
    xSemaphoreGive(s_blit_done);

    BaseType_t ok_p = xTaskCreatePinnedToCore(bog_present_task, "bog_present", 4096, NULL, 7, NULL, 1);
    BaseType_t ok_r = xTaskCreatePinnedToCore(bog_render_task,  "bog_render",  8192, NULL, 5, NULL, 1);
    ESP_LOGI(TAG, "UI tasks started (present=%d render=%d, int=%u KB, psram=%u KB)",
             (int)ok_p, (int)ok_r,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    /* Load on-device voice model in PSRAM after UI, Wi-Fi, and BLE have reserved internal SRAM */
    voice_init();
}
