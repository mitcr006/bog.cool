#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_MODE_FACE = 0,
    APP_MODE_FIDGET,
    APP_MODE_SETTINGS,
    APP_MODE_WIFI_SETUP,
    APP_MODE_OTA,
    APP_MODE_AUTH,
    APP_MODE_FIND,
    APP_MODE_GRID
} app_mode_t;

void nav_init(void);
void nav_tick(float dt, const bog_input_t *in);
void nav_render(gfx_ctx_t *g);
app_mode_t nav_get_mode(void);

void nav_request_reload(void);
void nav_request_launch(int canonical_id);
void nav_request_wifi_screen(bool force_setup_view);
void nav_request_ota_screen(void);
void nav_request_auth_screen(void);
void nav_request_auth_dismiss(void);
void nav_request_find_start(void);
void nav_request_grid_open(void);
bool nav_is_finding(void);
void nav_show_toast(const char *msg, float duration_s);

#ifdef __cplusplus
}
#endif
