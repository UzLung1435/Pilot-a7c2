#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "pilot_canvas.h"
#include "targets/target.h"
#include "sigma_font_aa.h"
#include "sigma_font.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

typedef int (*TextRmLoadFontFn)(const char *key, uint32_t *font_id_out);
typedef int (*TextRmCreateTextFn)(const char *utf8, uint32_t mode, uint32_t mask,
                                  const void *attrs, uint16_t max_width,
                                  void **out_obj);
typedef int (*TextRmDeleteTextFn)(void *text_obj);
typedef int (*TextRmGetBoundsFn)(void *text_obj, uint16_t out_wh[2]);
typedef int (*TextRmDrawTextFn)(void *text_obj, const void *rect8, void *pix_buf,
                                void *clip);

typedef struct {
    uint32_t font_id;         /* +0x00 (bit 0) */
    uint32_t enabled;         /* +0x04 (bit 1) */
    uint16_t font_size;       /* +0x08 (bit 2) */
    uint16_t line_gap;        /* +0x0a (bit 3) */
    uint32_t is_single_line;  /* +0x0c (bit 4) */
    uint32_t fore_color;      /* +0x10 (bit 5) */
    uint32_t back_color;      /* +0x14 (bit 6) */
    uint32_t h_align;         /* +0x18 (bit 7) */
    uint32_t outline_enabled; /* +0x1c (bit 8) */
    uint16_t outline_width;   /* +0x20 (bit 9) */
    uint16_t pad_22;
    uint32_t outline_color;   /* +0x24 (bit 10) */
    uint32_t ellipsis;        /* +0x28 (bit 11) */
    uint32_t v_align;         /* +0x2c */
} TextRmAttrs;

typedef struct __attribute__((packed)) {
    uint16_t width;
    uint16_t height;
    uint32_t stride_bytes;
} TextRmDrawRect;

const SigmaAaFont g_sigma_font_28  = { .size = 28u, .ascent = 22u, .descent = 6u };
const SigmaAaFont g_sigma_font_24  = { .size = 24u, .ascent = 19u, .descent = 5u };
const SigmaAaFont g_sigma_font_18  = { .size = 18u, .ascent = 14u, .descent = 4u };
const SigmaAaFont g_sigma_font_12b = { .size = 12u, .ascent = 10u, .descent = 2u };

/* Placeholder icons (drawn via geometric primitives or empty) */
static const uint8_t k_empty_icon_data[1] = { 0 };
const SigmaAaIcon g_sigma_icon_shoot  = { .w = 0u, .h = 0u, .data = k_empty_icon_data };
const SigmaAaIcon g_sigma_icon_record = { .w = 0u, .h = 0u, .data = k_empty_icon_data };
const SigmaAaIcon g_sigma_icon_color  = { .w = 0u, .h = 0u, .data = k_empty_icon_data };
const SigmaAaIcon g_sigma_icon_pilot  = { .w = 0u, .h = 0u, .data = k_empty_icon_data };
const SigmaAaIcon g_sigma_icon_system = { .w = 0u, .h = 0u, .data = k_empty_icon_data };

#define RM_CACHE_CAP    256u
#define RM_WCACHE_CAP   128u
#define RM_MAX_TEXT_LEN 160u
#define RM_MAX_BOX_W    640u
#define RM_MAX_BOX_H    48u

typedef struct {
    uint32_t hash;
    uint16_t font_size;
    uint16_t w;
    uint16_t h;
    uint64_t lru_seq;
    char     text[RM_MAX_TEXT_LEN];
    uint8_t *alpha; /* w * h bytes (0..255) */
} RmCacheEntry;

typedef struct {
    uint32_t hash;
    uint16_t font_size;
    uint16_t w;
    uint64_t lru_seq;
    char     text[RM_MAX_TEXT_LEN];
} RmWidthEntry;

static pthread_mutex_t    g_rm_lock = PTHREAD_MUTEX_INITIALIZER;
static int                g_rm_inited;
static int                g_rm_ready;
static TextRmLoadFontFn   g_fn_load;
static TextRmCreateTextFn g_fn_create;
static TextRmDeleteTextFn g_fn_del;
static TextRmGetBoundsFn  g_fn_bounds;
static TextRmDrawTextFn   g_fn_draw;
static uint32_t           g_fid_latin;
static uint32_t           g_fid_cjk;
static RmCacheEntry       g_cache[RM_CACHE_CAP];
static RmWidthEntry       g_wcache[RM_WCACHE_CAP];
static uint64_t           g_lru_clock;
static __thread int       g_rm_no_dispatch;
static __thread int       g_rm_missed;

