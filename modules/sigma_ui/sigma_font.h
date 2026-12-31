#ifndef SIGMA_FONT_H
#define SIGMA_FONT_H

#include "sigma_font_aa.h"
#include <stddef.h>
#include <stdint.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* 32-bit straight ARGB8888 (0xAARRGGBB) & 24-bit RGB helper */
#define SIGMA_ARGB(a, r, g, b) \
    (((uint32_t)((a) & 0xFFu) << 24) | ((uint32_t)((r) & 0xFFu) << 16) | \
     ((uint32_t)((g) & 0xFFu) << 8)  | ((uint32_t)((b) & 0xFFu)))
#define SIGMA_RGB(r, g, b) SIGMA_ARGB(0xFFu, (r), (g), (b))

/* Little-endian straight RGBA4444 pixel format: R[15:12], G[11:8], B[7:4], A[3:0] */
#define SIGMA_RGBA4444(r, g, b, a) \
    ((uint16_t)((((r) & 0xFu) << 12) | (((g) & 0xFu) << 8) | (((b) & 0xFu) << 4) | ((a) & 0xFu)))

static inline uint32_t sigma_utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = *s;
    if (!c)
        return 0u;
    if (c < 0x80u) {
        *p = (const char *)(s + 1);
        return c;
    }
    if ((c & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        *p = (const char *)(s + 2);
        return ((c & 0x1Fu) << 6) | (s[1] & 0x3Fu);
    }
    if ((c & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        *p = (const char *)(s + 3);
        return ((c & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
    }
    if ((c & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        *p = (const char *)(s + 4);
        return ((c & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
               ((uint32_t)(s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
    }
    *p = (const char *)(s + 1);
    return (uint32_t)'?';
}

static inline const SigmaAaGlyph *sigma_find_glyph(const SigmaAaFont *font, uint32_t cp)
{
    if (!font || !font->glyphs || font->glyph_count == 0u)
        return NULL;
    int lo = 0;
    int hi = (int)font->glyph_count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        uint32_t mcp = font->glyphs[mid].cp;
        if (mcp == cp)
            return &font->glyphs[mid];
        if (mcp < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    if (font->glyph_count > ('?' - 32u) && font->glyphs['?' - 32u].cp == '?')
        return &font->glyphs['?' - 32u];
    return &font->glyphs[0];
}

static inline void sigma_argb_fill_rect(uint32_t *fb, int fb_w, int fb_h,
                                        int x0, int y0, int w, int h, uint32_t argb)
{
    if (w <= 0 || h <= 0)
        return;
    int x1 = x0 + w;
    int y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    for (int y = y0; y < y1; ++y) {
        uint32_t *row = fb + y * fb_w;
        for (int x = x0; x < x1; ++x)
            row[x] = argb;
    }
}

static inline void sigma_argb_fill_rect_clip(uint32_t *fb, int fb_w, int fb_h,
                                             int x0, int y0, int w, int h,
                                             int clip_y0, int clip_y1, uint32_t argb)
{
    int cy0 = (clip_y0 > 0) ? clip_y0 : 0;
    int cy1 = (clip_y1 < fb_h) ? clip_y1 : fb_h;
    if (w <= 0 || h <= 0 || cy0 >= cy1)
        return;
    int y_start = (y0 > cy0) ? y0 : cy0;
    int y_end   = (y0 + h < cy1) ? (y0 + h) : cy1;
    if (y_start >= y_end)
        return;
    sigma_argb_fill_rect(fb, fb_w, fb_h, x0, y_start, w, y_end - y_start, argb);
}

static inline void sigma_argb_stroke_rect(uint32_t *fb, int fb_w, int fb_h,
                                          int x, int y, int w, int h,
                                          int thick, uint32_t argb)
{
    if (w <= 0 || h <= 0 || thick <= 0)
        return;
    if (thick * 2 > w) thick = w / 2;
    if (thick * 2 > h) thick = h / 2;
    sigma_argb_fill_rect(fb, fb_w, fb_h, x, y, w, thick, argb);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x, y + h - thick, w, thick, argb);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x, y + thick, thick, h - thick * 2, argb);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x + w - thick, y + thick, thick, h - thick * 2, argb);
}

/* Straight-alpha Porter-Duff source-over pixel blend */
static inline void sigma_argb_blend_px(uint32_t *fb, int fb_w, int fb_h,
                                       int x, int y, uint32_t src_rgb, uint8_t alpha8)
{
    if ((unsigned)x >= (unsigned)fb_w || (unsigned)y >= (unsigned)fb_h || alpha8 == 0u)
        return;

    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8)  & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;

    if (alpha8 == 255u) {
        fb[y * fb_w + x] = (0xFFu << 24) | (sr << 16) | (sg << 8) | sb;
        return;
    }

    uint32_t dst = fb[y * fb_w + x];
    uint32_t da  = (dst >> 24) & 0xFFu;
    if (da == 0u) {
        fb[y * fb_w + x] = ((uint32_t)alpha8 << 24) | (sr << 16) | (sg << 8) | sb;
        return;
    }

    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8)  & 0xFFu;
    uint32_t db = dst & 0xFFu;

    uint32_t a   = alpha8;
    uint32_t inv = 255u - a;
    if (da == 255u) {
        uint32_t tr = sr * a + dr * inv + 128u;
        uint32_t tg = sg * a + dg * inv + 128u;
        uint32_t tb = sb * a + db * inv + 128u;
        uint32_t rr = (tr + (tr >> 8)) >> 8;
        uint32_t rg = (tg + (tg >> 8)) >> 8;
        uint32_t rb = (tb + (tb >> 8)) >> 8;
        fb[y * fb_w + x] = (0xFFu << 24) | (rr << 16) | (rg << 8) | rb;
        return;
    }

    uint32_t out_a = a + (da * inv + 127u) / 255u;
    if (out_a > 255u)
        out_a = 255u;
    uint32_t w_src = a * 255u;
    uint32_t w_dst = da * inv;
    uint32_t denom = w_src + w_dst;
    uint32_t half  = denom >> 1;
    uint32_t rr    = (sr * w_src + dr * w_dst + half) / denom;
    uint32_t rg    = (sg * w_src + dg * w_dst + half) / denom;
    uint32_t rb    = (sb * w_src + db * w_dst + half) / denom;
    fb[y * fb_w + x] = (out_a << 24) | (rr << 16) | (rg << 8) | rb;
}

static inline void sigma_argb_blend_rect(uint32_t *fb, int fb_w, int fb_h,
                                         int x0, int y0, int w, int h, uint32_t argb)
{
    uint8_t a = (uint8_t)((argb >> 24) & 0xFFu);
    if (w <= 0 || h <= 0 || a == 0u)
        return;
    if (a == 255u) {
        sigma_argb_fill_rect(fb, fb_w, fb_h, x0, y0, w, h, argb);
        return;
    }
    int x1 = x0 + w;
    int y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    uint32_t rgb = argb & 0x00FFFFFFu;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x)
            sigma_argb_blend_px(fb, fb_w, fb_h, x, y, rgb, a);
    }
}

static inline void sigma_argb_draw_pill_aa(uint32_t *fb, int fb_w, int fb_h,
                                           int x, int y, int w, int h, uint32_t rgb)
{
    uint32_t opaque = (rgb & 0x00FFFFFFu) | 0xFF000000u;
    if (w < 6 || h < 6) {
        sigma_argb_fill_rect(fb, fb_w, fb_h, x, y, w, h, opaque);
        return;
    }
    sigma_argb_fill_rect(fb, fb_w, fb_h, x + 2, y, w - 4, 1, opaque);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x + 1, y + 1, w - 2, 1, opaque);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x, y + 2, w, h - 4, opaque);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x + 1, y + h - 2, w - 2, 1, opaque);
    sigma_argb_fill_rect(fb, fb_w, fb_h, x + 2, y + h - 1, w - 4, 1, opaque);

    sigma_argb_blend_px(fb, fb_w, fb_h, x + 1,     y,         rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x + w - 2, y,         rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x,         y + 1,     rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x + w - 1, y + 1,     rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x,         y + h - 2, rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x + w - 1, y + h - 2, rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x + 1,     y + h - 1, rgb, 136u);
    sigma_argb_blend_px(fb, fb_w, fb_h, x + w - 2, y + h - 1, rgb, 136u);
}

