#include "web/wifi_prov.h"
#include "web/web_server.h"
#include "web/dns_portal.h"
#include "core/storage.h"
#include "core/power.h"
#include "core/nav.h"
#include "core/usb_cap.h"
#include "core/bogpass.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_sntp.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STA_RETRIES 4

static const char *TAG = "bog_wifi";

static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif  = NULL;
static esp_timer_handle_t s_ap_off_timer = NULL;

static bool s_wifi_inited = false;
static bool s_wifi_started = false;
static bool s_mdns_inited = false;
static bool s_sntp_inited = false;

static volatile bool s_connected = false;
static volatile bool s_ap_active = false;
static volatile bool s_scanning  = false;
static volatile bool s_allow_reconnect = false;
static volatile int  s_retry_count = 0;

static volatile wifi_prov_status_t s_prov_status = WIFI_PROV_IDLE;
static char s_prov_err[64] = "";
static char s_ip_str[20] = "0.0.0.0";
static char s_dev_id[24] = "bog-unknown";
static char s_ap_pass[16] = "";

static void generate_ap_pass(void)
{
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; /* 32 unambiguous chars */
    char tmp[10];
    int pos = 0;
    for (int i = 0; i < 8; i++) {
        if (i == 4) tmp[pos++] = '-';
        tmp[pos++] = alphabet[esp_random() & 31U];
    }
    tmp[pos] = '\0';
    strlcpy(s_ap_pass, tmp, sizeof(s_ap_pass));
}

static void on_sntp_sync(struct timeval *tv)
{
    (void)tv;
    power_sync_rtc_from_system();
    ESP_LOGI(TAG, "SNTP time synced");
}

static void ensure_sntp_init(void)
{
    if (s_sntp_inited) return;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(on_sntp_sync);
    esp_sntp_init();
    s_sntp_inited = true;
}

static void ensure_mdns_init(void)
{
    if (s_mdns_inited) return;
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed");
        return;
    }
    mdns_hostname_set(BOG_MDNS_HOST);
    mdns_instance_name_set("Bog Studio");
    mdns_txt_item_t txt[] = {
        { "device", s_dev_id },
        { "path",   "/" },
    };
    mdns_service_add("Bog Studio", "_http", "_tcp", 80, txt, sizeof(txt) / sizeof(txt[0]));
    s_mdns_inited = true;
    ESP_LOGI(TAG, "mDNS active: http://%s.local/", BOG_MDNS_HOST);
}

static void ap_off_timer_cb(void *arg)
{
    (void)arg;
    if (s_connected && s_ap_active) {
        ESP_LOGI(TAG, "Auto-closing Setup AP after STA connection");
        wifi_stop_setup_ap();
    }
}

static void stop_ap_off_timer(void)
{
    if (s_ap_off_timer) {
        esp_timer_stop(s_ap_off_timer);
    }
}

static const char *reason_to_msg(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_EXPIRE:
        return "That password didn't work — try again";
    case WIFI_REASON_NO_AP_FOUND:
        return "Couldn't find that WiFi network — check it's 2.4 GHz and try again";
    case WIFI_REASON_ASSOC_FAIL:
        return "Couldn't join that WiFi network — try again";
    default:
        return "Couldn't connect — check your password and try again";
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_allow_reconnect && storage_get()->wifi_ssid[0] != '\0') {
            s_prov_status = WIFI_PROV_CONNECTING;
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
        s_connected = false;
        strcpy(s_ip_str, "0.0.0.0");

        if (s_scanning || !s_allow_reconnect || storage_get()->wifi_ssid[0] == '\0') {
            return;
        }

        s_retry_count++;
        if (s_retry_count <= MAX_STA_RETRIES) {
            ESP_LOGI(TAG, "Wi-Fi retry %d/%d (reason=%u)",
                     s_retry_count, MAX_STA_RETRIES, disc ? disc->reason : 0);
            s_prov_status = WIFI_PROV_CONNECTING;
            esp_wifi_connect();
        } else {
            s_allow_reconnect = false;
            s_prov_status = WIFI_PROV_FAILED;
            strlcpy(s_prov_err, reason_to_msg(disc ? disc->reason : 0), sizeof(s_prov_err));
            ESP_LOGW(TAG, "Wi-Fi failed after %d retries: %s", MAX_STA_RETRIES, s_prov_err);
            if (!s_ap_active) {
                wifi_start_setup_ap();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        s_connected = true;
        s_retry_count = 0;
        s_prov_status = WIFI_PROV_CONNECTED;
        s_prov_err[0] = '\0';
        esp_wifi_set_ps(WIFI_PS_NONE);
        ensure_mdns_init();
        ensure_sntp_init();
        web_server_start();
        ESP_LOGI(TAG, "Bog Studio live at http://%s.local/ (http://%s/)", BOG_MDNS_HOST, s_ip_str);

        if (s_ap_active && s_ap_off_timer) {
            esp_timer_stop(s_ap_off_timer);
            /* Keep Setup AP alive for 60 s after STA connect so phones can finish handover */
            esp_timer_start_once(s_ap_off_timer, 60000000ULL);
        }
    }
}

static void ensure_wifi_stack_init(void)
{
    if (s_wifi_inited) return;

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t er = esp_event_loop_create_default();
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(er);

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta_netif, BOG_MDNS_HOST);
    esp_netif_set_hostname(s_ap_netif, BOG_MDNS_HOST);

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    /* Store Wi-Fi credentials exclusively in Bog's encrypted NVS (no duplicate copy in nvs.net80211) */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    esp_timer_create_args_t targs = {
        .callback = ap_off_timer_cb,
        .name = "bog_ap_off",
    };
    esp_timer_create(&targs, &s_ap_off_timer);

    s_wifi_inited = true;
}

