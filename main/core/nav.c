#include "core/nav.h"
#include "core/power.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "core/settings.h"
#include "core/auth.h"
#include "core/wifi_screen.h"
#include "core/bogpass.h"
#include "core/bubble_grid.h"
#include "core/tutorial.h"
#include "core/egg.h"
#include "web/wifi_prov.h"
#include "web/ota_mgr.h"
#include "face/face_engine.h"
#include "fidgets/fidget_catalogue.h"
#include "audio/audio_engine.h"
#include "voice/voice_engine.h"
#include "voice/voice_commands.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    app_mode_t mode;
    app_mode_t grid_return_mode;
    int active_slot;         /* index into active enabled list (0 .. active_count-1) */
    int current_id;          /* canonical fidget ID currently running (-1 if none) */
    int cycle_last_id;       /* remembered canonical ID in favourites cycle (-1 on boot) */
    bool fidget_active;
    float indicator_timer;
    float trans_offset_x;
    float wrap_tick2_timer;  /* non-blocking 90 ms delay for wrap-around 2nd HAPTIC_TICK */

    /* Find-my-Bog state */
    float find_elapsed;
    float find_cycle_t;
    int   find_step;

    /* One-line celebratory toast banner (e.g. unlockables) */
    char  toast_msg[40];
    float toast_timer;

    /* On-device voice push-to-talk overlay animation phase */
    float voice_anim_t;
} s_nav;

static volatile bool s_req_reload = false;
static volatile bool s_req_home = false;
static volatile bool s_req_launch = false;
static volatile int  s_req_launch_id = -1;
static volatile bool s_req_wifi_screen = false;
static volatile bool s_req_wifi_force = false;
static volatile bool s_req_ota_screen = false;
static volatile bool s_req_auth_screen = false;
static volatile bool s_req_auth_dismiss = false;
static volatile bool s_req_find = false;
static volatile bool s_req_grid = false;
static volatile bool s_req_tutorial = false;
static volatile onboarding_cue_t s_req_onb_cue = ONB_CUE_NONE;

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

