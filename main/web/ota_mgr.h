#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ota_mgr_confirm_boot(void);
void ota_mgr_get_info(char *slot_buf, size_t slot_len,
                      char *ver_buf, size_t ver_len,
                      char *build_buf, size_t build_len);

bool ota_mgr_is_active(void);
int  ota_mgr_get_progress(void);          /* 0..100 */
const char *ota_mgr_get_status(void);     /* short label for display/JSON */
const char *ota_mgr_get_error(void);      /* empty or error string */

void ota_mgr_begin_ui(const char *status);
void ota_mgr_update_ui(int pct, const char *status);
void ota_mgr_fail_ui(const char *err_msg);
void ota_mgr_schedule_reboot(uint32_t delay_ms);

/* Async HTTP/HTTPS URL OTA download & flash */
esp_err_t ota_mgr_start_url(const char *url);

#ifdef __cplusplus
}
#endif
