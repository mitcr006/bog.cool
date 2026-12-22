/* 17. Stopwatch — tap to start/stop, big crisp digits, rotating arc, lap splits */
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
    bool running;
    float elapsed;
    float laps[3];
    int lap_count;
    float flash_t;
} s;

static void sw_create(void)
{
    memset(&s, 0, sizeof(s));
}

static void fmt_time(float sec, char *out, size_t n)
{
    int total_cs = (int)(sec * 100.0f);
    int cs = total_cs % 100;
    int ss = (total_cs / 100) % 60;
    int mm = (total_cs / 6000) % 100;
    snprintf(out, n, "%02d:%02d.%02d", mm, ss, cs);
}

static void sw_tick(float dt, const bog_input_t *in)
{
    if (s.running) s.elapsed += dt;
    if (s.flash_t > 0.0f) s.flash_t -= dt;

    if (in->tap) {
        /* Bottom pills: LAP (left) and RESET (right) */
        if (in->touch_y > 320.0f && in->touch_y < 405.0f) {
            if (in->touch_x < GFX_CX - 10.0f && s.running) {
                /* Record lap */
                s.laps[2] = s.laps[1];
                s.laps[1] = s.laps[0];
                s.laps[0] = s.elapsed;
                if (s.lap_count < 3) s.lap_count++;
                s.flash_t = 0.22f;
                audio_play_sfx(SFX_DING, 1.15f, 0.75f);
                haptics_play(HAPTIC_DOUBLE);
                return;
            } else if (in->touch_x > GFX_CX + 10.0f && !s.running && s.elapsed > 0.0f) {
                s.elapsed = 0.0f;
                s.lap_count = 0;
                audio_play_sfx(SFX_POP, 0.80f, 0.70f);
                haptics_play(HAPTIC_CLICK);
                return;
            }
        }
        /* Main area toggles start / stop */
        s.running = !s.running;
        s.flash_t = 0.18f;
        audio_play_sfx(s.running ? SFX_READY : SFX_DETENT_CLACK, s.running ? 1.05f : 0.90f, 0.80f);
        haptics_play(HAPTIC_CLICK);
    }
}

static void sw_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x060A12));

    gfx_color_t accent = s.running ? gfx_hex(0x00F5D4) : gfx_hex(0x38BDF8);
    gfx_ring(g, GFX_CX, GFX_CY, 214.0f, 8.0f, gfx_hex(0x162033), 230);

    /* Rotating 60-second sweep arc */
    float sec_frac = fmodf(s.elapsed, 60.0f) / 60.0f;
    if (sec_frac > 0.002f) {
        gfx_arc(g, GFX_CX, GFX_CY, 214.0f, -M_PI * 0.5f, -M_PI * 0.5f + sec_frac * 2.0f * M_PI, 8.0f, accent, 255);
    }
    /* Dot at tip */
    float tip_a = -M_PI * 0.5f + sec_frac * 2.0f * M_PI;
    gfx_fill_circle(g, GFX_CX + cosf(tip_a) * 214.0f, GFX_CY + sinf(tip_a) * 214.0f, 7.0f, gfx_hex(0xFFFFFF));

    if (s.flash_t > 0.0f) {
        float a = s.flash_t / 0.22f;
        gfx_ring(g, GFX_CX, GFX_CY, 185.0f, 6.0f, accent, (uint8_t)(a * 160));
    }

    /* Status label */
    gfx_draw_text(g, GFX_CX - (s.running ? 21 : 33), 108, s.running ? "RUN" : "READY", 2, accent);

    /* Big digits MM:SS.cc (scale 5 -> 8*30 = 240 px wide) */
    char buf[16];
    fmt_time(s.elapsed, buf, sizeof(buf));
    gfx_draw_text(g, GFX_CX - 144, 154, buf, 6, gfx_hex(0xF8FAFC));

    /* Recent lap times */
    for (int i = 0; i < s.lap_count; i++) {
        char lbuf[24];
        char tbuf[16];
        fmt_time(s.laps[i], tbuf, sizeof(tbuf));
        snprintf(lbuf, sizeof(lbuf), "L%d %s", s.lap_count - i, tbuf);
        gfx_draw_text(g, GFX_CX - 66, 226 + i * 24, lbuf, 2, (i == 0) ? gfx_hex(0xFFD166) : gfx_hex(0x94A3B8));
    }

    /* Bottom action pills */
    gfx_color_t lap_bg = s.running ? gfx_hex(0x162A36) : gfx_hex(0x111722);
    gfx_fill_rrect(g, 92, 336, 126, 44, 22, lap_bg);
    gfx_draw_text(g, 137, 351, "LAP", 2, s.running ? gfx_hex(0x00F5D4) : gfx_hex(0x475569));

    bool can_rst = (!s.running && s.elapsed > 0.0f);
    gfx_fill_rrect(g, 248, 336, 126, 44, 22, can_rst ? gfx_hex(0x2D1824) : gfx_hex(0x111722));
    gfx_draw_text(g, 291, 351, "RST", 2, can_rst ? gfx_hex(0xFF5C8A) : gfx_hex(0x475569));
}

static void sw_destroy(void) {}

const fidget_desc_t g_fidget_stopwatch = {
    .name = "Stopwatch",
    .icon_glyph = "T",
    .accent_hex = 0x00F5D4,
    .create = sw_create,
    .tick = sw_tick,
    .render = sw_render,
    .destroy = sw_destroy,
};
