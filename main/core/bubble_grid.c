#include "core/bubble_grid.h"
#include "core/storage.h"
#include "core/haptics.h"
#include "audio/audio_engine.h"
#include "fidgets/fidget_catalogue.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static const char *TAG = "bog_grid";

/* Geometry & physics constants */
#define GRID_MAX_ITEMS      (BOG_MAX_FIDGETS + 2) /* Face + all registered/custom fidgets + Settings */
#define GRID_HEX_SPACING    104.0f                /* centre-to-centre honeycomb pitch */
#define GRID_SPRITE_SZ      96
#define GRID_SPRITE_CX      48
#define GRID_SPRITE_CY      48
#define GRID_SPRITE_R       46                    /* diameter = 92 px at centre */
#define GRID_BG_HEX         0x060911U
#define GRID_IDLE_CLOSE_S   20.0f
#define GRID_MEM_WINDOW_MS  60000LL               /* 60 s reopen memory */
#define GRID_SNAP_RADIUS    44.0f
#define GRID_TAP_CENTER_R   28.0f
#define GRID_FISHEYE_R      218.0f
#define GRID_CULL_R         (GFX_RADIUS + 56.0f)

typedef enum {
    GITEM_FACE = 0,
    GITEM_FIDGET,
    GITEM_SETTINGS
} gitem_kind_t;

typedef struct {
    gitem_kind_t kind;
    int          id;          /* -1=Face, -2=Settings, 0..40=canonical fidget ID */
    uint32_t     accent_hex;
    char         name[20];
    char         glyph;
    float        wx, wy;      /* world honeycomb coords relative to Face (0,0) */
} grid_item_t;

static struct {
    bool         open;
    grid_item_t  items[GRID_MAX_ITEMS];
    int          count;
    float        max_cam_r;

    /* Pre-rendered full-size bubble sprites in PSRAM (count * 96 * 96 * 2 bytes) */
    uint16_t    *sprites;
    int          sprite_cap;

    /* Camera & pan/momentum state */
    float        cam_x, cam_y;
    float        vel_x, vel_y;
    bool         dragging;
    bool         drag_moved;
    bool         wait_lift;

    /* Smooth ease-to-target (tap-to-centre or magnetic snap) */
    bool         anim_active;
    float        anim_x0, anim_y0;
    float        anim_x1, anim_y1;
    float        anim_t, anim_dur;

    /* Zoom-to-launch transition */
    bool         launching;
    int          launch_idx;
    float        launch_t, launch_dur;
    float        launch_cam_x0, launch_cam_y0;

    /* Centred bubble tracking, crown-detent haptic & label crossfade */
    int          centred_idx;
    int          last_tap_idx;
    int64_t      last_tick_ms;
    char         prev_label[20];
    float        label_fade;   /* 0..1 */
    float        open_fade;    /* brief 120 ms open fade-in */
    float        idle_s;

    /* 60 s reopen memory */
    int64_t      last_close_ms;
    int          last_centred_key;
} s_g;

static uint32_t s_bg_packed = 0;
static gfx_color_t s_bg_be = 0;

/* ---------- Helpers ---------- */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static uint32_t pack_rgb565_from_be(uint16_t be)
{
    uint16_t c = (uint16_t)((be >> 8) | (be << 8));
    return (c | ((uint32_t)c << 16)) & 0x07E0F81FU;
}

static inline uint16_t blend_to_bg_be(uint16_t src_be, uint32_t a32)
{
    if (a32 >= 31) return src_be;
    if (a32 == 0)  return s_bg_be;
    uint16_t src = (uint16_t)((src_be >> 8) | (src_be << 8));
    uint32_t s = (src | ((uint32_t)src << 16)) & 0x07E0F81FU;
    uint32_t d = s_bg_packed;
    uint32_t r = ((((s - d) * a32) >> 5) + d) & 0x07E0F81FU;
    uint16_t out = (uint16_t)(r | (r >> 16));
    return (uint16_t)((out >> 8) | (out << 8));
}

static uint32_t scale_hex(uint32_t hex, float f)
{
    int r = (int)(((hex >> 16) & 0xFF) * f);
    int g = (int)(((hex >> 8)  & 0xFF) * f);
    int b = (int)((hex & 0xFF) * f);
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static uint32_t ink_for_accent(uint32_t hex)
{
    int r = (int)((hex >> 16) & 0xFF);
    int g = (int)((hex >> 8)  & 0xFF);
    int b = (int)(hex & 0xFF);
    int luma = (r * 77 + g * 150 + b * 29) >> 8;
    return (luma > 142) ? 0x090E17U : 0xF8FAFCU;
}

static float ease_out_cubic(float t)
{
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}

/* ---------- Sprite-local vector rasterizer (96x96 RGB565 BE) ---------- */

static inline void sp_px(uint16_t *spr, int x, int y, gfx_color_t col, uint8_t alpha)
{
    if ((unsigned)x >= GRID_SPRITE_SZ || (unsigned)y >= GRID_SPRITE_SZ || alpha <= 3) return;
    uint16_t *p = &spr[y * GRID_SPRITE_SZ + x];
    *p = (alpha >= 252) ? col : gfx_blend(*p, col, alpha);
}

static void sp_fill_circle(uint16_t *spr, float cx, float cy, float r, gfx_color_t col, uint8_t alpha)
{
    if (r <= 0.3f || alpha <= 3) return;
    int y0 = (int)floorf(cy - r);
    int y1 = (int)ceilf(cy + r);
    if (y0 < 0) y0 = 0;
    if (y1 >= GRID_SPRITE_SZ) y1 = GRID_SPRITE_SZ - 1;
    float r2 = r * r;
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float rem = r2 - dy * dy;
        if (rem <= 0.0f) continue;
        float dx = sqrtf(rem);
        int x0 = (int)floorf(cx - dx + 0.5f);
        int x1 = (int)floorf(cx + dx - 0.5f);
        if (x0 < 0) x0 = 0;
        if (x1 >= GRID_SPRITE_SZ) x1 = GRID_SPRITE_SZ - 1;
        for (int px = x0; px <= x1; px++) sp_px(spr, px, py, col, alpha);
    }
}

static void sp_ring(uint16_t *spr, float cx, float cy, float r, float thick, gfx_color_t col, uint8_t alpha)
{
    float ro = r + thick * 0.5f;
    float ri = r - thick * 0.5f;
    if (ri < 0.0f) ri = 0.0f;
    float ro2 = ro * ro, ri2 = ri * ri;
    int y0 = (int)floorf(cy - ro), y1 = (int)ceilf(cy + ro);
    if (y0 < 0) y0 = 0;
    if (y1 >= GRID_SPRITE_SZ) y1 = GRID_SPRITE_SZ - 1;
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float dy2 = dy * dy;
        if (dy2 >= ro2) continue;
        int x0 = (int)floorf(cx - sqrtf(ro2 - dy2));
        int x1 = (int)ceilf(cx + sqrtf(ro2 - dy2));
        if (x0 < 0) x0 = 0;
        if (x1 >= GRID_SPRITE_SZ) x1 = GRID_SPRITE_SZ - 1;
        for (int px = x0; px <= x1; px++) {
            float dx = ((float)px + 0.5f) - cx;
            float d2 = dx * dx + dy2;
            if (d2 <= ro2 && d2 >= ri2) sp_px(spr, px, py, col, alpha);
        }
    }
}