static void apply_ap_config(void)
{
    if (s_ap_pass[0] == '\0') {
        generate_ap_pass();
    }
    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, BOG_AP_SSID, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = (uint8_t)strlen(BOG_AP_SSID);
    strlcpy((char *)ap.ap.password, s_ap_pass, sizeof(ap.ap.password));
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.pmf_cfg.capable = true;
    ap.ap.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
}

static void apply_sta_config(const char *ssid, const char *pass)
{
    wifi_config_t sta = {0};
    strlcpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, pass, sizeof(sta.sta.password));
    sta.sta.threshold.authmode = (pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
}

void wifi_start_setup_ap(void)
{
    stop_ap_off_timer();
    ensure_wifi_stack_init();

    if (!s_ap_active || s_ap_pass[0] == '\0') {
        generate_ap_pass();
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    apply_ap_config();
    if (!s_wifi_started) {
        s_allow_reconnect = false;
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_started = true;
    }

    s_ap_active = true;
    dns_portal_start();
    ensure_mdns_init();
    web_server_start();
    if (!s_connected) {
        nav_request_wifi_screen(true);
        power_wake_now();
    }
    ESP_LOGI(TAG, "Setup hotspot active (WPA2-PSK): join '%s' using passphrase shown on screen -> http://bog.fidget/", BOG_AP_SSID);
}

void wifi_stop_setup_ap(void)
{
    stop_ap_off_timer();
    dns_portal_stop();
    s_ap_active = false;
    volatile char *p = s_ap_pass;
    for (size_t i = 0; i < sizeof(s_ap_pass); i++) p[i] = '\0';

    if (s_wifi_inited && s_wifi_started) {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }
    ESP_LOGI(TAG, "Setup hotspot disabled");
}

void wifi_reconnect_from_storage(void)
{
    const bog_config_t *cfg = storage_get();
    ensure_wifi_stack_init();

    if (cfg->wifi_ssid[0] == '\0') {
        s_allow_reconnect = false;
        s_connected = false;
        strcpy(s_ip_str, "0.0.0.0");
        s_prov_status = WIFI_PROV_IDLE;
        s_prov_err[0] = '\0';
        wifi_start_setup_ap();
        return;
    }

    s_retry_count = 0;
    s_allow_reconnect = true;
    s_prov_status = WIFI_PROV_CONNECTING;
    s_prov_err[0] = '\0';

    wifi_mode_t mode = s_ap_active ? WIFI_MODE_APSTA : WIFI_MODE_STA;
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));
    if (s_ap_active) apply_ap_config();
    apply_sta_config(cfg->wifi_ssid, cfg->wifi_pass);

    if (!s_wifi_started) {
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_started = true;
    } else {
        esp_wifi_disconnect();
        esp_wifi_connect();
    }

    ensure_mdns_init();
    web_server_start();
    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID '%s'...", cfg->wifi_ssid);
}

void wifi_connect_credentials(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') return;
    storage_set_wifi(ssid, pass ? pass : "");
    stop_ap_off_timer();
    wifi_reconnect_from_storage();
}

void wifi_forget_and_setup(void)
{
    stop_ap_off_timer();
    storage_clear_net();
    s_allow_reconnect = false;
    s_connected = false;
    s_retry_count = 0;
    s_prov_status = WIFI_PROV_IDLE;
    s_prov_err[0] = '\0';
    strcpy(s_ip_str, "0.0.0.0");
    if (s_wifi_started) {
        esp_wifi_disconnect();
    }
    wifi_start_setup_ap();
}