void sigma_rm_begin_no_dispatch(void)
{
    g_rm_no_dispatch = 1;
    g_rm_missed = 0;
}

int sigma_rm_missed(void)
{
    return g_rm_missed;
}

int sigma_rm_end_no_dispatch(void)
{
    int missed = g_rm_missed;
    g_rm_no_dispatch = 0;
    g_rm_missed = 0;
    return missed;
}

static uint32_t fnv1a_str(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; ++s) {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    return h;
}

/* German umlauts and sharp S belong to the Latin font, not CJK. */
static int has_non_latin1(const char *s)
{
    while (*s) {
        if (sigma_utf8_next(&s) > 0xFFu)
            return 1;
    }
    return 0;
}

static void rm_ensure_init_ui(void)
{
    if (g_rm_inited)
        return;
    g_rm_inited = 1;

    g_fn_load   = (TextRmLoadFontFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_LOAD_FONT);
    g_fn_create = (TextRmCreateTextFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_CREATE_TEXT);
    g_fn_del    = (TextRmDeleteTextFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_DELETE_TEXT);
    g_fn_bounds = (TextRmGetBoundsFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_TEXT_BOUNDS);
    g_fn_draw   = (TextRmDrawTextFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_DRAW_TEXT);

    if (!g_fn_load || !g_fn_create || !g_fn_del || !g_fn_bounds || !g_fn_draw)
        return;

    uint32_t fid_u = 0u, fid_c = 0u;
    if (g_fn_load(SIGMA_FONT_LATIN, &fid_u) == 0 && fid_u != 0u)
        g_fid_latin = fid_u;
    if (g_fn_load(SIGMA_FONT_CJK, &fid_c) == 0 && fid_c != 0u)
        g_fid_cjk = fid_c;
    if (!g_fid_latin)
        g_fid_latin = g_fid_cjk;
    if (!g_fid_cjk)
        g_fid_cjk = g_fid_latin;

    g_rm_ready = (g_fid_latin != 0u);
}

typedef struct {
    const char *key;
    uint16_t    font_size;
    int         need_pixels;
    int         ok;
    uint16_t    w;
    uint16_t    h;
    uint8_t    *alpha;
} RmRenderReq;

static uint16_t aspect_compress_w(uint16_t src_w)
{
    if (src_w == 0u)
        return 0u;
    uint32_t dw = ((uint32_t)src_w * SIGMA_TEXT_X_NUM + SIGMA_TEXT_X_DEN / 2) /
                  SIGMA_TEXT_X_DEN;
    return (dw == 0u) ? 1u : (uint16_t)dw;
}

static uint8_t *resample_alpha(const uint16_t *tmp, uint16_t src_w, uint16_t src_h,
                                   uint16_t dst_w)
{
    uint8_t *alp = (uint8_t *)malloc((size_t)dst_w * (size_t)src_h);
    if (!alp)
        return NULL;

    for (uint16_t row = 0u; row < src_h; ++row) {
        const uint16_t *srow = tmp + (size_t)row * (size_t)src_w;
        uint8_t *drow = alp + (size_t)row * (size_t)dst_w;
        for (uint16_t dx = 0u; dx < dst_w; ++dx) {
            /* Inverse horizontal scale at the pixel center (Q8 fixed-point) */
            int32_t sx_q8 = (((int32_t)dx * 2 + 1) * SIGMA_TEXT_X_DEN * 128) / SIGMA_TEXT_X_NUM - 128;
            if (sx_q8 < 0)
                sx_q8 = 0;
            int32_t max_q8 = ((int32_t)src_w - 1) << 8;
            if (sx_q8 > max_q8)
                sx_q8 = max_q8;
            uint16_t sx0 = (uint16_t)(sx_q8 >> 8);
            uint16_t sx1 = (sx0 + 1u < src_w) ? (sx0 + 1u) : sx0;
            uint32_t frac = (uint32_t)(sx_q8 & 0xFF);
            uint32_t a0 = (uint32_t)(srow[sx0] & 0x0Fu) * 17u;
            uint32_t a1 = (uint32_t)(srow[sx1] & 0x0Fu) * 17u;
            drow[dx] = (uint8_t)((a0 * (256u - frac) + a1 * frac + 128u) >> 8);
        }
    }
    return alp;
}