static void sp_capsule(uint16_t *spr, float x0, float y0, float x1, float y1, float rad, gfx_color_t col, uint8_t alpha)
{
    float minx = (x0 < x1 ? x0 : x1) - rad - 1.0f;
    float maxx = (x0 > x1 ? x0 : x1) + rad + 1.0f;
    float miny = (y0 < y1 ? y0 : y1) - rad - 1.0f;
    float maxy = (y0 > y1 ? y0 : y1) + rad + 1.0f;
    int ix0 = (int)floorf(minx); if (ix0 < 0) ix0 = 0;
    int ix1 = (int)ceilf(maxx);  if (ix1 >= GRID_SPRITE_SZ) ix1 = GRID_SPRITE_SZ - 1;
    int iy0 = (int)floorf(miny); if (iy0 < 0) iy0 = 0;
    int iy1 = (int)ceilf(maxy);  if (iy1 >= GRID_SPRITE_SZ) iy1 = GRID_SPRITE_SZ - 1;

    float vx = x1 - x0, vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    float r2 = rad * rad;
    for (int py = iy0; py <= iy1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = ix0; px <= ix1; px++) {
            float fx = (float)px + 0.5f;
            float t = (len2 > 0.001f) ? (((fx - x0) * vx + (fy - y0) * vy) / len2) : 0.0f;
            if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
            float dx = fx - (x0 + vx * t);
            float dy = fy - (y0 + vy * t);
            if (dx * dx + dy * dy <= r2) sp_px(spr, px, py, col, alpha);
        }
    }
}

static void sp_arc(uint16_t *spr, float cx, float cy, float r, float a0, float a1, float thick, gfx_color_t col, uint8_t alpha)
{
    const int segs = 14;
    float px = cx + cosf(a0) * r;
    float py = cy + sinf(a0) * r;
    for (int i = 1; i <= segs; i++) {
        float a = a0 + (a1 - a0) * ((float)i / (float)segs);
        float nx = cx + cosf(a) * r;
        float ny = cy + sinf(a) * r;
        sp_capsule(spr, px, py, nx, ny, thick * 0.5f, col, alpha);
        px = nx; py = ny;
    }
}

static void sp_fill_rrect(uint16_t *spr, float x, float y, float w, float h, float r, gfx_color_t col, uint8_t alpha)
{
    int y0 = (int)floorf(y), y1 = (int)ceilf(y + h) - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= GRID_SPRITE_SZ) y1 = GRID_SPRITE_SZ - 1;
    float r2 = r * r;
    for (int py = y0; py <= y1; py++) {
        float fy = (float)py + 0.5f;
        float dy = 0.0f;
        if (fy < y + r) dy = (y + r) - fy;
        else if (fy > y + h - r) dy = fy - (y + h - r);
        float inset = 0.0f;
        if (dy > 0.0f) {
            float rem = r2 - dy * dy;
            if (rem < 0.0f) continue;
            inset = r - sqrtf(rem);
        }
        int x0 = (int)floorf(x + inset), x1 = (int)ceilf(x + w - inset) - 1;
        if (x0 < 0) x0 = 0;
        if (x1 >= GRID_SPRITE_SZ) x1 = GRID_SPRITE_SZ - 1;
        for (int px = x0; px <= x1; px++) sp_px(spr, px, py, col, alpha);
    }
}

static void sp_fill_tri(uint16_t *spr, float x0, float y0, float x1, float y1, float x2, float y2, gfx_color_t col)
{
    float minx = x0; if (x1 < minx) minx = x1; if (x2 < minx) minx = x2;
    float maxx = x0; if (x1 > maxx) maxx = x1; if (x2 > maxx) maxx = x2;
    float miny = y0; if (y1 < miny) miny = y1; if (y2 < miny) miny = y2;
    float maxy = y0; if (y1 > maxy) maxy = y1; if (y2 > maxy) maxy = y2;
    int ix0 = (int)floorf(minx); if (ix0 < 0) ix0 = 0;
    int ix1 = (int)ceilf(maxx);  if (ix1 >= GRID_SPRITE_SZ) ix1 = GRID_SPRITE_SZ - 1;
    int iy0 = (int)floorf(miny); if (iy0 < 0) iy0 = 0;
    int iy1 = (int)ceilf(maxy);  if (iy1 >= GRID_SPRITE_SZ) iy1 = GRID_SPRITE_SZ - 1;
    float denom = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
    if (fabsf(denom) < 0.001f) return;
    float inv = 1.0f / denom;
    for (int py = iy0; py <= iy1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = ix0; px <= ix1; px++) {
            float fx = (float)px + 0.5f;
            float a = ((y1 - y2) * (fx - x2) + (x2 - x1) * (fy - y2)) * inv;
            float b = ((y2 - y0) * (fx - x2) + (x0 - x2) * (fy - y2)) * inv;
            float c = 1.0f - a - b;
            if (a >= -0.002f && b >= -0.002f && c >= -0.002f) sp_px(spr, px, py, col, 255);
        }
    }
}

static void sp_star(uint16_t *spr, float cx, float cy, float ro, float ri, int pts, gfx_color_t col)
{
    for (int i = 0; i < pts; i++) {
        float a0 = -M_PI * 0.5f + (float)i * (2.0f * M_PI / (float)pts);
        float a1 = a0 + M_PI / (float)pts;
        float a2 = a0 - M_PI / (float)pts;
        sp_fill_tri(spr, cx, cy, cx + cosf(a0) * ro, cy + sinf(a0) * ro, cx + cosf(a1) * ri, cy + sinf(a1) * ri, col);
        sp_fill_tri(spr, cx, cy, cx + cosf(a0) * ro, cy + sinf(a0) * ro, cx + cosf(a2) * ri, cy + sinf(a2) * ri, col);
    }
}