static inline void sigma_argb_draw_disc_aa(uint32_t *fb, int fb_w, int fb_h,
                                           int cx2, int cy2, int r2, uint32_t rgb)
{
    /* Half-pixel grid (coordinates in 0.5 px units) for crisp subpixel circle */
    int min_x = (cx2 - r2 - 2) / 2;
    int max_x = (cx2 + r2 + 2) / 2;
    int min_y = (cy2 - r2 - 2) / 2;
    int max_y = (cy2 + r2 + 2) / 2;
    int r_in  = r2 - 1;
    int r_out = r2 + 2;
    int r_in2 = r_in * r_in;
    int r_out2 = r_out * r_out;
    int span = r_out2 - r_in2;
    if (span <= 0)
        span = 1;

    for (int py = min_y; py <= max_y; ++py) {
        int dy = (py * 2 + 1) - cy2;
        for (int px = min_x; px <= max_x; ++px) {
            int dx = (px * 2 + 1) - cx2;
            int d2 = dx * dx + dy * dy;
            if (d2 <= r_in2) {
                sigma_argb_blend_px(fb, fb_w, fb_h, px, py, rgb, 255u);
            } else if (d2 < r_out2) {
                uint8_t a = (uint8_t)(((r_out2 - d2) * 255) / span);
                sigma_argb_blend_px(fb, fb_w, fb_h, px, py, rgb, a);
            }
        }
    }
}

