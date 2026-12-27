#include "core/gfx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static int16_t s_row_xmin[GFX_H];
static int16_t s_row_xmax[GFX_H];
static bool s_inited = false;

void gfx_init(void)
{
    if (s_inited) return;
    const float r2 = (float)(GFX_RADIUS * GFX_RADIUS);
    for (int y = 0; y < GFX_H; y++) {
        float dy = (float)y - (float)GFX_CY + 0.5f;
        float rem = r2 - dy * dy;
        if (rem <= 0.0f) {
            s_row_xmin[y] = GFX_W;
            s_row_xmax[y] = -1;
        } else {
            float dx = sqrtf(rem);
            int x0 = (int)floorf((float)GFX_CX - dx);
            int x1 = (int)ceilf((float)GFX_CX + dx);
            if (x0 < 0) x0 = 0;
            if (x1 >= GFX_W) x1 = GFX_W - 1;
            s_row_xmin[y] = (int16_t)x0;
            s_row_xmax[y] = (int16_t)x1;
        }
    }
    s_inited = true;
}

void gfx_row_bounds(int y, int *x_min, int *x_max)
{
    if (y < 0 || y >= GFX_H) {
        *x_min = GFX_W;
        *x_max = -1;
        return;
    }
    *x_min = s_row_xmin[y];
    *x_max = s_row_xmax[y];
}

gfx_color_t gfx_hsv(float h_deg, float s, float v)
{
    while (h_deg < 0.0f) h_deg += 360.0f;
    while (h_deg >= 360.0f) h_deg -= 360.0f;
    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(h_deg / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r = 0, g = 0, b = 0;
    if (h_deg < 60.0f)       { r = c; g = x; b = 0; }
    else if (h_deg < 120.0f) { r = x; g = c; b = 0; }
    else if (h_deg < 180.0f) { r = 0; g = c; b = x; }
    else if (h_deg < 240.0f) { r = 0; g = x; b = c; }
    else if (h_deg < 300.0f) { r = x; g = 0; b = c; }
    else                     { r = c; g = 0; b = x; }
    return gfx_rgb((uint8_t)((r + m) * 255.0f), (uint8_t)((g + m) * 255.0f), (uint8_t)((b + m) * 255.0f));
}

void gfx_clear(gfx_ctx_t *g, gfx_color_t color)
{
    uint16_t *fb = g->fb;
    if (color == 0) {
        memset(fb, 0, GFX_W * GFX_H * sizeof(uint16_t));
        return;
    }
    uint32_t c32 = ((uint32_t)color << 16) | color;
    for (int y = 0; y < GFX_H; y++) {
        int x0 = s_row_xmin[y];
        int x1 = s_row_xmax[y];
        if (x0 > x1) continue;
        uint16_t *row = fb + y * GFX_W;
        int x = x0;
        if (x & 1) {
            row[x++] = color;
        }
        uint32_t *p32 = (uint32_t *)(row + x);
        int pairs = (x1 - x + 1) >> 1;
        for (int i = 0; i < pairs; i++) {
            p32[i] = c32;
        }
        x += pairs << 1;
        if (x <= x1) row[x] = color;
    }
}

void gfx_pixel(gfx_ctx_t *g, int x, int y, gfx_color_t color)
{
    x += g->offset_x;
    y += g->offset_y;
    if ((unsigned)y >= GFX_H) return;
    if (x < s_row_xmin[y] || x > s_row_xmax[y]) return;
    g->fb[y * GFX_W + x] = color;
}

void gfx_pixel_a(gfx_ctx_t *g, int x, int y, gfx_color_t color, uint8_t alpha)
{
    if (alpha <= 3) return;
    x += g->offset_x;
    y += g->offset_y;
    if ((unsigned)y >= GFX_H) return;
    if (x < s_row_xmin[y] || x > s_row_xmax[y]) return;
    uint16_t *p = &g->fb[y * GFX_W + x];
    *p = gfx_blend(*p, color, alpha);
}

void gfx_hline(gfx_ctx_t *g, int x0, int x1, int y, gfx_color_t color)
{
    y += g->offset_y;
    if ((unsigned)y >= GFX_H) return;
    x0 += g->offset_x;
    x1 += g->offset_x;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    int cmin = s_row_xmin[y];
    int cmax = s_row_xmax[y];
    if (x1 < cmin || x0 > cmax) return;
    if (x0 < cmin) x0 = cmin;
    if (x1 > cmax) x1 = cmax;
    uint16_t *row = g->fb + y * GFX_W;
    uint32_t c32 = ((uint32_t)color << 16) | color;
    int x = x0;
    if (x & 1) row[x++] = color;
    int pairs = (x1 - x + 1) >> 1;
    uint32_t *p32 = (uint32_t *)(row + x);
    for (int i = 0; i < pairs; i++) p32[i] = c32;
    x += pairs << 1;
    if (x <= x1) row[x] = color;
}

void gfx_hline_a(gfx_ctx_t *g, int x0, int x1, int y, gfx_color_t color, uint8_t alpha)
{
    if (alpha <= 3) return;
    if (alpha >= 252) { gfx_hline(g, x0, x1, y, color); return; }
    y += g->offset_y;
    if ((unsigned)y >= GFX_H) return;
    x0 += g->offset_x;
    x1 += g->offset_x;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    int cmin = s_row_xmin[y];
    int cmax = s_row_xmax[y];
    if (x1 < cmin || x0 > cmax) return;
    if (x0 < cmin) x0 = cmin;
    if (x1 > cmax) x1 = cmax;
    uint16_t *row = g->fb + y * GFX_W;
    for (int x = x0; x <= x1; x++) {
        row[x] = gfx_blend(row[x], color, alpha);
    }
}

void gfx_fill_rect(gfx_ctx_t *g, int x, int y, int w, int h, gfx_color_t color)
{
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        gfx_hline(g, x, x + w - 1, y + j, color);
    }
}

