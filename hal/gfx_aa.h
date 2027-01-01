/*
 * BloodOS Anti-Aliased Pure-Integer Graphics & Typography Engine (hal/gfx_aa.h)
 *
 * Shared by BOTH hal/hal_linux.c (SDL2 & /dev/fb0) and hal/hal.c (freestanding x86-64).
 * 100% pure integer / fixed-point C — ZERO floating-point or SSE instructions.
 *
 * Expects the including HAL to define before #include "gfx_aa.h":
 *   - g_backbuf[], g_wallbuf[], g_wall_ready
 *   - g_fb_w, g_fb_h, g_cursor_accent
 *   - HAL_GFX_READY()
 *   - HAL_GFX_USE_BB()
 *   - HAL_GFX_FALLBACK_PUT(x, y, rgb)
 */

#ifndef BLOODOS_GFX_AA_H
#define BLOODOS_GFX_AA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "font_aa.h"
#include "icons_aa.h"

/*
 * HiDPI: the OS lays out in logical pixels; everything is rasterised in physical pixels.
 * gfx_* functions below work in physical space, the exported hal_* ones (end of file) in logical space.
 * A HAL that supports 2x defines HAL_GFX_SCALE (1 or 2 at run time) and HAL_GFX_HIDPI.
 */
#ifndef HAL_GFX_SCALE
#define HAL_GFX_SCALE 1u
#endif
#ifdef HAL_GFX_HIDPI
#include "font_aa_2x.h"
#include "icons_aa_2x.h"
#define GFX_MAX_W 3840u
#define GFX_PICK(one, two) ((HAL_GFX_SCALE == 2u) ? (two) : (one))
#else
#define GFX_MAX_W 1920u
#define GFX_PICK(one, two) (one)
#endif

/* ---- Exact Integer Blending & Math ---- */

static inline uint32_t gfx_div255(uint32_t x) {
    return (x + 1u + (x >> 8)) >> 8;
}

static inline uint32_t gfx_blend_rgb(uint32_t bg, uint32_t fg, uint32_t alpha) {
    if (alpha == 0u) return bg;
    if (alpha >= 255u) return fg;
    uint32_t inv = 255u - alpha;
    uint32_t r = gfx_div255(((fg >> 16) & 0xFFu) * alpha + ((bg >> 16) & 0xFFu) * inv);
    uint32_t g = gfx_div255(((fg >> 8)  & 0xFFu) * alpha + ((bg >> 8)  & 0xFFu) * inv);
    uint32_t b = gfx_div255((fg & 0xFFu) * alpha + (bg & 0xFFu) * inv);
    return (r << 16) | (g << 8) | b;
}

static inline uint32_t gfx_isqrt64(uint64_t v) {
    if (v == 0ull) return 0u;
    unsigned int lz = (unsigned int)__builtin_clzll(v);
    unsigned int shift = (63u - lz) >> 1;
    uint64_t x = 1ull << (shift + 1u);
    /* Newton-Raphson converges in <= 5 iterations for 64-bit inputs */
    for (int i = 0; i < 6; i++) {
        uint64_t nx = (x + v / x) >> 1;
        if (nx >= x) break;
        x = nx;
    }
    while (x * x > v) x--;
    return (uint32_t)x;
}

/* 4x4 ordered-dither matrix */
static const uint8_t gfx_bayer4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 }
};

/* ---- Clip region: lets a hover repaint one corner of the scene instead of every pixel ---- */

static uint32_t g_clip_x0 = 0u, g_clip_y0 = 0u, g_clip_x1 = UINT32_MAX, g_clip_y1 = UINT32_MAX;   /* physical px */
static bool g_clip_on = false;
static uint32_t g_clip_rect[4];                                                                   /* logical px */

static inline bool gfx_clipped(uint32_t x, uint32_t y) {
    return x < g_clip_x0 || y < g_clip_y0 || x >= g_clip_x1 || y >= g_clip_y1;
}
static inline bool gfx_clip_misses(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    return x1 <= (int64_t)g_clip_x0 || y1 <= (int64_t)g_clip_y0 || x0 >= (int64_t)g_clip_x1 || y0 >= (int64_t)g_clip_y1;
}

/* ---- Core Pixel & Rect Primitives ---- */

static void gfx_put_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (!HAL_GFX_READY() || x >= g_fb_w || y >= g_fb_h || gfx_clipped(x, y)) return;
    if (HAL_GFX_USE_BB()) g_backbuf[y * g_fb_w + x] = color;
    else { HAL_GFX_FALLBACK_PUT(x, y, color); }
}

static void gfx_blend_pixel(uint32_t x, uint32_t y, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || x >= g_fb_w || y >= g_fb_h || alpha == 0u || gfx_clipped(x, y)) return;
    if (alpha >= 255u) { gfx_put_pixel(x, y, color); return; }
    if (HAL_GFX_USE_BB()) {
        uint32_t idx = y * g_fb_w + x;
        g_backbuf[idx] = gfx_blend_rgb(g_backbuf[idx], color, alpha);
    } else if (alpha >= 128u) {
        HAL_GFX_FALLBACK_PUT(x, y, color);
    }
}

static inline void gfx_blend_pixel_signed(int32_t x, int32_t y, uint32_t color, uint32_t alpha) {
    if (x < 0 || y < 0) return;
    gfx_blend_pixel((uint32_t)x, (uint32_t)y, color, alpha);
}

static void gfx_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!HAL_GFX_READY() || w == 0u || h == 0u || x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    if (x < g_clip_x0) x = g_clip_x0;
    if (y < g_clip_y0) y = g_clip_y0;
    if (max_x > g_clip_x1) max_x = g_clip_x1;
    if (max_y > g_clip_y1) max_y = g_clip_y1;
    if (HAL_GFX_USE_BB()) {
        for (uint32_t py = y; py < max_y; py++) {
            uint32_t *row = g_backbuf + py * g_fb_w;
            for (uint32_t px = x; px < max_x; px++) row[px] = color;
        }
    } else {
        for (uint32_t py = y; py < max_y; py++) {
            for (uint32_t px = x; px < max_x; px++) { HAL_GFX_FALLBACK_PUT(px, py, color); }
        }
    }
}

