#include "web/ota_mgr.h"
#include "web/wifi_prov.h"
#include "core/nav.h"
#include "core/power.h"
#include "core/storage.h"
#include "audio/audio_engine.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_secure_boot.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "bog_ota";

static volatile bool s_active = false;
static volatile int  s_pct = 0;
static char s_status[32] = "READY";
static char s_error[96]  = "";
static char s_url[512]   = "";
static esp_timer_handle_t s_reboot_timer = NULL;

static void reboot_timer_cb(void *arg)
{
    (void)arg;
    storage_flush_stats();
    ESP_LOGI(TAG, "Rebooting into updated firmware...");
    esp_restart();
}

void ota_mgr_confirm_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *desc = esp_app_get_description();
    if (running) {
        esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
        if (esp_ota_get_state_partition(running, &st) == ESP_OK &&
            st == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
            ESP_LOGI(TAG, "OTA boot confirmed valid on %s (err=%s)",
                     running->label, esp_err_to_name(err));
        }
        ESP_LOGI(TAG, "Running slot=%s ver=%s built=%s %s",
                 running->label,
                 desc ? desc->version : "?",
                 desc ? desc->date : "?",
                 desc ? desc->time : "?");
    }
}

void ota_mgr_get_info(char *slot_buf, size_t slot_len,
                      char *ver_buf, size_t ver_len,
                      char *build_buf, size_t build_len)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *desc = esp_app_get_description();
    if (slot_buf && slot_len > 0) {
        strlcpy(slot_buf, running ? running->label : "unknown", slot_len);
    }
    if (ver_buf && ver_len > 0) {
        strlcpy(ver_buf, (desc && desc->version[0]) ? desc->version : "1.0", ver_len);
    }
    if (build_buf && build_len > 0) {
        if (desc) snprintf(build_buf, build_len, "%s %s", desc->date, desc->time);
        else strlcpy(build_buf, "unknown", build_len);
    }
}

bool ota_mgr_is_active(void)        { return s_active; }
int  ota_mgr_get_progress(void)     { return s_pct; }
const char *ota_mgr_get_status(void){ return s_status; }
const char *ota_mgr_get_error(void) { return s_error; }

void ota_mgr_begin_ui(const char *status)
{
    s_error[0] = '\0';
    s_pct = 0;
    strlcpy(s_status, status ? status : "FLASHING...", sizeof(s_status));
    s_active = true;
    power_wake_now();
    nav_request_ota_screen();
}

void ota_mgr_update_ui(int pct, const char *status)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_pct = pct;
    if (status) strlcpy(s_status, status, sizeof(s_status));
    power_wake_now();
}

void ota_mgr_fail_ui(const char *err_msg)
{
    strlcpy(s_error, err_msg ? err_msg : "Update failed", sizeof(s_error));
    strlcpy(s_status, "UPDATE FAILED", sizeof(s_status));
    s_active = false;
    audio_play_sfx(SFX_ERROR, 1.0f, 0.75f);
    ESP_LOGE(TAG, "OTA failed: %s", s_error);
}

void ota_mgr_schedule_reboot(uint32_t delay_ms)
{
    if (!s_reboot_timer) {
        esp_timer_create_args_t args = {
            .callback = reboot_timer_cb,
            .name = "bog_ota_reboot",
        };
        if (esp_timer_create(&args, &s_reboot_timer) != ESP_OK) {
            esp_restart();
            return;
        }
    }
    esp_timer_stop(s_reboot_timer);
    esp_timer_start_once(s_reboot_timer, (uint64_t)delay_ms * 1000ULL);
}