static void sp_draw_fidget_icon(uint16_t *spr, const grid_item_t *it, gfx_color_t ink)
{
    const float cx = GRID_SPRITE_CX, cy = GRID_SPRITE_CY;

    if (it->kind == GITEM_FACE) {
        /* Static mini-face: Bog green eyes + happy smile on deep ink */
        gfx_color_t bog_green = gfx_hex(0x35C74A);
        sp_capsule(spr, cx - 12.0f, cy - 11.0f, cx - 12.0f, cy - 2.0f, 4.8f, bog_green, 255);
        sp_capsule(spr, cx + 12.0f, cy - 11.0f, cx + 12.0f, cy - 2.0f, 4.8f, bog_green, 255);
        sp_arc(spr, cx, cy + 4.0f, 14.0f, 0.25f, M_PI - 0.25f, 4.8f, bog_green, 255);
        return;
    }

    if (it->kind == GITEM_SETTINGS) {
        /* Crisp 8-tooth vector gear */
        for (int i = 0; i < 8; i++) {
            float a = (float)i * (M_PI * 0.25f);
            sp_capsule(spr, cx + cosf(a) * 12.0f, cy + sinf(a) * 12.0f,
                       cx + cosf(a) * 20.5f, cy + sinf(a) * 20.5f, 3.6f, ink, 255);
        }
        sp_ring(spr, cx, cy, 12.5f, 6.2f, ink, 255);
        return;
    }

    /* Custom fidgets (32..39): render their configured shape */
    if (BOG_IS_CUSTOM_ID(it->id)) {
        int slot = BOG_CUSTOM_SLOT(it->id);
        const bog_custom_fidget_t *cf = &storage_get()->custom[slot];
        switch (cf->shape) {
        case CUSTOM_SHAPE_DIAMOND:
            sp_fill_tri(spr, cx, cy - 20, cx + 18, cy, cx, cy + 20, ink);
            sp_fill_tri(spr, cx, cy - 20, cx - 18, cy, cx, cy + 20, ink);
            break;
        case CUSTOM_SHAPE_SQUARE:
            sp_fill_rrect(spr, cx - 15, cy - 15, 30, 30, 5, ink, 255);
            break;
        case CUSTOM_SHAPE_STAR:
            sp_star(spr, cx, cy, 21, 9, 5, ink);
            break;
        case CUSTOM_SHAPE_RING:
            sp_ring(spr, cx, cy, 15, 5.5f, ink, 255);
            break;
        default:
            sp_fill_circle(spr, cx, cy, 15, ink, 255);
            break;
        }
        return;
    }

    /* Built-in fidget procedural vector icons (0..31 & 40 Golden Bubbles) */
    switch (it->id) {
    case 0: /* Bouncy Ball */
        sp_fill_circle(spr, cx, cy - 2, 16, ink, 255);
        sp_capsule(spr, cx - 14, cy + 19, cx + 14, cy + 19, 2.5f, ink, 210);
        break;
    case 1: /* Spinner */
        sp_fill_circle(spr, cx, cy, 5.5f, ink, 255);
        for (int i = 0; i < 3; i++) {
            float a = -M_PI * 0.5f + i * (2.0f * M_PI / 3.0f);
            float bx = cx + cosf(a) * 15.5f, by = cy + sinf(a) * 15.5f;
            sp_capsule(spr, cx, cy, bx, by, 4.2f, ink, 255);
            sp_fill_circle(spr, bx, by, 7.2f, ink, 255);
        }
        break;
    case 2: /* Ratchet */
        sp_ring(spr, cx, cy, 16, 4.5f, ink, 255);
        for (int i = 0; i < 6; i++) {
            float a = i * (M_PI / 3.0f);
            sp_capsule(spr, cx + cosf(a) * 12, cy + sinf(a) * 12, cx + cosf(a) * 21, cy + sinf(a) * 21, 2.5f, ink, 255);
        }
        sp_fill_circle(spr, cx, cy, 4.5f, ink, 255);
        break;
    case 3: /* Spring */
        sp_capsule(spr, cx - 12, cy - 16, cx + 12, cy - 9, 3.2f, ink, 255);
        sp_capsule(spr, cx + 12, cy - 9,  cx - 12, cy - 1, 3.2f, ink, 255);
        sp_capsule(spr, cx - 12, cy - 1,  cx + 12, cy + 7, 3.2f, ink, 255);
        sp_capsule(spr, cx + 12, cy + 7,  cx - 12, cy + 15, 3.2f, ink, 255);
        break;
    case 4: /* Slider */
        sp_capsule(spr, cx - 18, cy, cx + 18, cy, 5.5f, ink, 140);
        sp_fill_circle(spr, cx + 9, cy, 10.5f, ink, 255);
        break;
    case 5: /* Newton's Cradle */
        sp_capsule(spr, cx - 18, cy - 16, cx + 18, cy - 16, 2.2f, ink, 255);
        for (int i = -1; i <= 1; i++) {
            float bx = cx + i * 12.0f;
            sp_capsule(spr, bx, cy - 15, bx, cy + 10, 1.8f, ink, 230);
            sp_fill_circle(spr, bx, cy + 12, 5.8f, ink, 255);
        }
        break;
    case 6: /* Spiral */
        sp_arc(spr, cx, cy, 18, 0.0f, M_PI * 1.45f, 3.8f, ink, 255);
        sp_arc(spr, cx, cy, 11, M_PI * 0.5f, M_PI * 1.95f, 3.6f, ink, 255);
        sp_fill_circle(spr, cx, cy, 4.0f, ink, 255);
        break;
    case 7: /* Zipper */
        for (int i = -2; i <= 2; i++) {
            float y = cy + i * 7.5f;
            float side = (i & 1) ? 5.0f : -5.0f;
            sp_capsule(spr, cx + side - 5, y, cx + side + 5, y, 2.6f, ink, 255);
        }
        break;
    case 8: /* Shatter Glass */
        sp_capsule(spr, cx - 16, cy - 16, cx + 16, cy + 16, 3.0f, ink, 255);
        sp_capsule(spr, cx + 16, cy - 16, cx - 16, cy + 16, 3.0f, ink, 255);
        sp_capsule(spr, cx, cy - 20, cx, cy + 20, 2.2f, ink, 200);
        break;
    case 9: /* Bendy Bar */
        sp_arc(spr, cx + 12, cy, 20, M_PI * 0.65f, M_PI * 1.35f, 6.5f, ink, 255);
        break;
    case 10: /* Ripples */
        sp_ring(spr, cx, cy, 19, 3.2f, ink, 210);
        sp_ring(spr, cx, cy, 11.5f, 3.4f, ink, 255);
        sp_fill_circle(spr, cx, cy, 4.2f, ink, 255);
        break;
    case 11: /* Loader */
        sp_arc(spr, cx, cy, 16, -M_PI * 0.5f, M_PI * 0.9f, 5.2f, ink, 255);
        sp_fill_circle(spr, cx - 11, cy - 11, 3.5f, ink, 170);
        break;
    case 12: /* Lightning */
        sp_fill_tri(spr, cx + 5, cy - 22, cx - 12, cy + 2, cx + 2, cy + 2, ink);
        sp_fill_tri(spr, cx - 2, cy - 2, cx + 12, cy - 2, cx - 5, cy + 22, ink);
        break;
    case 13: /* Kinetic Sand */
        sp_fill_tri(spr, cx, cy - 14, cx - 20, cy + 16, cx + 20, cy + 16, ink);
        sp_fill_circle(spr, cx, cy - 19, 3.0f, ink, 255);
        break;
    case 14: /* Lighter flame */
        sp_fill_circle(spr, cx, cy + 6, 12, ink, 255);
        sp_fill_tri(spr, cx, cy - 21, cx - 12, cy + 6, cx + 12, cy + 6, ink);
        break;
    case 15: /* Flappy */
        sp_fill_tri(spr, cx - 15, cy - 14, cx + 19, cy, cx - 15, cy + 14, ink);
        break;
    case 16: /* Stopwatch */
        sp_ring(spr, cx, cy + 2, 16, 3.8f, ink, 255);
        sp_capsule(spr, cx - 5, cy - 18, cx + 5, cy - 18, 2.5f, ink, 255);
        sp_capsule(spr, cx, cy + 2, cx + 8, cy - 5, 2.8f, ink, 255);
        break;
    case 17: /* Timer */
        sp_arc(spr, cx, cy, 16, -M_PI * 0.5f, M_PI * 0.65f, 4.5f, ink, 255);
        sp_capsule(spr, cx, cy, cx, cy - 9, 2.8f, ink, 255);
        sp_capsule(spr, cx, cy, cx + 8, cy + 3, 2.8f, ink, 255);
        break;
    case 18: /* Dice */
        sp_fill_rrect(spr, cx - 17, cy - 17, 34, 34, 6, ink, 255);
        {
            gfx_color_t dot = gfx_hex(it->accent_hex);
            sp_fill_circle(spr, cx - 8, cy - 8, 3.2f, dot, 255);
            sp_fill_circle(spr, cx + 8, cy - 8, 3.2f, dot, 255);
            sp_fill_circle(spr, cx,     cy,     3.2f, dot, 255);
            sp_fill_circle(spr, cx - 8, cy + 8, 3.2f, dot, 255);
            sp_fill_circle(spr, cx + 8, cy + 8, 3.2f, dot, 255);
        }
        break;
    case 19: /* Coin */
        sp_ring(spr, cx, cy, 17, 4.2f, ink, 255);
        sp_capsule(spr, cx, cy - 11, cx, cy + 11, 2.6f, ink, 255);
        sp_capsule(spr, cx - 6, cy - 5, cx + 6, cy - 5, 2.3f, ink, 255);
        sp_capsule(spr, cx - 6, cy + 5, cx + 6, cy + 5, 2.3f, ink, 255);
        break;
    case 20: /* Clicker (+) */
        sp_capsule(spr, cx - 15, cy, cx + 15, cy, 4.8f, ink, 255);
        sp_capsule(spr, cx, cy - 15, cx, cy + 15, 4.8f, ink, 255);
        break;
    case 21: /* Breathe */
        sp_ring(spr, cx, cy, 18, 3.5f, ink, 175);
        sp_fill_circle(spr, cx, cy, 10, ink, 255);
        break;
    case 22: /* Bubbles */
    case BOG_GOLD_BUBBLES_ID: /* Golden Bubbles */
        sp_fill_circle(spr, cx - 9, cy - 7, 8.0f, ink, 255);
        sp_fill_circle(spr, cx + 10, cy - 5, 7.2f, ink, 255);
        sp_fill_circle(spr, cx - 1, cy + 10, 8.8f, ink, 255);
        break;
    case 23: /* Jelly */
        sp_fill_circle(spr, cx, cy + 2, 16, ink, 255);
        sp_fill_circle(spr, cx - 8, cy - 8, 9, ink, 255);
        sp_fill_circle(spr, cx + 8, cy - 8, 9, ink, 255);
        break;
    case 24: /* Dominoes */
        sp_fill_rrect(spr, cx - 18, cy - 16, 10, 32, 3, ink, 255);
        sp_fill_rrect(spr, cx - 4,  cy - 16, 10, 32, 3, ink, 255);
        sp_capsule(spr, cx + 11, cy - 14, cx + 18, cy + 14, 4.2f, ink, 255);
        break;
    case 25: /* Snowglobe */
        sp_ring(spr, cx, cy - 3, 15, 3.2f, ink, 255);
        sp_capsule(spr, cx - 14, cy + 15, cx + 14, cy + 15, 3.8f, ink, 255);
        sp_fill_circle(spr, cx - 5, cy - 7, 2.5f, ink, 255);
        sp_fill_circle(spr, cx + 6, cy - 4, 2.5f, ink, 255);
        sp_fill_circle(spr, cx,     cy + 2, 2.5f, ink, 255);
        break;
    case 26: /* Labyrinth */
        sp_ring(spr, cx, cy, 18, 3.2f, ink, 255);
        sp_arc(spr, cx, cy, 10.5f, 0.5f, M_PI * 1.65f, 3.2f, ink, 255);
        sp_fill_circle(spr, cx, cy, 4.0f, ink, 255);
        break;
    case 27: /* Hourglass */
        sp_fill_tri(spr, cx - 14, cy - 18, cx + 14, cy - 18, cx, cy + 1, ink);
        sp_fill_tri(spr, cx - 14, cy + 18, cx + 14, cy + 18, cx, cy - 1, ink);
        break;
    case 28: /* Rain */
        sp_capsule(spr, cx - 12, cy - 14, cx - 16, cy - 2, 2.8f, ink, 255);
        sp_capsule(spr, cx + 2,  cy - 16, cx - 2,  cy - 4, 2.8f, ink, 255);
        sp_capsule(spr, cx + 14, cy - 10, cx + 10, cy + 2, 2.8f, ink, 255);
        sp_capsule(spr, cx - 4,  cy + 4,  cx - 8,  cy + 16, 2.8f, ink, 255);
        sp_capsule(spr, cx + 10, cy + 6,  cx + 6,  cy + 18, 2.8f, ink, 255);
        break;
    case 29: /* Kaleidoscope */
        sp_star(spr, cx, cy, 21, 9, 6, ink);
        break;
    case 30: /* Fireflies */
        sp_fill_circle(spr, cx - 11, cy - 10, 5.2f, ink, 255);
        sp_fill_circle(spr, cx + 12, cy - 6,  4.2f, ink, 230);
        sp_fill_circle(spr, cx - 3,  cy + 11, 5.8f, ink, 255);
        sp_fill_circle(spr, cx + 10, cy + 11, 3.5f, ink, 200);
        break;
    case BOG_POOL_ID: /* Pool — simple 8-ball icon */
        sp_fill_circle(spr, cx, cy, 20.5f, gfx_hex(0x0B0F17), 255);
        sp_fill_circle(spr, cx - 7, cy - 8, 3.5f, gfx_hex(0x475569), 150);
        sp_fill_circle(spr, cx, cy, 10.5f, gfx_hex(0xF8FAFC), 255);
        sp_ring(spr, cx, cy - 3.3f, 3.2f, 2.2f, gfx_hex(0x0B0F17), 255);
        sp_ring(spr, cx, cy + 3.4f, 3.6f, 2.2f, gfx_hex(0x0B0F17), 255);
        break;
    case 31: /* Zen Rake — three parallel raked grooves + smooth stone */
        sp_capsule(spr, cx - 16, cy - 11, cx + 16, cy - 11, 2.5f, ink, 255);
        sp_capsule(spr, cx - 18, cy - 1,  cx + 10, cy - 1,  2.5f, ink, 255);
        sp_capsule(spr, cx - 15, cy + 9,  cx + 3,  cy + 9,  2.5f, ink, 255);
        sp_fill_circle(spr, cx + 12, cy + 9, 6.2f, ink, 255);
        break;
    default:
        sp_star(spr, cx, cy, 18, 8, 5, ink);
        break;
    }
}