static void gfx_blend_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || w == 0u || h == 0u || x >= g_fb_w || y >= g_fb_h || alpha == 0u) return;
    if (!HAL_GFX_USE_BB()) { if (alpha >= 128u) gfx_fill_rect(x, y, w, h, color); return; }
    if (alpha >= 255u) { gfx_fill_rect(x, y, w, h, color); return; }
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    if (x < g_clip_x0) x = g_clip_x0;
    if (y < g_clip_y0) y = g_clip_y0;
    if (max_x > g_clip_x1) max_x = g_clip_x1;
    if (max_y > g_clip_y1) max_y = g_clip_y1;
    uint32_t inv = 255u - alpha;
    uint32_t fr = ((color >> 16) & 0xFFu) * alpha;
    uint32_t fg = ((color >> 8)  & 0xFFu) * alpha;
    uint32_t fb = (color & 0xFFu) * alpha;
    for (uint32_t py = y; py < max_y; py++) {
        uint32_t *row = g_backbuf + py * g_fb_w;
        for (uint32_t px = x; px < max_x; px++) {
            uint32_t bg = row[px];
            uint32_t r = gfx_div255(fr + ((bg >> 16) & 0xFFu) * inv);
            uint32_t g = gfx_div255(fg + ((bg >> 8)  & 0xFFu) * inv);
            uint32_t b = gfx_div255(fb + (bg & 0xFFu) * inv);
            row[px] = (r << 16) | (g << 8) | b;
        }
    }
}

static void gfx_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (w == 0u || h == 0u) return;
    gfx_fill_rect(x, y, w, 1u, color);
    gfx_fill_rect(x, y + h - 1u, w, 1u, color);
    gfx_fill_rect(x, y, 1u, h, color);
    gfx_fill_rect(x + w - 1u, y, 1u, h, color);
}

/* ---- SDF Anti-Aliased Rounded Rectangles ---- */

static void gfx_blend_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || w == 0u || h == 0u || alpha == 0u) return;
    if (alpha > 255u) alpha = 255u;
    if (r == 0u) { gfx_blend_rect(x, y, w, h, color, alpha); return; }
    uint32_t max_r = (w < h ? w : h) / 2u;
    if (r > max_r) r = max_r;
    if (r == 0u) { gfx_blend_rect(x, y, w, h, color, alpha); return; }

    /* Interior non-corner spans (fast rect path) */
    if (h > 2u * r) gfx_blend_rect(x, y + r, w, h - 2u * r, color, alpha);
    if (w > 2u * r) {
        gfx_blend_rect(x + r, y, w - 2u * r, r, color, alpha);
        gfx_blend_rect(x + r, y + h - r, w - 2u * r, r, color, alpha);
    }

    /* 4-way symmetric SDF anti-aliased corner quadrants */
    int32_t r_fp8 = (int32_t)(r << 8);
    for (uint32_t dy = 0u; dy < r; dy++) {
        int32_t dy2 = (int32_t)(2u * (r - dy) - 1u);
        uint64_t dy2_sq = (uint64_t)((int64_t)dy2 * (int64_t)dy2);
        uint32_t py_top = y + dy;
        uint32_t py_bot = y + h - 1u - dy;
        for (uint32_t dx = 0u; dx < r; dx++) {
            int32_t dx2 = (int32_t)(2u * (r - dx) - 1u);
            uint64_t d2 = (uint64_t)((int64_t)dx2 * (int64_t)dx2) + dy2_sq;
            int32_t dist_fp8 = (int32_t)gfx_isqrt64(d2 << 14);
            int32_t cov = (r_fp8 - dist_fp8) + 128;
            if (cov <= 0) continue;
            if (cov > 255) cov = 255;
            uint32_t a = (alpha == 255u) ? (uint32_t)cov : gfx_div255((uint32_t)cov * alpha);
            if (a == 0u) continue;
            uint32_t px_l = x + dx;
            uint32_t px_r = x + w - 1u - dx;
            gfx_blend_pixel(px_l, py_top, color, a);
            gfx_blend_pixel(px_r, py_top, color, a);
            gfx_blend_pixel(px_l, py_bot, color, a);
            gfx_blend_pixel(px_r, py_bot, color, a);
        }
    }
}

static void gfx_fill_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) {
    gfx_blend_rounded_rect(x, y, w, h, r, color, 255u);
}

/* ---- Crisp 1px SDF Anti-Aliased Rounded Borders ---- */

static void gfx_blend_rounded_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || w < 2u || h < 2u || alpha == 0u) return;
    if (alpha > 255u) alpha = 255u;
    uint32_t max_r = (w < h ? w : h) / 2u;
    if (r > max_r) r = max_r;
    if (r == 0u) {
        gfx_blend_rect(x, y, w, 1u, color, alpha);
        gfx_blend_rect(x, y + h - 1u, w, 1u, color, alpha);
        if (h > 2u) {
            gfx_blend_rect(x, y + 1u, 1u, h - 2u, color, alpha);
            gfx_blend_rect(x + w - 1u, y + 1u, 1u, h - 2u, color, alpha);
        }
        return;
    }

    /* Straight 1px hairline segments */
    if (w > 2u * r) {
        gfx_blend_rect(x + r, y, w - 2u * r, 1u, color, alpha);
        gfx_blend_rect(x + r, y + h - 1u, w - 2u * r, 1u, color, alpha);
    }
    if (h > 2u * r) {
        gfx_blend_rect(x, y + r, 1u, h - 2u * r, color, alpha);
        gfx_blend_rect(x + w - 1u, y + r, 1u, h - 2u * r, color, alpha);
    }

    /* 4-way symmetric 1px AA corner arcs centered at radius (r - 0.5) */
    int32_t r_ring = (int32_t)(r << 8) - 128;
    for (uint32_t dy = 0u; dy < r; dy++) {
        int32_t dy2 = (int32_t)(2u * (r - dy) - 1u);
        uint64_t dy2_sq = (uint64_t)((int64_t)dy2 * (int64_t)dy2);
        uint32_t py_top = y + dy;
        uint32_t py_bot = y + h - 1u - dy;
        for (uint32_t dx = 0u; dx < r; dx++) {
            int32_t dx2 = (int32_t)(2u * (r - dx) - 1u);
            uint64_t d2 = (uint64_t)((int64_t)dx2 * (int64_t)dx2) + dy2_sq;
            int32_t dist_fp8 = (int32_t)gfx_isqrt64(d2 << 14);
            int32_t err = dist_fp8 - r_ring;
            if (err < 0) err = -err;
            int32_t cov = 255 - err;
            if (cov <= 0) continue;
            uint32_t a = (alpha == 255u) ? (uint32_t)cov : gfx_div255((uint32_t)cov * alpha);
            if (a == 0u) continue;
            uint32_t px_l = x + dx;
            uint32_t px_r = x + w - 1u - dx;
            gfx_blend_pixel(px_l, py_top, color, a);
            gfx_blend_pixel(px_r, py_top, color, a);
            gfx_blend_pixel(px_l, py_bot, color, a);
            gfx_blend_pixel(px_r, py_bot, color, a);
        }
    }
}


/* ---- Soft Drop Shadow: one smooth falloff around a rounded box, drawn only outside it ---- */