void gfx_fill_rect_a(gfx_ctx_t *g, int x, int y, int w, int h, gfx_color_t color, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || alpha <= 3) return;
    for (int j = 0; j < h; j++) {
        gfx_hline_a(g, x, x + w - 1, y + j, color, alpha);
    }
}

void gfx_fill_rrect_a(gfx_ctx_t *g, float x, float y, float w, float h, float r, gfx_color_t color, uint8_t alpha)
{
    if (w <= 0.5f || h <= 0.5f || alpha <= 3) return;
    float max_r = 0.5f * (w < h ? w : h);
    if (r > max_r) r = max_r;
    if (r < 0.0f) r = 0.0f;

    int y0 = (int)floorf(y);
    int y1 = (int)ceilf(y + h) - 1;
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
        int lx = (int)floorf(x + inset);
        int rx = (int)ceilf(x + w - inset) - 1;
        if (lx <= rx) {
            if (alpha >= 252) gfx_hline(g, lx, rx, py, color);
            else gfx_hline_a(g, lx, rx, py, color, alpha);
        }
    }
}

void gfx_fill_rrect(gfx_ctx_t *g, float x, float y, float w, float h, float r, gfx_color_t color)
{
    gfx_fill_rrect_a(g, x, y, w, h, r, color, 255);
}

void gfx_fill_circle_a(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t color, uint8_t alpha)
{
    if (r <= 0.4f || alpha <= 3) return;
    int y0 = (int)floorf(cy - r);
    int y1 = (int)ceilf(cy + r);
    float r2 = r * r;
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float rem = r2 - dy * dy;
        if (rem <= 0.0f) continue;
        float dx = sqrtf(rem);
        int lx = (int)floorf(cx - dx + 0.5f);
        int rx = (int)floorf(cx + dx - 0.5f);
        if (lx <= rx) {
            if (alpha >= 252) gfx_hline(g, lx, rx, py, color);
            else gfx_hline_a(g, lx, rx, py, color, alpha);
        }
    }
}

void gfx_fill_circle(gfx_ctx_t *g, float cx, float cy, float r, gfx_color_t color)
{
    gfx_fill_circle_a(g, cx, cy, r, color, 255);
}

