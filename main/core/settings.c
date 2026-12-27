#include "core/settings.h"
#include "core/haptics.h"
#include "core/nav.h"
#include "core/storage.h"
#include "core/power.h"
#include "audio/audio_engine.h"
#include "web/wifi_prov.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SLIDER_X0 78.0f
#define SLIDER_X1 388.0f
#define SLIDER_W  (SLIDER_X1 - SLIDER_X0)

#define BRIGHT_Y     148.0f
#define VOL_Y        204.0f
#define SWATCH_Y     258.0f
#define TOGGLE_R1_Y  308.0f
#define TOGGLE_R2_Y  354.0f
#define DONE_Y       406.0f

typedef enum {
    DRAG_NONE = 0,
    DRAG_BRIGHT,
    DRAG_VOL
} drag_target_t;

static struct {
    uint8_t volume;
    uint8_t brightness;
    uint8_t accent_idx;
    bool muted;
    uint8_t sleep_mode;
    bool haptics_en;
    bool boot_sound;

    drag_target_t dragging;
    int last_vol_tick;
    int last_bright_tick;
    float jolt_y;
    bool dirty;
} s;

static void apply_live(bool save_nvs)
{
    display_request_brightness(s.brightness);
    audio_set_volume(s.volume);
    audio_set_muted(s.muted);
    if (save_nvs) {
        storage_set_prefs(s.volume, s.brightness, s.accent_idx, s.muted, s.sleep_mode);
        s.dirty = false;
    }
}

void settings_enter(void)
{
    const bog_config_t *cfg = storage_get();
    s.volume     = cfg->volume;
    s.brightness = cfg->brightness;
    s.accent_idx = cfg->accent_idx;
    s.muted      = cfg->muted;
    s.sleep_mode = cfg->sleep_mode;
    s.haptics_en = cfg->haptics_enabled;
    s.boot_sound = cfg->boot_sound_enabled;
    s.dragging   = DRAG_NONE;
    s.last_vol_tick    = s.volume / 8;
    s.last_bright_tick = s.brightness / 8;
    s.jolt_y     = 0.0f;
    s.dirty      = false;
    audio_play_sfx(SFX_POP, 1.15f, 0.70f);
}

static float slider_frac_from_x(float x)
{
    float t = (x - SLIDER_X0) / SLIDER_W;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t;
}

