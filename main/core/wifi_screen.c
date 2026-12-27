#include "core/wifi_screen.h"
#include "core/qr.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/power.h"
#include "web/wifi_prov.h"
#include "audio/audio_engine.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    float time_s;
    bool  force_setup;
    bool  was_connected;
    bool  celebrated;
    float jolt_y;
    bool  qr_ready;
    bog_qr_t qr;
} s;

static void draw_centered(gfx_ctx_t *g, int y, const char *txt, int scale, gfx_color_t col)
{
    int w = (int)strlen(txt) * 6 * scale;
    gfx_draw_text(g, GFX_CX - w / 2, y, txt, scale, col);
}

static void draw_wifi_icon(gfx_ctx_t *g, float cx, float cy, gfx_color_t col, float phase, bool animate)
{
    const float a0 = -2.35f;
    const float a1 = -0.79f;
    for (int i = 0; i < 3; i++) {
        float r = 16.0f + (float)i * 12.0f;
        uint8_t alpha = 235;
        if (animate) {
            float wave = 0.5f + 0.5f * sinf(phase * 3.8f - (float)i * 1.15f);
            alpha = (uint8_t)(85.0f + wave * 165.0f);
        }
        gfx_arc(g, cx, cy, r, a0, a1, 4.5f, col, alpha);
    }
    gfx_glow_circle(g, cx, cy, 4.0f, 14.0f, col, 120);
    gfx_fill_circle(g, cx, cy, 5.5f, col);
}

static void ensure_studio_qr(void)
{
    if (s.qr_ready) return;
    char fqdn[32], url[48];
    wifi_get_fqdn(fqdn, sizeof(fqdn));
    snprintf(url, sizeof(url), "http://%s", fqdn);
    s.qr_ready = bog_qr_encode(url, &s.qr);
}

static void draw_qr_card(gfx_ctx_t *g, int cx, int top_y, int mod_px)
{
    ensure_studio_qr();
    if (!s.qr_ready) return;

    int qr_px = BOG_QR_SIZE * mod_px;
    int pad = 12; /* >= 2 modules quiet zone */
    int card_w = qr_px + pad * 2;
    int card_x = cx - card_w / 2;

    gfx_fill_rrect(g, (float)card_x, (float)top_y, (float)card_w, (float)card_w, 12.0f, gfx_hex(0xFFFFFF));

    gfx_color_t black = gfx_hex(0x000000);
    int ox = card_x + pad;
    int oy = top_y + pad;
    for (int y = 0; y < BOG_QR_SIZE; y++) {
        for (int x = 0; x < BOG_QR_SIZE; x++) {
            if (bog_qr_get(&s.qr, x, y)) {
                gfx_fill_rect(g, ox + x * mod_px, oy + y * mod_px, mod_px, mod_px, black);
            }
        }
    }
}

void wifi_screen_enter(bool force_setup_view)
{
    memset(&s, 0, sizeof(s));
    s.force_setup = force_setup_view;
    s.was_connected = wifi_is_connected();
    ensure_studio_qr();
    if (!force_setup_view && s.was_connected) {
        audio_play_sfx(SFX_POP, 1.12f, 0.65f);
    }
}

bool wifi_screen_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;
    s.jolt_y *= powf(0.72f, dt * 60.0f);

    bool conn = wifi_is_connected();
    if (!s.was_connected && conn) {
        s.force_setup = false;
        s.celebrated = true;
        s.jolt_y = 3.0f;
        audio_play_sfx(SFX_SUCCESS, 1.08f, 0.80f);
    }
    s.was_connected = conn;

    if (in->power_key_press || (in->swipe_up && in->touch_start_y > 330.0f)) {
        audio_play_sfx(SFX_POP, 0.92f, 0.65f);
        return false;
    }

    bool show_connected = conn && !s.force_setup;

    if (in->tap) {
        if (!show_connected) {
            if (in->touch_y >= 340.0f && in->touch_y <= 406.0f &&
                in->touch_x >= 138.0f && in->touch_x <= 328.0f) {
                audio_play_sfx(SFX_POP, 0.95f, 0.65f);
                haptics_play(HAPTIC_CLICK);
                return false;
            }
        } else {
            if (in->touch_y >= 338.0f && in->touch_y <= 402.0f &&
                in->touch_x >= 68.0f && in->touch_x <= 228.0f) {
                wifi_start_setup_ap();
                s.force_setup = true;
                s.was_connected = wifi_is_connected();
                s.jolt_y = 2.0f;
                audio_play_sfx(SFX_CLICK, 1.15f, 0.72f);
                haptics_play(HAPTIC_CLICK);
                return true;
            }

            if (in->touch_y >= 338.0f && in->touch_y <= 402.0f &&
                in->touch_x >= 238.0f && in->touch_x <= 398.0f) {
                audio_play_sfx(SFX_POP, 0.95f, 0.68f);
                haptics_play(HAPTIC_CLICK);
                return false;
            }
        }
    }

    return true;
}

