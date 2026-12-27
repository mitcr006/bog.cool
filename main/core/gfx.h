#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GFX_W 466
#define GFX_H 466
#define GFX_CX 233
#define GFX_CY 233
#define GFX_RADIUS 233
#define GFX_SAFE_RADIUS 200

typedef uint16_t gfx_color_t;

typedef struct {
    uint16_t *fb;       /* 466x466 RGB565 buffer */
    int16_t offset_x;   /* global draw offset (e.g. micro-shake / transition) */
    int16_t offset_y;
} gfx_ctx_t;

/* RGB888 -> big-endian RGB565 (native wire order for CO5300 QSPI DMA) */
static inline gfx_color_t gfx_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    return (uint16_t)((c >> 8) | (c << 8));
}

static inline gfx_color_t gfx_hex(uint32_t hex)
{
    return gfx_rgb((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF);
}

/* Fast big-endian RGB565 alpha blend: alpha in 0..255 */
static inline gfx_color_t gfx_blend(gfx_color_t dst_be, gfx_color_t src_be, uint8_t alpha)
{
    if (alpha >= 252) return src_be;
    if (alpha <= 3) return dst_be;
    uint16_t src = (uint16_t)((src_be >> 8) | (src_be << 8));
    uint16_t dst = (uint16_t)((dst_be >> 8) | (dst_be << 8));
    uint32_t a = (alpha + 4) >> 3; /* 0..32 */
    uint32_t s = (src | ((uint32_t)src << 16)) & 0x07E0F81FU;
    uint32_t d = (dst | ((uint32_t)dst << 16)) & 0x07E0F81FU;
    uint32_t r = ((((s - d) * a) >> 5) + d) & 0x07E0F81FU;
    uint16_t out = (uint16_t)(r | (r >> 16));
    return (uint16_t)((out >> 8) | (out << 8));
}

gfx_color_t gfx_hsv(float h_deg, float s, float v);

/* Initialize lookup tables (circle chord clip table) */
void gfx_init(void);

/* Screen chord bounds for row y */
void gfx_row_bounds(int y, int *x_min, int *x_max);

/* Clear inside circular display */
void gfx_clear(gfx_ctx_t *g, gfx_color_t color);

/* Pixel primitives (circle-clipped, offset applied) */
void gfx_pixel(gfx_ctx_t *g, int x, int y, gfx_color_t color);
void gfx_pixel_a(gfx_ctx_t *g, int x, int y, gfx_color_t color, uint8_t alpha);
void gfx_hline(gfx_ctx_t *g, int x0, int x1, int y, gfx_color_t color);
void gfx_hline_a(gfx_ctx_t *g, int x0, int x1, int y, gfx_color_t color, uint8_t alpha);

/* Vector primitives */
void gfx_fill_rect(gfx_ctx_t *g, int x, int y, int w, int h, gfx_color_t color);
void gfx_fill_rect_a(gfx_ctx_t *g, int x, int y, int w, int h, gfx_color_t color, uint8_t alpha);
void gfx_fill_rrect(gfx_ctx_t *g, float x, float y, float w, float h, float r, gfx_color_t color);
void gfx_fill_rrect_a(gfx_ctx_t *g, float x, float y, float w, float h, float r, gfx_color_t color, uint8_t alpha);

void gfx_fill_circle(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t color);
void gfx_fill_circle_a(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t color, uint8_t alpha);
void gfx_ring(gfx_ctx_t *g, float cx, float cy, float r, float thickness, gfx_color_t color, uint8_t alpha);
void gfx_glow_circle(gfx_ctx_t *g, float cx, float cy, float r_inner, float r_outer, gfx_color_t color, uint8_t max_alpha);

void gfx_fill_ellipse(gfx_ctx_t *g, float cx, float cy, float rx, float ry, gfx_color_t color);
void gfx_fill_ellipse_rot(gfx_ctx_t *g, float cx, float cy, float rx, float ry, float angle_rad, gfx_color_t color);
void gfx_fill_ellipse_rot_a(gfx_ctx_t *g, float cx, float cy, float rx, float ry, float angle_rad, gfx_color_t color, uint8_t alpha);

void gfx_line(gfx_ctx_t *g, float x0, float y0, float x1, float y1, gfx_color_t color);
void gfx_capsule(gfx_ctx_t *g, float x0, float y0, float x1, float y1, float radius, gfx_color_t color, uint8_t alpha);
void gfx_arc(gfx_ctx_t *g, float cx, float cy, float r, float start_rad, float end_rad, float thickness, gfx_color_t color, uint8_t alpha);

void gfx_fill_triangle(gfx_ctx_t *g, float x0, float y0, float x1, float y1, float x2, float y2, gfx_color_t color);
void gfx_fill_poly(gfx_ctx_t *g, const float *xs, const float *ys, int n, gfx_color_t color);
void gfx_fill_poly_a(gfx_ctx_t *g, const float *xs, const float *ys, int n, gfx_color_t color, uint8_t alpha);

/* Expressive procedural glyphs */
void gfx_draw_star(gfx_ctx_t *g, float cx, float cy, float r_outer, float r_inner, float rot_rad, gfx_color_t color);
void gfx_draw_heart(gfx_ctx_t *g, float cx, float cy, float size, gfx_color_t color);
void gfx_draw_teardrop(gfx_ctx_t *g, float cx, float cy, float r, float aspect, float rot_rad, gfx_color_t color, uint8_t alpha);
void gfx_draw_spiral(gfx_ctx_t *g, float cx, float cy, float max_r, float turns, float rot_rad, float thickness, gfx_color_t color);
void gfx_draw_battery_low(gfx_ctx_t *g, float cx, float cy, int pct, gfx_color_t color);

/* Minimal 5x7 vector-block text (used sparingly for debug/minimal badges) */
void gfx_draw_text(gfx_ctx_t *g, int x, int y, const char *txt, int scale, gfx_color_t color);
void gfx_draw_text_a(gfx_ctx_t *g, int x, int y, const char *txt, int scale, gfx_color_t color, uint8_t alpha);

#ifdef __cplusplus
}
#endif
