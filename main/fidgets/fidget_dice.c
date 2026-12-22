/* 19. Dice Roller — shake (IMU) or tap to tumble 1 or 2 dice with proper pips */
#include "fidgets/fidget.h"
#include "audio/audio_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static struct {
    int count;          /* 1 or 2 dice */
    int val[2];
    float roll_t;       /* >0 while tumbling */
    float swap_t;
    float bounce_y;
    float flash_t;
} s;

static void start_roll(void)
{
    s.roll_t = 0.72f;
    s.swap_t = 0.0f;
    audio_play_sfx(SFX_CLACK, 0.90f, 0.85f);
}

static void dice_create(void)
{
    memset(&s, 0, sizeof(s));
    s.count = 1;
    s.val[0] = 6;
    s.val[1] = 4;
}

static void dice_tick(float dt, const bog_input_t *in)
{
    if (in->shake_event) {
        start_roll();
    } else if (in->tap) {
        /* Bottom pill toggles 1D / 2D */
        if (in->touch_y > 345.0f && in->touch_y < 420.0f && fabsf(in->touch_x - GFX_CX) < 85.0f) {
            s.count = (s.count == 1) ? 2 : 1;
            audio_play_sfx(SFX_CLICK, 1.15f, 0.75f);
            start_roll();
        } else {
            start_roll();
        }
    }

    if (s.roll_t > 0.0f) {
        s.roll_t -= dt;
        s.swap_t -= dt;
        s.bounce_y = -fabsf(sinf(s.roll_t * 19.0f)) * (34.0f * (s.roll_t / 0.72f));
        if (s.swap_t <= 0.0f) {
            s.swap_t = 0.065f + (0.72f - s.roll_t) * 0.14f;
            s.val[0] = 1 + (rand() % 6);
            s.val[1] = 1 + (rand() % 6);
            audio_play_sfx(SFX_CLACK, 0.85f + (float)(rand() % 40) * 0.01f, 0.45f + s.roll_t * 0.5f);
        }
        if (s.roll_t <= 0.0f) {
            s.roll_t = 0.0f;
            s.bounce_y = 0.0f;
            s.flash_t = 0.25f;
            audio_play_sfx(SFX_POP, 1.20f, 0.80f);
        }
    }
    if (s.flash_t > 0.0f) s.flash_t -= dt;
}

static void draw_die(gfx_ctx_t *g, float cx, float cy, float sz, int val)
{
    float h = sz * 0.5f;
    /* Subtle shadow + crisp ivory rounded cube */
    gfx_fill_rrect_a(g, cx - h + 6, cy - h + 10, sz, sz, sz * 0.20f, gfx_hex(0x000000), 120);
    gfx_fill_rrect(g, cx - h, cy - h, sz, sz, sz * 0.20f, gfx_hex(0xF8FAFC));
    gfx_fill_rrect(g, cx - h + 5, cy - h + 5, sz - 10, sz - 10, sz * 0.16f, gfx_hex(0xEEF2F6));

    float off = sz * 0.25f;
    float pr  = sz * 0.095f;
    gfx_color_t pip = (val == 1) ? gfx_hex(0xEF4444) : gfx_hex(0x0F172A);
    if (val == 1) pr *= 1.35f;

    /* Standard 3x3 pip positions */
    bool tl = (val >= 4), tr = (val >= 2), ml = (val == 6), mc = (val & 1);
    bool mr = (val == 6), bl = (val >= 2), br = (val >= 4);

    if (tl) gfx_fill_circle(g, cx - off, cy - off, pr, pip);
    if (tr) gfx_fill_circle(g, cx + off, cy - off, pr, pip);
    if (ml) gfx_fill_circle(g, cx - off, cy,       pr, pip);
    if (mc) gfx_fill_circle(g, cx,       cy,       pr, pip);
    if (mr) gfx_fill_circle(g, cx + off, cy,       pr, pip);
    if (bl) gfx_fill_circle(g, cx - off, cy + off, pr, pip);
    if (br) gfx_fill_circle(g, cx + off, cy + off, pr, pip);
}

static void dice_render(gfx_ctx_t *g)
{
    gfx_clear(g, gfx_hex(0x091318));
    gfx_ring(g, GFX_CX, GFX_CY, 220.0f, 4.0f, gfx_hex(0x1E3A3A), 200);

    float jx = (s.roll_t > 0.0f) ? sinf(s.roll_t * 36.0f) * 14.0f * s.roll_t : 0.0f;
    if (s.count == 1) {
        if (s.flash_t > 0.0f) {
            float a = s.flash_t / 0.25f;
            gfx_ring(g, GFX_CX, GFX_CY - 12, 95.0f + (1.0f - a) * 35.0f, 6.0f, gfx_hex(0x00F5D4), (uint8_t)(a * 200));
        }
        draw_die(g, GFX_CX + jx, GFX_CY - 14 + s.bounce_y, 152.0f, s.val[0]);
    } else {
        draw_die(g, GFX_CX - 72 + jx, GFX_CY - 16 + s.bounce_y, 122.0f, s.val[0]);
        draw_die(g, GFX_CX + 72 - jx, GFX_CY - 16 - s.bounce_y * 0.6f, 122.0f, s.val[1]);
    }

    /* Mode pill */
    gfx_fill_rrect(g, GFX_CX - 62, 358, 124, 40, 20, gfx_hex(0x162432));
    gfx_draw_text(g, GFX_CX - 36, 371, (s.count == 1) ? "1 DIE" : "2 DICE", 2, gfx_hex(0x00F5D4));
}

static void dice_destroy(void) {}

const fidget_desc_t g_fidget_dice = {
    .name = "Dice",
    .icon_glyph = "D",
    .accent_hex = 0xEF4444,
    .create = dice_create,
    .tick = dice_tick,
    .render = dice_render,
    .destroy = dice_destroy,
};