static void gfx_soft_shadow(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                            int32_t blur, int32_t drop, uint32_t strength) {
    if (!HAL_GFX_READY() || !HAL_GFX_USE_BB() || w <= 0 || h <= 0 || blur <= 0 || strength == 0u) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (gfx_clip_misses((int64_t)x - blur, (int64_t)y + drop - blur, (int64_t)x + w + blur, (int64_t)y + drop + h + blur)) return;
    int32_t reach = blur;                       /* fades to zero this far outside ... */
    int32_t span = (reach + blur / 2) * 256;    /* ... starting half a blur inside the edge */
    int32_t sr = r + blur / 2;                  /* softer corners than the box itself */
    int32_t bx0 = x + sr, bx1 = x + w - sr, by0 = y + drop + sr, by1 = y + drop + h - sr;
    if (bx1 < bx0) bx0 = bx1 = x + w / 2;
    if (by1 < by0) by0 = by1 = y + drop + h / 2;
    for (int32_t py = y + drop - reach; py < y + drop + h + reach; py++) {
        if (py < 0 || py >= (int32_t)g_fb_h || (uint32_t)py < g_clip_y0 || (uint32_t)py >= g_clip_y1) continue;
        uint32_t *row = g_backbuf + (uint32_t)py * g_fb_w;
        /* pixels under the opaque box never need shading, except near its rounded corners */
        bool inside_y = (py >= y + r && py < y + h - r);
        bool cap_y = (py >= y && py < y + h);
        int32_t skip0 = inside_y ? x : x + r, skip1 = inside_y ? x + w : x + w - r;
        int64_t dy = (py < by0) ? (by0 - py) : (py > by1) ? (py - by1) : 0;
        for (int32_t px = x - reach; px < x + w + reach; px++) {
            if (cap_y && px == skip0 && skip1 > skip0) { px = skip1 - 1; continue; }
            if (px < 0 || px >= (int32_t)g_fb_w || (uint32_t)px < g_clip_x0 || (uint32_t)px >= g_clip_x1) continue;
            int64_t dx = (px < bx0) ? (bx0 - px) : (px > bx1) ? (px - bx1) : 0;
            int32_t d;
            if (dx == 0) d = (int32_t)dy * 256;
            else if (dy == 0) d = (int32_t)dx * 256;
            else d = (int32_t)gfx_isqrt64((uint64_t)(dx * dx + dy * dy) << 16);
            int32_t t = (sr + reach) * 256 - d;
            if (t <= 0) continue;
            uint32_t k = (t >= span) ? 256u : (uint32_t)(((int64_t)t * 256) / span);
            k = (k * k * (768u - 2u * k)) >> 16;        /* smoothstep */
            /* ordered dither keeps the long, faint ramp free of banding */
            uint32_t a = (k * strength + (uint32_t)gfx_bayer4[py & 3][px & 3] * 16u) >> 8;
            if (a > 0u) row[px] = gfx_blend_rgb(row[px], 0x000000u, a > 255u ? 255u : a);
        }
    }
}

/* ---- Frosted-Glass Backdrop Blur (2-Pass Separable Box Blur Clipped to Rounded Rect) ---- */

#define GFX_BLUR_MAX_W GFX_MAX_W
#define GFX_BLUR_MAX_R 24u
#define GFX_BLUR_RING  (2u * GFX_BLUR_MAX_R + 1u)

static uint32_t g_blur_ring[GFX_BLUR_RING][GFX_BLUR_MAX_W];
static uint32_t g_blur_col_r[GFX_BLUR_MAX_W];
static uint32_t g_blur_col_g[GFX_BLUR_MAX_W];
static uint32_t g_blur_col_b[GFX_BLUR_MAX_W];

static inline void gfx_blur_horiz_row(const uint32_t *src_row, uint32_t *dst_row,
                                      uint32_t bw, uint32_t rad, uint32_t recip) {
    uint32_t sr = 0u, sg = 0u, sb = 0u;
    uint32_t first = src_row[0];
    uint32_t fr = (first >> 16) & 0xFFu, fg = (first >> 8) & 0xFFu, fb = first & 0xFFu;
    sr = fr * (rad + 1u);
    sg = fg * (rad + 1u);
    sb = fb * (rad + 1u);
    for (uint32_t i = 1u; i <= rad; i++) {
        uint32_t c = src_row[i < bw ? i : (bw - 1u)];
        sr += (c >> 16) & 0xFFu;
        sg += (c >> 8) & 0xFFu;
        sb += c & 0xFFu;
    }
    for (uint32_t i = 0u; i < bw; i++) {
        uint32_t r = (sr * recip) >> 16;
        uint32_t g = (sg * recip) >> 16;
        uint32_t b = (sb * recip) >> 16;
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        dst_row[i] = (r << 16) | (g << 8) | b;

        uint32_t out_idx = (i > rad) ? (i - rad) : 0u;
        uint32_t in_idx  = (i + rad + 1u < bw) ? (i + rad + 1u) : (bw - 1u);
        uint32_t co = src_row[out_idx];
        uint32_t ci = src_row[in_idx];
        sr = sr + ((ci >> 16) & 0xFFu) - ((co >> 16) & 0xFFu);
        sg = sg + ((ci >> 8)  & 0xFFu) - ((co >> 8)  & 0xFFu);
        sb = sb + (ci & 0xFFu) - (co & 0xFFu);
    }
}