static void prerender_bubble(uint16_t *spr, const grid_item_t *it)
{
    /* Clear sprite to grid background color */
    for (int i = 0; i < GRID_SPRITE_SZ * GRID_SPRITE_SZ; i++) spr[i] = s_bg_be;

    if (it->kind == GITEM_FACE) {
        sp_fill_circle(spr, GRID_SPRITE_CX, GRID_SPRITE_CY, GRID_SPRITE_R, gfx_hex(0x0A0F14), 255);
        sp_ring(spr, GRID_SPRITE_CX, GRID_SPRITE_CY, GRID_SPRITE_R - 1.5f, 3.5f, gfx_hex(0x35C74A), 235);
        sp_draw_fidget_icon(spr, it, gfx_hex(0x35C74A));
        return;
    }

    gfx_color_t fill = gfx_hex(it->accent_hex);
    gfx_color_t rim  = gfx_hex(scale_hex(it->accent_hex, 0.62f));
    gfx_color_t hi   = gfx_hex(0xFFFFFF);
    gfx_color_t ink  = gfx_hex(ink_for_accent(it->accent_hex));

    sp_fill_circle(spr, GRID_SPRITE_CX, GRID_SPRITE_CY, GRID_SPRITE_R, fill, 255);
    /* Subtle top specular sheen */
    sp_fill_circle(spr, GRID_SPRITE_CX - 11.0f, GRID_SPRITE_CY - 14.0f, 18.0f, hi, 26);
    /* Subtle darker rim */
    sp_ring(spr, GRID_SPRITE_CX, GRID_SPRITE_CY, GRID_SPRITE_R - 1.5f, 3.2f, rim, 235);
    /* Centred vector icon glyph */
    sp_draw_fidget_icon(spr, it, ink);
}

