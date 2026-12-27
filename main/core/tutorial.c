#include "core/tutorial.h"
#include "core/haptics.h"
#include "core/storage.h"
#include "audio/audio_engine.h"
#include "voice/voice_engine.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#define TUT_STEPS 8

/* Physical side-button bezel angles on Waveshare ESP32-S3-Touch-AMOLED-1.75C:
 *   0 rad = 3 o'clock, negative = CCW (up), positive = CW (down).
 *   Top button (PWR) sits at ~2 o'clock (-28 deg = -0.49 rad).
 *   Bottom button (BOOT) sits at ~4 o'clock (+28 deg = +0.49 rad). */
#define BTN_TOP_ANGLE    (-0.49f)
#define BTN_BOTTOM_ANGLE (+0.49f)
#define BEZEL_TOP_ANGLE  (-1.5708f) /* 12 o'clock */

static struct {
    bool  active;
    int   step;
    float t;            /* time in current step */
    float fade;         /* 0..1 step transition fade */
    bool  celebrating;  /* short green checkmark beat after user performs the real move */
    float celeb_t;
    char  celeb_word[16];
    float poke_bounce;  /* micro-squash when face is poked on step 1 */
    bool  voice_started;   /* true while tutorial step 5 initiated a live PTT session */
    bool  voice_retry_hint;/* true if user released silently on step 5 */
    bool  voice_warmup_hold; /* true if user practiced hold while model was still warming up */
} s;

static void draw_text_centered(gfx_ctx_t *g, int cy_top, const char *txt, int scale, gfx_color_t col, uint8_t alpha)
{
    if (!txt || !txt[0]) return;
    int len = (int)strlen(txt);
    int w = len * 6 * scale - scale;
    gfx_draw_text_a(g, GFX_CX - w / 2, cy_top, txt, scale, col, alpha);
}

static void draw_mini_bog(gfx_ctx_t *g, float cx, float cy, float r, bool star_eyes, bool giggle, float t, uint8_t alpha)
{
    gfx_color_t green = gfx_hex(0x35C74A);
    gfx_color_t bg    = gfx_hex(0x0A1018);

    /* Subtle outer glow + crisp ring */
    gfx_glow_circle(g, cx, cy, r - 2.0f, r + 14.0f, green, (uint8_t)((int)alpha * 70 / 255));
    gfx_fill_circle_a(g, cx, cy, r, bg, alpha);
    gfx_ring(g, cx, cy, r, 4.0f, green, alpha);

    float bob = sinf(t * 2.8f) * 2.5f;
    float blink = 1.0f;
    float bcyc = fmodf(t, 3.6f);
    if (!star_eyes && !giggle && bcyc > 3.42f) {
        blink = 0.16f;
    }

    float ex = r * 0.30f;
    float ey = cy - r * 0.12f + bob;
    if (star_eyes) {
        gfx_color_t gold = gfx_hex(0xFFD166);
        float pulse = 1.0f + 0.10f * sinf(t * 6.5f);
        float sr = r * 0.24f * pulse;
        for (int side = -1; side <= 1; side += 2) {
            float sx = cx + (float)side * ex;
            gfx_capsule(g, sx, ey - sr, sx, ey + sr, 3.2f, gold, alpha);
            gfx_capsule(g, sx - sr, ey, sx + sr, ey, 3.2f, gold, alpha);
            float d = sr * 0.65f;
            gfx_capsule(g, sx - d, ey - d, sx + d, ey + d, 2.2f, gold, alpha);
            gfx_capsule(g, sx - d, ey + d, sx + d, ey - d, 2.2f, gold, alpha);
        }
    } else if (giggle) {
        /* Happy ^ ^ curved eyes */
        for (int side = -1; side <= 1; side += 2) {
            float sx = cx + (float)side * ex;
            gfx_arc(g, sx, ey + 5.0f, r * 0.18f, -2.65f, -0.49f, 4.5f, green, alpha);
        }
        /* Cute pink cheeks */
        gfx_fill_circle_a(g, cx - r * 0.48f, cy + r * 0.10f + bob, r * 0.11f, gfx_hex(0xFF5C8A), (uint8_t)(alpha * 0.65f));
        gfx_fill_circle_a(g, cx + r * 0.48f, cy + r * 0.10f + bob, r * 0.11f, gfx_hex(0xFF5C8A), (uint8_t)(alpha * 0.65f));
    } else {
        float ew = r * 0.16f;
        float eh = r * 0.32f * blink;
        if (eh < 4.0f) eh = 4.0f;
        gfx_fill_rrect_a(g, cx - ex - ew * 0.5f, ey - eh * 0.5f, ew, eh, ew * 0.48f, green, alpha);
        gfx_fill_rrect_a(g, cx + ex - ew * 0.5f, ey - eh * 0.5f, ew, eh, ew * 0.48f, green, alpha);
    }

    /* Warm smile arc */
    gfx_arc(g, cx, cy + r * 0.08f + bob, r * 0.34f, 0.38f, M_PI - 0.38f, 4.8f, green, alpha);
}