void gfx_ring(gfx_ctx_t *g, float cx, float cy, float r, float thickness, gfx_color_t color, uint8_t alpha)
{
    if (r <= 0.5f || thickness <= 0.4f || alpha <= 3) return;
    float ro = r + thickness * 0.5f;
    float ri = r - thickness * 0.5f;
    if (ri < 0.0f) ri = 0.0f;
    float ro2 = ro * ro;
    float ri2 = ri * ri;
    int y0 = (int)floorf(cy - ro);
    int y1 = (int)ceilf(cy + ro);
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float dy2 = dy * dy;
        if (dy2 >= ro2) continue;
        float dxo = sqrtf(ro2 - dy2);
        int ox0 = (int)floorf(cx - dxo + 0.5f);
        int ox1 = (int)floorf(cx + dxo - 0.5f);
        if (dy2 < ri2 && ri > 0.5f) {
            float dxi = sqrtf(ri2 - dy2);
            int ix0 = (int)floorf(cx - dxi + 0.5f);
            int ix1 = (int)floorf(cx + dxi - 0.5f);
            if (ox0 <= ix0) gfx_hline_a(g, ox0, ix0, py, color, alpha);
            if (ix1 <= ox1) gfx_hline_a(g, ix1, ox1, py, color, alpha);
        } else {
            gfx_hline_a(g, ox0, ox1, py, color, alpha);
        }
    }
}

void gfx_glow_circle(gfx_ctx_t *g, float cx, float cy, float r_inner, float r_outer, gfx_color_t color, uint8_t max_alpha)
{
    const int steps = 4;
    for (int i = steps; i >= 1; i--) {
        float t = (float)i / (float)steps;
        float r = r_inner + (r_outer - r_inner) * t;
        uint8_t a = (uint8_t)((float)max_alpha * (1.0f - t) * (1.0f - t) * 0.65f);
        if (a > 4) gfx_fill_circle_a(g, cx, cy, r, color, a);
    }
}

void gfx_fill_ellipse(gfx_ctx_t *g, float cx, float cy, float rx, float ry, gfx_color_t color)
{
    if (rx <= 0.4f || ry <= 0.4f) return;
    int y0 = (int)floorf(cy - ry);
    int y1 = (int)ceilf(cy + ry);
    float inv_ry = 1.0f / ry;
    for (int py = y0; py <= y1; py++) {
        float ny = (((float)py + 0.5f) - cy) * inv_ry;
        float rem = 1.0f - ny * ny;
        if (rem <= 0.0f) continue;
        float dx = rx * sqrtf(rem);
        int lx = (int)floorf(cx - dx + 0.5f);
        int rx_i = (int)floorf(cx + dx - 0.5f);
        if (lx <= rx_i) gfx_hline(g, lx, rx_i, py, color);
    }
}

void gfx_fill_ellipse_rot(gfx_ctx_t *g, float cx, float cy, float rx, float ry, float angle_rad, gfx_color_t color)
{
    if (fabsf(angle_rad) < 0.005f) {
        gfx_fill_ellipse(g, cx, cy, rx, ry, color);
        return;
    }
    if (rx <= 0.4f || ry <= 0.4f) return;
    float ca = cosf(angle_rad), sa = sinf(angle_rad);
    float max_r = (rx > ry ? rx : ry) + 1.0f;
    float inv_rx2 = 1.0f / (rx * rx);
    float inv_ry2 = 1.0f / (ry * ry);
    /* Quadratic in dx: A*dx^2 + B*dx + C <= 1 for fixed dy */
    float A = ca * ca * inv_rx2 + sa * sa * inv_ry2;
    float B_k = 2.0f * ca * sa * (inv_rx2 - inv_ry2);
    float C_k = sa * sa * inv_rx2 + ca * ca * inv_ry2;
    float inv_2A = 0.5f / A;

    int y0 = (int)floorf(cy - max_r);
    int y1 = (int)ceilf(cy + max_r);
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float B = B_k * dy;
        float C = C_k * dy * dy - 1.0f;
        float disc = B * B - 4.0f * A * C;
        if (disc <= 0.0f) continue;
        float sd = sqrtf(disc);
        float x_left = cx + (-B - sd) * inv_2A;
        float x_right = cx + (-B + sd) * inv_2A;
        int lx = (int)floorf(x_left + 0.5f);
        int rx_i = (int)floorf(x_right - 0.5f);
        if (lx <= rx_i) gfx_hline(g, lx, rx_i, py, color);
    }
}

