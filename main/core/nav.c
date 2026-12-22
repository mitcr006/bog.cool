#include "core/nav.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/settings.h"
#include "core/auth.h"
#include "core/wifi_screen.h"
#include "web/ota_mgr.h"
#include "face/face_engine.h"
#include "fidgets/fidget_catalogue.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    app_mode_t mode;
    int active_slot;         /* index into active enabled list (0 .. active_count-1) */
    int current_id;          /* canonical fidget ID currently running (-1 if none) */
    bool fidget_active;
    float indicator_timer;
    float trans_offset_x;
    float charge_happy_t;
} s_nav;

static volatile bool s_req_reload = false;
static volatile bool s_req_launch = false;
static volatile int  s_req_launch_id = -1;
static volatile bool s_req_wifi_screen = false;
static volatile bool s_req_wifi_force = false;
static volatile bool s_req_ota_screen = false;
static volatile bool s_req_auth_screen = false;
static volatile bool s_req_auth_dismiss = false;

void nav_request_ota_screen(void)
{
    s_req_ota_screen = true;
}

void nav_request_auth_screen(void)
{
    s_req_auth_screen = true;
}

void nav_request_auth_dismiss(void)
{
    s_req_auth_dismiss = true;
}

void nav_request_reload(void)
{
    s_req_reload = true;
}

void nav_request_launch(int canonical_id)
{
    s_req_launch_id = canonical_id;
    s_req_launch = true;
}

void nav_request_wifi_screen(bool force_setup_view)
{
    s_req_wifi_force = force_setup_view;
    s_req_wifi_screen = true;
}

static void destroy_current_fidget(void)
{
    haptics_stop();
    if (s_nav.fidget_active && s_nav.current_id >= 0) {
        const fidget_desc_t *old = fidget_catalogue_get_by_id(s_nav.current_id);
        if (old && old->destroy) old->destroy();
    }
    s_nav.fidget_active = false;
    s_nav.current_id = -1;
}

static void enter_fidget_by_id(int canonical_id, int dir)
{
    const fidget_desc_t *f = fidget_catalogue_get_by_id(canonical_id);
    if (!f) return;

    destroy_current_fidget();

    s_nav.mode = APP_MODE_FIDGET;
    s_nav.current_id = canonical_id;
    int slot = fidget_catalogue_find_active_slot(canonical_id);
    if (slot >= 0) s_nav.active_slot = slot;

    if (f->create) f->create();
    s_nav.fidget_active = true;
    s_nav.indicator_timer = 1.8f;
    s_nav.trans_offset_x = (float)dir * 145.0f;

    storage_set_last_fidget(canonical_id);
    storage_inc_total_fidgets();
    audio_play_sfx(SFX_CLICK, 1.0f + (float)(canonical_id % 12) * 0.025f, 0.70f);
    haptics_play(HAPTIC_TICK);
}

static void enter_active_slot(int slot, int dir)
{
    int count = fidget_catalogue_active_count();
    if (count <= 0 || slot < 0 || slot >= count) {
        destroy_current_fidget();
        s_nav.mode = APP_MODE_FACE;
        s_nav.indicator_timer = 1.6f;
        s_nav.trans_offset_x = (float)(-dir) * 140.0f;
        face_set_expr(FACE_HAPPY, 0.7f);
        audio_play_sfx(SFX_POP, 1.12f, 0.65f);
        return;
    }

    int id = fidget_catalogue_active_id(slot);
    s_nav.active_slot = slot;
    enter_fidget_by_id(id, dir);
}

static void return_to_face(bool check_milestone)
{
    destroy_current_fidget();
    s_nav.mode = APP_MODE_FACE;
    s_nav.indicator_timer = 1.4f;
    s_nav.trans_offset_x = 0.0f;

    uint32_t tot = storage_get()->total_fidgets;
    if (check_milestone && tot > 0 && (tot % 25 == 0)) {
        face_set_expr(FACE_PROUD, 2.2f);
        face_impulse(1.10f, 0.92f, true);
        audio_play_sfx(SFX_SUCCESS, 1.0f, 0.85f);
    } else {
        face_set_expr(FACE_HAPPY, 0.8f);
        audio_play_sfx(SFX_POP, 1.0f, 0.65f);
    }
}