void wifi_screen_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060911));
    g->offset_y += (int16_t)roundf(s.jolt_y);

    bool conn = wifi_is_connected();
    bool show_connected = conn && !s.force_setup;
    gfx_color_t accent = gfx_hex(storage_get_accent_hex());

    if (!show_connected) {
        gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, gfx_hex(0xFFD166), 95);
        draw_wifi_icon(g, GFX_CX, 74.0f, gfx_hex(0xFFD166), s.time_s, true);

        draw_centered(g, 96, "CONNECT BOG TO WIFI", 2, gfx_hex(0xF8FAFC));

        gfx_fill_rrect(g, 58, 118, 350, 92, 18, gfx_hex(0x0E1628));
        gfx_fill_rrect_a(g, 58, 118, 350, 92, 18, gfx_hex(0xFFD166), 18);
        draw_centered(g, 126, "1. JOIN WIFI:", 2, gfx_hex(0x94A3B8));
        draw_centered(g, 146, "BOG-SETUP", 3, gfx_hex(0xFFD166));
        char ap_pw[16], pw_line[28];
        wifi_get_ap_pass(ap_pw, sizeof(ap_pw));
        snprintf(pw_line, sizeof(pw_line), "PASS: %s", ap_pw[0] ? ap_pw : "--------");
        draw_centered(g, 178, pw_line, 2, gfx_hex(0xF8FAFC));

        gfx_fill_rrect(g, 58, 218, 350, 84, 18, gfx_hex(0x0E1628));
        gfx_fill_rrect_a(g, 58, 218, 350, 84, 18, gfx_hex(0x00F5D4), 16);
        draw_centered(g, 226, "2. GO TO:", 2, gfx_hex(0x94A3B8));
        draw_centered(g, 246, "BOG.FIDGET", 3, gfx_hex(0x00F5D4));
        draw_centered(g, 276, "OR 192.168.4.1", 2, gfx_hex(0x94A3B8));

        char err[64];
        wifi_prov_status_t st = wifi_get_prov_status(err, sizeof(err));
        if (st == WIFI_PROV_CONNECTING) {
            int dots = ((int)(s.time_s * 3.0f)) % 4;
            char msg[24];
            snprintf(msg, sizeof(msg), "CONNECTING%.*s", dots, "...");
            draw_centered(g, 314, msg, 2, gfx_hex(0x38BDF8));
        } else if (st == WIFI_PROV_FAILED) {
            draw_centered(g, 314, "FAILED - TRY AGAIN", 2, gfx_hex(0xFF5C8A));
        } else {
            draw_centered(g, 314, "OPEN ON PHONE OR MAC", 2, gfx_hex(0x64748B));
        }

        gfx_fill_rrect(g, 158, 348, 150, 46, 23, gfx_hex(0x162234));
        gfx_fill_rrect_a(g, 158, 348, 150, 46, 23, accent, 32);
        draw_centered(g, 364, "SKIP", 2, gfx_hex(0xF8FAFC));
    } else {
        gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, gfx_hex(0x4ADE80), 120);
        draw_wifi_icon(g, GFX_CX, 48.0f, gfx_hex(0x4ADE80), s.time_s, false);

        char fqdn[32], fqdn_up[32], studio_line[44];
        wifi_get_fqdn(fqdn, sizeof(fqdn));
        size_t flen = strlen(fqdn);
        if (flen >= sizeof(fqdn_up)) flen = sizeof(fqdn_up) - 1;
        for (size_t i = 0; i < flen; i++) {
            fqdn_up[i] = (char)toupper((unsigned char)fqdn[i]);
        }
        fqdn_up[flen] = '\0';
        snprintf(studio_line, sizeof(studio_line), "STUDIO: %s", fqdn_up);
        draw_centered(g, 66, studio_line, 2, gfx_hex(0x00F5D4));

        char ip[20];
        wifi_get_ip_str(ip, sizeof(ip));
        draw_centered(g, 90, ip, 2, gfx_hex(0xF8FAFC));

        /* Scannable QR code for http://bog-xxxx.local (25x25 @ 6px = 150px + 12px quiet zone) */
        draw_qr_card(g, GFX_CX, 114, 6);

        draw_centered(g, 302,
                      wifi_is_ap_mode() ? "CLOSING HOTSPOT..." : "SCAN TO OPEN STUDIO",
                      2, gfx_hex(0x94A3B8));

        gfx_fill_rrect(g, 80, 344, 144, 46, 23, gfx_hex(0x162234));
        gfx_fill_rrect_a(g, 80, 344, 144, 46, 23, gfx_hex(0xFFD166), 24);
        const char *nw_lbl = "NEW WIFI";
        gfx_draw_text(g, 152 - (int)strlen(nw_lbl) * 6, 360, nw_lbl, 2, gfx_hex(0xFFD166));

        gfx_fill_rrect(g, 242, 344, 144, 46, 23, accent);
        const char *dn_lbl = "DONE";
        gfx_draw_text(g, 314 - (int)strlen(dn_lbl) * 6, 360, dn_lbl, 2, gfx_hex(0x060911));
    }

    g->offset_y -= (int16_t)roundf(s.jolt_y);
}