void gfx_fill_ellipse_rot_a(gfx_ctx_t *g, float cx, float cy, float rx, float ry, float angle_rad, gfx_color_t color, uint8_t alpha)
{
    if (alpha <= 3 || rx <= 0.4f || ry <= 0.4f) return;
    if (alpha >= 252) {
        gfx_fill_ellipse_rot(g, cx, cy, rx, ry, angle_rad, color);
        return;
    }
    float ca = cosf(angle_rad), sa = sinf(angle_rad);
    float max_r = (rx > ry ? rx : ry) + 1.0f;
    float inv_rx2 = 1.0f / (rx * rx);
    float inv_ry2 = 1.0f / (ry * ry);
    float A = ca * ca * inv_rx2 + sa * sa * inv_ry2;
    float B_k = 2.0f * ca * sa * (inv_rx2 - inv_ry2);
    float C_k = sa * sa * inv_rx2 + ca * ca * inv_ry2;
    float inv_2A = 0.5f / A;

    int y0 = (int)floorf(cy - max_r);
    int y1 = (int)ceilf(cy + max_r);
    for (int py = y0; py <= y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        float B = B_k * dy;
        float C = C_k * dy * dy - 1.0f;
        float disc = B * B - 4.0f * A * C;
        if (disc <= 0.0f) continue;
        float sd = sqrtf(disc);
        float x_left = cx + (-B - sd) * inv_2A;
        float x_right = cx + (-B + sd) * inv_2A;
        int lx = (int)floorf(x_left + 0.5f);
        int rx_i = (int)floorf(x_right - 0.5f);
        if (lx <= rx_i) gfx_hline_a(g, lx, rx_i, py, color, alpha);
    }
}

