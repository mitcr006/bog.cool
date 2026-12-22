#include "core/auth.h"
#include "core/nav.h"
#include "core/power.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "web/ota_mgr.h"
#include "audio/audio_engine.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "bog_auth";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static struct {
    bool    pin_active;
    char    pin[8];
    char    action[24];
    int64_t pin_expires_us;
    int     attempts_used;

    bool    token_active;
    char    token[BOG_AUTH_TOKEN_HEX_LEN + 1];
    int64_t token_expires_us;

    float   time_s;
    float   jolt_y;
} s_auth;

static void secure_memzero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

static bool ct_eq(const char *a, const char *b, size_t n)
{
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static void draw_centered(gfx_ctx_t *g, int y, const char *txt, int scale, gfx_color_t col)
{
    int w = (int)strlen(txt) * 6 * scale;
    gfx_draw_text(g, GFX_CX - w / 2, y, txt, scale, col);
}

static void draw_padlock(gfx_ctx_t *g, float cx, float cy, gfx_color_t col)
{
    /* Shackle arc */
    gfx_arc(g, cx, cy - 8.0f, 11.0f, 3.14159f, 6.28318f, 4.0f, col, 240);
    /* Body */
    gfx_fill_rrect(g, cx - 15.0f, cy - 6.0f, 30.0f, 24.0f, 6.0f, col);
    /* Keyhole */
    gfx_fill_circle(g, cx, cy + 4.0f, 3.5f, gfx_hex(0x060911));
    gfx_fill_rrect(g, cx - 2.0f, cy + 5.0f, 4.0f, 7.0f, 1.5f, gfx_hex(0x060911));
}

void auth_init(void)
{
    portENTER_CRITICAL(&s_lock);
    secure_memzero(&s_auth, sizeof(s_auth));
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t auth_request_pin(const char *action_label)
{
    if (ota_mgr_is_active()) {
        return ESP_ERR_INVALID_STATE;
    }

    char clean_action[24];
    if (!action_label || action_label[0] == '\0') {
        strlcpy(clean_action, "PROTECTED ACTION", sizeof(clean_action));
    } else {
        size_t o = 0;
        for (size_t i = 0; action_label[i] != '\0' && o + 1 < sizeof(clean_action); i++) {
            unsigned char c = (unsigned char)action_label[i];
            if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == ' ' || c == '-' || c == '/' || c == '.') {
                clean_action[o++] = (char)c;
            }
        }
        clean_action[o] = '\0';
        if (o == 0) strlcpy(clean_action, "PROTECTED ACTION", sizeof(clean_action));
    }

    uint32_t code = esp_random() % 1000000U;
    char pin_buf[8];
    snprintf(pin_buf, sizeof(pin_buf), "%06lu", (unsigned long)code);
    int64_t now = esp_timer_get_time();

    portENTER_CRITICAL(&s_lock);
    strlcpy(s_auth.pin, pin_buf, sizeof(s_auth.pin));
    strlcpy(s_auth.action, clean_action, sizeof(s_auth.action));
    s_auth.pin_expires_us = now + (int64_t)(BOG_AUTH_PIN_TTL_S * 1e6f);
    s_auth.attempts_used = 0;
    s_auth.pin_active = true;
    s_auth.jolt_y = 3.0f;
    portEXIT_CRITICAL(&s_lock);

    secure_memzero(pin_buf, sizeof(pin_buf));

    power_wake_now();
    nav_request_auth_screen();
    audio_play_sfx(SFX_READY, 1.05f, 0.72f);
    haptics_play(HAPTIC_TICK);
    ESP_LOGI(TAG, "Pairing PIN challenge started for '%s' (expires in %.0fs)",
             clean_action, BOG_AUTH_PIN_TTL_S);
    return ESP_OK;
}

bool auth_verify_pin(const char *pin_in, char *token_out, size_t token_len, int *attempts_left)
{
    if (attempts_left) *attempts_left = 0;

    char norm[8];
    size_t n = 0;
    if (pin_in) {
        for (size_t i = 0; pin_in[i] != '\0' && n < 7; i++) {
            if (isdigit((unsigned char)pin_in[i])) {
                norm[n++] = pin_in[i];
            }
        }
    }
    norm[n] = '\0';

    int64_t now = esp_timer_get_time();
    bool ok = false;
    bool expired_or_maxed = false;
    int left = 0;
    char new_tok[BOG_AUTH_TOKEN_HEX_LEN + 1] = {0};

    if (n == 6) {
        uint8_t rnd[16];
        esp_fill_random(rnd, sizeof(rnd));
        for (int i = 0; i < 16; i++) {
            snprintf(new_tok + i * 2, 3, "%02x", rnd[i]);
        }
        secure_memzero(rnd, sizeof(rnd));
    }

    portENTER_CRITICAL(&s_lock);
    if (!s_auth.pin_active || now >= s_auth.pin_expires_us) {
        s_auth.pin_active = false;
        secure_memzero(s_auth.pin, sizeof(s_auth.pin));
        s_auth.attempts_used = 0;
        expired_or_maxed = true;
    } else if (n == 6 && ct_eq(s_auth.pin, norm, 6)) {
        ok = true;
        s_auth.pin_active = false;
        secure_memzero(s_auth.pin, sizeof(s_auth.pin));
        s_auth.attempts_used = 0;

        memcpy(s_auth.token, new_tok, BOG_AUTH_TOKEN_HEX_LEN + 1);
        s_auth.token_expires_us = now + (int64_t)(BOG_AUTH_TOKEN_TTL_S * 1e6f);
        s_auth.token_active = true;
    } else {
        s_auth.attempts_used++;
        left = BOG_AUTH_MAX_ATTEMPTS - s_auth.attempts_used;
        if (left <= 0) {
            left = 0;
            s_auth.pin_active = false;
            secure_memzero(s_auth.pin, sizeof(s_auth.pin));
            s_auth.attempts_used = 0;
            expired_or_maxed = true;
        }
        s_auth.jolt_y = -4.0f;
    }
    portEXIT_CRITICAL(&s_lock);

    secure_memzero(norm, sizeof(norm));

    if (attempts_left) *attempts_left = left;

    if (ok) {
        if (token_out && token_len > BOG_AUTH_TOKEN_HEX_LEN) {
            memcpy(token_out, new_tok, BOG_AUTH_TOKEN_HEX_LEN + 1);
        }
        secure_memzero(new_tok, sizeof(new_tok));
        nav_request_auth_dismiss();
        audio_play_sfx(SFX_SUCCESS, 1.05f, 0.78f);
        haptics_play(HAPTIC_SUCCESS);
        ESP_LOGI(TAG, "Pairing PIN verified — session token issued");
        return true;
    }

    secure_memzero(new_tok, sizeof(new_tok));
    audio_play_sfx(SFX_ERROR, 1.0f, 0.72f);
    haptics_play(HAPTIC_ERROR);
    if (expired_or_maxed) {
        nav_request_auth_dismiss();
        ESP_LOGW(TAG, "Pairing PIN challenge ended (expired or max attempts)");
    } else {
        ESP_LOGW(TAG, "Invalid pairing PIN (%d attempts left)", left);
    }
    return false;
}

bool auth_check_token(const char *token_in)
{
    if (!token_in) return false;
    size_t len = strlen(token_in);
    if (len != BOG_AUTH_TOKEN_HEX_LEN) return false;

    int64_t now = esp_timer_get_time();
    bool valid = false;

    portENTER_CRITICAL(&s_lock);
    if (s_auth.token_active) {
        if (now >= s_auth.token_expires_us) {
            s_auth.token_active = false;
            secure_memzero(s_auth.token, sizeof(s_auth.token));
        } else if (ct_eq(s_auth.token, token_in, BOG_AUTH_TOKEN_HEX_LEN)) {
            s_auth.token_expires_us = now + (int64_t)(BOG_AUTH_TOKEN_TTL_S * 1e6f);
            valid = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return valid;
}

void auth_revoke(void)
{
    portENTER_CRITICAL(&s_lock);
    s_auth.token_active = false;
    secure_memzero(s_auth.token, sizeof(s_auth.token));
    s_auth.pin_active = false;
    secure_memzero(s_auth.pin, sizeof(s_auth.pin));
    s_auth.attempts_used = 0;
    portEXIT_CRITICAL(&s_lock);
    nav_request_auth_dismiss();
    ESP_LOGI(TAG, "Auth session revoked");
}

void auth_cancel_challenge(void)
{
    bool was_active = false;
    portENTER_CRITICAL(&s_lock);
    was_active = s_auth.pin_active;
    s_auth.pin_active = false;
    secure_memzero(s_auth.pin, sizeof(s_auth.pin));
    s_auth.attempts_used = 0;
    portEXIT_CRITICAL(&s_lock);
    if (was_active) {
        ESP_LOGI(TAG, "Pairing PIN challenge cancelled");
    }
}

bool auth_screen_tick(float dt, const bog_input_t *in)
{
    int64_t now = esp_timer_get_time();
    bool active = false;

    portENTER_CRITICAL(&s_lock);
    s_auth.time_s += dt;
    s_auth.jolt_y *= 0.72f;
    if (s_auth.pin_active && now >= s_auth.pin_expires_us) {
        s_auth.pin_active = false;
        secure_memzero(s_auth.pin, sizeof(s_auth.pin));
        s_auth.attempts_used = 0;
    }
    active = s_auth.pin_active;
    portEXIT_CRITICAL(&s_lock);

    if (!active) {
        return false;
    }

    if (in->power_key_press) {
        auth_cancel_challenge();
        audio_play_sfx(SFX_POP, 0.90f, 0.65f);
        haptics_play(HAPTIC_CLICK);
        return false;
    }

    if (in->tap) {
        if (in->touch_y >= 344.0f && in->touch_y <= 406.0f &&
            in->touch_x >= 138.0f && in->touch_x <= 328.0f) {
            auth_cancel_challenge();
            audio_play_sfx(SFX_POP, 0.90f, 0.65f);
            haptics_play(HAPTIC_CLICK);
            return false;
        }
    }

    return true;
}

void auth_screen_render(gfx_ctx_t *g)
{
    char pin_copy[8] = "------";
    char action_copy[24] = "PROTECTED ACTION";
    int64_t now = esp_timer_get_time();
    int64_t rem_us = 0;
    float jolt = 0.0f;

    portENTER_CRITICAL(&s_lock);
    if (s_auth.pin_active) {
        memcpy(pin_copy, s_auth.pin, sizeof(pin_copy));
        memcpy(action_copy, s_auth.action, sizeof(action_copy));
        rem_us = s_auth.pin_expires_us - now;
        if (rem_us < 0) rem_us = 0;
    }
    jolt = s_auth.jolt_y;
    portEXIT_CRITICAL(&s_lock);

    float frac = (float)rem_us / (BOG_AUTH_PIN_TTL_S * 1e6f);
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    int secs = (int)((rem_us + 999999LL) / 1000000LL);

    gfx_clear(g, gfx_hex(0x060911));
    g->offset_y += (int16_t)jolt;

    gfx_color_t ring_col = (secs <= 15) ? gfx_hex(0xFF5C8A) : gfx_hex(0xFFD166);
    gfx_ring(g, GFX_CX, GFX_CY, 222.0f, 8.0f, gfx_hex(0x162234), 220);
    if (frac > 0.0f) {
        float span = frac * 6.283185f;
        gfx_arc(g, GFX_CX, GFX_CY, 222.0f, -1.5708f, -1.5708f + span, 9.0f, ring_col, 240);
    }

    draw_padlock(g, GFX_CX, 82.0f, gfx_hex(0xFFD166));
    draw_centered(g, 118, "PAIRING PIN", 2, gfx_hex(0xF8FAFC));
    draw_centered(g, 144, action_copy, 2, gfx_hex(0x94A3B8));

    /* Giant 6-digit PIN card formatted "XXX XXX" */
    gfx_fill_rrect(g, 56, 174, 354, 88, 22, gfx_hex(0x0E1628));
    gfx_fill_rrect_a(g, 56, 174, 354, 88, 22, gfx_hex(0xFFD166), 22);

    char formatted[10];
    snprintf(formatted, sizeof(formatted), "%.3s %.3s", pin_copy, pin_copy + 3);
    draw_centered(g, 200, formatted, 5, gfx_hex(0x00F5D4));
    secure_memzero(pin_copy, sizeof(pin_copy));
    secure_memzero(formatted, sizeof(formatted));

    draw_centered(g, 278, "ENTER IN BOG STUDIO", 2, gfx_hex(0x94A3B8));

    char tbuf[24];
    snprintf(tbuf, sizeof(tbuf), "EXPIRES IN %ds", secs);
    draw_centered(g, 308, tbuf, 2, (secs <= 15) ? gfx_hex(0xFF5C8A) : gfx_hex(0x64748B));

    gfx_fill_rrect(g, 158, 352, 150, 46, 23, gfx_hex(0x2B1520));
    gfx_fill_rrect_a(g, 158, 352, 150, 46, 23, gfx_hex(0xFF5C8A), 38);
    draw_centered(g, 368, "DENY", 2, gfx_hex(0xFF5C8A));

    g->offset_y -= (int16_t)jolt;
}