/* Draw sleek 42x22 toggle switch at (x, y) */
static inline void sigma_argb_draw_toggle_aa(uint32_t *fb, int fb_w, int fb_h,
                                             int x, int y, int on,
                                             uint32_t accent_rgb,
                                             uint32_t off_bg_rgb,
                                             uint32_t knob_rgb)
{
    const int tw = 42;
    const int th = 22;
    uint32_t track = on ? accent_rgb : off_bg_rgb;
    sigma_argb_draw_pill_aa(fb, fb_w, fb_h, x, y, tw, th, track);
    int kx2 = on ? ((x + tw - 11) * 2) : ((x + 11) * 2);
    int ky2 = (y + th / 2) * 2;
    sigma_argb_draw_disc_aa(fb, fb_w, fb_h, kx2, ky2, 15, knob_rgb);
}

int  sigma_rm_text_width(const char *s, const SigmaAaFont *font);
int  sigma_rm_text_width_only(const char *s, const SigmaAaFont *font);
void sigma_rm_begin_no_dispatch(void);
int  sigma_rm_missed(void);
int  sigma_rm_end_no_dispatch(void);
void sigma_rm_draw_text_clip(uint32_t *fb, int fb_w, int fb_h,
                             int x, int baseline_y, const char *s,
                             const SigmaAaFont *font, int clip_y0, int clip_y1,
                             uint32_t rgb);

static inline int sigma_text_width_aa(const char *s, const SigmaAaFont *font, int tracking)
{
    (void)tracking;
    return sigma_rm_text_width(s, font);
}

static inline void sigma_argb_draw_text_aa_clip(uint32_t *fb, int fb_w, int fb_h,
                                                int x, int baseline_y, const char *s,
                                                const SigmaAaFont *font, int tracking,
                                                int clip_y0, int clip_y1, uint32_t rgb)
{
    (void)tracking;
    sigma_rm_draw_text_clip(fb, fb_w, fb_h, x, baseline_y, s, font,
                            clip_y0, clip_y1, rgb);
}

static inline void sigma_argb_draw_text_aa(uint32_t *fb, int fb_w, int fb_h,
                                           int x, int baseline_y, const char *s,
                                           const SigmaAaFont *font, int tracking,
                                           uint32_t rgb)
{
    sigma_argb_draw_text_aa_clip(fb, fb_w, fb_h, x, baseline_y, s, font,
                                 tracking, 0, fb_h, rgb);
}

