#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOG_AP_SSID      "Bog-Setup"
#define BOG_MDNS_ALIAS   "bog"

typedef enum {
    WIFI_PROV_IDLE = 0,
    WIFI_PROV_CONNECTING,
    WIFI_PROV_CONNECTED,
    WIFI_PROV_FAILED
} wifi_prov_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
} bog_wifi_ap_t;

void wifi_prov_init(void);
bool wifi_is_connected(void);
void wifi_get_ip_str(char *buf, size_t len);
void wifi_get_device_id(char *buf, size_t len);
void wifi_get_hostname(char *buf, size_t len);       /* e.g. "bog-3ab0" */
void wifi_get_fqdn(char *buf, size_t len);           /* e.g. "bog-3ab0.local" */
void wifi_get_id_suffix(char *buf, size_t len);      /* e.g. "3ab0" */
bool wifi_has_bog_alias(void);
void wifi_mdns_refresh_personality(void);
void wifi_reconnect_from_storage(void);

bool wifi_is_ap_mode(void);
void wifi_get_ap_pass(char *buf, size_t len);
void wifi_start_setup_ap(void);
void wifi_stop_setup_ap(void);
void wifi_connect_credentials(const char *ssid, const char *pass);
void wifi_forget_and_setup(void);
int  wifi_scan_networks(bog_wifi_ap_t *out, int max_out);
wifi_prov_status_t wifi_get_prov_status(char *err_buf, size_t err_len);

#ifdef __cplusplus
}
#endif