/* Draw a glowing pulsing bezel arc + animated outward-pointing arrow toward a side button */
static void draw_bezel_pointer(gfx_ctx_t *g, float angle_rad, gfx_color_t col, float t, uint8_t alpha)
{
    float pulse = 0.5f + 0.5f * sinf(t * 7.0f);
    float ca = cosf(angle_rad);
    float sa = sinf(angle_rad);
    float px = -sa;
    float py =  ca;

    /* Glowing bezel beacon arc hugging the exact button edge */
    gfx_arc(g, GFX_CX, GFX_CY, 224.0f, angle_rad - 0.24f, angle_rad + 0.24f,
            10.0f + pulse * 4.0f, col, (uint8_t)((0.45f + 0.55f * pulse) * (float)alpha));
    gfx_arc(g, GFX_CX, GFX_CY, 214.0f, angle_rad - 0.16f, angle_rad + 0.16f,
            4.0f, gfx_hex(0xFFFFFF), (uint8_t)((0.50f + 0.50f * pulse) * (float)alpha));

    /* Bouncing arrow pointing outward toward the physical button */
    float hop = sinf(t * 6.5f) * 8.0f;
    float tip_r  = 205.0f + hop;
    float tail_r = 152.0f + hop;
    float tx = GFX_CX + ca * tip_r;
    float ty = GFX_CY + sa * tip_r;
    float sx = GFX_CX + ca * tail_r;
    float sy = GFX_CY + sa * tail_r;

    gfx_capsule(g, sx, sy, tx, ty, 5.5f, col, alpha);
    /* Arrowhead wings */
    float back_x = tx - ca * 18.0f;
    float back_y = ty - sa * 18.0f;
    gfx_capsule(g, tx, ty, back_x + px * 15.0f, back_y + py * 15.0f, 5.0f, col, alpha);
    gfx_capsule(g, tx, ty, back_x - px * 15.0f, back_y - py * 15.0f, 5.0f, col, alpha);
}

static void draw_star_glyph(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t col, uint8_t alpha)
{
    /* Crisp 5-point star using capsules */
    for (int i = 0; i < 5; i++) {
        float a = -M_PI * 0.5f + (float)i * (2.0f * M_PI / 5.0f);
        gfx_capsule(g, cx, cy, cx + cosf(a) * r, cy + sinf(a) * r, r * 0.26f, col, alpha);
    }
    gfx_fill_circle_a(g, cx, cy, r * 0.38f, col, alpha);
}

