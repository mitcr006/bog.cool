#pragma once

#include "core/gfx.h"
#include "core/input.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOG_AUTH_PIN_TTL_S      90.0f
#define BOG_AUTH_TOKEN_TTL_S    1800.0f
#define BOG_AUTH_MAX_ATTEMPTS   5
#define BOG_AUTH_TOKEN_HEX_LEN  32

void auth_init(void);

/* Generates a 6-digit pairing PIN and shows it on Bog's screen. */
esp_err_t auth_request_pin(const char *action_label);

/* Constant-time check against pending PIN. Issues a 128-bit hex session token on success. */
bool auth_verify_pin(const char *pin_in, char *token_out, size_t token_len, int *attempts_left);

/* Constant-time check against active session token; refreshes 30-min sliding expiry on hit. */
bool auth_check_token(const char *token_in);

/* Immediately wipes active session token and any pending PIN challenge. */
void auth_revoke(void);

/* Cancels any pending PIN challenge (called on DENY / BOOT / PWR). */
void auth_cancel_challenge(void);

/* Full-screen pairing PIN view */
bool auth_screen_tick(float dt, const bog_input_t *in);
void auth_screen_render(gfx_ctx_t *g);

#ifdef __cplusplus
}
#endif