static void gfx_blur_pass(uint32_t x0, uint32_t y0, uint32_t bw, uint32_t bh,
                          uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh,
                          uint32_t corner_r, uint32_t rad) {
    uint32_t win = 2u * rad + 1u;
    uint32_t recip = (65536u + (win >> 1)) / win;

    /* Prime rolling vertical window for row y0 */
    gfx_blur_horiz_row(g_backbuf + y0 * g_fb_w + x0, g_blur_ring[0], bw, rad, recip);
    for (uint32_t i = 0u; i < bw; i++) {
        uint32_t c = g_blur_ring[0][i];
        g_blur_col_r[i] = ((c >> 16) & 0xFFu) * (rad + 1u);
        g_blur_col_g[i] = ((c >> 8)  & 0xFFu) * (rad + 1u);
        g_blur_col_b[i] = (c & 0xFFu) * (rad + 1u);
    }
    for (uint32_t k = 1u; k <= rad; k++) {
        uint32_t sy = (k < bh) ? (y0 + k) : (y0 + bh - 1u);
        uint32_t slot = k % GFX_BLUR_RING;
        gfx_blur_horiz_row(g_backbuf + sy * g_fb_w + x0, g_blur_ring[slot], bw, rad, recip);
        for (uint32_t i = 0u; i < bw; i++) {
            uint32_t c = g_blur_ring[slot][i];
            g_blur_col_r[i] += (c >> 16) & 0xFFu;
            g_blur_col_g[i] += (c >> 8)  & 0xFFu;
            g_blur_col_b[i] += c & 0xFFu;
        }
    }

    int32_t r_fp8 = (int32_t)(corner_r << 8);
    for (uint32_t row = 0u; row < bh; row++) {
        uint32_t py = y0 + row;
        uint32_t *dst = g_backbuf + py * g_fb_w + x0;

        /* Determine if this row is inside top/bottom corner bands */
        bool in_corner_y = false;
        uint32_t dy_c = 0u;
        if (corner_r > 0u) {
            if (py < ry + corner_r) { in_corner_y = true; dy_c = py - ry; }
            else if (py >= ry + rh - corner_r) { in_corner_y = true; dy_c = (ry + rh - 1u) - py; }
        }

        if (!in_corner_y) {
            for (uint32_t i = 0u; i < bw; i++) {
                uint32_t r = (g_blur_col_r[i] * recip) >> 16;
                uint32_t g = (g_blur_col_g[i] * recip) >> 16;
                uint32_t b = (g_blur_col_b[i] * recip) >> 16;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                dst[i] = (r << 16) | (g << 8) | b;
            }
        } else {
            int32_t dy2 = (int32_t)(2u * (corner_r - dy_c) - 1u);
            uint64_t dy2_sq = (uint64_t)((int64_t)dy2 * (int64_t)dy2);
            for (uint32_t i = 0u; i < bw; i++) {
                uint32_t px = x0 + i;
                uint32_t cov = 255u;
                if (px < rx + corner_r || px >= rx + rw - corner_r) {
                    uint32_t dx_c = (px < rx + corner_r) ? (px - rx) : ((rx + rw - 1u) - px);
                    int32_t dx2 = (int32_t)(2u * (corner_r - dx_c) - 1u);
                    uint64_t d2 = (uint64_t)((int64_t)dx2 * (int64_t)dx2) + dy2_sq;
                    int32_t dist_fp8 = (int32_t)gfx_isqrt64(d2 << 14);
                    int32_t c = (r_fp8 - dist_fp8) + 128;
                    if (c <= 0) continue;
                    cov = (c > 255) ? 255u : (uint32_t)c;
                }
                uint32_t r = (g_blur_col_r[i] * recip) >> 16;
                uint32_t g = (g_blur_col_g[i] * recip) >> 16;
                uint32_t b = (g_blur_col_b[i] * recip) >> 16;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                uint32_t blurred = (r << 16) | (g << 8) | b;
                dst[i] = (cov == 255u) ? blurred : gfx_blend_rgb(dst[i], blurred, cov);
            }
        }

        /* Advance vertical sliding window by 1 row */
        if (row + 1u < bh) {
            uint32_t out_row = (row > rad) ? (row - rad) : 0u;
            uint32_t in_row  = (row + rad + 1u < bh) ? (row + rad + 1u) : (bh - 1u);
            const uint32_t *r_out = g_blur_ring[out_row % GFX_BLUR_RING];
            uint32_t in_slot = (row + rad + 1u) % GFX_BLUR_RING;
            uint32_t *r_in = g_blur_ring[in_slot];
            gfx_blur_horiz_row(g_backbuf + (y0 + in_row) * g_fb_w + x0, r_in, bw, rad, recip);
            for (uint32_t i = 0u; i < bw; i++) {
                uint32_t co = r_out[i];
                uint32_t ci = r_in[i];
                g_blur_col_r[i] = g_blur_col_r[i] + ((ci >> 16) & 0xFFu) - ((co >> 16) & 0xFFu);
                g_blur_col_g[i] = g_blur_col_g[i] + ((ci >> 8)  & 0xFFu) - ((co >> 8)  & 0xFFu);
                g_blur_col_b[i] = g_blur_col_b[i] + (ci & 0xFFu) - (co & 0xFFu);
            }
        }
    }
}

static void gfx_blur_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t radius) {
    if (!HAL_GFX_READY() || !HAL_GFX_USE_BB() || w == 0u || h == 0u || radius == 0u) return;
    if (x >= g_fb_w || y >= g_fb_h) return;
    if (radius > GFX_BLUR_MAX_R) radius = GFX_BLUR_MAX_R;

    uint64_t ex = (uint64_t)x + (uint64_t)w;
    uint64_t ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    uint32_t bw = max_x - x;
    uint32_t bh = max_y - y;
    if (bw == 0u || bh == 0u || bw > GFX_BLUR_MAX_W) return;

    uint32_t max_r = (w < h ? w : h) / 2u;
    if (r > max_r) r = max_r;

    /* 2 passes of separable box blur approximate a smooth Gaussian frosted glass */
    gfx_blur_pass(x, y, bw, bh, x, y, w, h, r, radius);
    if (radius >= 3u) {
        gfx_blur_pass(x, y, bw, bh, x, y, w, h, r, radius > 1u ? (radius - 1u) : 1u);
    }
}

/* ---- AA Circles, Xiaolin Wu AA Lines, Smooth Gradients ---- */

/* Centre and radius in half pixels, so 2x rendering keeps discs exactly centred. */
static void gfx_disc(int32_t cx2, int32_t cy2, int32_t r2, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || alpha == 0u || r2 <= 0) return;
    if (alpha > 255u) alpha = 255u;
    int32_t x0 = (cx2 - r2) / 2 - 1, x1 = (cx2 + r2) / 2 + 1;
    int32_t y0 = (cy2 - r2) / 2 - 1, y1 = (cy2 + r2) / 2 + 1;
    for (int32_t py = y0; py <= y1; py++) {
        int64_t dy = 2 * py + 1 - cy2;
        for (int32_t px = x0; px <= x1; px++) {
            int64_t dx = 2 * px + 1 - cx2;
            int32_t dist = (int32_t)gfx_isqrt64((uint64_t)(dx * dx + dy * dy) << 14);
            int32_t cov = r2 * 128 - dist + 128;
            if (cov <= 0) continue;
            if (cov > 255) cov = 255;
            gfx_blend_pixel_signed(px, py, color, gfx_div255((uint32_t)cov * alpha));
        }
    }
}