void nav_request_home(void)
{
    s_req_home = true;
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

void nav_request_find_start(void)
{
    s_req_find = true;
    power_set_find_active(true);
}

void nav_request_grid_open(void)
{
    s_req_grid = true;
}

void nav_request_tutorial_start(void)
{
    s_req_tutorial = true;
}

void nav_request_onboarding_cue(onboarding_cue_t cue)
{
    s_req_onb_cue = cue;
}

bool nav_is_finding(void)
{
    return (s_nav.mode == APP_MODE_FIND) || s_req_find;
}

void nav_show_toast(const char *msg, float duration_s)
{
    if (!msg || !msg[0]) return;
    strlcpy(s_nav.toast_msg, msg, sizeof(s_nav.toast_msg));
    s_nav.toast_timer = (duration_s > 0.5f) ? duration_s : 3.2f;
}

static void stop_find_mode(bool touched)
{
    power_set_find_active(false);
    audio_set_find_boost(false);
    haptics_stop();
    s_nav.mode = APP_MODE_FACE;
    s_nav.find_elapsed = 0.0f;
    s_nav.find_cycle_t = 0.0f;
    s_nav.find_step = 0;
    if (touched) {
        face_set_expr(FACE_HAPPY, 1.4f);
        face_impulse(1.08f, 0.94f, true);
        audio_play_sfx(SFX_POP, 1.15f, 0.70f);
    } else {
        face_set_expr(face_get_resting_expr(), 0.0f);
    }
}

static void destroy_current_fidget(void)
{
    s_nav.wrap_tick2_timer = 0.0f;
    haptics_stop();
    if (s_nav.fidget_active && s_nav.current_id >= 0) {
        const fidget_desc_t *old = fidget_catalogue_get_by_id(s_nav.current_id);
        if (old && old->destroy) old->destroy();
    }
    s_nav.fidget_active = false;
    s_nav.current_id = -1;
}

static void enter_fidget_by_id_ex(int canonical_id, int dir, bool play_default_fx)
{
    if (!fidget_catalogue_is_unlocked(canonical_id)) {
        return;
    }
    const fidget_desc_t *f = fidget_catalogue_get_by_id(canonical_id);
    if (!f) return;

    destroy_current_fidget();

    s_nav.mode = APP_MODE_FIDGET;
    s_nav.current_id = canonical_id;
    int slot = fidget_catalogue_find_active_slot(canonical_id);
    if (slot >= 0) s_nav.active_slot = slot;
    if (fidget_catalogue_find_cycle_slot(canonical_id) >= 0) {
        s_nav.cycle_last_id = canonical_id;
    }

    if (f->create) f->create();
    s_nav.fidget_active = true;
    s_nav.indicator_timer = 1.8f;
    s_nav.trans_offset_x = (float)dir * 145.0f;

    storage_set_last_fidget(canonical_id);
    storage_inc_total_fidgets();
    storage_record_fidget_play(canonical_id);
    if (play_default_fx) {
        audio_play_sfx(SFX_CLICK, 1.0f + (float)(canonical_id % 12) * 0.025f, 0.70f);
        haptics_play(HAPTIC_TICK);
    }
}

static void enter_fidget_by_id(int canonical_id, int dir)
{
    enter_fidget_by_id_ex(canonical_id, dir, true);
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

static void return_to_face_ex(bool check_milestone, bool via_long_press)
{
    storage_flush_stats();
    destroy_current_fidget();
    s_nav.mode = APP_MODE_FACE;
    s_nav.indicator_timer = 1.4f;
    s_nav.trans_offset_x = 0.0f;

    uint32_t tot = storage_get()->total_fidgets;
    if (via_long_press) {
        face_set_expr(FACE_HAPPY, 0.9f);
        face_impulse(1.06f, 0.95f, false);
        haptics_play(HAPTIC_SUCCESS);
        audio_play_sfx(SFX_POP, 1.0f, 0.42f);
    } else if (check_milestone && tot > 0 && (tot % 25 == 0)) {
        face_set_expr(FACE_PROUD, 2.2f);
        face_impulse(1.10f, 0.92f, true);
        audio_play_sfx(SFX_SUCCESS, 1.0f, 0.85f);
    } else {
        face_set_expr(FACE_HAPPY, 0.8f);
        audio_play_sfx(SFX_POP, 1.0f, 0.65f);
    }
}

static void return_to_face(bool check_milestone)
{
    return_to_face_ex(check_milestone, false);
}

static void boot_cycle_step(int delta)
{
    int cyc_n = fidget_catalogue_cycle_count();
    if (cyc_n <= 0) return;

    if (s_nav.mode == APP_MODE_AUTH) {
        auth_cancel_challenge();
    }

    int target_idx = 0;
    bool wrapped = false;

    if (s_nav.mode == APP_MODE_FACE) {
        /* From the face: single enters first favourite, double enters last favourite */
        target_idx = (delta > 0) ? 0 : (cyc_n - 1);
        wrapped = false;
    } else {
        int cur_cpos = (s_nav.mode == APP_MODE_FIDGET && s_nav.current_id >= 0)
                           ? fidget_catalogue_find_cycle_slot(s_nav.current_id)
                           : -1;
        if (cur_cpos < 0 && s_nav.cycle_last_id >= 0) {
            cur_cpos = fidget_catalogue_find_cycle_slot(s_nav.cycle_last_id);
        }

        if (cur_cpos < 0) {
            target_idx = (delta > 0) ? 0 : (cyc_n - 1);
            wrapped = false;
        } else if (delta > 0) {
            target_idx = cur_cpos + 1;
            if (target_idx >= cyc_n) {
                target_idx = 0;
                wrapped = true;
            }
        } else {
            target_idx = cur_cpos - 1;
            if (target_idx < 0) {
                target_idx = cyc_n - 1;
                wrapped = true;
            }
        }
    }

    int next_id = fidget_catalogue_cycle_id(target_idx);
    if (next_id < 0) return;

    s_nav.cycle_last_id = next_id;
    enter_fidget_by_id_ex(next_id, (delta > 0) ? 1 : -1, false);

    if (wrapped) {
        haptics_play(HAPTIC_TICK);
        s_nav.wrap_tick2_timer = 0.090f;
    } else {
        s_nav.wrap_tick2_timer = 0.0f;
        haptics_play(HAPTIC_CLICK);
    }
    /* Soft UI click when unmuted (quieter than fidget SFX) */
    audio_play_sfx(SFX_CLICK, wrapped ? 1.25f : 1.05f, 0.35f);
}

void nav_init(void)
{
    memset(&s_nav, 0, sizeof(s_nav));
    fidget_catalogue_rebuild_active();
    s_nav.mode = APP_MODE_FACE;
    s_nav.current_id = -1;
    s_nav.cycle_last_id = -1;
    int saved_slot = fidget_catalogue_find_active_slot(storage_get()->last_fidget);
    s_nav.active_slot = (saved_slot >= 0) ? saved_slot : 0;
    if (!storage_get()->hatched) {
        egg_enter();
        s_nav.mode = APP_MODE_EGG;
    } else if (!storage_get()->device_tour_done) {
        tutorial_enter();
        s_nav.mode = APP_MODE_TUTORIAL;
    }
}

static void celebrate_unlock(uint32_t newly_flags)
{
    if (!newly_flags) return;
    fidget_catalogue_rebuild_active();
    destroy_current_fidget();
    s_nav.mode = APP_MODE_FACE;
    s_nav.indicator_timer = 0.0f;
    s_nav.trans_offset_x = 0.0f;
    face_set_expr(FACE_SURPRISED, 2.8f);
    face_impulse(0.90f, 1.14f, true);
    audio_play_sfx(SFX_SURPRISED, 1.10f, 0.90f);
    audio_play_sfx(SFX_SUCCESS, 1.15f, 0.85f);
    haptics_play(HAPTIC_SUCCESS);

    if (newly_flags & BOG_UNLOCK_GOLD_BUBBLES) {
        nav_show_toast("GOLD BUBBLES UNLOCKED!", 3.8f);
    } else if (newly_flags & BOG_UNLOCK_GOLD_ACCENT) {
        nav_show_toast("GOLD ACCENT UNLOCKED!", 3.8f);
    } else if (newly_flags & BOG_UNLOCK_STAR_FACE) {
        nav_show_toast("NEW FACE UNLOCKED!", 3.8f);
    }
}

void nav_tick(float dt, const bog_input_t *in)
{
    storage_tick_flush(dt);
    /* Process thread-safe requests from Bog Studio web server */
    if (s_req_reload) {
        s_req_reload = false;
        fidget_catalogue_rebuild_active();
        if (s_nav.mode == APP_MODE_GRID) {
            bubble_grid_invalidate();
        } else if (s_nav.mode == APP_MODE_FIDGET && s_nav.current_id >= 0) {
            int slot = fidget_catalogue_find_active_slot(s_nav.current_id);
            if (slot >= 0) {
                s_nav.active_slot = slot;
                if (BOG_IS_CUSTOM_ID(s_nav.current_id)) {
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

    if (s_req_launch && s_nav.mode != APP_MODE_EGG) {
        s_req_launch = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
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
        s_req_find = false;
        s_req_grid = false;
        s_req_tutorial = false;
        s_req_onb_cue = ONB_CUE_NONE;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
        if (s_nav.mode == APP_MODE_FIND) {
            power_set_find_active(false);
            audio_set_find_boost(false);
        }
        destroy_current_fidget();
        s_nav.mode = APP_MODE_OTA;
        s_nav.indicator_timer = 0.0f;
        return;
    }

    if (s_req_find && s_nav.mode != APP_MODE_OTA && s_nav.mode != APP_MODE_EGG) {
        s_req_find = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
        destroy_current_fidget();
        s_nav.mode = APP_MODE_FIND;
        s_nav.find_elapsed = 0.0f;
        s_nav.find_cycle_t = 0.0f;
        s_nav.find_step = 0;
        s_nav.indicator_timer = 0.0f;
        power_set_find_active(true);
        audio_set_find_boost(true);
        face_set_expr(FACE_SURPRISED, 30.5f);
        face_impulse(0.88f, 1.15f, true);
        return;
    }

    if (s_req_auth_screen && s_nav.mode != APP_MODE_OTA && s_nav.mode != APP_MODE_EGG) {
        s_req_auth_screen = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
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

    /* Defer Wi-Fi setup screen until after first-boot Egg hatch + on-device onboarding tour */
    if (s_req_wifi_screen && s_nav.mode != APP_MODE_EGG && s_nav.mode != APP_MODE_TUTORIAL) {
        bool force = s_req_wifi_force;
        s_req_wifi_screen = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        destroy_current_fidget();
        wifi_screen_enter(force);
        s_nav.mode = APP_MODE_WIFI_SETUP;
        s_nav.indicator_timer = 0.0f;
        return;
    }

    const bog_power_status_t *pwr = power_get_status();

    /* Lock navigation during active OTA flash so updates can never be interrupted */
    if (s_nav.mode == APP_MODE_OTA || ota_mgr_is_active()) {
        if (!ota_mgr_is_active() && in->tap) {
            return_to_face(false);
        }
        return;
    }

    /* Non-blocking wrap-around second haptic TICK (90 ms after first) */
    if (s_nav.wrap_tick2_timer > 0.0f) {
        s_nav.wrap_tick2_timer -= dt;
        if (s_nav.wrap_tick2_timer <= 0.0f) {
            s_nav.wrap_tick2_timer = 0.0f;
            haptics_play(HAPTIC_TICK);
        }
    }

    /* Toast countdown */
    if (s_nav.toast_timer > 0.0f) {
        s_nav.toast_timer -= dt;
        if (s_nav.toast_timer < 0.0f) s_nav.toast_timer = 0.0f;
    }

    if (s_req_home) {
        s_req_home = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
        return_to_face(s_nav.mode == APP_MODE_FIDGET);
        return;
    }

    /* First-boot Egg hatching screen: uninterrupted until Bog hatches (no timeout, no wrong answers) */
    if (s_nav.mode == APP_MODE_EGG) {
        s_req_home = false;
        s_req_launch = false;
        s_req_grid = false;
        s_req_tutorial = false;
        s_req_onb_cue = ONB_CUE_NONE;
        if (in && (in->tap || in->touch_down || in->shake_event)) {
            power_wake_now();
        }
        egg_action_t eact = egg_tick(dt, in);
        if (eact == EGG_ACT_HATCHED) {
            if (!storage_get()->device_tour_done) {
                tutorial_enter();
                s_nav.mode = APP_MODE_TUTORIAL;
            } else {
                s_nav.mode = APP_MODE_FACE;
                face_set_expr(FACE_HAPPY, 1.2f);
            }
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
        }
        return;
    }

    /* Poll completed on-device voice recognition results on the main UI thread
     * (skipped during APP_MODE_TUTORIAL so onboarding Step 5 handles voice interactively). */
    if (s_nav.mode != APP_MODE_TUTORIAL) {
        voice_result_t vres;
        if (voice_poll_result(&vres)) {
            char vtoast[40] = "";
            bool ok = false;
            if (vres.recognized) {
                ok = voice_commands_execute(vres.command_id, vtoast, sizeof(vtoast));
            } else if (vres.raw_phonemes[0] != '\0') {
                /* Compositional phoneme fallback (e.g. "a blue pink lava lamp" or accented "open spinner") */
                ok = voice_commands_execute_phonemes(vres.raw_phonemes, vtoast, sizeof(vtoast));
            }

            if (ok) {
                haptics_play(HAPTIC_SUCCESS);
                if (!audio_is_muted()) {
                    audio_play_sfx(SFX_SUCCESS, 1.0f, 0.75f);
                }
                if (vtoast[0] != '\0') {
                    nav_show_toast(vtoast, 2.5f);
                }
            } else {
                haptics_play(HAPTIC_ERROR);
                audio_play_sfx(SFX_ERROR, 1.0f, 0.55f);
                nav_show_toast(vtoast[0] ? vtoast : "DIDN'T CATCH THAT", 2.0f);
            }
        }

        /* Active push-to-talk session: keep animating overlay and notify on bottom-button release */
        if (voice_is_active()) {
            s_nav.voice_anim_t += dt;
            if (!in->boot_held && voice_get_state() == VOICE_STATE_LISTENING) {
                voice_ptt_end();
            }
            /* Keep face alive gently while listening on Face screen */
            if (s_nav.mode == APP_MODE_FACE) {
                face_tick(dt, in, false);
            }
            return;
        }
    }

    /* Critical <= 2% clean goodbye shutdown sequence */
    if (pwr->crit_shutdown_active) {
        s_req_grid = false;
        s_req_tutorial = false;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode == APP_MODE_TUTORIAL) tutorial_exit();
        if (s_nav.mode == APP_MODE_FIND) {
            power_set_find_active(false);
            audio_set_find_boost(false);
        }
        if (s_nav.mode != APP_MODE_FACE) {
            destroy_current_fidget();
            s_nav.mode = APP_MODE_FACE;
            s_nav.indicator_timer = 0.0f;
        }
        face_set_resting_expr(FACE_SLEEPY);
        face_set_expr(FACE_SLEEPY, 0.0f);
        face_show_glyph(FACE_GLYPH_ZZZ, 1.0f, pwr->battery_pct);
        face_tick(dt, in, false);
        return;
    }

    /* Find-my-Bog active mode: loud chirp + full-bright surprised flash + haptics, stop on touch/button or 30s */
    if (s_nav.mode == APP_MODE_FIND) {
        if (in->touch_down || in->touch_just_pressed || in->tap ||
            in->boot_down_edge || in->boot_short_press || in->power_key_press) {
            if (in->boot_down_edge || in->boot_short_press) {
                input_suppress_boot_press();
            }
            stop_find_mode(true);
            return;
        }
        s_nav.find_elapsed += dt;
        if (s_nav.find_elapsed >= 30.0f) {
            stop_find_mode(false);
            return;
        }
        power_wake_now();
        s_nav.find_cycle_t += dt;
        if (s_nav.find_step == 0) {
            audio_play_sfx(SFX_SURPRISED, 1.25f, 1.35f);
            haptics_play(HAPTIC_DOUBLE);
            face_set_expr(FACE_SURPRISED, 2.0f);
            face_impulse(0.88f, 1.15f, true);
            s_nav.find_step = 1;
        } else if (s_nav.find_step == 1 && s_nav.find_cycle_t >= 0.18f) {
            audio_play_sfx(SFX_DING, 1.35f, 1.35f);
            s_nav.find_step = 2;
        } else if (s_nav.find_step == 2 && s_nav.find_cycle_t >= 0.36f) {
            audio_play_sfx(SFX_SURPRISED, 1.55f, 1.35f);
            haptics_play(HAPTIC_CLICK);
            s_nav.find_step = 3;
        } else if (s_nav.find_cycle_t >= 1.25f) {
            s_nav.find_cycle_t = 0.0f;
            s_nav.find_step = 0;
        }
        face_tick(dt, in, false);
        return;
    }

    if (s_req_onb_cue != ONB_CUE_NONE &&
        s_nav.mode != APP_MODE_OTA && s_nav.mode != APP_MODE_AUTH &&
        s_nav.mode != APP_MODE_FIND && !pwr->crit_shutdown_active) {
        onboarding_cue_t cue = s_req_onb_cue;
        s_req_onb_cue = ONB_CUE_NONE;
        if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
        if (s_nav.mode != APP_MODE_FACE) {
            destroy_current_fidget();
            s_nav.mode = APP_MODE_FACE;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
        }
        power_wake_now();
        if (cue == ONB_CUE_WELCOME) {
            face_set_expr(FACE_HAPPY, 12.0f);
            face_impulse(1.06f, 0.94f, true);
        } else if (cue == ONB_CUE_WIFI_OK) {
            face_set_expr(FACE_VERY_HAPPY, 4.0f);
            face_impulse(1.12f, 0.88f, true);
            audio_play_sfx(SFX_SUCCESS, 1.08f, 0.72f);
            haptics_play(HAPTIC_SUCCESS);
        } else if (cue == ONB_CUE_DONE) {
            face_set_expr(FACE_STAR_EYES, 4.5f);
            face_impulse(1.14f, 0.88f, true);
            audio_play_sfx(SFX_SUCCESS, 1.12f, 0.75f);
            haptics_play(HAPTIC_SUCCESS);
        }
    }

    /* Power / sleep / battery -> Face resting personality
     * Note: If the screen sleeps while a fidget is active, keep the fidget loaded so eyes-free
     * button presses resume the cycle right from that position.
     * Exception: if a BogPass meeting happened while asleep, reveal it first on wake! */
    if (pwr->just_woke) {
        char peer_nick[BOGPASS_NICK_MAX + 1] = {0};
        if (bogpass_consume_sleep_reveal(peer_nick, sizeof(peer_nick))) {
            destroy_current_fidget();
            s_nav.mode = APP_MODE_FACE;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
            face_trigger_bogpass_wake();
            haptics_play(HAPTIC_HEARTBEAT);
        } else if (s_nav.mode == APP_MODE_FACE) {
            face_trigger_wake_sequence();
        }
    }

    /* Awake BogPass meeting reveal (surprised -> delighted + soft 2-note chirp + SUCCESS) */
    if (pwr->sleep_state != PWR_DISPLAY_OFF &&
        (s_nav.mode == APP_MODE_FACE || s_nav.mode == APP_MODE_FIDGET)) {
        char peer_nick[BOGPASS_NICK_MAX + 1] = {0};
        if (bogpass_consume_awake_reveal(peer_nick, sizeof(peer_nick))) {
            if (s_nav.mode != APP_MODE_FACE) {
                destroy_current_fidget();
                s_nav.mode = APP_MODE_FACE;
                s_nav.indicator_timer = 0.0f;
                s_nav.trans_offset_x = 0.0f;
            }
            face_trigger_bogpass_awake();
            audio_play_sfx(SFX_SUCCESS, 1.08f, 0.58f);
            haptics_play(HAPTIC_SUCCESS);
        }
    }
    if (pwr->sleep_state == PWR_DIM_SLEEPY) {
        if (s_nav.mode == APP_MODE_FACE) {
            face_set_sleepy_mode(true);
            face_set_resting_expr(FACE_SLEEPY);
        }
    } else if (pwr->sleep_state == PWR_ACTIVE) {
        if (s_nav.mode == APP_MODE_FACE) {
            face_set_sleepy_mode(false);
            if (pwr->plugged_charging) {
                face_set_resting_expr(FACE_CONTENT);
            } else if (pwr->low_batt_5) {
                face_set_resting_expr(FACE_DIZZY);
            } else if (pwr->low_battery) {
                face_set_resting_expr(FACE_SLEEPY);
            } else {
                face_set_resting_expr(FACE_NEUTRAL);
            }
        }
    }
    if (pwr->low_batt_5_chirp) {
        /* One soft low-battery chirp the first time <= 5% is crossed per charge cycle */
        audio_play_sfx(SFX_ERROR, 1.80f, 0.42f);
        if (s_nav.mode == APP_MODE_FACE) {
            face_show_glyph(FACE_GLYPH_LOW_BATTERY, 3.5f, pwr->battery_pct);
        }
    } else if (pwr->low_batt_notify && s_nav.mode == APP_MODE_FACE) {
        face_show_glyph(FACE_GLYPH_LOW_BATTERY, 3.0f, pwr->battery_pct);
    }
    if (pwr->just_charged_full && s_nav.mode == APP_MODE_FACE) {
        face_set_expr(FACE_PROUD, 2.5f);
        face_impulse(1.08f, 0.94f, true);
        audio_play_sfx(SFX_SUCCESS, 1.1f, 0.8f);
    }

    /* Smooth slide transition decay */
    s_nav.trans_offset_x *= powf(0.76f, dt * 60.0f);
    if (fabsf(s_nav.trans_offset_x) < 0.8f) s_nav.trans_offset_x = 0.0f;
    if (s_nav.indicator_timer > 0.0f) s_nav.indicator_timer -= dt;

    /* BOOT button control (ignored while Wi-Fi setup screen is open, OTA is running, or <=2% goodnight —
     * NOT blocked by a background fallback Bog-Setup AP when using Bog offline!) */
    bool boot_ignored = (s_nav.mode == APP_MODE_WIFI_SETUP) || ota_mgr_is_active();

    if (s_req_tutorial) {
        s_req_tutorial = false;
        if (!ota_mgr_is_active()) {
            if (s_nav.mode == APP_MODE_GRID) bubble_grid_close();
            destroy_current_fidget();
            tutorial_enter();
            s_nav.mode = APP_MODE_TUTORIAL;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
            power_wake_now();
            return;
        }
    }

    /* On-Bog interactive guided tour handles all touch + top/bottom button prompts directly */
    if (s_nav.mode == APP_MODE_TUTORIAL) {
        tutorial_action_t tact = tutorial_tick(dt, in);
        if (tact == TUT_ACT_DONE || tact == TUT_ACT_SKIPPED) {
            storage_set_device_tour_done(true);
            if (s_req_wifi_screen && !wifi_is_connected()) {
                bool force = s_req_wifi_force;
                s_req_wifi_screen = false;
                wifi_screen_enter(force);
                s_nav.mode = APP_MODE_WIFI_SETUP;
                s_nav.indicator_timer = 0.0f;
                s_nav.trans_offset_x = 0.0f;
            } else {
                s_req_wifi_screen = false;
                return_to_face(false);
            }
        }
        return;
    }

    if (s_req_grid) {
        s_req_grid = false;
        if (!boot_ignored && s_nav.mode != APP_MODE_GRID) {
            s_nav.grid_return_mode = s_nav.mode;
            destroy_current_fidget();
            bubble_grid_open(false);
            s_nav.mode = APP_MODE_GRID;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
            return;
        }
    }

    /* When inside the Bubble Grid, let the grid handle BOOT short-press / touch directly */
    if (s_nav.mode == APP_MODE_GRID) {
        if (!boot_ignored && storage_get()->button_control && in->boot_down_edge) {
            haptics_play(HAPTIC_TICK);
        }
        int launch_id = -1;
        grid_action_t act = bubble_grid_tick(dt, in, &launch_id);
        if (act == GRID_ACT_CLOSE_FACE) {
            return_to_face(false);
        } else if (act == GRID_ACT_CLOSE_PREV) {
            if (s_nav.grid_return_mode == APP_MODE_SETTINGS) {
                settings_enter();
                s_nav.mode = APP_MODE_SETTINGS;
            } else {
                return_to_face(false);
            }
        } else if (act == GRID_ACT_OPEN_SETTINGS) {
            settings_enter();
            s_nav.mode = APP_MODE_SETTINGS;
        } else if (act == GRID_ACT_LAUNCH_FIDGET && launch_id >= 0) {
            enter_fidget_by_id_ex(launch_id, 0, false);
        }
        return;
    }

    /* Top (PMIC power) key short press:
     *   - inside a fidget -> return home to Face
     *   - on Face -> open Honeycomb Bubble Grid
     * Only blocked during active OTA (NOT by a background Wi-Fi fallback AP when the user is
     * already on Face or inside a fidget). Handled ahead of BOOT cycling so it is never dropped. */
    if (!ota_mgr_is_active() && in->power_key_press) {
        if (s_nav.mode == APP_MODE_FIDGET) {
            return_to_face_ex(true, true);
            return;
        }
        if (s_nav.mode == APP_MODE_FACE) {
            s_nav.grid_return_mode = APP_MODE_FACE;
            bubble_grid_open(false);
            s_nav.mode = APP_MODE_GRID;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
            return;
        }
    }

    if (!boot_ignored) {
        if (storage_get()->button_control) {
            if (in->boot_down_edge) {
                /* Instant haptic acknowledgement on every press-down */
                s_nav.wrap_tick2_timer = 0.0f;
                haptics_play(HAPTIC_TICK);
            }
            if (in->boot_long_press) {
                s_nav.wrap_tick2_timer = 0.0f;
                if (s_nav.mode == APP_MODE_AUTH) {
                    auth_cancel_challenge();
                    return_to_face_ex(false, true);
                    return;
                }
                if (s_nav.mode == APP_MODE_FACE || s_nav.mode == APP_MODE_FIDGET) {
                    /* Hold bottom button -> on-device voice push-to-talk */
                    voice_state_t vst = voice_get_state();
                    if (vst == VOICE_STATE_IDLE) {
                        s_nav.voice_anim_t = 0.0f;
                        haptics_play(HAPTIC_CLICK);
                        audio_play_sfx(SFX_READY, 1.15f, 0.70f);
                        voice_ptt_begin();
                    } else if (vst == VOICE_STATE_LOADING) {
                        nav_show_toast("VOICE WARMING UP...", 1.5f);
                    } else if (vst == VOICE_STATE_UNAVAILABLE) {
                        nav_show_toast("VOICE UNAVAILABLE", 1.8f);
                    }
                    return;
                }
                return_to_face_ex(false, true);
                return;
            }
            if (in->boot_double_press) {
                boot_cycle_step(-1);
                return;
            }
            if (in->boot_single_press) {
                boot_cycle_step(+1);
                return;
            }
        } else {
            if (in->boot_long_press &&
                (s_nav.mode == APP_MODE_FACE || s_nav.mode == APP_MODE_FIDGET)) {
                voice_state_t vst = voice_get_state();
                if (vst == VOICE_STATE_IDLE) {
                    s_nav.voice_anim_t = 0.0f;
                    haptics_play(HAPTIC_CLICK);
                    audio_play_sfx(SFX_READY, 1.15f, 0.70f);
                    voice_ptt_begin();
                } else if (vst == VOICE_STATE_LOADING) {
                    nav_show_toast("VOICE WARMING UP...", 1.5f);
                } else if (vst == VOICE_STATE_UNAVAILABLE) {
                    nav_show_toast("VOICE UNAVAILABLE", 1.8f);
                }
                return;
            }
            if (in->boot_short_press) {
                /* Legacy mode (Button control = Off): short press returns to Face */
                if (s_nav.mode == APP_MODE_AUTH) {
                    auth_cancel_challenge();
                }
                if (s_nav.mode != APP_MODE_FACE) {
                    return_to_face(s_nav.mode == APP_MODE_FIDGET);
                    return;
                }
            }
        }
    }

    if (s_nav.mode == APP_MODE_FACE) {
        /* Touch-and-hold on Face (>= 500 ms with < 10 px movement) -> Bubble Grid */
        if (!boot_ignored && in->touch_down && in->touch_hold_s >= 0.50f && in->touch_max_dist < 10.0f) {
            s_nav.grid_return_mode = APP_MODE_FACE;
            bubble_grid_open(true);
            s_nav.mode = APP_MODE_GRID;
            s_nav.indicator_timer = 0.0f;
            s_nav.trans_offset_x = 0.0f;
            return;
        }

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

        /* Record fidget interaction for unlockables (once per touch gesture or shake) */
        if (in->touch_just_pressed || in->shake_event) {
            uint32_t newly = storage_record_interaction(power_get_current_day());
            if (newly) {
                celebrate_unlock(newly);
                return;
            }
        }
    } else if (s_nav.mode == APP_MODE_SETTINGS) {
        if (!settings_tick(dt, in)) {
            return_to_face(false);
            return;
        }
    } else if (s_nav.mode == APP_MODE_WIFI_SETUP) {
        if (!wifi_screen_tick(dt, in)) {
            if (!storage_get()->device_tour_done) {
                tutorial_enter();
                s_nav.mode = APP_MODE_TUTORIAL;
                s_nav.indicator_timer = 0.0f;
                s_nav.trans_offset_x = 0.0f;
            } else {
                return_to_face(false);
            }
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

static void render_find_screen(gfx_ctx_t *g)
{
    face_render(g);
    float pulse = 0.5f + 0.5f * sinf(s_nav.find_elapsed * 16.0f);
    gfx_color_t flash_col = (pulse > 0.5f) ? gfx_hex(0xFFFFFF) : gfx_hex(0x38BDF8);
    gfx_ring(g, GFX_CX, GFX_CY, 222.0f, 14.0f, flash_col, (uint8_t)(130 + pulse * 120));
    gfx_ring(g, GFX_CX, GFX_CY, 206.0f, 6.0f, gfx_hex(0xFFD166), (uint8_t)(90 + pulse * 140));

    const char *lbl = "TAP TO STOP";
    int lw = (int)strlen(lbl) * 12 + 28;
    gfx_fill_rrect_a(g, GFX_CX - lw * 0.5f, 386.0f, (float)lw, 34.0f, 17.0f, gfx_hex(0x0B1220), 230);
    gfx_draw_text(g, GFX_CX - (lw - 28) / 2, 396, lbl, 2, gfx_hex(0xFFD166));
}

static void render_toast_banner(gfx_ctx_t *g)
{
    if (s_nav.toast_timer <= 0.0f || !s_nav.toast_msg[0]) return;
    float fade = s_nav.toast_timer / 0.45f;
    if (fade > 1.0f) fade = 1.0f;
    uint8_t alpha = (uint8_t)(fade * 245.0f);
    int tw = (int)strlen(s_nav.toast_msg) * 12;
    int bw = tw + 30;
    if (bw > 410) bw = 410;
    gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, 68.0f, (float)bw, 34.0f, 17.0f, gfx_hex(0x141B2D), alpha);
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 6.0f, gfx_hex(0xFFD700), (uint8_t)(fade * 140.0f));
    if (alpha > 80) {
        gfx_draw_text(g, GFX_CX - tw / 2, 78, s_nav.toast_msg, 2, gfx_hex(0xFFD700));
    }
}

static void render_voice_overlay(gfx_ctx_t *g)
{
    if (!voice_is_active()) return;

    voice_state_t vst = voice_get_state();
    float lvl = voice_get_level();
    float pulse = 0.5f + 0.5f * sinf(s_nav.voice_anim_t * 6.5f);
    gfx_color_t col = (vst == VOICE_STATE_THINKING) ? gfx_hex(0xFFD166) : gfx_hex(0x35C74A);

    /* Reactive outer Bog Green bezel halo */
    float ring_w = 8.0f + lvl * 12.0f + pulse * 3.0f;
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f - ring_w * 0.35f, ring_w, col, 220);
    gfx_ring(g, GFX_CX, GFX_CY, 210.0f - lvl * 10.0f, 3.0f, col, (uint8_t)(90 + (int)(lvl * 120.0f)));

    /* Bottom status pill with 5 live equalizer bars */
    const float pw = 236.0f;
    const float ph = 72.0f;
    const float px = GFX_CX - pw * 0.5f;
    const float py = 330.0f;
    gfx_fill_rrect_a(g, px, py, pw, ph, 24.0f, gfx_hex(0x0B1016), 235);

    const char *label = (vst == VOICE_STATE_THINKING) ? "THINKING..." : "SPEAK NOW";
    int tw = (int)strlen(label) * 12;
    gfx_draw_text(g, GFX_CX - tw / 2, (int)py + 12, label, 2, col);

    /* 5 animated audio bars reacting to live ES7210 mic level */
    const float bar_w = 10.0f;
    const float bar_gap = 10.0f;
    const float total_w = 5.0f * bar_w + 4.0f * bar_gap;
    const float bx0 = GFX_CX - total_w * 0.5f;
    const float base_y = py + ph - 12.0f;
    for (int i = 0; i < 5; i++) {
        float phase = s_nav.voice_anim_t * (7.0f + (float)i * 1.4f) + (float)i * 1.1f;
        float wave = 0.5f + 0.5f * sinf(phase);
        float weight = (i == 2) ? 1.0f : ((i == 1 || i == 3) ? 0.82f : 0.62f);
        float bh = (vst == VOICE_STATE_THINKING)
                       ? (6.0f + wave * 14.0f)
                       : (5.0f + (0.18f + lvl * 0.82f) * (10.0f + wave * 16.0f) * weight);
        if (bh > 26.0f) bh = 26.0f;
        gfx_fill_rrect_a(g, bx0 + (float)i * (bar_w + bar_gap), base_y - bh,
                         bar_w, bh, 5.0f, col, 245);
    }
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
    } else if (s_nav.mode == APP_MODE_FIND) {
        render_find_screen(g);
    } else if (s_nav.mode == APP_MODE_GRID) {
        bubble_grid_render(g);
    } else if (s_nav.mode == APP_MODE_TUTORIAL) {
        tutorial_render(g);
    } else if (s_nav.mode == APP_MODE_EGG) {
        egg_render(g);
    }

    g->offset_x = 0;
    g->offset_y = 0;
    if (s_nav.mode != APP_MODE_FIND && s_nav.mode != APP_MODE_GRID &&
        s_nav.mode != APP_MODE_TUTORIAL && s_nav.mode != APP_MODE_EGG) {
        render_indicator_dots(g);
    }
    if (s_nav.mode != APP_MODE_TUTORIAL && s_nav.mode != APP_MODE_EGG) {
        render_voice_overlay(g);
    }
    render_toast_banner(g);
}

app_mode_t nav_get_mode(void)
{
    return s_nav.mode;
}

int nav_get_current_id(void)
{
    return (s_nav.mode == APP_MODE_FIDGET) ? s_nav.current_id : -1;
}