static void draw_gear_glyph(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t col, uint8_t alpha)
{
    for (int i = 0; i < 8; i++) {
        float a = (float)i * (M_PI / 4.0f);
        gfx_capsule(g, cx + cosf(a) * (r * 0.65f), cy + sinf(a) * (r * 0.65f),
                    cx + cosf(a) * r, cy + sinf(a) * r, 4.0f, col, alpha);
    }
    gfx_ring(g, cx, cy, r * 0.62f, 6.0f, col, alpha);
    gfx_fill_circle_a(g, cx, cy, r * 0.25f, gfx_hex(0x060911), alpha);
}

static void draw_mic_glyph(gfx_ctx_t *g, float cx, float cy, gfx_color_t col, float lvl, bool listening, float t, uint8_t alpha)
{
    /* Soft radial glow behind the mic */
    float glow_r = listening ? (40.0f + lvl * 22.0f) : (32.0f + 4.0f * sinf(t * 3.5f));
    gfx_glow_circle(g, cx, cy - 4.0f, 18.0f, glow_r, col, (uint8_t)((int)alpha * (listening ? 120 : 65) / 255));

    /* Mic capsule body */
    gfx_fill_rrect_a(g, cx - 12.0f, cy - 28.0f, 24.0f, 34.0f, 12.0f, col, alpha);
    /* Cradle arc */
    gfx_arc(g, cx, cy - 2.0f, 20.0f, 0.15f, M_PI - 0.15f, 4.2f, col, alpha);
    /* Stand stem + base */
    gfx_capsule(g, cx, cy + 18.0f, cx, cy + 28.0f, 3.5f, col, alpha);
    gfx_capsule(g, cx - 13.0f, cy + 28.0f, cx + 13.0f, cy + 28.0f, 3.5f, col, alpha);

    /* Reactive soundwave equalizer bars flanking the mic */
    for (int side = -1; side <= 1; side += 2) {
        for (int b = 0; b < 2; b++) {
            float bx = cx + (float)side * (34.0f + (float)b * 14.0f);
            float ph = t * (listening ? 9.0f : 4.2f) + (float)b * 1.3f + (side > 0 ? 0.8f : 0.0f);
            float wv = 0.5f + 0.5f * sinf(ph);
            float bh = listening
                           ? (8.0f + (0.25f + lvl * 0.75f) * (14.0f + wv * 20.0f) * (b == 0 ? 1.0f : 0.72f))
                           : (6.0f + wv * (b == 0 ? 14.0f : 9.0f));
            gfx_capsule(g, bx, cy - 4.0f - bh * 0.5f, bx, cy - 4.0f + bh * 0.5f, 4.2f, col, alpha);
        }
    }
}

static void advance_step(int next_step)
{
    if (s.voice_started) {
        voice_ptt_end();
        s.voice_started = false;
    }
    s.step = next_step;
    s.t = 0.0f;
    s.fade = 0.0f;
    s.celebrating = false;
    s.celeb_t = 0.0f;
    s.poke_bounce = 0.0f;
    s.voice_retry_hint = false;
    s.voice_warmup_hold = false;
}

static void trigger_step_success(const char *word, sfx_id_t sfx, HapticEffect hap)
{
    if (s.celebrating) return;
    s.celebrating = true;
    s.celeb_t = 0.0f;
    strlcpy(s.celeb_word, word, sizeof(s.celeb_word));
    audio_play_sfx(sfx, 1.12f, 0.75f);
    haptics_play(hap);
}

void tutorial_enter(void)
{
    memset(&s, 0, sizeof(s));
    s.active = true;
    s.step = 0;
    s.fade = 0.0f;
    audio_play_sfx(SFX_POP, 1.12f, 0.65f);
    haptics_play_scaled(HAPTIC_POP, 0.65f);
}

void tutorial_exit(void)
{
    if (s.voice_started) {
        voice_ptt_end();
        s.voice_started = false;
    }
    s.active = false;
}

bool tutorial_is_active(void)
{
    return s.active;
}

int tutorial_get_step(void)
{
    return s.step;
}