static void rm_render_on_ui_cb(void *user)
{
    RmRenderReq *req = (RmRenderReq *)user;
    rm_ensure_init_ui();
    if (!g_rm_ready)
        return;

    uint32_t fid = has_non_latin1(req->key) ? g_fid_cjk : g_fid_latin;
    TextRmAttrs attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.font_id        = fid;
    attrs.enabled        = 1u;
    attrs.font_size      = req->font_size;
    attrs.is_single_line = 1u;
    attrs.fore_color     = 0xFFFFFFFFu;
    attrs.back_color     = 0x00000000u;

    void *tobj = NULL;
    if (g_fn_create(req->key, 0u, SIGMA_TEXT_ATTR_MASK, &attrs, (uint16_t)RM_MAX_BOX_W, &tobj) != 0 || !tobj)
        return;

    uint16_t wh[2] = {0u, 0u};
    if (g_fn_bounds(tobj, wh) != 0 || wh[0] == 0u || wh[1] == 0u) {
        (void)g_fn_del(tobj);
        return;
    }
    if (wh[0] > RM_MAX_BOX_W) wh[0] = (uint16_t)RM_MAX_BOX_W;
    if (wh[1] > RM_MAX_BOX_H) wh[1] = (uint16_t)RM_MAX_BOX_H;

    uint16_t dst_w = aspect_compress_w(wh[0]);
    req->w = dst_w;
    req->h = wh[1];

    if (req->need_pixels) {
        static uint16_t s_rm_tmp[(RM_MAX_BOX_W + 32u) * (RM_MAX_BOX_H + 16u) * 2u];
        size_t clear_bytes = (size_t)(wh[0] + 16u) * (size_t)(wh[1] + 8u) * 4u;
        if (clear_bytes > sizeof(s_rm_tmp))
            clear_bytes = sizeof(s_rm_tmp);
        memset(s_rm_tmp, 0, clear_bytes);
        TextRmDrawRect rect = {
            .width        = wh[0],
            .height       = wh[1],
            .stride_bytes = (uint32_t)wh[0] * 2u,
        };
        if (g_fn_draw(tobj, &rect, s_rm_tmp, NULL) == 0)
            req->alpha = resample_alpha(s_rm_tmp, wh[0], wh[1], dst_w);
        req->ok = (req->alpha != NULL);
    } else {
        req->ok = 1;
    }

    (void)g_fn_del(tobj);
}

static RmCacheEntry *rm_find_alpha_locked(const char *key, uint32_t h, uint16_t font_size)
{
    for (uint32_t i = 0u; i < RM_CACHE_CAP; ++i) {
        if (g_cache[i].alpha != NULL &&
            g_cache[i].hash == h && g_cache[i].font_size == font_size &&
            strcmp(g_cache[i].text, key) == 0) {
            g_cache[i].lru_seq = ++g_lru_clock;
            return &g_cache[i];
        }
    }
    return NULL;
}

static RmCacheEntry *rm_store_alpha_locked(const char *key, size_t len, uint32_t h,
                                           uint16_t font_size, uint16_t w, uint16_t h_px,
                                           uint8_t *alpha)
{
    int match_slot = -1;
    int free_slot  = -1;
    int lru_slot   = 0;
    uint64_t lru_min = UINT64_MAX;
    for (uint32_t i = 0u; i < RM_CACHE_CAP; ++i) {
        if (g_cache[i].text[0] == '\0') {
            if (free_slot < 0)
                free_slot = (int)i;
            continue;
        }
        if (g_cache[i].hash == h && g_cache[i].font_size == font_size &&
            strcmp(g_cache[i].text, key) == 0) {
            match_slot = (int)i;
            break;
        }
        if (g_cache[i].lru_seq < lru_min) {
            lru_min  = g_cache[i].lru_seq;
            lru_slot = (int)i;
        }
    }

    int slot = (match_slot >= 0) ? match_slot : ((free_slot >= 0) ? free_slot : lru_slot);
    RmCacheEntry *ent = &g_cache[slot];
    if (ent->alpha) {
        if (match_slot >= 0 && !alpha) {
            ent->lru_seq = ++g_lru_clock;
            return ent;
        }
        free(ent->alpha);
        ent->alpha = NULL;
    }

    ent->hash      = h;
    ent->font_size = font_size;
    ent->w         = w;
    ent->h         = h_px;
    ent->lru_seq   = ++g_lru_clock;
    memcpy(ent->text, key, len + 1u);
    ent->alpha     = alpha;
    return ent;
}