/* ---------- General Honeycomb Ring Placement ---------- */

static void assign_honeycomb_coords(void)
{
    if (s_g.count <= 0) return;

    /* Ring 0: centre bubble (Face) at (0, 0) */
    s_g.items[0].wx = 0.0f;
    s_g.items[0].wy = 0.0f;
    s_g.max_cam_r = 0.0f;

    /* Axial directions walking clockwise around a hex ring starting at (0, -ring) */
    static const int8_t dq[6] = {  1,  0, -1, -1,  0,  1 };
    static const int8_t dr[6] = {  0,  1,  1,  0, -1, -1 };

    int placed = 1;
    for (int ring = 1; placed < s_g.count; ring++) {
        int q = 0;
        int r = -ring;
        for (int side = 0; side < 6 && placed < s_g.count; side++) {
            for (int step = 0; step < ring && placed < s_g.count; step++) {
                float wx = GRID_HEX_SPACING * ((float)q + 0.5f * (float)r);
                float wy = GRID_HEX_SPACING * (0.8660254f * (float)r);
                s_g.items[placed].wx = wx;
                s_g.items[placed].wy = wy;
                float dist = hypotf(wx, wy);
                if (dist > s_g.max_cam_r) s_g.max_cam_r = dist;
                placed++;
                q += dq[side];
                r += dr[side];
            }
        }
    }
}

static void build_layout_and_sprites(void)
{
    s_bg_be = gfx_hex(GRID_BG_HEX);
    s_bg_packed = pack_rgb565_from_be(s_bg_be);

    const bog_config_t *cfg = storage_get();
    uint64_t placed_mask = 0ULL;
    int n = 0;

    /* 1. Face — centre bubble, always */
    s_g.items[n].kind = GITEM_FACE;
    s_g.items[n].id = -1;
    s_g.items[n].accent_hex = 0x35C74A;
    strlcpy(s_g.items[n].name, "Bog", sizeof(s_g.items[n].name));
    s_g.items[n].glyph = 'B';
    n++;

    /* 2. Starred favourites, in Studio order (skipping disabled/locked) */
    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS && n < GRID_MAX_ITEMS - 1; i++) {
        uint8_t id = cfg->fidget_order[i];
        if (id >= BOG_MAX_FIDGETS) continue;
        if (!fidget_catalogue_is_unlocked(id)) continue;
        if ((cfg->fidget_enabled_mask & (1ULL << id)) == 0) continue;
        if ((cfg->fidget_fav_mask & (1ULL << id)) == 0) continue;
        const fidget_desc_t *f = fidget_catalogue_get_by_id(id);
        if (!f) continue;

        s_g.items[n].kind = GITEM_FIDGET;
        s_g.items[n].id = (int)id;
        s_g.items[n].accent_hex = f->accent_hex;
        strlcpy(s_g.items[n].name, f->name ? f->name : "Fidget", sizeof(s_g.items[n].name));
        s_g.items[n].glyph = (f->icon_glyph && f->icon_glyph[0]) ? f->icon_glyph[0] : '*';
        placed_mask |= (1ULL << id);
        n++;
    }

    /* 3. All other enabled fidgets (including customs), in Studio order */
    for (int i = 0; i < cfg->fidget_order_count && i < BOG_MAX_FIDGETS && n < GRID_MAX_ITEMS - 1; i++) {
        uint8_t id = cfg->fidget_order[i];
        if (id >= BOG_MAX_FIDGETS) continue;
        if (!fidget_catalogue_is_unlocked(id)) continue;
        if ((cfg->fidget_enabled_mask & (1ULL << id)) == 0) continue;
        if (placed_mask & (1ULL << id)) continue;
        const fidget_desc_t *f = fidget_catalogue_get_by_id(id);
        if (!f) continue;

        s_g.items[n].kind = GITEM_FIDGET;
        s_g.items[n].id = (int)id;
        s_g.items[n].accent_hex = f->accent_hex;
        strlcpy(s_g.items[n].name, f->name ? f->name : "Fidget", sizeof(s_g.items[n].name));
        s_g.items[n].glyph = (f->icon_glyph && f->icon_glyph[0]) ? f->icon_glyph[0] : '*';
        placed_mask |= (1ULL << id);
        n++;
    }

    /* 4. Settings — always outermost/last bubble */
    s_g.items[n].kind = GITEM_SETTINGS;
    s_g.items[n].id = -2;
    s_g.items[n].accent_hex = 0x334155;
    strlcpy(s_g.items[n].name, "Settings", sizeof(s_g.items[n].name));
    s_g.items[n].glyph = 'S';
    n++;

    s_g.count = n;
    assign_honeycomb_coords();

    /* Allocate & pre-render sprite atlas in PSRAM once per grid-open */
    size_t sprite_px = (size_t)GRID_SPRITE_SZ * GRID_SPRITE_SZ;
    if (s_g.sprite_cap < n) {
        free(s_g.sprites);
        s_g.sprites = heap_caps_malloc((size_t)n * sprite_px * sizeof(uint16_t),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_g.sprite_cap = s_g.sprites ? n : 0;
    }
    if (s_g.sprites) {
        for (int i = 0; i < n; i++) {
            prerender_bubble(s_g.sprites + (size_t)i * sprite_px, &s_g.items[i]);
        }
    } else {
        ESP_LOGE(TAG, "Failed to allocate PSRAM sprite atlas for %d bubbles", n);
    }
}