static inline void sigma_argb_draw_icon_aa(uint32_t *fb, int fb_w, int fb_h,
                                           int x0, int y0, const SigmaAaIcon *icon,
                                           uint32_t rgb)
{
    if (!icon || !icon->data)
        return;
    uint32_t total = (uint32_t)icon->w * (uint32_t)icon->h;
    for (uint32_t idx = 0u; idx < total; ++idx) {
        uint8_t byte = icon->data[idx >> 1];
        uint8_t a4 = (idx & 1u) ? (byte >> 4) : (byte & 0x0Fu);
        if (a4 == 0u)
            continue;
        int px = x0 + (int)(idx % icon->w);
        int py = y0 + (int)(idx / icon->w);
        sigma_argb_blend_px(fb, fb_w, fb_h, px, py, rgb, (uint8_t)(a4 * 17u));
    }
}

static inline void sigma_argb_draw_dots_ellipsis(uint32_t *fb, int fb_w, int fb_h,
                                                 int right_x, int center_y, uint32_t rgb)
{
    static const uint8_t dot3x3[9] = {
         80, 190,  80,
        190, 255, 190,
         80, 190,  80,
    };
    int cx[3] = { right_x - 16, right_x - 9, right_x - 2 };
    for (int d = 0; d < 3; ++d) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                uint8_t a = dot3x3[(dy + 1) * 3 + (dx + 1)];
                sigma_argb_blend_px(fb, fb_w, fb_h, cx[d] + dx, center_y + dy, rgb, a);
            }
        }
    }
}

static inline void sigma_argb_draw_chevron_left(uint32_t *fb, int fb_w, int fb_h,
                                                int left_x, int center_y, uint32_t rgb)
{
    int x0 = left_x + 6;
    for (int step = 0; step <= 6; ++step) {
        int px = x0 - step;
        int py_top = center_y - (6 - step);
        int py_bot = center_y + (6 - step);
        sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_top,     rgb, 240u);
        sigma_argb_blend_px(fb, fb_w, fb_h, px + 1, py_top,     rgb, 110u);
        sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_top + 1, rgb, 90u);
        if (py_bot != py_top) {
            sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_bot,     rgb, 240u);
            sigma_argb_blend_px(fb, fb_w, fb_h, px + 1, py_bot,     rgb, 110u);
            sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_bot - 1, rgb, 90u);
        }
    }
}

static inline void sigma_argb_draw_chevron_right_clip(uint32_t *fb, int fb_w, int fb_h,
                                                       int right_x, int center_y,
                                                       int clip_y0, int clip_y1, uint32_t rgb)
{
    int x0 = right_x - 6;
    for (int step = 0; step <= 6; ++step) {
        int px = x0 + step;
        int py_top = center_y - (6 - step);
        int py_bot = center_y + (6 - step);
        if (py_top >= clip_y0 && py_top < clip_y1) {
            sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_top,     rgb, 240u);
            sigma_argb_blend_px(fb, fb_w, fb_h, px - 1, py_top,     rgb, 110u);
            if (py_top + 1 < clip_y1)
                sigma_argb_blend_px(fb, fb_w, fb_h, px, py_top + 1, rgb, 90u);
        }
        if (py_bot != py_top && py_bot >= clip_y0 && py_bot < clip_y1) {
            sigma_argb_blend_px(fb, fb_w, fb_h, px,     py_bot,     rgb, 240u);
            sigma_argb_blend_px(fb, fb_w, fb_h, px - 1, py_bot,     rgb, 110u);
            if (py_bot - 1 >= clip_y0)
                sigma_argb_blend_px(fb, fb_w, fb_h, px, py_bot - 1, rgb, 90u);
        }
    }
}

static inline void sigma_argb_draw_chevron_right(uint32_t *fb, int fb_w, int fb_h,
                                                 int right_x, int center_y, uint32_t rgb)
{
    sigma_argb_draw_chevron_right_clip(fb, fb_w, fb_h, right_x, center_y, 0, fb_h, rgb);
}

