/* 18. Countdown Timer — spin dial to set, Bog panics as time runs out! */
#include "fidgets/fidget.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static struct {
    float set_sec;
    float rem_sec;
    bool running;
    bool ringing;
    bool spinning;
    float prev_ang;
    int last_step;
    float time_s;
    float ring_beep_t;
    int last_panic_sec;
    bool halfway_fired;
} s;

static void timer_create(void)
{
    memset(&s, 0, sizeof(s));
    s.set_sec = 30.0f;
    s.rem_sec = 30.0f;
    s.last_step = 6;
}

static void timer_tick(float dt, const bog_input_t *in)
{
    s.time_s += dt;

    if (s.ringing) {
        s.ring_beep_t -= dt;
        if (s.ring_beep_t <= 0.0f) {
            s.ring_beep_t = 0.45f;
            audio_play_sfx(SFX_DING, 1.25f, 0.90f);
        }
        if (in->tap || in->shake_event) {
            s.ringing = false;
            s.running = false;
            s.rem_sec = s.set_sec;
            s.halfway_fired = false;
            haptics_stop();
            audio_play_sfx(SFX_POP, 1.0f, 0.70f);
        }
        return;
    }

    float dx = in->touch_x - GFX_CX;
    float dy = in->touch_y - GFX_CY;
    float r  = hypotf(dx, dy);

    /* Spin outer dial when paused to set duration (5s .. 600s) */
    if (!s.running && in->touch_just_pressed && r > 95.0f) {
        s.spinning = true;
        s.prev_ang = atan2f(dy, dx);
    }
    if (s.spinning && in->touch_down && !s.running) {
        float ang = atan2f(dy, dx);
        float da = ang - s.prev_ang;
        while (da > M_PI)  da -= 2.0f * M_PI;
        while (da < -M_PI) da += 2.0f * M_PI;
        s.set_sec += da * (60.0f / (2.0f * M_PI));
        if (s.set_sec < 5.0f)   s.set_sec = 5.0f;
        if (s.set_sec > 600.0f) s.set_sec = 600.0f;
        s.rem_sec = roundf(s.set_sec / 5.0f) * 5.0f;
        if (s.rem_sec < 5.0f) s.rem_sec = 5.0f;
        int step = (int)(s.rem_sec / 5.0f);
        if (step != s.last_step) {
            s.last_step = step;
            audio_play_sfx(SFX_RATCHET_CW, 0.90f + (float)(step % 12) * 0.04f, 0.65f);
            haptics_play(HAPTIC_TICK);
        }
        s.prev_ang = ang;
    } else {
        s.spinning = false;
    }

    if (in->tap) {
        s.running = !s.running;
        s.last_panic_sec = (int)ceilf(s.rem_sec);
        if (s.running && s.rem_sec >= s.set_sec - 0.1f) s.halfway_fired = false;
        audio_play_sfx(s.running ? SFX_READY : SFX_CLICK, 1.0f, 0.80f);
        haptics_play(HAPTIC_CLICK);
    }

    if (s.running) {
        s.rem_sec -= dt;
        if (s.set_sec >= 20.0f && !s.halfway_fired && s.rem_sec <= s.set_sec * 0.5f && s.rem_sec > 0.0f) {
            s.halfway_fired = true;
            haptics_play(HAPTIC_DOUBLE);
        }
        if (s.rem_sec <= 10.0f && s.rem_sec > 0.0f) {
            int sec_i = (int)ceilf(s.rem_sec);
            if (sec_i != s.last_panic_sec) {
                s.last_panic_sec = sec_i;
                audio_play_sfx(SFX_CLICK, 1.1f + (10.0f - (float)sec_i) * 0.08f, 0.75f);
            }
        }
        if (s.rem_sec <= 0.0f) {
            s.rem_sec = 0.0f;
            s.running = false;
            s.ringing = true;
            s.ring_beep_t = 0.0f;
            haptics_play(HAPTIC_ALARM);
        }
    }
}