static int find_nearest_bubble(float cx, float cy, float *out_dist)
{
    int best = 0;
    float best_d2 = 1e18f;
    for (int i = 0; i < s_g.count; i++) {
        float dx = s_g.items[i].wx - cx;
        float dy = s_g.items[i].wy - cy;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = i;
        }
    }
    if (out_dist) *out_dist = sqrtf(best_d2);
    return best;
}

static void start_cam_ease(float tx, float ty, float dur_s)
{
    s_g.anim_active = true;
    s_g.anim_x0 = s_g.cam_x;
    s_g.anim_y0 = s_g.cam_y;
    s_g.anim_x1 = tx;
    s_g.anim_y1 = ty;
    s_g.anim_t = 0.0f;
    s_g.anim_dur = dur_s;
    s_g.vel_x = 0.0f;
    s_g.vel_y = 0.0f;
}

static void start_launch(int idx, float dur_s)
{
    if (idx < 0 || idx >= s_g.count) return;
    s_g.launching = true;
    s_g.launch_idx = idx;
    s_g.launch_t = 0.0f;
    s_g.launch_dur = dur_s;
    s_g.launch_cam_x0 = s_g.cam_x;
    s_g.launch_cam_y0 = s_g.cam_y;
    s_g.anim_active = false;
    s_g.dragging = false;
    s_g.vel_x = 0.0f;
    s_g.vel_y = 0.0f;
    s_g.centred_idx = idx;
    haptics_play(HAPTIC_CLICK);
    audio_play_sfx(SFX_CLICK, 1.15f, 0.45f);
}

/* ---------- Public Lifecycle ---------- */

void bubble_grid_open(bool wait_touch_release)
{
    int64_t t_now = now_ms();
    int64_t prev_close = s_g.last_close_ms;
    int prev_key = s_g.last_centred_key;

    /* Preserve sprite buffer pointer if somehow still open */
    uint16_t *old_sprites = s_g.sprites;
    int old_cap = s_g.sprite_cap;
    memset(&s_g, 0, sizeof(s_g));
    s_g.sprites = old_sprites;
    s_g.sprite_cap = old_cap;
    s_g.last_close_ms = prev_close;
    s_g.last_centred_key = prev_key;
    s_g.open = true;
    s_g.wait_lift = wait_touch_release;
    s_g.last_tap_idx = -1;
    s_g.label_fade = 1.0f;

    build_layout_and_sprites();

    /* Restore last centred bubble if reopened within 60 s; otherwise centre on Face */
    int start_idx = 0;
    if (prev_close > 0 && (t_now - prev_close) <= GRID_MEM_WINDOW_MS) {
        for (int i = 0; i < s_g.count; i++) {
            if (s_g.items[i].id == prev_key) {
                start_idx = i;
                break;
            }
        }
    }

    s_g.centred_idx = start_idx;
    s_g.cam_x = s_g.items[start_idx].wx;
    s_g.cam_y = s_g.items[start_idx].wy;
    s_g.last_tick_ms = t_now;

    /* Soft POP on grid open */
    haptics_play_scaled(HAPTIC_POP, 0.65f);
    audio_play_sfx(SFX_POP, 1.10f, 0.42f);
}

void bubble_grid_close(void)
{
    if (!s_g.open) return;
    s_g.last_close_ms = now_ms();
    if (s_g.centred_idx >= 0 && s_g.centred_idx < s_g.count) {
        s_g.last_centred_key = s_g.items[s_g.centred_idx].id;
    } else {
        s_g.last_centred_key = -1;
    }
    s_g.open = false;
    s_g.launching = false;
    free(s_g.sprites);
    s_g.sprites = NULL;
    s_g.sprite_cap = 0;
}

void bubble_grid_invalidate(void)
{
    if (!s_g.open) return;
    int keep_id = (s_g.centred_idx >= 0 && s_g.centred_idx < s_g.count) ? s_g.items[s_g.centred_idx].id : -1;
    build_layout_and_sprites();
    int idx = 0;
    for (int i = 0; i < s_g.count; i++) {
        if (s_g.items[i].id == keep_id) { idx = i; break; }
    }
    s_g.centred_idx = idx;
    s_g.cam_x = s_g.items[idx].wx;
    s_g.cam_y = s_g.items[idx].wy;
}

static int hit_test_bubble(float tx, float ty)
{
    int best = -1;
    float best_d = 1e9f;
    for (int i = 0; i < s_g.count; i++) {
        float dx = s_g.items[i].wx - s_g.cam_x;
        float dy = s_g.items[i].wy - s_g.cam_y;
        float d_ctr = hypotf(dx, dy);
        if (d_ctr > GRID_CULL_R) continue;
        float t = d_ctr / GRID_FISHEYE_R;
        if (t > 1.0f) t = 1.0f;
        float u = t * t * (3.0f - 2.0f * t);
        float scale = 1.0f - 0.45f * u;
        float r_hit = GRID_SPRITE_R * scale + 11.0f;
        float sx = GFX_CX + dx;
        float sy = GFX_CY + dy;
        float dtap = hypotf(tx - sx, ty - sy);
        if (dtap <= r_hit && dtap < best_d) {
            best_d = dtap;
            best = i;
        }
    }
    return best;
}