/* Anti-aliased round-capped stroke; endpoints in half pixels, half-width in 1/256 px. */
static void gfx_stroke(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t hw, uint32_t color, uint32_t alpha) {
    if (!HAL_GFX_READY() || alpha == 0u) return;
    if (alpha > 255u) alpha = 255u;
    int32_t pad = hw / 256 + 2;
    int32_t x0 = (ax < bx ? ax : bx) / 2 - pad, x1 = (ax > bx ? ax : bx) / 2 + pad;
    int32_t y0 = (ay < by ? ay : by) / 2 - pad, y1 = (ay > by ? ay : by) / 2 + pad;
    int64_t vx = bx - ax, vy = by - ay, len2 = vx * vx + vy * vy;
    for (int32_t py = y0; py <= y1; py++) {
        for (int32_t px = x0; px <= x1; px++) {
            int64_t wx = 2 * px + 1 - ax, wy = 2 * py + 1 - ay;
            int64_t t = wx * vx + wy * vy;
            uint64_t d2;    /* squared distance in (half px)^2, 14 fractional bits */
            if (len2 == 0 || t <= 0) d2 = (uint64_t)(wx * wx + wy * wy) << 14;
            else if (t >= len2) { wx -= vx; wy -= vy; d2 = (uint64_t)(wx * wx + wy * wy) << 14; }
            else { int64_t c = wx * vy - wy * vx; d2 = ((uint64_t)(c * c) << 14) / (uint64_t)len2; }
            int32_t cov = hw - (int32_t)gfx_isqrt64(d2) + 128;
            if (cov <= 0) continue;
            if (cov > 255) cov = 255;
            gfx_blend_pixel_signed(px, py, color, gfx_div255((uint32_t)cov * alpha));
        }
    }
}

static void gfx_fill_grad_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t col_top, uint32_t col_bot) {
    if (!HAL_GFX_READY() || w == 0u || h == 0u || x >= g_fb_w || y >= g_fb_h) return;
    if (h == 1u || col_top == col_bot) { gfx_fill_rect(x, y, w, h, col_top); return; }

    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;

    int32_t r0 = (int32_t)((col_top >> 16) & 0xFFu), g0 = (int32_t)((col_top >> 8) & 0xFFu), b0 = (int32_t)(col_top & 0xFFu);
    int32_t dr = (int32_t)((col_bot >> 16) & 0xFFu) - r0;
    int32_t dg = (int32_t)((col_bot >> 8)  & 0xFFu) - g0;
    int32_t db = (int32_t)(col_bot & 0xFFu) - b0;
    int32_t denom = (int32_t)(h - 1u);

    for (uint32_t py = y; py < max_y; py++) {
        int32_t t = (int32_t)(py - y);
        uint32_t r = (uint32_t)(r0 + (dr * t) / denom);
        uint32_t g = (uint32_t)(g0 + (dg * t) / denom);
        uint32_t b = (uint32_t)(b0 + (db * t) / denom);
        uint32_t col = (r << 16) | (g << 8) | b;
        if (HAL_GFX_USE_BB()) {
            uint32_t *row = g_backbuf + py * g_fb_w;
            for (uint32_t px = x; px < max_x; px++) if (!gfx_clipped(px, py)) row[px] = col;
        } else {
            for (uint32_t px = x; px < max_x; px++) { HAL_GFX_FALLBACK_PUT(px, py, col); }
        }
    }
}

/* ---- Blood art: RLE sprites baked by tools/bake_blood.py ---- */

__asm__(".pushsection .rodata\n.balign 16\nblood_art_1x:\n.incbin \"hal/blood_art.bin\"\n"
#ifdef HAL_GFX_HIDPI
        ".balign 16\nblood_art_2x:\n.incbin \"hal/blood_art_2x.bin\"\n"
#endif
        ".popsection\n");
extern const uint8_t blood_art_1x[] __attribute__((visibility("hidden")));
#ifdef HAL_GFX_HIDPI
extern const uint8_t blood_art_2x[] __attribute__((visibility("hidden")));
#endif

/* Sprite ids; 6.. are the app glyphs in dock order, then Wi-Fi */
enum { BLOOD_MOON, BLOOD_CURTAIN, BLOOD_LAKE, BLOOD_MARK, BLOOD_FALLING, BLOOD_TRAIL, BLOOD_GLYPHS };
/* How a sprite meets a screen of another width */
enum { FIT_NONE, FIT_EDGES /* halves stick to both sides */, FIT_MIRROR /* centred, mirrored outwards */ };

#define BLOOD_MOON_CY 207u   /* logical: moon centre inside its sprite */

static uint32_t gfx_le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static const uint8_t *gfx_blood_info(uint32_t id, uint32_t *w, uint32_t *h) {
    const uint8_t *art = GFX_PICK(blood_art_1x, blood_art_2x);
    if (id >= gfx_le32(art)) return NULL;
    const uint8_t *e = art + 4u + id * 12u;
    *w = gfx_le32(e + 4); *h = gfx_le32(e + 8);
    return art + gfx_le32(e);
}

static void gfx_wall_px(int32_t x, int32_t y, uint32_t rgb, uint32_t a) {
    if (x < 0 || y < 0 || (uint32_t)x >= g_fb_w || (uint32_t)y >= g_fb_h) return;
    uint32_t *p = g_wallbuf + (uint32_t)y * g_fb_w + (uint32_t)x;
    *p = gfx_blend_rgb(*p, rgb, a);
}

/* Decode sprite `id` at physical (x, y), into the wallpaper or onto the screen. */
static void gfx_blood(uint32_t id, int32_t x, int32_t y, bool wall, uint32_t fit) {
    uint32_t w, h;
    const uint8_t *p = gfx_blood_info(id, &w, &h);
    if (p == NULL || (!wall && gfx_clip_misses(x, y, (int64_t)x + w, (int64_t)y + h))) return;
    const uint8_t *pal = p;
    int32_t sw = (int32_t)w, half = sw / 2, dw = (int32_t)g_fb_w;
    p += 768;
    /* Runs continue across row ends */
    for (int32_t r = 0, c = 0; r < (int32_t)h;) {
        uint32_t t = *p++;
        bool clear = t < 128u, soft = t >= 192u;
        for (uint32_t n = clear ? t + 1u : soft ? t - 191u : t - 127u; n > 0u; n--) {
            if (!clear) {
                const uint8_t *q = pal + 3u * *p++;
                uint32_t rgb = (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2], a = soft ? *p++ : 255u;
                if (!wall) {
                    gfx_blend_pixel_signed(x + c, y + r, rgb, a);
                } else if (fit == FIT_EDGES) {
                    if (c < half && c < dw / 2) gfx_wall_px(c, y + r, rgb, a);
                    if (c >= half && c - sw + dw >= dw / 2) gfx_wall_px(c - sw + dw, y + r, rgb, a);
                    if (c == half) for (int32_t k = half; k < dw - half; k++) gfx_wall_px(k, y + r, rgb, a);
                } else {
                    gfx_wall_px(x + c, y + r, rgb, a);
                    if (fit == FIT_MIRROR && x > 0) {
                        gfx_wall_px(x - 1 - c, y + r, rgb, a);
                        gfx_wall_px(x + 2 * sw - 1 - c, y + r, rgb, a);
                    }
                }
            }
            if (++c == sw) { c = 0; r++; }
        }
    }
}

/* ---- Wallpaper: a melting blood moon over a still lake, 4x4 Bayer dithered ---- */