void nav_init(void)
{
    memset(&s_nav, 0, sizeof(s_nav));
    fidget_catalogue_rebuild_active();
    s_nav.mode = APP_MODE_FACE;
    s_nav.current_id = -1;
    int saved_slot = fidget_catalogue_find_active_slot(storage_get()->last_fidget);
    s_nav.active_slot = (saved_slot >= 0) ? saved_slot : 0;
    s_nav.charge_happy_t = 12.0f;
}

void nav_tick(float dt, const bog_input_t *in)
{
    /* Process thread-safe requests from Bog Studio web server */
    if (s_req_reload) {
        s_req_reload = false;
        fidget_catalogue_rebuild_active();
        if (s_nav.mode == APP_MODE_FIDGET && s_nav.current_id >= 0) {
            int slot = fidget_catalogue_find_active_slot(s_nav.current_id);
            if (slot >= 0) {
                s_nav.active_slot = slot;
                if (s_nav.current_id >= BOG_BUILTIN_FIDGETS) {
                    const fidget_desc_t *f = fidget_catalogue_get_by_id(s_nav.current_id);
                    if (f && f->create) f->create();
                }
            } else {
                return_to_face(false);
            }
        } else {
            if (s_nav.active_slot >= fidget_catalogue_active_count()) s_nav.active_slot = 0;
        }
    }

    if (s_req_launch) {
        s_req_launch = false;
        int id = s_req_launch_id;
        if (id < 0) {
            return_to_face(false);
        } else {
            enter_fidget_by_id(id, 1);
        }
        return;
    }

    if (s_req_ota_screen) {
        s_req_ota_screen = false;
        s_req_auth_screen = false;
        destroy_current_fidget();
        s_nav.mode = APP_MODE_OTA;
        s_nav.indicator_timer = 0.0f;
        return;
    }

    if (s_req_auth_screen && s_nav.mode != APP_MODE_OTA) {
        s_req_auth_screen = false;
        destroy_current_fidget();
        s_nav.mode = APP_MODE_AUTH;
        s_nav.indicator_timer = 0.0f;
        return;
    }

    if (s_req_auth_dismiss) {
        s_req_auth_dismiss = false;
        if (s_nav.mode == APP_MODE_AUTH) {
            return_to_face(false);
            return;
        }
    }

    if (s_req_wifi_screen) {
        bool force = s_req_wifi_force;
        s_req_wifi_screen = false;
        destroy_current_fidget();
        wifi_screen_enter(force);
        s_nav.mode = APP_MODE_WIFI_SETUP;
        s_nav.indicator_timer = 0.0f;
        return;
    }

    const bog_power_status_t *pwr = power_get_status();

    /* Lock navigation during active OTA flash so updates can never be interrupted */
    if (s_nav.mode == APP_MODE_OTA) {
        if (!ota_mgr_is_active() && (in->tap || in->boot_short_press || in->power_key_press)) {
            return_to_face(false);
        }
        return;
    }

    /* Power / sleep / battery -> Face reactions */
    if (pwr->just_woke) {
        if (s_nav.mode != APP_MODE_FACE) return_to_face(false);
        face_trigger_wake_sequence();
    }
    if (pwr->sleep_state == PWR_DIM_SLEEPY) {
        if (s_nav.mode != APP_MODE_FACE) return_to_face(false);
        face_set_sleepy_mode(true);
    } else if (pwr->sleep_state == PWR_ACTIVE) {
        face_set_sleepy_mode(false);
    }
    if (pwr->low_batt_notify && s_nav.mode == APP_MODE_FACE) {
        face_set_expr(FACE_SLEEPY, 2.4f);
        face_show_glyph(FACE_GLYPH_LOW_BATTERY, 3.0f, pwr->battery_pct);
    }
    if (pwr->just_charged_full && s_nav.mode == APP_MODE_FACE) {
        face_set_expr(FACE_PROUD, 2.5f);
        face_impulse(1.08f, 0.94f, true);
        audio_play_sfx(SFX_SUCCESS, 1.1f, 0.8f);
    }
    if (pwr->charging && s_nav.mode == APP_MODE_FACE && pwr->sleep_state == PWR_ACTIVE) {
        s_nav.charge_happy_t -= dt;
        if (s_nav.charge_happy_t <= 0.0f) {
            s_nav.charge_happy_t = 18.0f;
            if (face_get_expr() == FACE_NEUTRAL) {
                face_set_expr(FACE_HAPPY, 1.8f);
            }
        }
    }

    /* Smooth slide transition decay */
    s_nav.trans_offset_x *= powf(0.76f, dt * 60.0f);
    if (fabsf(s_nav.trans_offset_x) < 0.8f) s_nav.trans_offset_x = 0.0f;
    if (s_nav.indicator_timer > 0.0f) s_nav.indicator_timer -= dt;

    /* Global BOOT short press -> Home (Face) */
    if (in->boot_short_press) {
        if (s_nav.mode == APP_MODE_AUTH) {
            auth_cancel_challenge();
        }
        if (s_nav.mode != APP_MODE_FACE) {
            return_to_face(s_nav.mode == APP_MODE_FIDGET);
            return;
        }
    }

    /* Power key short press toggles Settings from Face or Fidgets */
    if (in->power_key_press && (s_nav.mode == APP_MODE_FACE || s_nav.mode == APP_MODE_FIDGET)) {
        destroy_current_fidget();
        settings_enter();
        s_nav.mode = APP_MODE_SETTINGS;
        return;
    }

    if (s_nav.mode == APP_MODE_FACE) {
        /* Pull down from top -> Settings menu */
        if (in->swipe_down) {
            settings_enter();
            s_nav.mode = APP_MODE_SETTINGS;
            return;
        }

        /* Swipe left/right (or tap far left/right edge zone) -> enter active fidgets */
        bool edge_tap_r = in->tap && (in->touch_x > GFX_W - 54.0f) && fabsf(in->touch_y - GFX_CY) < 110.0f;
        bool edge_tap_l = in->tap && (in->touch_x < 54.0f) && fabsf(in->touch_y - GFX_CY) < 110.0f;
        int active_n = fidget_catalogue_active_count();

        if (active_n > 0) {
            if (in->swipe_left || edge_tap_r) {
                int slot = (s_nav.active_slot < active_n) ? s_nav.active_slot : 0;
                enter_active_slot(slot, 1);
                return;
            }
            if (in->swipe_right || edge_tap_l) {
                enter_active_slot(active_n - 1, -1);
                return;
            }
        }

        face_tick(dt, in, true);
    } else if (s_nav.mode == APP_MODE_FIDGET) {
        if (in->edge_swipe_left) {
            enter_active_slot(s_nav.active_slot + 1, 1);
            return;
        }
        if (in->edge_swipe_right) {
            enter_active_slot(s_nav.active_slot - 1, -1);
            return;
        }
        if (in->tap && fabsf(in->touch_y - GFX_CY) < 70.0f) {
            if (in->touch_x > GFX_W - 34.0f) { enter_active_slot(s_nav.active_slot + 1, 1); return; }
            if (in->touch_x < 34.0f)         { enter_active_slot(s_nav.active_slot - 1, -1); return; }
        }

        const fidget_desc_t *f = fidget_catalogue_get_by_id(s_nav.current_id);
        if (f && f->tick) f->tick(dt, in);
    } else if (s_nav.mode == APP_MODE_SETTINGS) {
        if (!settings_tick(dt, in)) {
            return_to_face(false);
            return;
        }
    } else if (s_nav.mode == APP_MODE_WIFI_SETUP) {
        if (!wifi_screen_tick(dt, in)) {
            return_to_face(false);
            return;
        }
    } else if (s_nav.mode == APP_MODE_AUTH) {
        if (!auth_screen_tick(dt, in)) {
            return_to_face(false);
            return;
        }
    }
}