tutorial_action_t tutorial_tick(float dt, const bog_input_t *in)
{
    if (!s.active) return TUT_ACT_DONE;

    s.t += dt;
    if (s.fade < 1.0f) {
        s.fade += dt / 0.18f;
        if (s.fade > 1.0f) s.fade = 1.0f;
    }
    if (s.poke_bounce > 0.0f) {
        s.poke_bounce -= dt * 3.5f;
        if (s.poke_bounce < 0.0f) s.poke_bounce = 0.0f;
    }

    if (s.celebrating) {
        s.celeb_t += dt;
        if (s.celeb_t >= 0.72f) {
            if (s.step + 1 < TUT_STEPS) {
                advance_step(s.step + 1);
            } else {
                s.active = false;
                return TUT_ACT_DONE;
            }
        }
        return TUT_ACT_NONE;
    }

    /* Common bottom SKIP zone on steps 0..5 (y = 410..452) */
    bool hit_skip = (s.step < TUT_STEPS - 1) && in->tap &&
                    in->touch_y >= 408.0f && fabsf(in->touch_x - GFX_CX) <= 85.0f;
    if (hit_skip) {
        s.active = false;
        audio_play_sfx(SFX_POP, 0.90f, 0.55f);
        haptics_play(HAPTIC_TICK);
        return TUT_ACT_SKIPPED;
    }

    /* Common bottom primary pill (START / NEXT / LET'S PLAY!) at y = 348..404 */
    bool hit_next = in->tap && in->touch_y >= 344.0f && in->touch_y <= 406.0f &&
                    fabsf(in->touch_x - GFX_CX) <= 105.0f;

    switch (s.step) {
    case 0: /* Welcome */
        if (hit_next || (in->tap && in->touch_y < 408.0f) ||
            in->power_key_press || in->boot_down_edge || in->boot_short_press) {
            if (in->boot_down_edge || in->boot_short_press) input_suppress_boot_press();
            audio_play_sfx(SFX_POP, 1.15f, 0.65f);
            haptics_play(HAPTIC_TICK);
            advance_step(1);
        }
        break;

    case 1: /* Tap Bog's face */
        if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(2);
        } else if (in->tap && in->touch_y >= 90.0f && in->touch_y <= 320.0f) {
            s.poke_bounce = 1.0f;
            trigger_step_success("NICE!", SFX_GIGGLE, HAPTIC_POP);
        }
        break;

    case 2: /* Top button -> Bubble Grid */
        if (in->power_key_press) {
            trigger_step_success("GOT IT!", SFX_SUCCESS, HAPTIC_CLICK);
        } else if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(3);
        }
        break;

    case 3: /* Swipe left & right between fidgets */
        if (in->swipe_left || in->swipe_right) {
            trigger_step_success("SMOOTH!", SFX_POP, HAPTIC_TICK);
        } else if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(4);
        }
        break;

    case 4: /* Bottom button -> Cycle favourites */
        if (in->boot_down_edge || in->boot_short_press || in->boot_single_press) {
            input_suppress_boot_press();
            trigger_step_success("AWESOME!", SFX_CLICK, HAPTIC_TICK);
        } else if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(5);
        }
        break;

    case 5: { /* Hold bottom button -> Talk to Bog (on-device voice commands) */
        voice_result_t vres;
        if (voice_poll_result(&vres)) {
            s.voice_started = false;
            if (vres.recognized || vres.raw_phonemes[0] != '\0') {
                s.voice_retry_hint = false;
                trigger_step_success("HEARD YOU!", SFX_SUCCESS, HAPTIC_SUCCESS);
            } else {
                s.voice_retry_hint = true;
                audio_play_sfx(SFX_ERROR, 1.0f, 0.55f);
                haptics_play(HAPTIC_TICK);
            }
            break;
        }

        if (s.voice_started) {
            if (!in->boot_held && voice_get_state() == VOICE_STATE_LISTENING) {
                voice_ptt_end();
            }
            break;
        }

        if (s.voice_warmup_hold) {
            if (!in->boot_held) {
                s.voice_warmup_hold = false;
                trigger_step_success("GOT IT!", SFX_SUCCESS, HAPTIC_SUCCESS);
            }
            break;
        }

        if (in->boot_long_press) {
            s.voice_retry_hint = false;
            voice_state_t vst = voice_get_state();
            if (vst == VOICE_STATE_IDLE) {
                haptics_play(HAPTIC_CLICK);
                audio_play_sfx(SFX_READY, 1.15f, 0.70f);
                voice_ptt_begin();
                s.voice_started = true;
            } else {
                /* Voice still warming up right after first boot: still reward the hold gesture */
                haptics_play(HAPTIC_CLICK);
                audio_play_sfx(SFX_READY, 1.15f, 0.70f);
                s.voice_warmup_hold = true;
            }
        } else if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(6);
        }
        break;
    }

    case 6: /* Swipe down from top on Face -> Settings */
        if (in->swipe_down) {
            trigger_step_success("PERFECT!", SFX_POP, HAPTIC_TICK);
        } else if (hit_next) {
            audio_play_sfx(SFX_CLICK, 1.10f, 0.60f);
            haptics_play(HAPTIC_TICK);
            advance_step(7);
        }
        break;

    case 7: /* All set! */
        if (hit_next || in->tap || in->power_key_press || in->boot_down_edge || in->boot_short_press) {
            if (in->boot_down_edge || in->boot_short_press) input_suppress_boot_press();
            s.active = false;
            audio_play_sfx(SFX_SUCCESS, 1.12f, 0.78f);
            haptics_play(HAPTIC_SUCCESS);
            return TUT_ACT_DONE;
        }
        break;
    }

    return TUT_ACT_NONE;
}