grid_action_t bubble_grid_tick(float dt, const bog_input_t *in, int *out_fidget_id)
{
    if (out_fidget_id) *out_fidget_id = -1;
    if (!s_g.open) return GRID_ACT_CLOSE_FACE;

    if (s_g.open_fade < 1.0f) {
        s_g.open_fade += dt / 0.12f;
        if (s_g.open_fade > 1.0f) s_g.open_fade = 1.0f;
    }
    if (s_g.label_fade < 1.0f) {
        s_g.label_fade += dt / 0.14f;
        if (s_g.label_fade > 1.0f) s_g.label_fade = 1.0f;
    }

    /* Active zoom-to-launch transition */
    if (s_g.launching) {
        s_g.launch_t += dt;
        float u = ease_out_cubic(s_g.launch_t / s_g.launch_dur);
        const grid_item_t *it = &s_g.items[s_g.launch_idx];
        s_g.cam_x = s_g.launch_cam_x0 + (it->wx - s_g.launch_cam_x0) * u;
        s_g.cam_y = s_g.launch_cam_y0 + (it->wy - s_g.launch_cam_y0) * u;
        if (s_g.launch_t >= s_g.launch_dur) {
            gitem_kind_t k = it->kind;
            int id = it->id;
            bubble_grid_close();
            if (k == GITEM_FACE) return GRID_ACT_CLOSE_FACE;
            if (k == GITEM_SETTINGS) return GRID_ACT_OPEN_SETTINGS;
            if (out_fidget_id) *out_fidget_id = id;
            return GRID_ACT_LAUNCH_FIDGET;
        }
        return GRID_ACT_NONE;
    }

    /* BOOT short-press closes back to previous screen; long-press or top power-key short-press closes to Face */
    if (in->boot_short_press) {
        input_suppress_boot_press();
        bubble_grid_close();
        return GRID_ACT_CLOSE_PREV;
    }
    if (in->boot_long_press || in->power_key_press) {
        bubble_grid_close();
        return GRID_ACT_CLOSE_FACE;
    }

    /* 20 s idle auto-close to Face */
    if (in->touch_down || in->touch_just_pressed || in->touch_just_released || in->boot_down_edge) {
        s_g.idle_s = 0.0f;
    } else {
        s_g.idle_s += dt;
        if (s_g.idle_s >= GRID_IDLE_CLOSE_S) {
            bubble_grid_close();
            return GRID_ACT_CLOSE_FACE;
        }
    }

    /* Wait for opening touch-and-hold finger to lift before accepting pan/taps */
    if (s_g.wait_lift) {
        if (!in->touch_down) s_g.wait_lift = false;
        return GRID_ACT_NONE;
    }

    /* Touch pan (1:1) & release velocity */
    if (in->touch_just_pressed) {
        s_g.dragging = true;
        s_g.drag_moved = false;
        s_g.anim_active = false;
        s_g.vel_x = 0.0f;
        s_g.vel_y = 0.0f;
    } else if (in->touch_down && s_g.dragging) {
        if (in->touch_max_dist >= 8.0f) s_g.drag_moved = true;
        float dx = -in->touch_dx;
        float dy = -in->touch_dy;

        /* Soft rubber-band resistance beyond outermost ring */
        float cur_r = hypotf(s_g.cam_x, s_g.cam_y);
        if (cur_r > s_g.max_cam_r && cur_r > 0.1f) {
            float nx = s_g.cam_x / cur_r, ny = s_g.cam_y / cur_r;
            float outward = dx * nx + dy * ny;
            if (outward > 0.0f) {
                dx -= outward * 0.68f * nx;
                dy -= outward * 0.68f * ny;
            }
        }
        s_g.cam_x += dx;
        s_g.cam_y += dy;

        if (s_g.drag_moved) {
            float vx = -in->touch_vx;
            float vy = -in->touch_vy;
            if (vx < -1800.0f) vx = -1800.0f; else if (vx > 1800.0f) vx = 1800.0f;
            if (vy < -1800.0f) vy = -1800.0f; else if (vy > 1800.0f) vy = 1800.0f;
            s_g.vel_x = s_g.vel_x * 0.45f + vx * 0.55f;
            s_g.vel_y = s_g.vel_y * 0.45f + vy * 0.55f;
        }
    } else if (in->touch_just_released) {
        s_g.dragging = false;
        if (!s_g.drag_moved) {
            s_g.vel_x = 0.0f;
            s_g.vel_y = 0.0f;
        }
    }

    /* Selection: double-tap (centre + launch) or single-tap (launch if centred, else centre) */
    if (in->double_tap) {
        int hit = hit_test_bubble(in->touch_x, in->touch_y);
        if (hit < 0) hit = s_g.last_tap_idx;
        if (hit >= 0) {
            start_launch(hit, 0.21f);
            return GRID_ACT_NONE;
        }
    } else if (in->tap && !s_g.drag_moved) {
        int hit = hit_test_bubble(in->touch_x, in->touch_y);
        if (hit >= 0) {
            s_g.last_tap_idx = hit;
            float dc = hypotf(s_g.items[hit].wx - s_g.cam_x, s_g.items[hit].wy - s_g.cam_y);
            if (hit == s_g.centred_idx && dc <= GRID_TAP_CENTER_R) {
                start_launch(hit, 0.18f);
                return GRID_ACT_NONE;
            } else {
                start_cam_ease(s_g.items[hit].wx, s_g.items[hit].wy, 0.15f);
            }
        }
    }

    /* Ease-to-target animation OR momentum + rubber-band + magnetic snap */
    if (s_g.anim_active) {
        s_g.anim_t += dt;
        float u = ease_out_cubic(s_g.anim_t / s_g.anim_dur);
        s_g.cam_x = s_g.anim_x0 + (s_g.anim_x1 - s_g.anim_x0) * u;
        s_g.cam_y = s_g.anim_y0 + (s_g.anim_y1 - s_g.anim_y0) * u;
        if (s_g.anim_t >= s_g.anim_dur) {
            s_g.cam_x = s_g.anim_x1;
            s_g.cam_y = s_g.anim_y1;
            s_g.anim_active = false;
        }
    } else if (!s_g.dragging) {
        s_g.cam_x += s_g.vel_x * dt;
        s_g.cam_y += s_g.vel_y * dt;

        float decay = powf(0.90f, dt * 60.0f);
        s_g.vel_x *= decay;
        s_g.vel_y *= decay;

        /* Rubber-band springback past outermost ring */
        float cur_r = hypotf(s_g.cam_x, s_g.cam_y);
        if (cur_r > s_g.max_cam_r && cur_r > 0.1f) {
            float nx = s_g.cam_x / cur_r, ny = s_g.cam_y / cur_r;
            float over = cur_r - s_g.max_cam_r;
            float pull = over * 18.0f;
            s_g.vel_x -= nx * pull * dt * 10.0f;
            s_g.vel_y -= ny * pull * dt * 10.0f;
            s_g.vel_x *= 0.80f;
            s_g.vel_y *= 0.80f;
            s_g.cam_x -= nx * over * (1.0f - powf(0.76f, dt * 60.0f));
            s_g.cam_y -= ny * over * (1.0f - powf(0.76f, dt * 60.0f));
        }

        float spd = hypotf(s_g.vel_x, s_g.vel_y);
        if (spd < 46.0f && cur_r <= s_g.max_cam_r + 3.0f) {
            s_g.vel_x = 0.0f;
            s_g.vel_y = 0.0f;
            float d_near = 0.0f;
            int near = find_nearest_bubble(s_g.cam_x, s_g.cam_y, &d_near);
            if (d_near > 0.8f && d_near <= GRID_SNAP_RADIUS) {
                start_cam_ease(s_g.items[near].wx, s_g.items[near].wy, 0.17f);
            }
        }
    }

    /* Update centred bubble -> crown-detent HAPTIC_TICK + label crossfade */
    int cur_ctr = find_nearest_bubble(s_g.cam_x, s_g.cam_y, NULL);
    if (cur_ctr != s_g.centred_idx) {
        if (s_g.centred_idx >= 0 && s_g.centred_idx < s_g.count) {
            strlcpy(s_g.prev_label, s_g.items[s_g.centred_idx].name, sizeof(s_g.prev_label));
        }
        s_g.centred_idx = cur_ctr;
        s_g.label_fade = 0.0f;
        int64_t t_now = now_ms();
        if ((t_now - s_g.last_tick_ms) >= 45LL) {
            haptics_play(HAPTIC_TICK);
            s_g.last_tick_ms = t_now;
        }
    }

    return GRID_ACT_NONE;
}

/* ---------- Fast Scaled Sprite Blitter (zero framebuffer reads) ---------- */