static void render_indicator_dots(gfx_ctx_t *g)
{
    if (s_nav.indicator_timer <= 0.0f) return;
    float fade = s_nav.indicator_timer / 0.45f;
    if (fade > 1.0f) fade = 1.0f;
    uint8_t alpha = (uint8_t)(fade * 225.0f);

    int total = fidget_catalogue_active_count();
    gfx_color_t accent = gfx_hex(storage_get_accent_hex());

    /* Sleek bottom progress arc showing position across enabled fidgets */
    float span = 1.15f;
    float a0 = 1.5708f - span * 0.5f;
    float a1 = 1.5708f + span * 0.5f;
    gfx_arc(g, GFX_CX, GFX_CY, 214.0f, a0, a1, 5.0f, gfx_hex(0x334155), (uint8_t)(alpha * 0.7f));

    float pos = (s_nav.mode == APP_MODE_FACE || total <= 0) ? 0.0f : ((float)(s_nav.active_slot + 1) / (float)total);
    float cur_a = a1 - pos * span;
    gfx_fill_circle_a(g, GFX_CX + cosf(cur_a) * 214.0f, GFX_CY + sinf(cur_a) * 214.0f, 6.0f, accent, alpha);

    char badge[32];
    if (s_nav.mode == APP_MODE_FACE) {
        snprintf(badge, sizeof(badge), "BOG");
    } else {
        const fidget_desc_t *f = fidget_catalogue_get_by_id(s_nav.current_id);
        if (total > 0) snprintf(badge, sizeof(badge), "%s %d/%d", f ? f->name : "", s_nav.active_slot + 1, total);
        else           snprintf(badge, sizeof(badge), "%s", f ? f->name : "");
    }
    int bw = (int)strlen(badge) * 12 + 24;
    gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, 396.0f, (float)bw, 28.0f, 14.0f, gfx_hex(0x0B1220), (uint8_t)(alpha * 0.85f));
    if (alpha > 80) {
        gfx_draw_text(g, GFX_CX - (bw - 24) / 2, 403, badge, 2, accent);
    }
}