bool settings_tick(float dt, const bog_input_t *in)
{
    s.jolt_y *= powf(0.70f, dt * 60.0f);

    /* Close via PWR short press or upward swipe (when not dragging a slider) */
    if (in->power_key_press || (s.dragging == DRAG_NONE && in->swipe_up && in->touch_start_y > 330.0f)) {
        if (s.dirty) apply_live(true);
        audio_play_sfx(SFX_POP, 0.92f, 0.65f);
        return false;
    }

    if (in->touch_just_pressed) {
        if (fabsf(in->touch_y - BRIGHT_Y) < 28.0f && in->touch_x > 52.0f && in->touch_x < 414.0f) {
            s.dragging = DRAG_BRIGHT;
        } else if (fabsf(in->touch_y - VOL_Y) < 28.0f && in->touch_x > 52.0f && in->touch_x < 414.0f) {
            s.dragging = DRAG_VOL;
        } else {
            s.dragging = DRAG_NONE;
        }
    }

    if (s.dragging != DRAG_NONE && in->touch_down) {
        float t = slider_frac_from_x(in->touch_x);
        if (s.dragging == DRAG_BRIGHT) {
            uint8_t nb = (uint8_t)(15 + (int)roundf(t * 85.0f));
            if (nb != s.brightness) {
                s.brightness = nb;
                s.dirty = true;
                apply_live(false);
                int tick = nb / 8;
                if (tick != s.last_bright_tick) {
                    s.last_bright_tick = tick;
                    audio_play_sfx(SFX_CLICK, 0.85f + t * 0.45f, 0.55f);
                }
            }
        } else if (s.dragging == DRAG_VOL) {
            uint8_t nv = (uint8_t)roundf(t * 100.0f);
            if (nv != s.volume) {
                s.volume = nv;
                if (nv > 0 && s.muted) s.muted = false;
                s.dirty = true;
                apply_live(false);
                int tick = nv / 8;
                if (tick != s.last_vol_tick) {
                    s.last_vol_tick = tick;
                    audio_play_sfx(SFX_DETENT_CLACK, 0.85f + t * 0.55f, 0.75f);
                }
            }
        }
    } else if (in->touch_just_released && s.dragging != DRAG_NONE) {
        s.dragging = DRAG_NONE;
        if (s.dirty) apply_live(true);
    }

    /* Discrete taps: colour swatches, toggles, DONE */
    if (in->tap) {
        /* Tapping top Wi-Fi/IP header opens the full-screen Wi-Fi Guide */
        if (in->touch_y >= 68.0f && in->touch_y <= 116.0f &&
            in->touch_x >= 60.0f && in->touch_x <= 406.0f) {
            if (s.dirty) apply_live(true);
            if (!wifi_is_connected() && !wifi_is_ap_mode()) {
                wifi_start_setup_ap();
            }
            nav_request_wifi_screen(false);
            audio_play_sfx(SFX_POP, 1.12f, 0.70f);
            haptics_play(HAPTIC_CLICK);
            return true;
        }
        /* Accent swatches (6 standard + 7th Gold once unlocked or hatched Gold) */
        if (fabsf(in->touch_y - SWATCH_Y) < 28.0f) {
            bool has_gold = storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT) ||
                            (storage_get()->personality == BOG_PERS_GOLD);
            int n_sw = has_gold ? BOG_ACCENT_COUNT : BOG_BASE_ACCENT_COUNT;
            float step = (n_sw == 7) ? 51.0f : 58.0f;
            float x0   = GFX_CX - (float)(n_sw - 1) * step * 0.5f;
            for (int i = 0; i < n_sw; i++) {
                float sx = x0 + (float)i * step;
                if (hypotf(in->touch_x - sx, in->touch_y - SWATCH_Y) < 25.0f) {
                    s.accent_idx = (uint8_t)i;
                    s.jolt_y = 2.0f;
                    apply_live(true);
                    audio_play_sfx(SFX_PLINK, 0.90f + (float)i * 0.12f, 0.75f);
                    haptics_play(HAPTIC_CLICK);
                    break;
                }
            }
        }
        /* Toggle row 1: SFX + HAPTICS + BOOT SOUND */
        else if (fabsf(in->touch_y - TOGGLE_R1_Y) < 21.0f) {
            if (in->touch_x >= 58.0f && in->touch_x <= 168.0f) {
                s.muted = !s.muted;
                s.jolt_y = 2.0f;
                apply_live(true);
                if (!s.muted) audio_play_sfx(SFX_POP, 1.15f, 0.80f);
                haptics_play(HAPTIC_CLICK);
            } else if (in->touch_x >= 178.0f && in->touch_x <= 288.0f) {
                s.haptics_en = !s.haptics_en;
                s.jolt_y = 2.0f;
                haptics_set_enabled(s.haptics_en, s.haptics_en);
                audio_play_sfx(SFX_CLICK, s.haptics_en ? 1.18f : 0.85f, 0.75f);
            } else if (in->touch_x >= 298.0f && in->touch_x <= 408.0f) {
                s.boot_sound = !s.boot_sound;
                s.jolt_y = 2.0f;
                storage_set_boot_sound(s.boot_sound);
                audio_play_sfx(SFX_CLICK, s.boot_sound ? 1.22f : 0.82f, 0.75f);
                haptics_play(HAPTIC_CLICK);
            }
        }
        /* Toggle row 2: SLEEP + WIFI */
        else if (fabsf(in->touch_y - TOGGLE_R2_Y) < 21.0f) {
            if (in->touch_x >= 86.0f && in->touch_x <= 226.0f) {
                s.sleep_mode = (uint8_t)((s.sleep_mode + 1) % 3);
                s.jolt_y = 2.0f;
                apply_live(true);
                audio_play_sfx(SFX_CLICK, 1.0f + (float)s.sleep_mode * 0.15f, 0.75f);
                haptics_play(HAPTIC_CLICK);
            } else if (in->touch_x >= 240.0f && in->touch_x <= 380.0f) {
                s.jolt_y = 2.0f;
                if (s.dirty) apply_live(true);
                if (!wifi_is_connected() && !wifi_is_ap_mode()) {
                    wifi_start_setup_ap();
                }
                nav_request_wifi_screen(false);
                audio_play_sfx(SFX_POP, 1.12f, 0.72f);
                haptics_play(HAPTIC_CLICK);
                return true;
            }
        }
        /* Bottom TOUR + DONE pills */
        else if (in->touch_y >= 384.0f && in->touch_y <= 434.0f) {
            if (in->touch_x >= 110.0f && in->touch_x <= 226.0f) {
                if (s.dirty) apply_live(true);
                nav_request_tutorial_start();
                audio_play_sfx(SFX_POP, 1.10f, 0.70f);
                haptics_play(HAPTIC_CLICK);
                return true;
            } else if (in->touch_x >= 238.0f && in->touch_x <= 356.0f) {
                if (s.dirty) apply_live(true);
                audio_play_sfx(SFX_POP, 0.95f, 0.70f);
                haptics_play(HAPTIC_CLICK);
                return false;
            }
        }
    }

    return true;
}