static void ota_url_task(void *arg)
{
    (void)arg;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        ota_mgr_fail_ui("No OTA partition available");
        vTaskDelete(NULL);
        return;
    }

    esp_http_client_config_t hcfg = {
        .url = s_url,
        .timeout_ms = 15000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (!client) {
        ota_mgr_fail_ui("HTTP client init failed");
        vTaskDelete(NULL);
        return;
    }

    int64_t content_len = -1;
    int status_code = 0;
    bool opened = false;
    for (int hop = 0; hop <= 5; hop++) {
        if (esp_http_client_open(client, 0) != ESP_OK) {
            esp_http_client_cleanup(client);
            ota_mgr_fail_ui("Could not connect to URL");
            vTaskDelete(NULL);
            return;
        }
        content_len = esp_http_client_fetch_headers(client);
        status_code = esp_http_client_get_status_code(client);
        if (status_code == 301 || status_code == 302 || status_code == 303 ||
            status_code == 307 || status_code == 308) {
            if (hop == 5 || esp_http_client_set_redirection(client) != ESP_OK) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                ota_mgr_fail_ui("Too many redirects");
                vTaskDelete(NULL);
                return;
            }
            esp_http_client_close(client);
            continue;
        }
        opened = true;
        break;
    }
    if (!opened || status_code < 200 || status_code >= 300) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Server returned HTTP %d", status_code);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ota_mgr_fail_ui(msg);
        vTaskDelete(NULL);
        return;
    }
    if (content_len > 0 && (size_t)content_len > part->size) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ota_mgr_fail_ui("Firmware larger than OTA slot");
        vTaskDelete(NULL);
        return;
    }

    uint8_t *buf = malloc(4096);
    if (!buf) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ota_mgr_fail_ui("Out of memory");
        vTaskDelete(NULL);
        return;
    }

    esp_ota_handle_t ota_h = 0;
    bool begun = false;
    size_t written = 0;
    int chunks = 0;
    bool ok = true;

    while (1) {
        int r = esp_http_client_read(client, (char *)buf, 4096);
        if (r < 0) {
            ota_mgr_fail_ui("Download read error");
            ok = false;
            break;
        }
        if (r == 0) break;

        if (!begun) {
            if (buf[0] != 0xE9) {
                ota_mgr_fail_ui("Invalid firmware (bad magic byte)");
                ok = false;
                break;
            }
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota_h) != ESP_OK) {
                ota_mgr_fail_ui("esp_ota_begin failed");
                ok = false;
                break;
            }
            begun = true;
        }

        if (esp_ota_write(ota_h, buf, (size_t)r) != ESP_OK) {
            ota_mgr_fail_ui("Flash write failed");
            ok = false;
            break;
        }
        written += (size_t)r;
        chunks++;

        int pct = (content_len > 0) ? (int)((written * 98ULL) / (uint64_t)content_len) : (int)((written / 12000U) % 95);
        ota_mgr_update_ui(pct, "DOWNLOADING...");
        if ((chunks & 7) == 0) vTaskDelay(1);
    }

    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!ok || !begun || written == 0) {
        if (begun) esp_ota_abort(ota_h);
        if (ok) ota_mgr_fail_ui("Empty firmware file");
        vTaskDelete(NULL);
        return;
    }

    ota_mgr_update_ui(99, "VERIFYING...");
    if (esp_ota_end(ota_h) != ESP_OK) {
        ota_mgr_fail_ui("Firmware verification failed");
        vTaskDelete(NULL);
        return;
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        ota_mgr_fail_ui("Failed to set boot slot");
        vTaskDelete(NULL);
        return;
    }

    ota_mgr_update_ui(100, "REBOOTING!");
    audio_play_sfx(SFX_SUCCESS, 1.05f, 0.80f);
    ESP_LOGI(TAG, "URL OTA complete (%u bytes -> %s)", (unsigned)written, part->label);
    ota_mgr_schedule_reboot(900);
    vTaskDelete(NULL);
}

esp_err_t ota_mgr_start_url(const char *url)
{
    if (s_active) return ESP_ERR_INVALID_STATE;
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (esp_secure_boot_enabled() && strncmp(url, "https://", 8) != 0) {
        ESP_LOGW(TAG, "Rejecting non-HTTPS OTA URL on Secure Boot unit");
        return ESP_ERR_INVALID_ARG;
    }
    char fqdn[32];
    wifi_get_fqdn(fqdn, sizeof(fqdn));
    if (strstr(url, "/api/ota") != NULL ||
        strstr(url, "bog.local") != NULL ||
        strstr(url, fqdn) != NULL ||
        strstr(url, "bog.fidget") != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(s_url, url, sizeof(s_url));
    ota_mgr_begin_ui("CONNECTING...");
    BaseType_t ok = xTaskCreatePinnedToCore(ota_url_task, "bog_ota_url", 8192, NULL, 4, NULL, 0);
    if (ok != pdPASS) {
        ota_mgr_fail_ui("Could not start OTA task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