int wifi_scan_networks(bog_wifi_ap_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    ensure_wifi_stack_init();

    if (!s_wifi_started) {
        s_allow_reconnect = false;
        ESP_ERROR_CHECK(esp_wifi_set_mode(s_ap_active ? WIFI_MODE_APSTA : WIFI_MODE_STA));
        if (s_ap_active) apply_ap_config();
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_started = true;
    }

    s_scanning = true;
    if (!s_connected) {
        esp_wifi_disconnect();
    }

    wifi_scan_config_t sc = { 0 };
    sc.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
        s_scanning = false;
        return 0;
    }

    uint16_t ap_num = 32;
    wifi_ap_record_t *recs = calloc(ap_num, sizeof(wifi_ap_record_t));
    if (!recs) {
        s_scanning = false;
        return 0;
    }

    int count = 0;
    if (esp_wifi_scan_get_ap_records(&ap_num, recs) == ESP_OK) {
        for (int i = 0; i < (int)ap_num; i++) {
            const char *ssid = (const char *)recs[i].ssid;
            if (ssid[0] == '\0') continue;

            /* Deduplicate by SSID keeping strongest RSSI */
            int dup = -1;
            for (int j = 0; j < count; j++) {
                if (strcmp(out[j].ssid, ssid) == 0) {
                    dup = j;
                    break;
                }
            }
            if (dup >= 0) {
                if (recs[i].rssi > out[dup].rssi) {
                    out[dup].rssi = recs[i].rssi;
                    out[dup].secured = (recs[i].authmode != WIFI_AUTH_OPEN);
                }
            } else if (count < max_out) {
                strlcpy(out[count].ssid, ssid, sizeof(out[count].ssid));
                out[count].rssi = recs[i].rssi;
                out[count].secured = (recs[i].authmode != WIFI_AUTH_OPEN);
                count++;
            }
        }
    }
    free(recs);

    /* Sort descending by RSSI */
    for (int i = 0; i < count - 1; i++) {
        for (int j = i + 1; j < count; j++) {
            if (out[j].rssi > out[i].rssi) {
                bog_wifi_ap_t tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
        }
    }

    s_scanning = false;
    return count;
}

wifi_prov_status_t wifi_get_prov_status(char *err_buf, size_t err_len)
{
    if (err_buf && err_len > 0) {
        strlcpy(err_buf, s_prov_err, err_len);
    }
    return s_prov_status;
}