static void draw_slider(gfx_ctx_t *g, float cy, float norm, const char *label, int pct, gfx_color_t accent)
{
    char val_txt[16];
    snprintf(val_txt, sizeof(val_txt), "%d%%", pct);

    /* Label left + percentage right above track */
    gfx_draw_text(g, (int)SLIDER_X0 + 4, (int)cy - 29, label, 2, gfx_hex(0x94A3B8));
    int vlen = (int)strlen(val_txt) * 12;
    gfx_draw_text(g, (int)SLIDER_X1 - vlen - 2, (int)cy - 29, val_txt, 2, gfx_hex(0xF8FAFC));

    /* Rounded pill track */
    gfx_fill_rrect(g, SLIDER_X0, cy - 13.0f, SLIDER_W, 26.0f, 13.0f, gfx_hex(0x161E31));
    float fill_w = SLIDER_W * norm;
    if (fill_w < 26.0f) fill_w = 26.0f;
    gfx_fill_rrect(g, SLIDER_X0, cy - 13.0f, fill_w, 26.0f, 13.0f, accent);

    /* Crisp white thumb knob */
    float kx = SLIDER_X0 + 13.0f + (SLIDER_W - 26.0f) * norm;
    gfx_fill_circle(g, kx, cy, 11.0f, gfx_hex(0xFFFFFF));
}