typedef struct {
    uint8_t top_r, top_g, top_b;
    uint8_t bot_r, bot_g, bot_b;
    /* 3 soft glows: (cx_num/16, cy_num/16), color, strength (0..255) */
    uint8_t l1_cx, l1_cy, l1_r, l1_g, l1_b, l1_str;
    uint8_t l2_cx, l2_cy, l2_r, l2_g, l2_b, l2_str;
    uint8_t l3_cx, l3_cy, l3_r, l3_g, l3_b, l3_str;
} WallGlow;

/* Near-black cherry; moonlight in the middle, a little warmth along the lake */
static const WallGlow gfx_wall = {
    11, 6, 8,    15, 5, 8,
    8,  6,    92, 13, 25,  125,
    3,  15,   58, 9, 18,   95,
    13, 15,   58, 9, 18,   95
};

static void gfx_restore_wallpaper_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h);

/* Logical y of the moon's centre: behind the lock screen clock (matches moon_clock_top() in kernel/lib.blood) */
static uint32_t gfx_moon_cy(uint32_t lh) {
    uint32_t mid = (58u + (lh > 80u ? lh - 80u : lh)) / 2u;
    return (mid > 213u ? mid - 143u : 70u) + 58u;
}

static void gfx_draw_wallpaper(void) {
    if (!HAL_GFX_READY()) return;
    if (!HAL_GFX_USE_BB()) {
        gfx_fill_rect(0u, 0u, g_fb_w, g_fb_h, 0x0B0608u);
        return;
    }
    if (!g_wall_ready) {
        const WallGlow *wt = &gfx_wall;
        int64_t cx1 = ((int64_t)g_fb_w * wt->l1_cx) / 16;
        int64_t cy1 = ((int64_t)g_fb_h * wt->l1_cy) / 16;
        int64_t cx2 = ((int64_t)g_fb_w * wt->l2_cx) / 16;
        int64_t cy2 = ((int64_t)g_fb_h * wt->l2_cy) / 16;
        int64_t cx3 = ((int64_t)g_fb_w * wt->l3_cx) / 16;
        int64_t cy3 = ((int64_t)g_fb_h * wt->l3_cy) / 16;

        uint64_t max_r2 = ((uint64_t)g_fb_w * (uint64_t)g_fb_w * 5ull) / 8ull + 1ull;
        uint64_t inv_scale = (255ull << 24) / max_r2;
        uint32_t h_den = (g_fb_h > 1u) ? (g_fb_h - 1u) : 1u;

        for (uint32_t y = 0u; y < g_fb_h; y++) {
            uint32_t *row = g_wallbuf + y * g_fb_w;
            /* Vertical base gradient in 8.4 fixed-point (0..4080) */
            int32_t br_fp = ((int32_t)wt->top_r << 4) + ((((int32_t)wt->bot_r - (int32_t)wt->top_r) * (int32_t)y * 16) / (int32_t)h_den);
            int32_t bg_fp = ((int32_t)wt->top_g << 4) + ((((int32_t)wt->bot_g - (int32_t)wt->top_g) * (int32_t)y * 16) / (int32_t)h_den);
            int32_t bb_fp = ((int32_t)wt->top_b << 4) + ((((int32_t)wt->bot_b - (int32_t)wt->top_b) * (int32_t)y * 16) / (int32_t)h_den);

            int64_t dy1 = (int64_t)y - cy1;
            int64_t dy2 = (int64_t)y - cy2;
            int64_t dy3 = (int64_t)y - cy3;
            uint64_t dy1_2 = (uint64_t)(dy1 * dy1) * 2ull;
            uint64_t dy2_2 = (uint64_t)(dy2 * dy2) * 2ull;
            uint64_t dy3_2 = (uint64_t)(dy3 * dy3) * 3ull;
            const uint8_t *bayer_row = gfx_bayer4[y & 3u];

            for (uint32_t x = 0u; x < g_fb_w; x++) {
                int64_t dx1 = (int64_t)x - cx1;
                int64_t dx2 = (int64_t)x - cx2;
                int64_t dx3 = (int64_t)x - cx3;
                uint64_t d1 = (uint64_t)(dx1 * dx1) + dy1_2;
                uint64_t d2 = (uint64_t)(dx2 * dx2) + dy2_2;
                uint64_t d3 = (uint64_t)(dx3 * dx3) + dy3_2;

                int32_t cr = br_fp, cg = bg_fp, cb = bb_fp;

                if (d1 < max_r2) {
                    uint32_t t = (uint32_t)(((max_r2 - d1) * inv_scale) >> 24);
                    if (t > 255u) t = 255u;
                    /* Smoothstep-like cubic falloff: t*t*(3*255 - 2*t) approximated by t*t>>8 */
                    uint32_t w1 = (((t * t) >> 8) * wt->l1_str) >> 8;
                    cr += ((((int32_t)wt->l1_r << 4) - cr) * (int32_t)w1) >> 8;
                    cg += ((((int32_t)wt->l1_g << 4) - cg) * (int32_t)w1) >> 8;
                    cb += ((((int32_t)wt->l1_b << 4) - cb) * (int32_t)w1) >> 8;
                }
                if (d2 < max_r2) {
                    uint32_t t = (uint32_t)(((max_r2 - d2) * inv_scale) >> 24);
                    if (t > 255u) t = 255u;
                    uint32_t w2 = (((t * t) >> 8) * wt->l2_str) >> 8;
                    cr += ((((int32_t)wt->l2_r << 4) - cr) * (int32_t)w2) >> 8;
                    cg += ((((int32_t)wt->l2_g << 4) - cg) * (int32_t)w2) >> 8;
                    cb += ((((int32_t)wt->l2_b << 4) - cb) * (int32_t)w2) >> 8;
                }
                if (d3 < max_r2) {
                    uint32_t t = (uint32_t)(((max_r2 - d3) * inv_scale) >> 24);
                    if (t > 255u) t = 255u;
                    uint32_t w3 = (((t * t) >> 8) * wt->l3_str) >> 8;
                    cr += ((((int32_t)wt->l3_r << 4) - cr) * (int32_t)w3) >> 8;
                    cg += ((((int32_t)wt->l3_g << 4) - cg) * (int32_t)w3) >> 8;
                    cb += ((((int32_t)wt->l3_b << 4) - cb) * (int32_t)w3) >> 8;
                }

                /* 4x4 Bayer ordered dithering eliminates 8-bit gradient banding */
                int32_t d = (int32_t)bayer_row[x & 3u];
                int32_t r = (cr + d) >> 4;
                int32_t g = (cg + d) >> 4;
                int32_t b = (cb + d) >> 4;
                if (r < 0) r = 0; else if (r > 255) r = 255;
                if (g < 0) g = 0; else if (g > 255) g = 255;
                if (b < 0) b = 0; else if (b > 255) b = 255;
                row[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            }
        }
        uint32_t s = HAL_GFX_SCALE, w, h;
        if (gfx_blood_info(BLOOD_LAKE, &w, &h) != NULL)
            gfx_blood(BLOOD_LAKE, ((int32_t)g_fb_w - (int32_t)w) / 2, (int32_t)g_fb_h - (int32_t)h, true, FIT_MIRROR);
        if (gfx_blood_info(BLOOD_MOON, &w, &h) != NULL)
            gfx_blood(BLOOD_MOON, ((int32_t)g_fb_w - (int32_t)w) / 2, ((int32_t)gfx_moon_cy(g_fb_h / s) - (int32_t)BLOOD_MOON_CY) * (int32_t)s, true, FIT_NONE);
        gfx_blood(BLOOD_CURTAIN, 0, 0, true, FIT_EDGES);
        g_wall_ready = true;
    }
    gfx_restore_wallpaper_rect(0u, 0u, g_fb_w, g_fb_h);
}

static void gfx_restore_wallpaper_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!HAL_GFX_READY() || !HAL_GFX_USE_BB() || !g_wall_ready || w == 0u || h == 0u || x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    if (x < g_clip_x0) x = g_clip_x0;
    if (y < g_clip_y0) y = g_clip_y0;
    if (max_x > g_clip_x1) max_x = g_clip_x1;
    if (max_y > g_clip_y1) max_y = g_clip_y1;
    if (x >= max_x) return;
    size_t bw = (size_t)(max_x - x) * 4u;
    for (uint32_t py = y; py < max_y; py++) {
        memcpy(g_backbuf + py * g_fb_w + x, g_wallbuf + py * g_fb_w + x, bw);
    }
}