static void blit_bubble_scaled(gfx_ctx_t *g, const uint16_t *spr, int sx, int sy, float scale, uint8_t alpha)
{
    if (!spr || alpha <= 4) return;
    int r = (int)roundf((float)GRID_SPRITE_R * scale);
    if (r < 2) return;

    int r2 = r * r;
    uint32_t inv_s = (uint32_t)(((float)GRID_SPRITE_R / (float)r) * 65536.0f);
    uint32_t a32 = (alpha >= 248) ? 32U : ((uint32_t)(alpha + 4) >> 3);

    int y0 = sy - r;
    int y1 = sy + r;
    if (y0 < 0) y0 = 0;
    if (y1 >= GFX_H) y1 = GFX_H - 1;

    uint16_t *fb = g->fb;

    for (int py = y0; py <= y1; py++) {
        int dy = py - sy;
        int rem = r2 - dy * dy;
        if (rem <= 0) continue;

        int cmin, cmax;
        gfx_row_bounds(py, &cmin, &cmax);
        if (cmin > cmax) continue;

        int dx_max = (int)sqrtf((float)rem);
        int lx = sx - dx_max;
        int rx = sx + dx_max;
        if (rx < cmin || lx > cmax) continue;
        if (lx < cmin) lx = cmin;
        if (rx > cmax) rx = cmax;

        int src_y = GRID_SPRITE_CY + ((dy * (int)inv_s) >> 16);
        if (src_y < 0) src_y = 0;
        else if (src_y >= GRID_SPRITE_SZ) src_y = GRID_SPRITE_SZ - 1;

        const uint16_t *srow = spr + (size_t)src_y * GRID_SPRITE_SZ;
        uint16_t *drow = fb + (size_t)py * GFX_W;

        int32_t u_fp = (GRID_SPRITE_CX << 16) + (lx - sx) * (int32_t)inv_s;
        if (a32 >= 31) {
            for (int px = lx; px <= rx; px++) {
                int ux = u_fp >> 16;
                if ((unsigned)ux < GRID_SPRITE_SZ) drow[px] = srow[ux];
                u_fp += (int32_t)inv_s;
            }
        } else {
            for (int px = lx; px <= rx; px++) {
                int ux = u_fp >> 16;
                if ((unsigned)ux < GRID_SPRITE_SZ) drow[px] = blend_to_bg_be(srow[ux], a32);
                u_fp += (int32_t)inv_s;
            }
        }
    }
}

static void draw_label_pill(gfx_ctx_t *g, const char *txt, uint8_t alpha, uint32_t accent_hex)
{
    if (!txt || !txt[0] || alpha <= 12) return;
    int tw = (int)strlen(txt) * 12;
    int bw = tw + 26;
    if (bw > 320) bw = 320;
    float y = GFX_CY + 58.0f;
    gfx_fill_rrect_a(g, GFX_CX - bw * 0.5f, y, (float)bw, 30.0f, 15.0f, gfx_hex(0x0B1220), (uint8_t)((alpha * 220U) >> 8));
    gfx_draw_text_a(g, GFX_CX - tw / 2, (int)y + 8, txt, 2, gfx_hex(accent_hex), alpha);
}

void bubble_grid_render(gfx_ctx_t *g)
{
    gfx_clear(g, s_bg_be);
    if (!s_g.open) return;

    const size_t sprite_px = (size_t)GRID_SPRITE_SZ * GRID_SPRITE_SZ;
    float launch_u = s_g.launching ? ease_out_cubic(s_g.launch_t / s_g.launch_dur) : 0.0f;

    /* Draw all non-launching bubbles first (culled outside viewport + 1 bubble margin) */
    for (int i = 0; i < s_g.count; i++) {
        if (s_g.launching && i == s_g.launch_idx) continue;

        float dx = s_g.items[i].wx - s_g.cam_x;
        float dy = s_g.items[i].wy - s_g.cam_y;
        float d = hypotf(dx, dy);
        if (d > GRID_CULL_R) continue;

        float t = d / GRID_FISHEYE_R;
        if (t > 1.0f) t = 1.0f;
        float u = t * t * (3.0f - 2.0f * t);

        float scale = 1.0f - 0.45f * u; /* 1.0 at centre -> 0.55 at rim */
        float af    = 1.0f - 0.65f * u; /* 1.0 at centre -> 0.35 at rim */
        if (d > GRID_FISHEYE_R) {
            float rim_fade = 1.0f - (d - GRID_FISHEYE_R) / (GRID_CULL_R - GRID_FISHEYE_R);
            if (rim_fade < 0.0f) rim_fade = 0.0f;
            af *= rim_fade;
        }
        af *= s_g.open_fade;
        if (s_g.launching) af *= (1.0f - launch_u);

        uint8_t alpha = (uint8_t)(af * 255.0f);
        if (alpha <= 4) continue;

        int sx = (int)roundf(GFX_CX + dx);
        int sy = (int)roundf(GFX_CY + dy);
        if (s_g.sprites) {
            blit_bubble_scaled(g, s_g.sprites + (size_t)i * sprite_px, sx, sy, scale, alpha);
        } else {
            gfx_fill_circle_a(g, (float)sx, (float)sy, GRID_SPRITE_R * scale, gfx_hex(s_g.items[i].accent_hex), alpha);
        }
    }

    /* Launching bubble zooms cleanly to fill the 466x466 circle */
    if (s_g.launching) {
        const grid_item_t *it = &s_g.items[s_g.launch_idx];
        float dx = it->wx - s_g.cam_x;
        float dy = it->wy - s_g.cam_y;
        float sx = GFX_CX + dx;
        float sy = GFX_CY + dy;
        float r = GRID_SPRITE_R + (GFX_RADIUS + 14.0f - GRID_SPRITE_R) * launch_u;
        gfx_color_t col = (it->kind == GITEM_FACE) ? gfx_hex(0x060911) : gfx_hex(it->accent_hex);
        gfx_fill_circle(g, sx, sy, r, col);
        if (s_g.sprites && launch_u < 0.35f) {
            blit_bubble_scaled(g, s_g.sprites + (size_t)s_g.launch_idx * sprite_px,
                               (int)roundf(sx), (int)roundf(sy), 1.0f + launch_u * 0.45f, 255);
        }
        return;
    }

    /* Subtle centre focus halo + crossfading name label beneath centred bubble only */
    if (s_g.centred_idx >= 0 && s_g.centred_idx < s_g.count) {
        const grid_item_t *cit = &s_g.items[s_g.centred_idx];
        uint32_t lbl_col = (cit->kind == GITEM_FACE) ? 0x35C74A :
                           (cit->kind == GITEM_SETTINGS ? 0xCBD5E1 : cit->accent_hex);
        uint8_t cur_a = (uint8_t)(s_g.label_fade * s_g.open_fade * 255.0f);
        if (s_g.label_fade < 1.0f && s_g.prev_label[0]) {
            uint8_t prev_a = (uint8_t)((1.0f - s_g.label_fade) * s_g.open_fade * 255.0f);
            draw_label_pill(g, s_g.prev_label, prev_a, 0x94A3B8);
        }
        draw_label_pill(g, cit->name, cur_a, lbl_col);
    }
}