void tutorial_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060911));

    gfx_color_t green = gfx_hex(0x35C74A);
    gfx_color_t white = gfx_hex(0xF8FAFC);
    gfx_color_t muted = gfx_hex(0x94A3B8);
    uint8_t a = (uint8_t)(s.fade * 255.0f);

    /* Subtle rim ring */
    gfx_ring(g, GFX_CX, GFX_CY, 224.0f, 4.0f, gfx_hex(0x162234), 190);

    /* Progress dots near top (y = 44) */
    const float dot_gap = 18.0f;
    float dx0 = GFX_CX - (float)(TUT_STEPS - 1) * dot_gap * 0.5f;
    for (int i = 0; i < TUT_STEPS; i++) {
        float px = dx0 + (float)i * dot_gap;
        if (i == s.step) {
            gfx_fill_circle(g, px, 44.0f, 5.5f, green);
        } else if (i < s.step) {
            gfx_fill_circle(g, px, 44.0f, 3.8f, gfx_hex(0x4ADE80));
        } else {
            gfx_fill_circle(g, px, 44.0f, 3.2f, gfx_hex(0x334155));
        }
    }

    /* Step-specific visuals & copy */
    switch (s.step) {
    case 0: { /* Welcome */
        draw_mini_bog(g, GFX_CX, 162.0f, 64.0f, false, false, s.t, a);
        draw_text_centered(g, 248, "HI, I'M BOG!", 3, white, a);
        draw_text_centered(g, 286, "QUICK 1-MIN TOUR", 2, green, a);
        draw_text_centered(g, 312, "LEARN EVERY MOVE", 2, muted, a);
        break;
    }

    case 1: { /* Tap Bog's face */
        float r_face = 58.0f + s.poke_bounce * 8.0f;
        /* Expanding invite ripple */
        float cyc = fmodf(s.t * 0.9f, 1.0f);
        gfx_ring(g, GFX_CX, 166.0f, 62.0f + cyc * 34.0f, 3.0f, green,
                 (uint8_t)((1.0f - cyc) * 165.0f * s.fade));
        draw_mini_bog(g, GFX_CX, 166.0f, r_face, false, s.celebrating || s.poke_bounce > 0.1f, s.t, a);
        draw_text_centered(g, 248, "TAP MY FACE", 3, white, a);
        draw_text_centered(g, 286, "POKE ME TO REACT", 2, green, a);
        draw_text_centered(g, 312, "TRY TAPPING ABOVE!", 2, muted, a);
        break;
    }

    case 2: { /* Top button -> Bubble Grid (points directly to 2 o'clock) */
        draw_bezel_pointer(g, BTN_TOP_ANGLE, green, s.t, a);

        /* Mini 7-bubble honeycomb graphic slightly left of center to balance arrow */
        float hx = GFX_CX - 14.0f, hy = 158.0f;
        float br = 15.0f + 1.5f * sinf(s.t * 4.0f);
        static const uint32_t hcols[6] = { 0x38BDF8, 0xFF5C8A, 0xFFD166, 0x00F5D4, 0xA78BFA, 0x4ADE80 };
        for (int i = 0; i < 6; i++) {
            float ang = (float)i * (M_PI / 3.0f);
            gfx_fill_circle_a(g, hx + cosf(ang) * 36.0f, hy + sinf(ang) * 36.0f, 13.0f, gfx_hex(hcols[i]), a);
        }
        gfx_fill_circle_a(g, hx, hy, br, gfx_hex(0x0A1018), a);
        gfx_ring(g, hx, hy, br, 3.0f, green, a);
        gfx_fill_circle_a(g, hx - 4.0f, hy - 2.0f, 2.2f, green, a);
        gfx_fill_circle_a(g, hx + 4.0f, hy - 2.0f, 2.2f, green, a);

        draw_text_centered(g, 232, "TOP BUTTON", 3, green, a);
        draw_text_centered(g, 270, "OPENS BUBBLE GRID", 2, white, a);
        draw_text_centered(g, 294, "PICK ANY FIDGET", 2, muted, a);
        draw_text_centered(g, 318, "(PRESS AGAIN: HOME)", 2, muted, a);
        break;
    }

    case 3: { /* Swipe left & right */
        float sx = GFX_CX + sinf(s.t * 3.0f) * 62.0f;
        float cy = 158.0f;
        /* Track + sliding fidget orb */
        gfx_capsule(g, GFX_CX - 82.0f, cy, GFX_CX + 82.0f, cy, 4.0f, gfx_hex(0x1E293B), a);
        gfx_glow_circle(g, sx, cy, 18.0f, 34.0f, gfx_hex(0x00F5D4), (uint8_t)(a * 0.55f));
        gfx_fill_circle_a(g, sx, cy, 20.0f, gfx_hex(0x00F5D4), a);
        /* Left & right chevrons */
        float pulse = 0.55f + 0.45f * sinf(s.t * 5.0f);
        uint8_t ca = (uint8_t)(pulse * (float)a);
        gfx_capsule(g, GFX_CX - 102.0f, cy, GFX_CX - 84.0f, cy - 16.0f, 4.0f, white, ca);
        gfx_capsule(g, GFX_CX - 102.0f, cy, GFX_CX - 84.0f, cy + 16.0f, 4.0f, white, ca);
        gfx_capsule(g, GFX_CX + 102.0f, cy, GFX_CX + 84.0f, cy - 16.0f, 4.0f, white, ca);
        gfx_capsule(g, GFX_CX + 102.0f, cy, GFX_CX + 84.0f, cy + 16.0f, 4.0f, white, ca);

        draw_text_centered(g, 234, "SWIPE SIDEWAYS", 3, white, a);
        draw_text_centered(g, 274, "LEFT OR RIGHT TO", 2, gfx_hex(0x00F5D4), a);
        draw_text_centered(g, 298, "FLIP FIDGETS", 2, muted, a);
        draw_text_centered(g, 320, "TRY SWIPING NOW!", 2, muted, a);
        break;
    }

    case 4: { /* Bottom button -> Cycle favourites (points directly to 4 o'clock) */
        gfx_color_t gold = gfx_hex(0xFFD166);
        draw_bezel_pointer(g, BTN_BOTTOM_ANGLE, gold, s.t, a);

        /* 3 hopping favourite stars */
        int active_star = ((int)(s.t * 2.2f)) % 3;
        float sy = 152.0f;
        for (int i = 0; i < 3; i++) {
            float sx = GFX_CX - 56.0f + (float)i * 56.0f;
            bool on = (i == active_star);
            if (on) {
                gfx_glow_circle(g, sx, sy, 18.0f, 32.0f, gold, (uint8_t)(a * 0.55f));
            }
            draw_star_glyph(g, sx, sy, on ? 20.0f : 13.0f, on ? gold : gfx_hex(0x475569), a);
        }

        draw_text_centered(g, 226, "BOTTOM BUTTON", 3, gold, a);
        if (storage_get()->button_control) {
            draw_text_centered(g, 266, "CYCLE FAVOURITES", 2, white, a);
            draw_text_centered(g, 290, "1X: NEXT   2X: BACK", 2, muted, a);
            draw_text_centered(g, 314, "TRY PRESSING IT!", 2, muted, a);
        } else {
            draw_text_centered(g, 266, "PRESS TO GO HOME", 2, white, a);
            draw_text_centered(g, 292, "TRY PRESSING IT!", 2, muted, a);
        }
        break;
    }

    case 5: { /* Hold bottom button -> Talk to Bog (Voice Commands) */
        bool active_mic = s.voice_started || s.voice_warmup_hold;
        voice_state_t vst = voice_get_state();
        float lvl = s.voice_started ? voice_get_level() : (s.voice_warmup_hold ? 0.45f : 0.0f);
        gfx_color_t mic_col = (vst == VOICE_STATE_THINKING) ? gfx_hex(0xFFD166) : green;

        if (active_mic) {
            float ring_w = 8.0f + lvl * 12.0f;
            gfx_ring(g, GFX_CX, GFX_CY, 224.0f - ring_w * 0.35f, ring_w, mic_col, 220);
        } else {
            draw_bezel_pointer(g, BTN_BOTTOM_ANGLE, green, s.t, a);
        }

        draw_mic_glyph(g, GFX_CX - (active_mic ? 0.0f : 12.0f), 152.0f, mic_col, lvl, active_mic, s.t, a);

        if (active_mic) {
            const char *st_lbl = (vst == VOICE_STATE_THINKING) ? "THINKING..." : "SPEAK NOW!";
            draw_text_centered(g, 226, st_lbl, 3, mic_col, a);
            draw_text_centered(g, 268, "TRY: LAVA LAMP", 2, white, a);
            draw_text_centered(g, 294, "RELEASE WHEN DONE", 2, muted, a);
        } else {
            draw_text_centered(g, 226, "HOLD TO TALK", 3, green, a);
            draw_text_centered(g, 266, "HOLD BOTTOM BUTTON", 2, white, a);
            if (s.voice_retry_hint) {
                draw_text_centered(g, 292, "HOLD & SAY A PHRASE!", 2, gfx_hex(0xFFD166), a);
            } else {
                draw_text_centered(g, 292, "SAY \"LAVA LAMP\"", 2, muted, a);
            }
            draw_text_centered(g, 316, "OR \"OPEN SPINNER\"", 2, muted, a);
        }
        break;
    }

    case 6: { /* Swipe down from top on Face -> Settings */
        gfx_color_t sky = gfx_hex(0x38BDF8);
        float pulse = 0.5f + 0.5f * sinf(s.t * 6.0f);
        /* Top bezel arc at 12 o'clock */
        gfx_arc(g, GFX_CX, GFX_CY, 224.0f, BEZEL_TOP_ANGLE - 0.30f, BEZEL_TOP_ANGLE + 0.30f,
                10.0f + pulse * 3.0f, sky, (uint8_t)((0.5f + 0.5f * pulse) * (float)a));

        /* Animated downward swipe trail + chevron */
        float cyc = fmodf(s.t * 0.85f, 1.0f);
        float py = 74.0f + cyc * 64.0f;
        gfx_capsule(g, GFX_CX, 68.0f, GFX_CX, py, 4.0f, sky, (uint8_t)((1.0f - cyc * 0.4f) * (float)a));
        gfx_fill_circle_a(g, GFX_CX, py, 9.0f, sky, a);
        gfx_capsule(g, GFX_CX, py + 12.0f, GFX_CX - 12.0f, py, 3.5f, white, a);
        gfx_capsule(g, GFX_CX, py + 12.0f, GFX_CX + 12.0f, py, 3.5f, white, a);

        /* Gear icon below the swipe */
        draw_gear_glyph(g, GFX_CX, 184.0f, 24.0f, sky, a);

        draw_text_centered(g, 232, "SWIPE FROM TOP", 3, sky, a);
        draw_text_centered(g, 272, "ON THE FACE FOR", 2, white, a);
        draw_text_centered(g, 296, "SETTINGS & WIFI", 2, muted, a);
        draw_text_centered(g, 320, "TRY SWIPING DOWN!", 2, muted, a);
        break;
    }

    case 7: { /* All set! */
        draw_mini_bog(g, GFX_CX, 158.0f, 64.0f, true, false, s.t, a);
        /* Twinkling sparkles around Bog */
        for (int i = 0; i < 6; i++) {
            float ang = s.t * 0.9f + (float)i * (M_PI / 3.0f);
            float r_sp = 88.0f + 8.0f * sinf(s.t * 4.0f + (float)i);
            float sx = GFX_CX + cosf(ang) * r_sp;
            float sy = 158.0f + sinf(ang) * r_sp * 0.72f;
            gfx_fill_circle_a(g, sx, sy, 4.0f, (i & 1) ? gfx_hex(0xFFD166) : green, a);
        }
        draw_text_centered(g, 246, "YOU'RE READY!", 3, white, a);
        draw_text_centered(g, 286, "CUSTOMISE MORE AT", 2, muted, a);
        draw_text_centered(g, 310, "BOG.LOCAL", 2, green, a);
        break;
    }
    }

    /* Celebratory green checkmark overlay pill when user performs the real gesture */
    if (s.celebrating) {
        gfx_fill_rrect_a(g, GFX_CX - 104.0f, 346.0f, 208.0f, 48.0f, 24.0f, green, 255);
        draw_text_centered(g, 360, s.celeb_word, 3, gfx_hex(0x060911), 255);
        return;
    }

    /* Bottom action pill + subtle SKIP */
    const char *btn_lbl = (s.step == 0) ? "START" :
                          (s.step == TUT_STEPS - 1) ? "LET'S PLAY!" : "NEXT";
    int bw = (s.step == TUT_STEPS - 1) ? 186 : 148;
    gfx_color_t btn_bg = (s.step == 0 || s.step == TUT_STEPS - 1) ? green : gfx_hex(0x162234);
    gfx_color_t btn_fg = (s.step == 0 || s.step == TUT_STEPS - 1) ? gfx_hex(0x060911) : white;
    gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, 350.0f, (float)bw, 46.0f, 23.0f, btn_bg, a);
    if (s.step > 0 && s.step < TUT_STEPS - 1) {
        /* Subtle bright border on NEXT pill */
        gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, 350.0f, (float)bw, 46.0f, 23.0f, green, (uint8_t)(a * 0.22f));
    }
    draw_text_centered(g, 366, btn_lbl, 2, btn_fg, a);

    if (s.step < TUT_STEPS - 1) {
        draw_text_centered(g, 412, "SKIP", 2, gfx_hex(0x64748B), a);
    }
}