/* ---- Crisp Anti-Aliased macOS/Linux Mouse Pointer ---- */

#define CUR_AA_W 18
#define CUR_AA_H 24
#define CUR_AA_HOT_X 1
#define CUR_AA_HOT_Y 1

/* cursor_aa / cursor_aa_2x masks come from icons_aa.h: { fill (white), outline (dark), shadow } */

static inline uint32_t gfx_composite_cursor_px(uint32_t bg, uint8_t fa, uint8_t oa, uint8_t sa) {
    uint32_t c = bg;
    if (sa > 0u) c = gfx_blend_rgb(c, 0x000000u, sa);
    if (oa > 0u) c = gfx_blend_rgb(c, 0x12141Au, oa);
    if (fa > 0u) c = gfx_blend_rgb(c, 0xFAFAFCu, fa);
    return c;
}

/* ==== Exported API: logical coordinates ==== */

#define S_ HAL_GFX_SCALE

/* Blend an 8-bit coverage mask, clipped to the framebuffer. */
static void gfx_mask(const uint8_t *m, uint32_t mw, uint32_t mh, int32_t x, int32_t y, uint32_t color) {
    if (gfx_clip_misses(x, y, (int64_t)x + mw, (int64_t)y + mh)) return;
    for (uint32_t r = 0u; r < mh; r++, m += mw)
        for (uint32_t c = 0u; c < mw; c++)
            if (m[c] != 0u) gfx_blend_pixel_signed(x + (int32_t)c, y + (int32_t)r, color, m[c]);
}

void hal_put_pixel(uint32_t x, uint32_t y, uint32_t color) { gfx_fill_rect(x * S_, y * S_, S_, S_, color); }
void hal_blend_pixel(uint32_t x, uint32_t y, uint32_t color, uint32_t a) { gfx_blend_rect(x * S_, y * S_, S_, S_, color, a); }
void hal_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) { gfx_fill_rect(x * S_, y * S_, w * S_, h * S_, color); }
void hal_blend_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t a) { gfx_blend_rect(x * S_, y * S_, w * S_, h * S_, color, a); }
void hal_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) { gfx_draw_rect(x * S_, y * S_, w * S_, h * S_, color); }
void hal_fill_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) { gfx_fill_rounded_rect(x * S_, y * S_, w * S_, h * S_, r * S_, color); }
void hal_blend_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color, uint32_t a) { gfx_blend_rounded_rect(x * S_, y * S_, w * S_, h * S_, r * S_, color, a); }
void hal_fill_grad_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t top, uint32_t bot) { gfx_fill_grad_rect(x * S_, y * S_, w * S_, h * S_, top, bot); }
void hal_restore_wallpaper_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) { gfx_restore_wallpaper_rect(x * S_, y * S_, w * S_, h * S_); }
void hal_draw_wallpaper(void) { gfx_draw_wallpaper(); }
void hal_draw_blood(uint32_t id, uint32_t x, uint32_t y) {
    if (HAL_GFX_READY()) gfx_blood(id, (int32_t)(x * S_), (int32_t)(y * S_), false, FIT_NONE);
}
/* Limit drawing and the next hal_present() to one rect; w == 0 lifts the limit. */
void hal_set_clip(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    g_clip_on = (w != 0u && h != 0u);
    g_clip_rect[0] = x; g_clip_rect[1] = y; g_clip_rect[2] = w; g_clip_rect[3] = h;
    g_clip_x0 = g_clip_on ? x * S_ : 0u;
    g_clip_y0 = g_clip_on ? y * S_ : 0u;
    g_clip_x1 = g_clip_on ? (x + w) * S_ : UINT32_MAX;
    g_clip_y1 = g_clip_on ? (y + h) * S_ : UINT32_MAX;
}
void hal_blur_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t radius) { if (!gfx_clip_misses(x * S_, y * S_, (x + w) * S_, (y + h) * S_)) gfx_blur_rounded_rect(x * S_, y * S_, w * S_, h * S_, r * S_, radius * S_); }

/* Hairlines are one physical pixel: thinner and sharper on HiDPI, so give them a little more ink. */
void hal_blend_rounded_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color, uint32_t a) {
    gfx_blend_rounded_border(x * S_, y * S_, w * S_, h * S_, r * S_, color, S_ == 1u ? a : a + a / 3u);
}
void hal_draw_rounded_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) { hal_blend_rounded_border(x, y, w, h, r, color, 255u); }

void hal_blend_circle(uint32_t cx, uint32_t cy, uint32_t r, uint32_t color, uint32_t a) {
    gfx_disc((int32_t)((2u * cx + 1u) * S_), (int32_t)((2u * cy + 1u) * S_), (int32_t)((2u * r + (r == 0u ? 1u : 0u)) * S_), color, a);
}
void hal_fill_circle(uint32_t cx, uint32_t cy, uint32_t r, uint32_t color) { hal_blend_circle(cx, cy, r, color, 255u); }
void hal_draw_line(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t color, uint32_t a) {
    gfx_stroke((int32_t)((2u * x0 + 1u) * S_), (int32_t)((2u * y0 + 1u) * S_),
               (int32_t)((2u * x1 + 1u) * S_), (int32_t)((2u * y1 + 1u) * S_), (int32_t)(160u * S_), color, a);
}