static void render_ota_screen(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060911));
    int pct = ota_mgr_get_progress();
    bool active = ota_mgr_is_active();
    bool failed = (ota_mgr_get_error()[0] != '\0');

    gfx_color_t ring_col = failed ? gfx_hex(0xFF5C8A) :
                           (pct >= 100 ? gfx_hex(0x4ADE80) : gfx_hex(storage_get_accent_hex()));

    gfx_ring(g, GFX_CX, GFX_CY, 206.0f, 10.0f, gfx_hex(0x162234), 220);
    if (pct > 0) {
        float span = ((float)pct / 100.0f) * 6.283185f;
        gfx_arc(g, GFX_CX, GFX_CY, 206.0f, -1.5708f, -1.5708f + span, 11.0f, ring_col, 245);
    }

    const char *hdr = "FIRMWARE UPDATE";
    gfx_draw_text(g, GFX_CX - (int)strlen(hdr) * 6, 142, hdr, 2, gfx_hex(0x94A3B8));

    char ptxt[12];
    snprintf(ptxt, sizeof(ptxt), "%d%%", pct);
    gfx_draw_text(g, GFX_CX - (int)strlen(ptxt) * 15, 194, ptxt, 5, gfx_hex(0xF8FAFC));

    const char *st = ota_mgr_get_status();
    gfx_draw_text(g, GFX_CX - (int)strlen(st) * 6, 258, st, 2, ring_col);

    const char *ftr = active ? "DO NOT UNPLUG" : (failed ? "TAP TO CLOSE" : "PLEASE WAIT");
    gfx_draw_text(g, GFX_CX - (int)strlen(ftr) * 6, 298, ftr, 2, gfx_hex(0x64748B));
}

void nav_render(gfx_ctx_t *g)
{
    g->offset_x = (int16_t)roundf(s_nav.trans_offset_x);
    g->offset_y = 0;

    if (s_nav.mode == APP_MODE_FACE) {
        face_render(g);
    } else if (s_nav.mode == APP_MODE_FIDGET) {
        const fidget_desc_t *f = fidget_catalogue_get_by_id(s_nav.current_id);
        if (f && f->render) f->render(g);
    } else if (s_nav.mode == APP_MODE_SETTINGS) {
        settings_render(g);
    } else if (s_nav.mode == APP_MODE_WIFI_SETUP) {
        wifi_screen_render(g);
    } else if (s_nav.mode == APP_MODE_OTA) {
        render_ota_screen(g);
    } else if (s_nav.mode == APP_MODE_AUTH) {
        auth_screen_render(g);
    }

    g->offset_x = 0;
    g->offset_y = 0;
    render_indicator_dots(g);
}

app_mode_t nav_get_mode(void)
{
    return s_nav.mode;
}