void settings_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060911));
    g->offset_y += (int16_t)roundf(s.jolt_y);

    gfx_color_t accent = gfx_hex(storage_accent_hex_for(s.accent_idx));
    const bog_power_status_t *pwr = power_get_status();

    /* Ambient rim ring */
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 5.0f, accent, 85);

    /* Title */
    gfx_draw_text(g, GFX_CX - 48, 52, "SETTINGS", 2, gfx_hex(0xF8FAFC));

    /* Compact telemetry: Battery + bog.local / Setup AP instructions */
    char hdr1[40], hdr2[40];
    if (wifi_is_ap_mode() && !wifi_is_connected()) {
        snprintf(hdr1, sizeof(hdr1), "JOIN: %s", BOG_AP_SSID);
        snprintf(hdr2, sizeof(hdr2), "GO TO BOG.FIDGET");
        int w1 = (int)strlen(hdr1) * 12;
        int w2 = (int)strlen(hdr2) * 12;
        gfx_draw_text(g, GFX_CX - w1 / 2, 76, hdr1, 2, gfx_hex(0xFFD166));
        gfx_draw_text(g, GFX_CX - w2 / 2, 98, hdr2, 2, gfx_hex(0x00F5D4));
    } else if (wifi_is_connected()) {
        char ip[20], fqdn[32];
        wifi_get_ip_str(ip, sizeof(ip));
        wifi_get_fqdn(fqdn, sizeof(fqdn));
        snprintf(hdr1, sizeof(hdr1), "%d%% %s", pwr->battery_pct, fqdn);
        snprintf(hdr2, sizeof(hdr2), "%s", wifi_is_ap_mode() ? "AP+STUDIO" : ip);
        int w1 = (int)strlen(hdr1) * 12;
        int w2 = (int)strlen(hdr2) * 12;
        gfx_draw_text(g, GFX_CX - w1 / 2, 76, hdr1, 2, gfx_hex(0x4ADE80));
        gfx_draw_text(g, GFX_CX - w2 / 2, 98, hdr2, 2, gfx_hex(0x94A3B8));
    } else {
        snprintf(hdr1, sizeof(hdr1), "BAT %d%%  OFFLINE", pwr->battery_pct);
        snprintf(hdr2, sizeof(hdr2), "TAP WIFI TO SETUP");
        int w1 = (int)strlen(hdr1) * 12;
        int w2 = (int)strlen(hdr2) * 12;
        gfx_draw_text(g, GFX_CX - w1 / 2, 76, hdr1, 2, gfx_hex(0x94A3B8));
        gfx_draw_text(g, GFX_CX - w2 / 2, 98, hdr2, 2, gfx_hex(0x64748B));
    }

    /* Sliders: Brightness & Volume */
    float b_norm = ((float)s.brightness - 15.0f) / 85.0f;
    float v_norm = (float)s.volume / 100.0f;
    draw_slider(g, BRIGHT_Y, b_norm, "BRIGHT", s.brightness, accent);
    draw_slider(g, VOL_Y,    v_norm, "VOLUME", s.muted ? 0 : s.volume, s.muted ? gfx_hex(0x475569) : accent);

    /* Accent colour swatches (6 standard + 7th Gold when unlocked or hatched Gold) */
    {
        bool has_gold = storage_has_unlock(BOG_UNLOCK_GOLD_ACCENT) ||
                        (storage_get()->personality == BOG_PERS_GOLD);
        int n_sw = has_gold ? BOG_ACCENT_COUNT : BOG_BASE_ACCENT_COUNT;
        float step = (n_sw == 7) ? 51.0f : 58.0f;
        float x0   = GFX_CX - (float)(n_sw - 1) * step * 0.5f;
        float r_base = (n_sw == 7) ? 16.0f : 18.0f;
        for (int i = 0; i < n_sw; i++) {
            float sx = x0 + (float)i * step;
            gfx_color_t sw = gfx_hex(storage_accent_hex_for((uint8_t)i));
            if (i == s.accent_idx) {
                gfx_glow_circle(g, sx, SWATCH_Y, r_base + 2.0f, r_base + 11.0f, sw, 140);
                gfx_fill_circle(g, sx, SWATCH_Y, r_base + 4.0f, gfx_hex(0xFFFFFF));
                gfx_fill_circle(g, sx, SWATCH_Y, r_base - 1.0f, sw);
            } else {
                gfx_fill_circle(g, sx, SWATCH_Y, r_base, sw);
            }
        }
    }

    /* Quick toggle row 1: SFX + Haptics + Boot sound */
    gfx_color_t mute_bg = s.muted ? gfx_hex(0x2A1624) : gfx_hex(0x162234);
    gfx_fill_rrect(g, 58, TOGGLE_R1_Y - 19, 110, 38, 19, mute_bg);
    if (!s.muted) gfx_fill_rrect_a(g, 58, TOGGLE_R1_Y - 19, 110, 38, 19, accent, 45);
    const char *m_lbl = s.muted ? "MUTED" : "SFX ON";
    gfx_draw_text(g, 113 - (int)strlen(m_lbl) * 6, (int)TOGGLE_R1_Y - 7, m_lbl, 2,
                  s.muted ? gfx_hex(0xFF5C8A) : gfx_hex(0xF8FAFC));

    gfx_fill_rrect(g, 178, TOGGLE_R1_Y - 19, 110, 38, 19, gfx_hex(0x162234));
    if (s.haptics_en) gfx_fill_rrect_a(g, 178, TOGGLE_R1_Y - 19, 110, 38, 19, accent, 55);
    const char *h_lbl = s.haptics_en ? "HAP ON" : "HAP OFF";
    gfx_draw_text(g, 233 - (int)strlen(h_lbl) * 6, (int)TOGGLE_R1_Y - 7, h_lbl, 2,
                  s.haptics_en ? gfx_hex(0xF8FAFC) : gfx_hex(0x94A3B8));

    gfx_fill_rrect(g, 298, TOGGLE_R1_Y - 19, 110, 38, 19, gfx_hex(0x162234));
    if (s.boot_sound) gfx_fill_rrect_a(g, 298, TOGGLE_R1_Y - 19, 110, 38, 19, accent, 55);
    const char *b_lbl = s.boot_sound ? "BOOT ON" : "BOOT OFF";
    gfx_draw_text(g, 353 - (int)strlen(b_lbl) * 6, (int)TOGGLE_R1_Y - 7, b_lbl, 2,
                  s.boot_sound ? gfx_hex(0xF8FAFC) : gfx_hex(0x94A3B8));

    /* Quick toggle row 2: Sleep + Wi-Fi Setup */
    const char *slp_lbl = (s.sleep_mode == 0) ? "SLP 90" : (s.sleep_mode == 1 ? "SLP 3M" : "SLP NO");
    gfx_fill_rrect(g, 86, TOGGLE_R2_Y - 19, 140, 38, 19, gfx_hex(0x162234));
    if (s.sleep_mode == 2) gfx_fill_rrect_a(g, 86, TOGGLE_R2_Y - 19, 140, 38, 19, accent, 55);
    gfx_draw_text(g, 156 - (int)strlen(slp_lbl) * 6, (int)TOGGLE_R2_Y - 7, slp_lbl, 2, gfx_hex(0xF8FAFC));

    bool ap_on = wifi_is_ap_mode();
    gfx_fill_rrect(g, 240, TOGGLE_R2_Y - 19, 140, 38, 19, ap_on ? gfx_hex(0x3A2B0E) : gfx_hex(0x162234));
    if (ap_on) gfx_fill_rrect_a(g, 240, TOGGLE_R2_Y - 19, 140, 38, 19, gfx_hex(0xFFD166), 55);
    const char *w_lbl = ap_on ? "AP ON" : "WIFI";
    gfx_draw_text(g, 310 - (int)strlen(w_lbl) * 6, (int)TOGGLE_R2_Y - 7, w_lbl, 2,
                  ap_on ? gfx_hex(0xFFD166) : gfx_hex(0xF8FAFC));

    /* Bottom TOUR + DONE pills */
    gfx_fill_rrect(g, 114, DONE_Y - 19, 108, 38, 19, gfx_hex(0x162234));
    gfx_draw_text(g, 168 - 24, (int)DONE_Y - 7, "TOUR", 2, gfx_hex(0xF8FAFC));

    gfx_fill_rrect(g, 244, DONE_Y - 19, 108, 38, 19, accent);
    gfx_draw_text(g, 298 - 24, (int)DONE_Y - 7, "DONE", 2, gfx_hex(0x060911));

    g->offset_y -= (int16_t)roundf(s.jolt_y);
}