/* Rounded rect with a vertical colour ramp: paint the corners' coverage row by row. */
void hal_fill_rounded_grad(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t top, uint32_t bot) {
    x *= S_; y *= S_; w *= S_; h *= S_; r *= S_;
    if (w == 0u || h == 0u) return;
    if (r > w / 2u) r = w / 2u;
    if (r > h / 2u) r = h / 2u;
    for (uint32_t row = 0u; row < h; row++) {
        uint32_t col = gfx_blend_rgb(top, bot, h > 1u ? (row * 255u) / (h - 1u) : 0u);
        uint32_t edge = (row < r) ? row : (h - 1u - row < r) ? (h - 1u - row) : r;
        uint32_t inset = (edge < r) ? r : 0u;
        gfx_fill_rect(x + inset, y + row, w - 2u * inset, 1u, col);
        uint64_t dy = 2u * (uint64_t)(r - edge) - 1u;
        for (uint32_t c = 0u; c < inset; c++) {
            uint64_t dx = 2u * (uint64_t)(r - c) - 1u;
            int32_t cov = (int32_t)(r * 256u) - (int32_t)gfx_isqrt64((dx * dx + dy * dy) << 14) + 128;
            if (cov <= 0) continue;
            if (cov > 255) cov = 255;
            gfx_blend_pixel(x + c, y + row, col, (uint32_t)cov);
            gfx_blend_pixel(x + w - 1u - c, y + row, col, (uint32_t)cov);
        }
    }
}

/* blur = how far the shadow reaches, strength = its darkness (0..255) next to the edge */
void hal_draw_shadow_soft(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t blur, uint32_t strength) {
    gfx_soft_shadow((int32_t)(x * S_), (int32_t)(y * S_), (int32_t)(w * S_), (int32_t)(h * S_), (int32_t)(r * S_),
                    (int32_t)(blur * S_), (int32_t)(blur * S_ / 3u), strength);
}
void hal_draw_shadow(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r) { hal_draw_shadow_soft(x, y, w, h, r, 12u, 110u); }

/* ---- Typography ---- */

/* Fixed-width 8x16 text. Scaled-up text uses the sharpest baked size that divides the target. */
void hal_draw_char_trans(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg, uint32_t scale) {
    uint32_t idx = (ch >= 32u && ch <= 126u) ? (ch - 32u) : 0u;
    uint32_t f = (scale == 0u ? 1u : scale) * S_, k = 1u;
    const uint8_t *m = font_mono_aa[idx];
    if (f % 2u == 0u) { m = font_mono_aa_2x[idx]; k = 2u; }
#ifdef HAL_GFX_HIDPI
    if (f % 4u == 0u) { m = font_mono_aa_4x[idx]; k = 4u; }
#endif
    uint32_t cw = 8u * k, chh = 16u * k, b = f / k;
    if (b == 1u) { gfx_mask(m, cw, chh, (int32_t)(x * S_), (int32_t)(y * S_), fg); return; }
    for (uint32_t r = 0u; r < chh; r++)
        for (uint32_t c = 0u; c < cw; c++)
            if (m[r * cw + c] != 0u) gfx_blend_rect(x * S_ + c * b, y * S_ + r * b, b, b, fg, m[r * cw + c]);
}
void hal_draw_char(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg, uint32_t bg, uint32_t scale) {
    if (scale == 0u) scale = 1u;
    hal_fill_rect(x, y, 8u * scale, 16u * scale, bg);
    hal_draw_char_trans(x, y, ch, fg, scale);
}

/* Terminal and editor text: 9x18 cell, Geist Mono's natural spacing. */
void hal_draw_char_code(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg) {
    if (ch <= 32u || ch > 126u) return;
    gfx_mask(GFX_PICK(font_code_aa[ch - 32u], font_code_aa_2x[ch - 32u]), 9u * S_, 18u * S_,
             (int32_t)(x * S_), (int32_t)(y * S_), fg);
}

static const BloodUiGlyph *gfx_ui_glyph(uint32_t ch, uint32_t weight) {
    if (weight >= FONT_UI_WEIGHTS) weight = FONT_UI_WEIGHTS - 1u;
    uint32_t idx = (ch >= 32u && ch <= 126u) ? (ch - 32u) : 0u;
    return GFX_PICK(&font_ui_glyphs[weight][idx], &font_ui_glyphs_2x[weight][idx]);
}
/* Advance in 1/64 logical px, for measuring whole strings without rounding drift. */
uint32_t hal_ui_char_adv64(uint32_t ch, uint32_t weight) { return gfx_ui_glyph(ch, weight)->advance / S_; }
uint32_t hal_ui_char_width(uint32_t ch, uint32_t weight) { return (hal_ui_char_adv64(ch, weight) + 32u) / 64u; }

/*
 * Callers step through a string using the returned whole-pixel advance. When a call continues
 * exactly where the previous one ended, resume from the exact fractional pen so letter spacing
 * stays even instead of being rounded at every glyph.
 */
uint32_t hal_draw_char_ui(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg, uint32_t weight) {
    static uint32_t last_x, last_y, last_w, pen64;
    const BloodUiGlyph *g = gfx_ui_glyph(ch, weight);
    if (x != last_x || y != last_y || weight != last_w) pen64 = x * S_ * 64u;
    if (HAL_GFX_READY() && g->width != 0u) {
        const uint8_t *atlas = GFX_PICK(font_ui_atlas, font_ui_atlas_2x);
        gfx_mask(atlas + g->offset, g->width, g->height, (int32_t)((pen64 + 32u) / 64u) + g->x_off,
                 (int32_t)(y * S_) + g->y_off, fg);
    }
    pen64 += g->advance;
    last_x = (pen64 + 32u * S_) / (64u * S_);
    if (last_x < x) last_x = x;
    last_y = y; last_w = weight;
    return last_x - x;
}

/* ---- Icons ---- */

void hal_draw_icon(uint32_t id, uint32_t x, uint32_t y, uint32_t color) {
    if (!HAL_GFX_READY() || id >= ICON_AA_COUNT) return;
    gfx_mask(GFX_PICK(icons_aa[id], icons_aa_2x[id]), 16u * S_, 16u * S_, (int32_t)(x * S_), (int32_t)(y * S_), color);
}
void hal_draw_icon_lg(uint32_t id, uint32_t x, uint32_t y, uint32_t color) {    /* 22x22 */
    if (!HAL_GFX_READY() || id >= ICON_AA_COUNT) return;
    gfx_mask(GFX_PICK(icons_lg[id], icons_lg_2x[id]), 22u * S_, 22u * S_, (int32_t)(x * S_), (int32_t)(y * S_), color);
}
#undef S_

#endif /* BLOODOS_GFX_AA_H */