/* Fast exact ARGB8888 -> straight RGBA4444 conversion.
 * (c * 15 + 135) >> 8 matches (c * 15 + 127) / 255 for all c in [0, 255]. */
static inline uint16_t sigma_px_to_rgba4444(uint32_t argb)
{
    uint32_t a4 = (((argb >> 24) & 0xFFu) * 15u + 135u) >> 8;
    if (a4 == 0u)
        return 0u;
    uint32_t r4 = (((argb >> 16) & 0xFFu) * 15u + 135u) >> 8;
    uint32_t g4 = (((argb >> 8)  & 0xFFu) * 15u + 135u) >> 8;
    uint32_t b4 = ((argb         & 0xFFu) * 15u + 135u) >> 8;
    return (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | a4);
}

static inline void sigma_argb_to_rgba4444_rect(const uint32_t *src, uint16_t *dst,
                                               int fb_w, int fb_h,
                                               int rx, int ry, int rw, int rh)
{
    if (rw <= 0 || rh <= 0)
        return;
    int x0 = rx < 0 ? 0 : rx;
    int y0 = ry < 0 ? 0 : ry;
    int x1 = rx + rw > fb_w ? fb_w : rx + rw;
    int y1 = ry + rh > fb_h ? fb_h : ry + rh;
    if (x0 >= x1 || y0 >= y1)
        return;
#if defined(__aarch64__)
    const uint16x8_t v135 = vdupq_n_u16(135u);
    for (int y = y0; y < y1; ++y) {
        const uint32_t *srow = src + (size_t)y * (size_t)fb_w;
        uint16_t *drow = dst + (size_t)y * (size_t)fb_w;
        int x = x0;
        for (; x + 8 <= x1; x += 8) {
            uint8x8x4_t px = vld4_u8((const uint8_t *)(srow + x));
            uint16x8_t b16 = vmovl_u8(px.val[0]);
            uint16x8_t g16 = vmovl_u8(px.val[1]);
            uint16x8_t r16 = vmovl_u8(px.val[2]);
            uint16x8_t a16 = vmovl_u8(px.val[3]);
            uint16x8_t b4 = vshrq_n_u16(vaddq_u16(vsubq_u16(vshlq_n_u16(b16, 4), b16), v135), 8);
            uint16x8_t g4 = vshrq_n_u16(vaddq_u16(vsubq_u16(vshlq_n_u16(g16, 4), g16), v135), 8);
            uint16x8_t r4 = vshrq_n_u16(vaddq_u16(vsubq_u16(vshlq_n_u16(r16, 4), r16), v135), 8);
            uint16x8_t a4 = vshrq_n_u16(vaddq_u16(vsubq_u16(vshlq_n_u16(a16, 4), a16), v135), 8);
            uint16x8_t out = vorrq_u16(vorrq_u16(vshlq_n_u16(r4, 12), vshlq_n_u16(g4, 8)),
                                       vorrq_u16(vshlq_n_u16(b4, 4), a4));
            out = vandq_u16(out, vtstq_u16(a4, a4));
            vst1q_u16(drow + x, out);
        }
        for (; x < x1; ++x)
            drow[x] = sigma_px_to_rgba4444(srow[x]);
    }
#else
    uint32_t last_argb = 0u;
    uint16_t last_4444 = 0u;
    for (int y = y0; y < y1; ++y) {
        const uint32_t *srow = src + (size_t)y * (size_t)fb_w;
        uint16_t *drow = dst + (size_t)y * (size_t)fb_w;
        for (int x = x0; x < x1; ++x) {
            uint32_t argb = srow[x];
            if (argb != last_argb) {
                last_argb = argb;
                last_4444 = sigma_px_to_rgba4444(argb);
            }
            drow[x] = last_4444;
        }
    }
#endif
}

static inline void sigma_argb_to_rgba4444(const uint32_t *src, uint16_t *dst,
                                          int w, int h)
{
    sigma_argb_to_rgba4444_rect(src, dst, w, h, 0, 0, w, h);
}

#endif /* SIGMA_FONT_H */