static void timer_render(gfx_ctx_t *g)
{
    float frac = (s.set_sec > 0.1f) ? (s.rem_sec / s.set_sec) : 0.0f;
    float panic = 0.0f;
    if (s.ringing) panic = 1.0f;
    else if (s.running && s.rem_sec < 12.0f) panic = (12.0f - s.rem_sec) / 12.0f;

    gfx_clear(g, s.ringing && ((int)(s.time_s * 8.0f) & 1) ? gfx_hex(0x2A0912) : gfx_hex(0x070B14));

    /* Outer progress dial */
    gfx_color_t ring_col = (panic > 0.4f) ? gfx_hex(0xFF4D6D) : ((panic > 0.05f) ? gfx_hex(0xFBBF24) : gfx_hex(0x00F5D4));
    gfx_ring(g, GFX_CX, GFX_CY, 206.0f, 14.0f, gfx_hex(0x162033), 230);
    if (frac > 0.005f) {
        gfx_arc(g, GFX_CX, GFX_CY, 206.0f, -M_PI * 0.5f, -M_PI * 0.5f + frac * 2.0f * M_PI, 14.0f, ring_col, 255);
    }

    /* Expressive mini-Bog inside the dial — panics as countdown gets low! */
    float jx = (panic > 0.1f) ? sinf(s.time_s * (26.0f + panic * 30.0f)) * (panic * 7.0f) : 0.0f;
    float jy = (panic > 0.1f) ? cosf(s.time_s * (22.0f + panic * 25.0f)) * (panic * 5.0f) : 0.0f;
    float eye_r = 26.0f + panic * 11.0f;
    float pupil_r = 12.0f - panic * 4.5f;

    float lx = GFX_CX - 48.0f + jx, rx = GFX_CX + 48.0f + jx, ey = 172.0f + jy;
    gfx_fill_circle(g, lx, ey, eye_r, gfx_hex(0xF8FAFC));
    gfx_fill_circle(g, rx, ey, eye_r, gfx_hex(0xF8FAFC));
    gfx_fill_circle(g, lx + jx * 0.5f, ey, pupil_r, gfx_hex(0x0B0F1A));
    gfx_fill_circle(g, rx + jx * 0.5f, ey, pupil_r, gfx_hex(0x0B0F1A));
    gfx_fill_circle(g, lx - 5, ey - 6, 4.0f, gfx_hex(0xFFFFFF));
    gfx_fill_circle(g, rx - 5, ey - 6, 4.0f, gfx_hex(0xFFFFFF));

    /* Worried eyebrows & sweat drop when panicking */
    if (panic > 0.15f) {
        gfx_capsule(g, lx - 24, ey - 32, lx + 18, ey - 42, 4.0f, ring_col, 255);
        gfx_capsule(g, rx - 18, ey - 42, rx + 24, ey - 32, 4.0f, ring_col, 255);
        float drop_y = 144.0f + fmodf(s.time_s * 55.0f, 36.0f);
        gfx_fill_circle(g, rx + 36, drop_y, 6.0f, gfx_hex(0x38BDF8));
        /* Screaming/panicking "O" mouth */
        gfx_fill_ellipse(g, GFX_CX + jx, 232.0f + jy, 16.0f + panic * 10.0f, 12.0f + panic * 14.0f, ring_col);
        gfx_fill_ellipse(g, GFX_CX + jx, 232.0f + jy, 10.0f + panic * 8.0f, 7.0f + panic * 10.0f, gfx_hex(0x140D1E));
    } else {
        /* Calm smile */
        gfx_arc(g, GFX_CX, 212.0f, 24.0f, 0.35f, M_PI - 0.35f, 5.5f, gfx_hex(0xF8FAFC), 255);
    }

    /* Digital readout below face */
    int sec_i = (int)ceilf(s.rem_sec);
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d", sec_i / 60, sec_i % 60);
    gfx_draw_text(g, GFX_CX - 75, 290, tbuf, 5, gfx_hex(0xF8FAFC));

    if (!s.running && !s.ringing) {
        gfx_draw_text(g, GFX_CX - 66, 356, "SPIN OR TAP", 2, gfx_hex(0x64748B));
    } else if (s.ringing) {
        gfx_draw_text(g, GFX_CX - 48, 356, "TIME UP!", 2, gfx_hex(0xFF4D6D));
    }
}

static void timer_destroy(void) { haptics_stop(); }

const fidget_desc_t g_fidget_timer = {
    .name = "Timer",
    .icon_glyph = "t",
    .accent_hex = 0xFBBF24,
    .create = timer_create,
    .tick = timer_tick,
    .render = timer_render,
    .destroy = timer_destroy,
};