void gfx_line(gfx_ctx_t *g, float x0f, float y0f, float x1f, float y1f, gfx_color_t color)
{
    int x0 = (int)roundf(x0f), y0 = (int)roundf(y0f);
    int x1 = (int)roundf(x1f), y1 = (int)roundf(y1f);
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_pixel(g, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err << 1;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_capsule(gfx_ctx_t *g, float x0, float y0, float x1, float y1, float radius, gfx_color_t color, uint8_t alpha)
{
    if (alpha <= 3) return;
    if (radius <= 0.7f && alpha >= 252) {
        gfx_line(g, x0, y0, x1, y1, color);
        return;
    }
    float vx = x1 - x0, vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    if (len2 < 0.25f) {
        gfx_fill_circle_a(g, x0, y0, radius, color, alpha);
        return;
    }
    float inv_len2 = 1.0f / len2;
    float r2 = radius * radius;
    float minx = (x0 < x1 ? x0 : x1) - radius;
    float maxx = (x0 > x1 ? x0 : x1) + radius;
    float miny = (y0 < y1 ? y0 : y1) - radius;
    float maxy = (y0 > y1 ? y0 : y1) + radius;

    int iy0 = (int)floorf(miny), iy1 = (int)ceilf(maxy);
    int ix0 = (int)floorf(minx), ix1 = (int)ceilf(maxx);

    for (int py = iy0; py <= iy1; py++) {
        int sy = py + g->offset_y;
        if ((unsigned)sy >= GFX_H) continue;
        int cmin = s_row_xmin[sy] - g->offset_x;
        int cmax = s_row_xmax[sy] - g->offset_x;
        int rx0 = ix0 < cmin ? cmin : ix0;
        int rx1 = ix1 > cmax ? cmax : ix1;
        if (rx0 > rx1) continue;

        float fy = (float)py + 0.5f - y0;
        uint16_t *row = g->fb + sy * GFX_W + g->offset_x;
        for (int px = rx0; px <= rx1; px++) {
            float fx = (float)px + 0.5f - x0;
            float t = (fx * vx + fy * vy) * inv_len2;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            float dx = fx - vx * t;
            float dy = fy - vy * t;
            float d2 = dx * dx + dy * dy;
            if (d2 <= r2) {
                if (alpha >= 252) row[px] = color;
                else row[px] = gfx_blend(row[px], color, alpha);
            }
        }
    }
}

void gfx_arc(gfx_ctx_t *g, float cx, float cy, float r, float start_rad, float end_rad, float thickness, gfx_color_t color, uint8_t alpha)
{
    float span = end_rad - start_rad;
    if (fabsf(span) < 0.01f) return;
    int segs = (int)(fabsf(span) * r / 10.0f);
    if (segs < 6) segs = 6;
    if (segs > 48) segs = 48;
    float half_t = thickness * 0.5f;
    float px = cx + cosf(start_rad) * r;
    float py = cy + sinf(start_rad) * r;
    for (int i = 1; i <= segs; i++) {
        float a = start_rad + span * ((float)i / (float)segs);
        float nx = cx + cosf(a) * r;
        float ny = cy + sinf(a) * r;
        gfx_capsule(g, px, py, nx, ny, half_t, color, alpha);
        px = nx;
        py = ny;
    }
}

void gfx_fill_triangle(gfx_ctx_t *g, float x0, float y0, float x1, float y1, float x2, float y2, gfx_color_t color)
{
    if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    if (y1 > y2) { float t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }
    if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    if (y2 - y0 < 0.5f) return;

    int iy0 = (int)floorf(y0), iy2 = (int)ceilf(y2);
    float inv_02 = 1.0f / (y2 - y0);
    float inv_01 = (y1 - y0 > 0.001f) ? (1.0f / (y1 - y0)) : 0.0f;
    float inv_12 = (y2 - y1 > 0.001f) ? (1.0f / (y2 - y1)) : 0.0f;

    for (int py = iy0; py <= iy2; py++) {
        float fy = (float)py + 0.5f;
        if (fy < y0 || fy > y2) continue;
        float xa = x0 + (x2 - x0) * (fy - y0) * inv_02;
        float xb;
        if (fy < y1) {
            xb = (inv_01 > 0.0f) ? (x0 + (x1 - x0) * (fy - y0) * inv_01) : x1;
        } else {
            xb = (inv_12 > 0.0f) ? (x1 + (x2 - x1) * (fy - y1) * inv_12) : x2;
        }
        int lx = (int)floorf((xa < xb ? xa : xb) + 0.5f);
        int rx = (int)floorf((xa > xb ? xa : xb) - 0.5f);
        if (lx <= rx) gfx_hline(g, lx, rx, py, color);
    }
}

void gfx_fill_poly(gfx_ctx_t *g, const float *xs, const float *ys, int n, gfx_color_t color)
{
    if (n < 3 || n > 32) return;
    float miny = ys[0], maxy = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    int iy0 = (int)floorf(miny), iy1 = (int)ceilf(maxy);
    float nodes[32];
    for (int py = iy0; py <= iy1; py++) {
        float fy = (float)py + 0.5f;
        int cnt = 0;
        int j = n - 1;
        for (int i = 0; i < n; i++) {
            if ((ys[i] < fy && ys[j] >= fy) || (ys[j] < fy && ys[i] >= fy)) {
                nodes[cnt++] = xs[i] + (fy - ys[i]) / (ys[j] - ys[i]) * (xs[j] - xs[i]);
            }
            j = i;
        }
        /* Insertion sort */
        for (int i = 1; i < cnt; i++) {
            float key = nodes[i];
            int k = i - 1;
            while (k >= 0 && nodes[k] > key) { nodes[k + 1] = nodes[k]; k--; }
            nodes[k + 1] = key;
        }
        for (int i = 0; i + 1 < cnt; i += 2) {
            int lx = (int)floorf(nodes[i] + 0.5f);
            int rx = (int)floorf(nodes[i + 1] - 0.5f);
            if (lx <= rx) gfx_hline(g, lx, rx, py, color);
        }
    }
}

void gfx_fill_poly_a(gfx_ctx_t *g, const float *xs, const float *ys, int n, gfx_color_t color, uint8_t alpha)
{
    if (n < 3 || n > 32 || alpha <= 3) return;
    if (alpha >= 252) {
        gfx_fill_poly(g, xs, ys, n, color);
        return;
    }
    float miny = ys[0], maxy = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    int iy0 = (int)floorf(miny), iy1 = (int)ceilf(maxy);
    float nodes[32];
    for (int py = iy0; py <= iy1; py++) {
        float fy = (float)py + 0.5f;
        int cnt = 0;
        int j = n - 1;
        for (int i = 0; i < n; i++) {
            if ((ys[i] < fy && ys[j] >= fy) || (ys[j] < fy && ys[i] >= fy)) {
                nodes[cnt++] = xs[i] + (fy - ys[i]) / (ys[j] - ys[i]) * (xs[j] - xs[i]);
            }
            j = i;
        }
        for (int i = 1; i < cnt; i++) {
            float key = nodes[i];
            int k = i - 1;
            while (k >= 0 && nodes[k] > key) { nodes[k + 1] = nodes[k]; k--; }
            nodes[k + 1] = key;
        }
        for (int i = 0; i + 1 < cnt; i += 2) {
            int lx = (int)floorf(nodes[i] + 0.5f);
            int rx = (int)floorf(nodes[i + 1] - 0.5f);
            if (lx <= rx) gfx_hline_a(g, lx, rx, py, color, alpha);
        }
    }
}

void gfx_draw_teardrop(gfx_ctx_t *g, float cx, float cy, float r, float aspect, float rot_rad, gfx_color_t color, uint8_t alpha)
{
    if (r <= 1.0f || alpha <= 3) return;
    if (aspect < 0.2f) aspect = 0.2f;
    if (aspect > 5.0f) aspect = 5.0f;
    /* Parametric 16-vertex smooth teardrop (tip at -y, rounded bulb at +y) */
    float xs[16], ys[16];
    float ca = cosf(rot_rad), sa = sinf(rot_rad);
    float rx = r * aspect;
    float ry = r * 1.35f;
    for (int i = 0; i < 16; i++) {
        float t = (float)i * (2.0f * M_PI / 16.0f);
        /* Classic smooth flame/teardrop curve: pinched tip at -y (top), rounded bulb at +y (bottom) */
        float st = sinf(t);
        float ct = cosf(t);
        float lx = rx * st * (0.5f + 0.5f * ct);
        float ly = ry * (ct - 0.28f);
        xs[i] = cx + lx * ca - ly * sa;
        ys[i] = cy + lx * sa + ly * ca;
    }
    gfx_fill_poly_a(g, xs, ys, 16, color, alpha);
}

void gfx_draw_star(gfx_ctx_t *g, float cx, float cy, float r_outer, float r_inner, float rot_rad, gfx_color_t color)
{
    float xs[10], ys[10];
    for (int i = 0; i < 10; i++) {
        float a = rot_rad - M_PI * 0.5f + (float)i * (M_PI / 5.0f);
        float r = (i & 1) ? r_inner : r_outer;
        xs[i] = cx + cosf(a) * r;
        ys[i] = cy + sinf(a) * r;
    }
    gfx_fill_poly(g, xs, ys, 10, color);
}

void gfx_draw_heart(gfx_ctx_t *g, float cx, float cy, float size, gfx_color_t color)
{
    float r = size * 0.34f;
    gfx_fill_circle(g, cx - r * 0.88f, cy - r * 0.45f, r, color);
    gfx_fill_circle(g, cx + r * 0.88f, cy - r * 0.45f, r, color);
    gfx_fill_triangle(g,
                      cx - r * 1.78f, cy - r * 0.15f,
                      cx + r * 1.78f, cy - r * 0.15f,
                      cx, cy + size * 0.58f, color);
}

void gfx_draw_spiral(gfx_ctx_t *g, float cx, float cy, float max_r, float turns, float rot_rad, float thickness, gfx_color_t color)
{
    const int steps = 42;
    float px = cx, py = cy;
    float ht = thickness * 0.5f;
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float a = rot_rad + t * turns * 2.0f * M_PI;
        float r = t * max_r;
        float nx = cx + cosf(a) * r;
        float ny = cy + sinf(a) * r;
        gfx_capsule(g, px, py, nx, ny, ht, color, 255);
        px = nx;
        py = ny;
    }
}

void gfx_draw_battery_low(gfx_ctx_t *g, float cx, float cy, int pct, gfx_color_t color)
{
    float w = 44, h = 22;
    float x = cx - w * 0.5f, y = cy - h * 0.5f;
    gfx_fill_rrect(g, x, y, w, h, 5, color);
    gfx_fill_rrect(g, x + 3, y + 3, w - 6, h - 6, 3, gfx_hex(0x060911));
    gfx_fill_rrect(g, x + w, cy - 5, 4, 10, 2, color);
    int fill_w = (int)((w - 10) * (pct < 5 ? 5 : pct) / 100.0f);
    if (fill_w < 4) fill_w = 4;
    gfx_fill_rrect(g, x + 5, y + 5, (float)fill_w, h - 10, 2, color);
}

/* Compact 5x7 uppercase + digits font */
static const uint8_t s_font5x7[][5] = {
    [' ' - 32] = {0x00,0x00,0x00,0x00,0x00},
    ['!' - 32] = {0x00,0x00,0x5F,0x00,0x00},
    ['%' - 32] = {0x23,0x13,0x08,0x64,0x62},
    ['&' - 32] = {0x36,0x49,0x55,0x22,0x50},
    ['\'' - 32] = {0x00,0x05,0x03,0x00,0x00},
    ['(' - 32] = {0x00,0x1C,0x22,0x41,0x00},
    [')' - 32] = {0x00,0x41,0x22,0x1C,0x00},
    [',' - 32] = {0x00,0x50,0x30,0x00,0x00},
    ['-' - 32] = {0x08,0x08,0x08,0x08,0x08},
    ['.' - 32] = {0x00,0x60,0x60,0x00,0x00},
    ['/' - 32] = {0x20,0x10,0x08,0x04,0x02},
    ['0' - 32] = {0x3E,0x51,0x49,0x45,0x3E},
    ['1' - 32] = {0x00,0x42,0x7F,0x40,0x00},
    ['2' - 32] = {0x42,0x61,0x51,0x49,0x46},
    ['3' - 32] = {0x21,0x41,0x45,0x4B,0x31},
    ['4' - 32] = {0x18,0x14,0x12,0x7F,0x10},
    ['5' - 32] = {0x27,0x45,0x45,0x45,0x39},
    ['6' - 32] = {0x3C,0x4A,0x49,0x49,0x30},
    ['7' - 32] = {0x01,0x71,0x09,0x05,0x03},
    ['8' - 32] = {0x36,0x49,0x49,0x49,0x36},
    ['9' - 32] = {0x06,0x49,0x49,0x29,0x1E},
    [':' - 32] = {0x00,0x36,0x36,0x00,0x00},
    ['?' - 32] = {0x02,0x01,0x51,0x09,0x06},
    ['A' - 32] = {0x7E,0x11,0x11,0x11,0x7E},
    ['B' - 32] = {0x7F,0x49,0x49,0x49,0x36},
    ['C' - 32] = {0x3E,0x41,0x41,0x41,0x22},
    ['D' - 32] = {0x7F,0x41,0x41,0x22,0x1C},
    ['E' - 32] = {0x7F,0x49,0x49,0x49,0x41},
    ['F' - 32] = {0x7F,0x09,0x09,0x09,0x01},
    ['G' - 32] = {0x3E,0x41,0x49,0x49,0x7A},
    ['H' - 32] = {0x7F,0x08,0x08,0x08,0x7F},
    ['I' - 32] = {0x00,0x41,0x7F,0x41,0x00},
    ['J' - 32] = {0x20,0x40,0x41,0x3F,0x01},
    ['K' - 32] = {0x7F,0x08,0x14,0x22,0x41},
    ['L' - 32] = {0x7F,0x40,0x40,0x40,0x40},
    ['M' - 32] = {0x7F,0x02,0x0C,0x02,0x7F},
    ['N' - 32] = {0x7F,0x04,0x08,0x10,0x7F},
    ['O' - 32] = {0x3E,0x41,0x41,0x41,0x3E},
    ['P' - 32] = {0x7F,0x09,0x09,0x09,0x06},
    ['Q' - 32] = {0x3E,0x41,0x51,0x21,0x5E},
    ['R' - 32] = {0x7F,0x09,0x19,0x29,0x46},
    ['S' - 32] = {0x46,0x49,0x49,0x49,0x31},
    ['T' - 32] = {0x01,0x01,0x7F,0x01,0x01},
    ['U' - 32] = {0x3F,0x40,0x40,0x40,0x3F},
    ['V' - 32] = {0x1F,0x20,0x40,0x20,0x1F},
    ['W' - 32] = {0x3F,0x40,0x38,0x40,0x3F},
    ['X' - 32] = {0x63,0x14,0x08,0x14,0x63},
    ['Y' - 32] = {0x07,0x08,0x70,0x08,0x07},
    ['Z' - 32] = {0x61,0x51,0x49,0x45,0x43},
};

void gfx_draw_text_a(gfx_ctx_t *g, int x, int y, const char *txt, int scale, gfx_color_t color, uint8_t alpha)
{
    if (!txt || scale < 1 || alpha <= 3) return;
    int cx = x;
    while (*txt) {
        char ch = *txt++;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch >= 32 && ch <= 'Z') {
            const uint8_t *col = s_font5x7[ch - 32];
            for (int i = 0; i < 5; i++) {
                uint8_t bits = col[i];
                for (int r = 0; r < 7; r++) {
                    if (bits & (1 << r)) {
                        if (alpha >= 252) {
                            gfx_fill_rect(g, cx + i * scale, y + r * scale, scale, scale, color);
                        } else {
                            gfx_fill_rect_a(g, cx + i * scale, y + r * scale, scale, scale, color, alpha);
                        }
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

void gfx_draw_text(gfx_ctx_t *g, int x, int y, const char *txt, int scale, gfx_color_t color)
{
    gfx_draw_text_a(g, x, y, txt, scale, color, 255);
}