static RmCacheEntry *rm_acquire_alpha_locked(const char *s, uint16_t font_size)
{
    if (!s || !s[0] || font_size == 0u)
        return NULL;

    size_t len = strlen(s);
    if (len >= RM_MAX_TEXT_LEN)
        len = RM_MAX_TEXT_LEN - 1u;

    char key[RM_MAX_TEXT_LEN];
    memcpy(key, s, len);
    key[len] = '\0';
    uint32_t h = fnv1a_str(key);

    pthread_mutex_lock(&g_rm_lock);
    RmCacheEntry *hit = rm_find_alpha_locked(key, h, font_size);
    if (hit)
        return hit;
    pthread_mutex_unlock(&g_rm_lock);

    if (g_rm_no_dispatch) {
        g_rm_missed = 1;
        return NULL;
    }

    RmRenderReq req = {
        .key         = key,
        .font_size   = font_size,
        .need_pixels = 1,
        .ok          = 0,
        .w           = 0u,
        .h           = 0u,
        .alpha       = NULL,
    };
    if (pilot_canvas_run_on_ui(rm_render_on_ui_cb, &req) != PILOT_STATUS_OK || !req.ok || !req.alpha) {
        free(req.alpha);
        return NULL;
    }

    pthread_mutex_lock(&g_rm_lock);
    RmCacheEntry *ent = rm_store_alpha_locked(key, len, h, font_size, req.w, req.h, req.alpha);
    if (ent->alpha != req.alpha)
        free(req.alpha);
    return ent;
}

int sigma_rm_text_width(const char *s, const SigmaAaFont *font)
{
    if (!s || !s[0] || !font)
        return 0;
    RmCacheEntry *ent = rm_acquire_alpha_locked(s, font->size);
    if (!ent)
        return 0;
    int w = (int)ent->w;
    pthread_mutex_unlock(&g_rm_lock);
    return w;
}

int sigma_rm_text_width_only(const char *s, const SigmaAaFont *font)
{
    if (!s || !s[0] || !font || font->size == 0u)
        return 0;

    size_t len = strlen(s);
    if (len >= RM_MAX_TEXT_LEN)
        len = RM_MAX_TEXT_LEN - 1u;

    char key[RM_MAX_TEXT_LEN];
    memcpy(key, s, len);
    key[len] = '\0';
    uint32_t h = fnv1a_str(key);

    pthread_mutex_lock(&g_rm_lock);
    RmCacheEntry *ahit = rm_find_alpha_locked(key, h, font->size);
    if (ahit) {
        int w = (int)ahit->w;
        pthread_mutex_unlock(&g_rm_lock);
        return w;
    }
    for (uint32_t i = 0u; i < RM_WCACHE_CAP; ++i) {
        if (g_wcache[i].text[0] != '\0' &&
            g_wcache[i].hash == h && g_wcache[i].font_size == font->size &&
            strcmp(g_wcache[i].text, key) == 0) {
            g_wcache[i].lru_seq = ++g_lru_clock;
            int w = (int)g_wcache[i].w;
            pthread_mutex_unlock(&g_rm_lock);
            return w;
        }
    }
    pthread_mutex_unlock(&g_rm_lock);

    if (g_rm_no_dispatch) {
        g_rm_missed = 1;
        return 0;
    }

    RmRenderReq req = {
        .key         = key,
        .font_size   = font->size,
        .need_pixels = 0,
        .ok          = 0,
        .w           = 0u,
        .h           = 0u,
        .alpha       = NULL,
    };
    if (pilot_canvas_run_on_ui(rm_render_on_ui_cb, &req) != PILOT_STATUS_OK || !req.ok)
        return 0;

    pthread_mutex_lock(&g_rm_lock);
    int match_slot = -1;
    int free_slot  = -1;
    int lru_slot   = 0;
    uint64_t lru_min = UINT64_MAX;
    for (uint32_t i = 0u; i < RM_WCACHE_CAP; ++i) {
        if (g_wcache[i].text[0] == '\0') {
            if (free_slot < 0)
                free_slot = (int)i;
            continue;
        }
        if (g_wcache[i].hash == h && g_wcache[i].font_size == font->size &&
            strcmp(g_wcache[i].text, key) == 0) {
            match_slot = (int)i;
            break;
        }
        if (g_wcache[i].lru_seq < lru_min) {
            lru_min  = g_wcache[i].lru_seq;
            lru_slot = (int)i;
        }
    }
    int slot = (match_slot >= 0) ? match_slot : ((free_slot >= 0) ? free_slot : lru_slot);
    RmWidthEntry *we = &g_wcache[slot];
    we->hash      = h;
    we->font_size = font->size;
    we->w         = req.w;
    we->lru_seq   = ++g_lru_clock;
    memcpy(we->text, key, len + 1u);
    pthread_mutex_unlock(&g_rm_lock);
    return (int)req.w;
}