static void handle_cli_line(char *line)
{
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) {
        line[--n] = '\0';
    }
    if (n == 0) return;

    if (strncasecmp(line, "HELP", 4) == 0) {
        printf("\n--- Bog Provisioning CLI ---\n"
               "  SET_WIFI <ssid> <password>   Store Wi-Fi credentials & connect\n"
               "  START_SETUP                  Start Bog-Setup hotspot (bog.fidget)\n"
               "  GET_CONFIG                   Show current config, IP & status\n"
               "  CLEAR_CONFIG                 Clear Wi-Fi & enter setup hotspot\n"
               "  HELP                         Show this help\n");
    } else if (strncasecmp(line, "SET_WIFI ", 9) == 0) {
        char *args = line + 9;
        char *sp = strchr(args, ' ');
        char ssid[64] = {0}, pass[64] = {0};
        if (sp) {
            size_t slen = (size_t)(sp - args);
            if (slen >= sizeof(ssid)) slen = sizeof(ssid) - 1;
            memcpy(ssid, args, slen);
            strlcpy(pass, sp + 1, sizeof(pass));
        } else {
            strlcpy(ssid, args, sizeof(ssid));
        }
        printf("OK: Wi-Fi saved (ssid='%s'). Reconnecting...\n", ssid);
        wifi_connect_credentials(ssid, pass);
    } else if (strncasecmp(line, "START_SETUP", 11) == 0) {
        wifi_start_setup_ap();
        printf("OK: Setup AP '%s' started -> http://bog.fidget/\n", BOG_AP_SSID);
    } else if (strncasecmp(line, "GET_CONFIG", 10) == 0) {
        const bog_config_t *c = storage_get();
        const bog_power_status_t *p = power_get_status();
        printf("DeviceId: %s\nWiFi SSID: '%s' (connected=%d, ip=%s)\n"
               "AP Mode: %d (%s)\n"
               "Bog Studio: http://%s.local/ (http://%s/)\n"
               "Battery: %d%% (chg=%d) | Vol: %u%% | Bright: %u%% | EnabledMask: 0x%010llx\n",
               s_dev_id, c->wifi_ssid, s_connected ? 1 : 0, s_ip_str,
               s_ap_active ? 1 : 0, BOG_AP_SSID,
               BOG_MDNS_HOST, s_ip_str,
               p->battery_pct, p->charging ? 1 : 0, c->volume, c->brightness,
               (unsigned long long)c->fidget_enabled_mask);
    } else if (strncasecmp(line, "CLEAR_CONFIG", 12) == 0) {
        wifi_forget_and_setup();
        printf("OK: Network config cleared; Setup AP '%s' active.\n", BOG_AP_SSID);
    } else if (strncasecmp(line, "CAP_BMP", 7) == 0) {
        usb_cap_send_bmp();
    } else if (strncasecmp(line, "CAP_JPG", 7) == 0) {
        int q = 92;
        if (line[7] == ' ') q = atoi(line + 8);
        usb_cap_send_jpeg(q);
    } else if (strncasecmp(line, "CAP_STREAM", 10) == 0) {
        int fps = 12, q = 80, sz = 320;
        if (line[10] == ' ') {
            sscanf(line + 11, "%d %d %d", &fps, &q, &sz);
        }
        usb_cap_stream_jpeg(q, fps, sz);
    } else if (strcasecmp(line, "GRID_OPEN") == 0) {
        nav_request_grid_open();
        power_wake_now();
        printf("OK: GRID_OPEN\n");
    } else if (strcasecmp(line, "AXP_DUMP") == 0) {
        power_dump_axp_regs();
    } else if (strcasecmp(line, "ONB_RESET") == 0) {
        storage_set_onboarding_done(false);
        printf("OK: onboarding_done=0\n");
    } else if (strcasecmp(line, "TOUR_START") == 0) {
        nav_request_tutorial_start();
        power_wake_now();
        printf("OK: TOUR_START\n");
    } else if (strcasecmp(line, "TOUR_RESET") == 0) {
        storage_set_device_tour_done(false);
        printf("OK: device_tour_done=0\n");
    } else if (strcasecmp(line, "BP_STATUS") == 0) {
        bogpass_status_t st;
        bogpass_get_status(&st);
        printf("BP_STATUS en=%d susp=%d adv=%d scan=%d met=%d cd=%lu eph=%02x%02x%02x%02x%02x%02x dram=%u psram=%u\n",
               st.enabled ? 1 : 0, st.suspended ? 1 : 0, st.advertising ? 1 : 0,
               st.scanning ? 1 : 0, st.passport_count, (unsigned long)st.cooldown_rem_s,
               st.ephem_id[0], st.ephem_id[1], st.ephem_id[2], st.ephem_id[3], st.ephem_id[4], st.ephem_id[5],
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    } else {
        printf("Unknown command '%s'. Type HELP for commands.\n", line);
    }
}

static void cli_task(void *arg)
{
    (void)arg;
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t ucfg = {
            .tx_buffer_size = 8192,
            .rx_buffer_size = 512,
        };
        if (usb_serial_jtag_driver_install(&ucfg) == ESP_OK) {
            usb_serial_jtag_vfs_use_driver();
        }
    }

    char line[256];
    int pos = 0;
    while (1) {
        uint8_t c = 0;
        int r = usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(40));
        if (r <= 0) {
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (pos > 0) {
                line[pos] = '\0';
                handle_cli_line(line);
                pos = 0;
            }
        } else if (pos < (int)sizeof(line) - 1) {
            line[pos++] = (char)c;
        }
    }
}

void wifi_prov_init(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_dev_id, sizeof(s_dev_id), "bog-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    ensure_wifi_stack_init();
    if (storage_get()->wifi_ssid[0] != '\0') {
        wifi_reconnect_from_storage();
    } else {
        wifi_start_setup_ap();
    }
    xTaskCreatePinnedToCore(cli_task, "bog_cli", 8192, NULL, 4, NULL, 0);
}

bool wifi_is_connected(void)
{
    return s_connected;
}

bool wifi_is_ap_mode(void)
{
    return s_ap_active;
}

void wifi_get_ap_pass(char *buf, size_t len)
{
    if (!buf || len == 0) return;
    strlcpy(buf, s_ap_pass, len);
}

void wifi_get_ip_str(char *buf, size_t len)
{
    strlcpy(buf, s_ip_str, len);
}

void wifi_get_device_id(char *buf, size_t len)
{
    strlcpy(buf, s_dev_id, len);
}