void sigma_rm_draw_text_clip(uint32_t *fb, int fb_w, int fb_h,
                             int x, int baseline_y, const char *s,
                             const SigmaAaFont *font, int clip_y0, int clip_y1,
                             uint32_t rgb)
{
    if (!fb || !s || !s[0] || !font)
        return;

    RmCacheEntry *ent = rm_acquire_alpha_locked(s, font->size);
    if (!ent)
        return;

    const uint8_t *alpha = ent->alpha;
    int bw = (int)ent->w;
    int bh = (int)ent->h;
    int gy0 = baseline_y - (int)font->ascent;
    int y0 = clip_y0 > 0 ? clip_y0 : 0;
    int y1 = clip_y1 < fb_h ? clip_y1 : fb_h;
    int r0 = y0 > gy0 ? y0 - gy0 : 0;
    int r1 = y1 - gy0 < bh ? y1 - gy0 : bh;
    int c0 = x < 0 ? -x : 0;
    int c1 = x + bw > fb_w ? fb_w - x : bw;

    if (alpha && r0 < r1 && c0 < c1) {
        uint32_t sr = (rgb >> 16) & 0xFFu;
        uint32_t sg = (rgb >> 8)  & 0xFFu;
        uint32_t sb = rgb & 0xFFu;
        uint32_t opaque_px = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
        for (int row = r0; row < r1; ++row) {
            uint32_t *drow = fb + (size_t)(gy0 + row) * (size_t)fb_w + (size_t)x;
            const uint8_t *arow = alpha + (size_t)row * (size_t)bw;
            for (int col = c0; col < c1; ++col) {
                uint8_t a8 = arow[col];
                if (a8 == 0u)
                    continue;
                if (a8 == 255u) {
                    drow[col] = opaque_px;
                    continue;
                }
                uint32_t dst = drow[col];
                uint32_t da = dst >> 24;
                if (da == 0u) {
                    drow[col] = ((uint32_t)a8 << 24) | (sr << 16) | (sg << 8) | sb;
                } else if (da == 255u) {
                    uint32_t a = a8;
                    uint32_t inv = 255u - a;
                    uint32_t tr = sr * a + ((dst >> 16) & 0xFFu) * inv + 128u;
                    uint32_t tg = sg * a + ((dst >> 8)  & 0xFFu) * inv + 128u;
                    uint32_t tb = sb * a + (dst         & 0xFFu) * inv + 128u;
                    drow[col] = 0xFF000000u |
                                (((tr + (tr >> 8)) >> 8) << 16) |
                                (((tg + (tg >> 8)) >> 8) << 8) |
                                ((tb + (tb >> 8)) >> 8);
                } else {
                    sigma_argb_blend_px(fb, fb_w, fb_h, x + col, gy0 + row, rgb, a8);
                }
            }
        }
    }
    pthread_mutex_unlock(&g_rm_lock);
}
