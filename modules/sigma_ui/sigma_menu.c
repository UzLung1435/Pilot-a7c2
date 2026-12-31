#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_ui.h"
#include "sigma_live_ui.h"
#include "pilot_sigma_ui.h"
#include "sigma_font.h"
#include "sigma_i18n.h"
#include "pilot_ui.h"
#include "pilot_canvas.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIGMA_FB_W 640
#define SIGMA_FB_H 480

/* Clean RGBA4444-quantizing ARGB8888 palette */
#define COL_CLEAR        0x00000000u
#define COL_RAIL_BG      0xCC000000u
#define COL_PANEL_BG     0xDD000000u
#define COL_PANEL_HDR    0xEE111111u
#define COL_DESC_BG      0xEE0C141Cu
#define COL_PICKER_BG    0xF4000000u
#define COL_SEL_BG       0xFF112233u
#define COL_FULL_BG      0xFF000000u
#define COL_SIDEBAR_BG   0xFF111111u
#define COL_LINE         0xFF222222u
#define COL_ROW_DIV      0xFF111111u

#define COL_ACCENT       0x2288CCu
#define COL_ACCENT_DIM   0x114466u
#define COL_GOOD         0x22AA66u
#define COL_TEXT_BRIGHT  0xEEF4F8u
#define COL_TEXT_MUTED   0xBBCCD4u
#define COL_TEXT_SUB     0x8899AAu
#define COL_TEXT_DIM     0x556677u

/* Layer 1: Enlarged Quick Pilot Menu geometry */
#define Q_RAIL_W         224
#define Q_HDR_H          48
#define Q_RAIL_VP_Y      50
#define Q_RAIL_VP_H      374   /* ends at 424; fits 6 x 62px rows comfortably */
#define Q_ROW_H          62
#define Q_LIVE_Y         426   /* pinned "Live UI" footer row 426..480 */

#define Q_PANEL_X        230
#define Q_PANEL_Y        16
#define Q_PANEL_W        398
#define Q_OPT_HDR_H      48
#define Q_DESC_H         36
#define Q_OPT_VP_Y       (Q_PANEL_Y + Q_OPT_HDR_H) /* 64 */
#define Q_OPT_ROW_H      64
#define Q_OPT_VP_MAX_H   384   /* 6 x 64px rows */
#define Q_OPT_VP_DESC_MAX_H 348 /* keeps panel_y + hdr + desc + vp <= 468 */

/* Overlay Option Picker (Sub-submenu) geometry */
#define P_X              280
#define P_Y              24
#define P_W              348
#define P_HDR_H          48
#define P_VP_Y           (P_Y + P_HDR_H) /* 72 */
#define P_ROW_H          58
#define P_VP_MAX_H       348   /* 6 x 58px rows */

/* Layer 2: Live UI Full Menu geometry */
#define L_HDR_H          (SIGMA_CONTENT_Y - 1)
#define L_RAIL_W         (SIGMA_CONTENT_X - 1)
#define L_VP_X           SIGMA_CONTENT_X
#define L_VP_Y           SIGMA_CONTENT_Y
#define L_VP_W           (SIGMA_FB_W - L_VP_X)
#define L_VP_H           (SIGMA_FB_H - L_VP_Y)
#define L_ROW_H          60

#define SIGMA_MAX_PILOT_MODS 32u
#define SIGMA_MAX_SUB_DEPTH  4
#define SIGMA_MAX_LIVE_PAGES 16

typedef enum {
    VIEW_QUICK_PILOT = 0,
    VIEW_LIVE_FULL   = 1,
} SigmaViewMode;

typedef enum {
    ZONE_NONE      = 0,
    ZONE_RAIL      = 1,
    ZONE_PANEL     = 2,
    ZONE_PICKER    = 3,
    ZONE_LIVE_RAIL = 4,
    ZONE_LIVE_VP   = 5,
} SigmaTouchZone;

typedef struct {
    int               open;
    int               dirty;
    SigmaViewMode     view;

    /* Dynamic Pilot modules */
    PilotUiModuleInfo mods[SIGMA_MAX_PILOT_MODS];
    size_t            mod_count;
    int               rail_idx;      /* 0..mod_count (mod_count == pinned Live UI row) */
    int               rail_scroll_px;
    int               pane;          /* 0 = left rail, 1 = right option panel */

    /* Right option panel & submenu stack */
    int               opt_idx;
    int               opt_scroll_px;
    int               sub_depth;
    size_t            sub_path[SIGMA_MAX_SUB_DEPTH];
    PilotUiOption    *sub_opts[SIGMA_MAX_SUB_DEPTH];
    size_t            sub_counts[SIGMA_MAX_SUB_DEPTH];
    char              sub_titles[SIGMA_MAX_SUB_DEPTH][64];

    /* Safe Overlay Option Picker (for BOOL / ENUM / ACTION) */
    int               picker_open;
    int               picker_opt_row;
    int               picker_idx;
    int               picker_scroll_px;

    /* Sticky memory across Quick Menu close/reopen */
    char              last_mod_name[65];
    int               last_opt_idx;
    int               last_pane;

    /* Touch drag-scroll tracking */
    int               touch_active;
    int               touch_dragged;
    int               touch_down_x;
    int               touch_down_y;
    int               touch_last_y;
    SigmaTouchZone    touch_zone;
    SigmaUiRect       pressed;
    int               pressed_row;
    uint32_t          finger;
    int               control;
    int               first_tab;
    int               warm_batch;
    int               trace_live;

    /* Layer 2 Live UI state */
    int               live_idx;
    int               live_focus; /* 0 = rail, 1 = content */
    uint64_t          last_tick_ms;

    /* Diagnostics */
    int               sniffer_log;
} SigmaMenuState;

static SigmaMenuState           g_menu;
static const PilotApi          *g_api;
static const PilotSharedCanvas *g_canvas;
static const PilotSharedCanvasExt *g_canvas_ext;
static int                      g_canvas_ext_resolved;
static PilotCanvasLayer         g_layer;
static int                      g_using_fallback;
static uint32_t                *g_argb_fb;
static uint16_t                *g_rgba_fb;
static pthread_mutex_t          g_desc_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned desc_epoch = 1;
static unsigned g_desc_notify_count;
static int      g_mod_list_valid;
static int      g_mod_list_lang = -1;
static int      g_mod_list_has_sdb;
static uint32_t g_mod_list_reg_ver;
static unsigned g_mod_list_desc_count;
static struct {
    unsigned epoch;
    char module_name[65];
    char text[256];
} desc_cache[SIGMA_MAX_PILOT_MODS];

static SigmaLiveUiPage          g_live_pages[SIGMA_MAX_LIVE_PAGES];
static SigmaUiPageV2            g_live_pages_v2[SIGMA_MAX_LIVE_PAGES];
static int                      g_live_page_count;

/* ---------- Helpers ---------- */

static int abs_val(int v)
{
    return (v < 0) ? -v : v;
}

static int clamp_int(int v, int lo, int hi)
{
    if (hi < lo)
        return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static int wrap_index(int cur, int delta, int count)
{
    if (count <= 0)
        return 0;
    int next = (cur + delta) % count;
    if (next < 0)
        next += count;
    return next;
}

static void format_utf8_truncated(char *out, size_t cap, const char *src,
                                  const SigmaAaFont *font, int max_w)
{
    if (!out || cap == 0u)
        return;
    out[0] = '\0';
    if (!src || !src[0])
        return;
    if (strlen(src) < cap && (!font || max_w <= 0 || sigma_text_width_aa(src, font, 0) <= max_w)) {
        snprintf(out, cap, "%s", src);
        return;
    }

    if (!font || max_w <= 0 || cap < 4u) return;
    int dots_w = sigma_rm_text_width_only("...", font);
    if (sigma_rm_missed() || dots_w > max_w) return;

    /* Each width miss dispatches to the UI thread. Search UTF-8 boundaries
     * using width-only probes so discarded prefixes never rasterize bitmaps. */
    size_t lo = 0, hi = strlen(src);
    if (hi > cap - 4u) hi = cap - 4u;
    while (lo < hi) {
        size_t mid = lo + (hi - lo + 1) / 2;
        size_t end = mid;
        while (end > lo && ((unsigned char)src[end] & 0xc0u) == 0x80u)
            --end;
        if (end == lo) {
            const char *next = src + lo;
            sigma_utf8_next(&next);
            end = (size_t)(next - src);
            if (end <= lo || end > hi) break;
        }
        memcpy(out, src, end);
        out[end] = 0;
        if (sigma_rm_text_width_only(out, font) <= max_w - dots_w)
            lo = end;
        else
            hi = end - 1;
        if (sigma_rm_missed()) {
            out[0] = '\0';
            return;
        }
    }
    memcpy(out, src, lo);
    memcpy(out + lo, "...", 4u);
}

static void draw_text_truncated_clip(uint32_t *fb, int x, int baseline_y,
                                     const char *text, const SigmaAaFont *font,
                                     int max_w, int clip_y0, int clip_y1,
                                     uint32_t rgb)
{
    char buf[128];
    format_utf8_truncated(buf, sizeof(buf), text, font, max_w);
    if (sigma_rm_missed())
        return;
    sigma_argb_draw_text_aa_clip(fb, SIGMA_FB_W, SIGMA_FB_H, x, baseline_y,
                                 buf, font, 0, clip_y0, clip_y1, rgb);
}

static void draw_text_truncated_aa(uint32_t *fb, int x, int baseline_y,
                                   const char *text, const SigmaAaFont *font,
                                   int max_w, uint32_t rgb)
{
    draw_text_truncated_clip(fb, x, baseline_y, text, font, max_w,
                             0, SIGMA_FB_H, rgb);
}

static uint32_t active_trigger_key(void)
{
    switch (sigma_input_get_trigger()) {
    case SIGMA_TRIG_MENU_HOLD: return SIGMA_KEY_MENU;
    case SIGMA_TRIG_C1_TAP:    return SIGMA_KEY_C1;
    case SIGMA_TRIG_C3_HOLD:   return SIGMA_KEY_C3_TRIGGER;
    case SIGMA_TRIG_AFON_HOLD: return SIGMA_KEY_AF_ON;
    case SIGMA_TRIG_FN_HOLD:
    case SIGMA_TRIG_FN_TAP:
    default:                   return SIGMA_KEY_FN;
    }
}

static const char *trigger_mode_name(int trig)
{
    switch (trig) {
    case SIGMA_TRIG_FN_HOLD:   return sigma_tr("Hold Fn",    "长按 Fn", "Fn halten");
    case SIGMA_TRIG_MENU_HOLD: return sigma_tr("Hold MENU",  "长按 MENU", "MENU halten");
    case SIGMA_TRIG_C1_TAP:    return sigma_tr("Tap C1",     "单按 C1", "C1 drücken");
    case SIGMA_TRIG_C3_HOLD:   return sigma_tr("Hold C3",    "长按 C3", "C3 halten");
    case SIGMA_TRIG_FN_TAP:    return sigma_tr("Tap Fn",     "单按 Fn", "Fn drücken");
    case SIGMA_TRIG_AFON_HOLD: return sigma_tr("Hold AF-ON", "长按 AF-ON", "AF-ON halten");
    default:                   return sigma_tr("Hold Fn",    "长按 Fn", "Fn halten");
    }
}

static const char *dial_role_name(int role)
{
    switch (role) {
    case SIGMA_DIAL_ROLE_NAV:   return sigma_tr("Navigate",     "调整选中", "Navigieren");
    case SIGMA_DIAL_ROLE_VALUE: return sigma_tr("Adjust Value", "切换值", "Wert ändern");
    case SIGMA_DIAL_ROLE_NONE:  return sigma_tr("None",         "无", "Keine");
    default:                    return sigma_tr("Navigate",     "调整选中", "Navigieren");
    }
}

static const char *live_page_title(const SigmaLiveUiPage *pg)
{
    if (!pg) return "";
    if (pg->id && strcmp(pg->id, "pilot_overview") == 0)
        return sigma_tr("System Settings", "系统设置", "Systemeinst.");
    if (pg->id && strcmp(pg->id, "sd_bench") == 0)
        return sigma_tr("SD Benchmark", "SD 卡测速", "SD-Kartentest");
    /* Registered Screen Colour page: keep its rail/title labels in the host's
     * active language (the page itself only supplies a static fallback). */
    if (pg->id && strcmp(pg->id, "screen_color") == 0)
        return sigma_tr("Screen Colour", "屏幕色彩", "Bildschirmfarbe");
    if (pg->id && strcmp(pg->id, "module_mgr") == 0)
        return sigma_tr("Modules", "模块管理", "Module");
    return pg->title ? pg->title : (pg->id ? pg->id : "");
}

static const char *live_page_subtitle(const SigmaLiveUiPage *pg)
{
    if (!pg) return NULL;
    if (pg->id && strcmp(pg->id, "sd_bench") == 0)
        return sigma_tr("Seq Write", "顺序写入", "Seq. Schreiben");
    if (pg->id && strcmp(pg->id, "module_mgr") == 0)
        return sigma_tr("Boot & Toggle", "开关与耗时", "Start & Status");
    return pg->subtitle;
}

/* ---------- Live UI Plugin Registry & Public SDK ---------- */

static const SigmaAaFont *sdk_font_from_id(int font_size)
{
    switch (font_size) {
    case SIGMA_UI_FONT_12B: return &g_sigma_font_12b;
    case SIGMA_UI_FONT_24:  return &g_sigma_font_24;
    case SIGMA_UI_FONT_28:  return &g_sigma_font_28;
    case SIGMA_UI_FONT_18:
    default:                return &g_sigma_font_18;
    }
}

static void sdk_fill_rect(const SigmaUiDrawCtx *ctx, int x, int y, int w, int h,
                          uint32_t argb)
{
    if (!ctx || !ctx->fb || w <= 0 || h <= 0)
        return;
    sigma_argb_fill_rect(ctx->fb, ctx->fb_w, ctx->fb_h, x, y, w, h, argb);
}

static void sdk_draw_hline(const SigmaUiDrawCtx *ctx, int x, int y, int w,
                           uint32_t argb)
{
    sdk_fill_rect(ctx, x, y, w, 1, argb);
}

static void sdk_draw_rect(const SigmaUiDrawCtx *ctx, int x, int y, int w, int h,
                          int thickness, uint32_t argb)
{
    if (!ctx || !ctx->fb || w <= 0 || h <= 0 || thickness <= 0)
        return;
    int t = thickness;
    if (t * 2 > w) t = w / 2;
    if (t * 2 > h) t = h / 2;
    if (t <= 0)
        return;
    sdk_fill_rect(ctx, x, y, w, t, argb);
    sdk_fill_rect(ctx, x, y + h - t, w, t, argb);
    sdk_fill_rect(ctx, x, y + t, t, h - 2 * t, argb);
    sdk_fill_rect(ctx, x + w - t, y + t, t, h - 2 * t, argb);
}

static void sdk_draw_text(const SigmaUiDrawCtx *ctx, int x, int y,
                          const char *text, int font_size, uint32_t rgb)
{
    if (!ctx || !ctx->fb || !text || !text[0])
        return;
    sigma_argb_draw_text_aa(ctx->fb, ctx->fb_w, ctx->fb_h, x, y,
                            text, sdk_font_from_id(font_size), 0, rgb);
}

static int sdk_measure_text(const char *text, int font_size)
{
    if (!text || !text[0])
        return 0;
    return sigma_text_width_aa(text, sdk_font_from_id(font_size), 0);
}

static const SigmaUiDrawOps k_sdk_draw_ops = {
    .struct_size  = sizeof(SigmaUiDrawOps),
    .fill_rect    = sdk_fill_rect,
    .draw_rect    = sdk_draw_rect,
    .draw_hline   = sdk_draw_hline,
    .draw_text    = sdk_draw_text,
    .measure_text = sdk_measure_text,
};

static void sdk_v2_render_stub(const SigmaLiveUiDrawCtx *ctx, void *user)
{
    (void)ctx;
    (void)user;
}

__attribute__((visibility("default")))
uint32_t sigma_ui_sdk_version_v1(void)
{
    return PILOT_SIGMA_UI_SDK_VERSION;
}

__attribute__((visibility("default")))
const SigmaUiDrawOps *sigma_ui_draw_ops_v1(void)
{
    return &k_sdk_draw_ops;
}

__attribute__((visibility("default")))
int sigma_live_ui_register_v1(const SigmaLiveUiPage *page)
{
    if (!page || page->struct_size < sizeof(SigmaLiveUiPage) ||
        !page->id || !page->id[0] || !page->on_render)
        return 0;

    for (int i = 0; i < g_live_page_count; ++i) {
        if (g_live_pages[i].id && strcmp(g_live_pages[i].id, page->id) == 0) {
            g_live_pages[i] = *page;
            memset(&g_live_pages_v2[i], 0, sizeof(g_live_pages_v2[i]));
            return 1;
        }
    }
    if (g_live_page_count >= SIGMA_MAX_LIVE_PAGES)
        return 0;
    memset(&g_live_pages_v2[g_live_page_count], 0, sizeof(g_live_pages_v2[0]));
    g_live_pages[g_live_page_count++] = *page;
    return 1;
}

__attribute__((visibility("default")))
int sigma_ui_register_page_v2(const SigmaUiPageV2 *page)
{
    if (!page || page->struct_size < offsetof(SigmaUiPageV2, controls) ||
        !page->id || !page->id[0] || !page->on_render)
        return 0;

    SigmaUiPageV2 registered = {0};
    size_t bytes = page->struct_size >= sizeof(registered)
        ? sizeof(registered) : offsetof(SigmaUiPageV2, controls);
    memcpy(&registered, page, bytes);
    const SigmaUiControls *c = registered.controls;
    if (c && (!c->count || !c->bounds || !c->activate)) return 0;
    SigmaLiveUiPage shim = {
        .struct_size  = sizeof(SigmaLiveUiPage),
        .id           = page->id,
        .title        = page->title,
        .subtitle     = page->subtitle,
        .on_enter     = page->on_enter,
        .on_leave     = page->on_leave,
        .on_render    = sdk_v2_render_stub,
        .on_event     = NULL,
        .needs_redraw = page->needs_redraw,
        .user         = page->user,
    };

    for (int i = 0; i < g_live_page_count; ++i) {
        if (g_live_pages[i].id && strcmp(g_live_pages[i].id, page->id) == 0) {
            g_live_pages[i] = shim;
            g_live_pages_v2[i] = registered;
            return 1;
        }
    }
    if (g_live_page_count >= SIGMA_MAX_LIVE_PAGES)
        return 0;
    g_live_pages[g_live_page_count] = shim;
    g_live_pages_v2[g_live_page_count] = registered;
    ++g_live_page_count;
    return 1;
}

static SigmaLiveUiPage *active_live_page(void);

__attribute__((visibility("default")))
void sigma_ui_request_redraw_v1(const char *page_id)
{
    if (!g_menu.open)
        return;
    if (!page_id || !page_id[0]) {
        g_menu.dirty = 1;
        return;
    }
    SigmaLiveUiPage *pg = active_live_page();
    if (pg && pg->id && strcmp(pg->id, page_id) == 0)
        g_menu.dirty = 1;
}

__attribute__((visibility("default")))
int sigma_ui_is_open_v1(void)
{
    return g_menu.open || sigma_pb_opened();
}

__attribute__((visibility("default")))
void sigma_ui_close_v1(void)
{
    sigma_pb_request_close();
    if (g_menu.open)
        sigma_menu_close();
}

static SigmaLiveUiPage *active_live_page(void)
{
    if (g_live_page_count <= 0)
        return NULL;
    if (g_menu.live_idx < 0 || g_menu.live_idx >= g_live_page_count)
        g_menu.live_idx = 0;
    return &g_live_pages[g_menu.live_idx];
}

/* ---------- Built-in Live UI Page: Pilot System Overview ---------- */

#include "sigma_overview.inc"

/* ---------- Dynamic Pilot Module Discovery & Option Navigation ---------- */

static void refresh_pilot_modules(void)
{
    int cur_lang = pilot_ui_get_language();
    uint32_t cur_ver = pilot_ui_registry_version();
    unsigned cur_desc_cnt = __atomic_load_n(&g_desc_notify_count, __ATOMIC_ACQUIRE);

    /* Avoid re-scanning SD-card config.json on every menu open when only live
     * module descriptions changed (or nothing changed). Older menu_ui builds
     * such as fn60.1.cjk.4 do uncached Fsys_Open calls inside list_modules(). */
    if (g_mod_list_valid && g_menu.mod_count > 0u && cur_lang == g_mod_list_lang &&
        (cur_ver - g_mod_list_reg_ver) == (uint32_t)(cur_desc_cnt - g_mod_list_desc_count)) {
        g_mod_list_reg_ver = cur_ver;
        g_mod_list_desc_count = cur_desc_cnt;
        return;
    }

    int lang_changed = (cur_lang != g_mod_list_lang);
    pthread_mutex_lock(&g_desc_lock);
    if (lang_changed) {
        for (size_t i = 0u; i < SIGMA_MAX_PILOT_MODS; ++i) {
            desc_cache[i].epoch = 0u;
            desc_cache[i].module_name[0] = '\0';
        }
        __atomic_add_fetch(&desc_epoch, 1u, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_desc_lock);
    PilotUiModuleInfo raw[SIGMA_MAX_PILOT_MODS];
    size_t cnt = 0u;
    if (pilot_ui_list_modules(raw, SIGMA_MAX_PILOT_MODS, &cnt) != PILOT_STATUS_OK) {
        g_menu.mod_count = 0u;
        g_mod_list_valid = 0;
        return;
    }

    size_t out = 0u;
    int sigma_idx = -1;
    int has_sdb = 0;
    for (size_t i = 0u; i < cnt && out < SIGMA_MAX_PILOT_MODS; ++i) {
        if (strcmp(raw[i].module_name, "pilot_sigma_ui.so") == 0) {
            sigma_idx = (int)i;
            continue;
        }
        if (strcmp(raw[i].module_name, "pilot_sdb.so") == 0)
            has_sdb = 1;
        g_menu.mods[out++] = raw[i];
    }
    /* Include pilot_sdb.so if it publishes a live desc without registering options. */
    if (!has_sdb && out < SIGMA_MAX_PILOT_MODS) {
        char sdb_desc[128];
        if (pilot_ui_get_module_desc("pilot_sdb.so", sdb_desc, sizeof(sdb_desc)) == PILOT_STATUS_OK &&
            sdb_desc[0]) {
            PilotUiModuleInfo *m = &g_menu.mods[out++];
            memset(m, 0, sizeof(*m));
            snprintf(m->module_name, sizeof(m->module_name), "pilot_sdb.so");
            snprintf(m->display_title, sizeof(m->display_title), "SDB");
            has_sdb = 1;
        }
    }
    if (sigma_idx >= 0 && out < SIGMA_MAX_PILOT_MODS) {
        g_menu.mods[out] = raw[sigma_idx];
        snprintf(g_menu.mods[out].display_title,
                 sizeof(g_menu.mods[out].display_title), "%s",
                 sigma_tr("SigmaUI Settings", "SigmaUI 设置", "SigmaUI-Setup"));
        ++out;
    }
    g_menu.mod_count = out;
    pthread_mutex_lock(&g_desc_lock);
    for (size_t i = 0u; i < out; ++i) {
        if (desc_cache[i].module_name[0] &&
            strcmp(desc_cache[i].module_name, g_menu.mods[i].module_name) != 0) {
            desc_cache[i].epoch = 0u;
            desc_cache[i].module_name[0] = '\0';
        }
    }
    pthread_mutex_unlock(&g_desc_lock);
    g_mod_list_valid = (out > 0u);
    g_mod_list_lang = cur_lang;
    g_mod_list_has_sdb = has_sdb;
    g_mod_list_reg_ver = cur_ver;
    g_mod_list_desc_count = cur_desc_cnt;
}

static const PilotUiModuleInfo *active_module(void)
{
    if (g_menu.rail_idx < 0 || (size_t)g_menu.rail_idx >= g_menu.mod_count)
        return NULL;
    return &g_menu.mods[g_menu.rail_idx];
}

static void active_options(PilotUiOption **opts_out, size_t *cnt_out, const char **title_out)
{
    const PilotUiModuleInfo *mod = active_module();
    if (!mod) {
        if (opts_out)  *opts_out  = NULL;
        if (cnt_out)   *cnt_out   = 0u;
        if (title_out) *title_out = sigma_tr("Tools", "功能", "Werkzeuge");
        return;
    }
    if (g_menu.sub_depth > 0) {
        int top = g_menu.sub_depth - 1;
        if (opts_out)  *opts_out  = g_menu.sub_opts[top];
        if (cnt_out)   *cnt_out   = g_menu.sub_counts[top];
        if (title_out) *title_out = g_menu.sub_titles[top];
        return;
    }
    if (opts_out)  *opts_out  = mod->options;
    if (cnt_out)   *cnt_out   = mod->option_count;
    if (title_out) *title_out = mod->display_title[0] ? mod->display_title : mod->module_name;
}

static int active_module_desc(char *out, size_t cap)
{
    if (!out || cap < 2u)
        return 0;
    out[0] = '\0';
    if (g_menu.sub_depth > 0)
        return 0;
    const PilotUiModuleInfo *mod = active_module();
    if (!mod || !mod->module_name[0])
        return 0;

    unsigned epoch = __atomic_load_n(&desc_epoch, __ATOMIC_ACQUIRE);
    int idx = g_menu.rail_idx;
    if (idx < 0 || (size_t)idx >= SIGMA_MAX_PILOT_MODS)
        return 0;
    pthread_mutex_lock(&g_desc_lock);
    int cached = (desc_cache[idx].epoch == epoch &&
                  (desc_cache[idx].module_name[0] == '\0' ||
                   strcmp(desc_cache[idx].module_name, mod->module_name) == 0));
    if (cached)
        snprintf(out, cap, "%s", desc_cache[idx].text);
    pthread_mutex_unlock(&g_desc_lock);
    if (!cached) {
        char text[256] = "";
        /* The registry caches metadata when there is no live description. */
        (void)pilot_ui_get_module_desc(mod->module_name, text, sizeof(text));
        pthread_mutex_lock(&g_desc_lock);
        desc_cache[idx].epoch = __atomic_load_n(&desc_epoch, __ATOMIC_ACQUIRE);
        snprintf(desc_cache[idx].module_name, sizeof(desc_cache[idx].module_name),
                 "%.64s", mod->module_name);
        snprintf(desc_cache[idx].text, sizeof(desc_cache[idx].text), "%s", text);
        snprintf(out, cap, "%s", desc_cache[idx].text);
        pthread_mutex_unlock(&g_desc_lock);
    }
    if (!out[0])
        return 0;

    /* Flatten newlines into single spaces for the compact status bar. */
    for (size_t i = 0u; out[i]; ++i) {
        if (out[i] == '\r' || out[i] == '\n')
            out[i] = ' ';
    }
    return 1;
}

static int opt_desc_height(void)
{
    char tmp[256];
    return active_module_desc(tmp, sizeof(tmp)) ? Q_DESC_H : 0;
}

static int opt_viewport_height_for(size_t opt_cnt, int desc_h)
{
    int max_h = (desc_h > 0) ? Q_OPT_VP_DESC_MAX_H : Q_OPT_VP_MAX_H;
    if (opt_cnt == 0u)
        return 76;
    int h = (int)opt_cnt * Q_OPT_ROW_H;
    return (h > max_h) ? max_h : h;
}

static int opt_viewport_height(size_t opt_cnt)
{
    return opt_viewport_height_for(opt_cnt, opt_desc_height());
}

static void on_registry_lang_changed(const char *lang_code,
                                     int lang_id,
                                     void *user)
{
    (void)lang_code;
    (void)lang_id;
    (void)user;
    g_mod_list_valid = 0;
    __atomic_add_fetch(&desc_epoch, 1, __ATOMIC_RELEASE);
    if (g_menu.open)
        __atomic_store_n(&g_menu.dirty, 1, __ATOMIC_RELEASE);
}

static void on_registry_desc_changed(const char *module_name,
                                     const char *desc,
                                     int active,
                                     void *user)
{
    (void)desc;
    (void)active;
    (void)user;
    __atomic_add_fetch(&g_desc_notify_count, 1u, __ATOMIC_RELEASE);
    if (!module_name || !module_name[0])
        return;
    if (active && !__atomic_load_n(&g_mod_list_has_sdb, __ATOMIC_ACQUIRE) &&
        strcmp(module_name, "pilot_sdb.so") == 0) {
        __atomic_store_n(&g_mod_list_valid, 0, __ATOMIC_RELEASE);
    }
    pthread_mutex_lock(&g_desc_lock);
    int cur_idx = __atomic_load_n(&g_menu.rail_idx, __ATOMIC_ACQUIRE);
    int hits_active = 0;
    for (size_t i = 0u; i < SIGMA_MAX_PILOT_MODS; ++i) {
        if (desc_cache[i].module_name[0] &&
            strcmp(desc_cache[i].module_name, module_name) == 0) {
            desc_cache[i].epoch = 0u;
            if ((int)i == cur_idx)
                hits_active = 1;
        }
    }
    if (hits_active && g_menu.open && g_menu.view == VIEW_QUICK_PILOT) {
        __atomic_add_fetch(&desc_epoch, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_menu.dirty, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_desc_lock);
}

static int max_rail_scroll_px(void)
{
    int tot = (int)g_menu.mod_count * Q_ROW_H;
    int m = tot - Q_RAIL_VP_H;
    return (m > 0) ? m : 0;
}

static int max_opt_scroll_px(size_t opt_cnt)
{
    int vp_h = opt_viewport_height(opt_cnt);
    int tot = (int)opt_cnt * Q_OPT_ROW_H;
    int m = tot - vp_h;
    return (m > 0) ? m : 0;
}

static int picker_choice_count(const PilotUiOption *opt)
{
    if (!opt)
        return 0;
    if (opt->kind == PILOT_UI_OPT_ENUM)
        return (int)opt->choice_count;
    if (opt->kind == PILOT_UI_OPT_BOOL || opt->kind == PILOT_UI_OPT_ACTION)
        return 2;
    return 0;
}

static int picker_viewport_height(int choice_cnt)
{
    if (choice_cnt <= 0)
        return P_ROW_H;
    int h = choice_cnt * P_ROW_H;
    return (h > P_VP_MAX_H) ? P_VP_MAX_H : h;
}

static int max_picker_scroll_px(int choice_cnt)
{
    int vp_h = picker_viewport_height(choice_cnt);
    int tot = choice_cnt * P_ROW_H;
    int m = tot - vp_h;
    return (m > 0) ? m : 0;
}

static void ensure_rail_visible(void)
{
    if (g_menu.rail_idx < (int)g_menu.mod_count) {
        int top = g_menu.rail_idx * Q_ROW_H;
        int bot = top + Q_ROW_H;
        if (top < g_menu.rail_scroll_px)
            g_menu.rail_scroll_px = top;
        if (bot > g_menu.rail_scroll_px + Q_RAIL_VP_H)
            g_menu.rail_scroll_px = bot - Q_RAIL_VP_H;
    }
    g_menu.rail_scroll_px = clamp_int(g_menu.rail_scroll_px, 0, max_rail_scroll_px());
}

static void ensure_opt_visible(void)
{
    PilotUiOption *opts = NULL;
    size_t cnt = 0u;
    active_options(&opts, &cnt, NULL);
    int vp_h = opt_viewport_height(cnt);
    if (cnt > 0u && g_menu.opt_idx >= 0 && g_menu.opt_idx < (int)cnt) {
        int top = g_menu.opt_idx * Q_OPT_ROW_H;
        int bot = top + Q_OPT_ROW_H;
        if (top < g_menu.opt_scroll_px)
            g_menu.opt_scroll_px = top;
        if (bot > g_menu.opt_scroll_px + vp_h)
            g_menu.opt_scroll_px = bot - vp_h;
    }
    g_menu.opt_scroll_px = clamp_int(g_menu.opt_scroll_px, 0, max_opt_scroll_px(cnt));
}

static void ensure_picker_visible(int choice_cnt)
{
    int vp_h = picker_viewport_height(choice_cnt);
    if (choice_cnt > 0 && g_menu.picker_idx >= 0 && g_menu.picker_idx < choice_cnt) {
        int top = g_menu.picker_idx * P_ROW_H;
        int bot = top + P_ROW_H;
        if (top < g_menu.picker_scroll_px)
            g_menu.picker_scroll_px = top;
        if (bot > g_menu.picker_scroll_px + vp_h)
            g_menu.picker_scroll_px = bot - vp_h;
    }
    g_menu.picker_scroll_px = clamp_int(g_menu.picker_scroll_px, 0, max_picker_scroll_px(choice_cnt));
}

static void save_sticky_memory(void)
{
    const PilotUiModuleInfo *mod = active_module();
    if (!mod)
        return;
    snprintf(g_menu.last_mod_name, sizeof(g_menu.last_mod_name),
             "%.64s", mod->module_name);
    if (g_menu.sub_depth == 0)
        g_menu.last_opt_idx = g_menu.opt_idx;
    g_menu.last_pane = g_menu.pane;
}

static void restore_sticky_memory(void)
{
    g_menu.sub_depth        = 0;
    g_menu.opt_scroll_px    = 0;
    g_menu.picker_open      = 0;
    g_menu.picker_scroll_px = 0;

    if (g_menu.mod_count == 0u) {
        g_menu.rail_idx       = 0;
        g_menu.rail_scroll_px = 0;
        g_menu.opt_idx        = 0;
        g_menu.pane           = 0;
        return;
    }

    int found = -1;
    if (g_menu.last_mod_name[0]) {
        for (size_t i = 0u; i < g_menu.mod_count; ++i) {
            if (strcmp(g_menu.mods[i].module_name, g_menu.last_mod_name) == 0) {
                found = (int)i;
                break;
            }
        }
    }

    if (found >= 0) {
        g_menu.rail_idx = found;
        size_t oc = g_menu.mods[found].option_count;
        int oi = g_menu.last_opt_idx;
        if (oi < 0) oi = 0;
        if (oc > 0u && oi >= (int)oc) oi = (int)oc - 1;
        g_menu.opt_idx = oi;
        g_menu.pane    = (oc > 0u && g_menu.last_pane) ? 1 : 0;
    } else {
        g_menu.rail_idx = 0;
        g_menu.opt_idx  = 0;
        g_menu.pane     = 0;
    }
    ensure_rail_visible();
    ensure_opt_visible();
}

static void select_module_index(int idx, int focus_pane)
{
    if (idx < 0 || idx > (int)g_menu.mod_count)
        return;
    g_menu.rail_idx      = idx;
    g_menu.sub_depth     = 0;
    g_menu.opt_idx       = 0;
    g_menu.opt_scroll_px = 0;
    g_menu.picker_open   = 0;
    if (idx < (int)g_menu.mod_count && g_menu.mods[idx].option_count > 0u && focus_pane)
        g_menu.pane = 1;
    else
        g_menu.pane = 0;
    save_sticky_memory();
    ensure_rail_visible();
    ensure_opt_visible();
}

static void enter_submenu(PilotUiOption *opt, int opt_row)
{
    const PilotUiModuleInfo *mod = active_module();
    if (!mod || !opt || opt->kind != PILOT_UI_OPT_SUBMENU ||
        !opt->sub_options || opt->sub_count == 0u ||
        g_menu.sub_depth >= SIGMA_MAX_SUB_DEPTH)
        return;

    PilotUiResolvedOptionText txt = {0};
    (void)pilot_ui_resolve_option_text(
        mod->module_name, g_menu.sub_path, (size_t)g_menu.sub_depth,
        (size_t)opt_row, opt, &txt);

    int d = g_menu.sub_depth++;
    g_menu.sub_path[d]   = (size_t)opt_row;
    g_menu.sub_opts[d]   = opt->sub_options;
    g_menu.sub_counts[d] = opt->sub_count;
    snprintf(g_menu.sub_titles[d], sizeof(g_menu.sub_titles[d]),
             "%.63s", txt.label ? txt.label : sigma_tr("Submenu", "子菜单", "Untermenü"));
    g_menu.opt_idx       = 0;
    g_menu.opt_scroll_px = 0;
    g_menu.picker_open   = 0;
    ensure_opt_visible();
}

static int pop_submenu(void)
{
    if (g_menu.sub_depth <= 0)
        return 0;
    --g_menu.sub_depth;
    g_menu.opt_idx     = (int)g_menu.sub_path[g_menu.sub_depth];
    g_menu.picker_open = 0;
    ensure_opt_visible();
    return 1;
}

static void open_picker_for_row(int opt_row)
{
    PilotUiOption *opts = NULL;
    size_t cnt = 0u;
    active_options(&opts, &cnt, NULL);
    if (!opts || opt_row < 0 || opt_row >= (int)cnt)
        return;

    PilotUiOption *opt = &opts[opt_row];
    if (opt->kind == PILOT_UI_OPT_SUBMENU) {
        enter_submenu(opt, opt_row);
        return;
    }

    int ch_cnt = picker_choice_count(opt);
    if (ch_cnt <= 0)
        return;

    g_menu.opt_idx        = opt_row;
    g_menu.picker_opt_row = opt_row;
    g_menu.picker_open    = 1;

    int init_idx = 0;
    if (opt->kind == PILOT_UI_OPT_BOOL)
        init_idx = opt->value ? 1 : 0;
    else if (opt->kind == PILOT_UI_OPT_ENUM)
        init_idx = clamp_int((int)opt->value, 0, ch_cnt - 1);
    else
        init_idx = 0; /* ACTION: index 0 = confirm */

    g_menu.picker_idx       = init_idx;
    g_menu.picker_scroll_px = 0;
    ensure_picker_visible(ch_cnt);
    save_sticky_memory();
}

static void commit_picker_choice(int choice_idx)
{
    if (!g_menu.picker_open)
        return;
    PilotUiOption *opts = NULL;
    size_t cnt = 0u;
    active_options(&opts, &cnt, NULL);
    if (!opts || g_menu.picker_opt_row < 0 || g_menu.picker_opt_row >= (int)cnt) {
        g_menu.picker_open = 0;
        return;
    }

    PilotUiOption *opt = &opts[g_menu.picker_opt_row];
    int ch_cnt = picker_choice_count(opt);
    if (ch_cnt <= 0) {
        g_menu.picker_open = 0;
        return;
    }
    choice_idx = clamp_int(choice_idx, 0, ch_cnt - 1);

    if (opt->kind == PILOT_UI_OPT_BOOL) {
        int v = (choice_idx != 0) ? 1 : 0;
        if (opt->value != v) {
            opt->value = v;
            if (opt->on_change)
                opt->on_change(opt, opt->user);
        }
    } else if (opt->kind == PILOT_UI_OPT_ENUM) {
        if (opt->value != choice_idx) {
            opt->value = choice_idx;
            if (opt->on_change)
                opt->on_change(opt, opt->user);
        }
    } else if (opt->kind == PILOT_UI_OPT_ACTION) {
        if (choice_idx == 0) {
            opt->value += 1;
            if (opt->on_change)
                opt->on_change(opt, opt->user);
        }
    }

    g_menu.picker_open = 0;
    save_sticky_memory();
}

static void enter_live_view(void)
{
    g_menu.picker_open = 0;
    g_menu.view        = VIEW_LIVE_FULL;
    g_menu.trace_live = 1;
    g_menu.live_focus  = 0;
    SigmaLiveUiPage *pg = active_live_page();
    if (pg && pg->on_enter)
        pg->on_enter(pg->user);
}

static void leave_live_view(void)
{
    SigmaLiveUiPage *pg = active_live_page();
    if (pg && pg->on_leave)
        pg->on_leave(pg->user);
    g_menu.view       = VIEW_QUICK_PILOT;
    g_menu.live_focus = 0;
}

/* ---------- Framebuffer Rendering ---------- */

#include "sigma_navigation.inc"

static void paint_overlay_picker(uint32_t *fb, const PilotUiModuleInfo *mod,
                                 PilotUiOption *opt, int opt_row, int panel_h)
{
    if (!mod || !opt)
        return;

    /* Do not dim the panel again when only repainting the picker. */
    if (panel_h > 0) sigma_argb_blend_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                          Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, panel_h, 0x99000000u);

    PilotUiResolvedOptionText txt = {0};
    (void)pilot_ui_resolve_option_text(
        mod->module_name, g_menu.sub_path, (size_t)g_menu.sub_depth,
        (size_t)opt_row, opt, &txt);

    int ch_cnt = picker_choice_count(opt);
    int vp_h = picker_viewport_height(ch_cnt);
    int card_h = P_HDR_H + vp_h;
    int scroll_px = clamp_int(g_menu.picker_scroll_px, 0, max_picker_scroll_px(ch_cnt));
    g_menu.picker_scroll_px = scroll_px;

    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         P_X, P_Y, P_W, card_h, COL_PICKER_BG);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         P_X, P_Y, P_W, P_HDR_H, COL_SIDEBAR_BG);
    sigma_argb_stroke_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                           P_X, P_Y, P_W, card_h, 2, 0xFF000000u | COL_ACCENT);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         P_X + 2, P_Y + P_HDR_H - 1, P_W - 4, 1, COL_LINE);

    sigma_argb_draw_chevron_left(fb, SIGMA_FB_W, SIGMA_FB_H,
                                 P_X + 14, P_Y + P_HDR_H / 2, COL_ACCENT);
    draw_text_truncated_aa(fb, P_X + 32, P_Y + 32,
                           txt.label ? txt.label : sigma_tr("Option", "选项", "Option"),
                           &g_sigma_font_24, P_W - 46, COL_TEXT_BRIGHT);

    int clip0 = P_VP_Y;
    int clip1 = P_VP_Y + vp_h;
    int cur_val = -1;
    if (opt->kind == PILOT_UI_OPT_BOOL)
        cur_val = opt->value ? 1 : 0;
    else if (opt->kind == PILOT_UI_OPT_ENUM)
        cur_val = (int)opt->value;

    for (int i = 0; i < ch_cnt; ++i) {
        int ry = P_VP_Y + i * P_ROW_H - scroll_px;
        if (ry + P_ROW_H <= clip0 || ry >= clip1)
            continue;

        int is_foc = (i == g_menu.picker_idx);
        int is_cur = (i == cur_val);

        if (is_foc) {
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      P_X + 2, ry, P_W - 4, P_ROW_H,
                                      clip0, clip1, COL_SEL_BG);
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      P_X + 2, ry + 4, 4, P_ROW_H - 8,
                                      clip0, clip1, 0xFF000000u | COL_ACCENT);
        } else if (i + 1 < ch_cnt) {
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      P_X + 14, ry + P_ROW_H - 1, P_W - 28, 1,
                                      clip0, clip1, COL_LINE);
        }

        const char *clbl = "?";
        if (opt->kind == PILOT_UI_OPT_BOOL) {
            clbl = (i == 0) ? sigma_tr("Off", "关闭", "Aus") : sigma_tr("On", "开启", "Ein");
        } else if (opt->kind == PILOT_UI_OPT_ENUM) {
            if (txt.choices && txt.choices[i])
                clbl = txt.choices[i];
        } else if (opt->kind == PILOT_UI_OPT_ACTION) {
            if (i == 0)
                clbl = (txt.action_text && txt.action_text[0]) ? txt.action_text : sigma_tr("Confirm", "确认执行", "Bestätigen");
            else
                clbl = sigma_tr("Cancel", "取消", "Abbrechen");
        }

        uint32_t tcol = is_foc ? COL_TEXT_BRIGHT : (is_cur ? COL_GOOD : COL_TEXT_MUTED);
        draw_text_truncated_clip(fb, P_X + 18, ry + 37, clbl,
                                 &g_sigma_font_24, P_W - 54,
                                 clip0, clip1, tcol);

        if (is_cur) {
            int cy = ry + P_ROW_H / 2;
            if (cy - 6 >= clip0 && cy + 6 < clip1) {
                sigma_argb_draw_disc_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                        (P_X + P_W - 24) * 2, cy * 2, 10,
                                        COL_GOOD);
            }
        }
    }

    int tot_h = ch_cnt * P_ROW_H;
    if (tot_h > vp_h) {
        int track_h = vp_h - 12;
        int thumb_h = (track_h * vp_h) / tot_h;
        if (thumb_h < 22) thumb_h = 22;
        int max_sc = tot_h - vp_h;
        int thumb_y = P_VP_Y + 6 + ((track_h - thumb_h) * scroll_px) / (max_sc > 0 ? max_sc : 1);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             P_X + P_W - 6, thumb_y, 3, thumb_h, 0xFF556677u);
    }
}

static void paint_quick_pilot(uint32_t *fb)
{
    memset(fb, 0, (size_t)SIGMA_FB_W * SIGMA_FB_H * sizeof(uint32_t));

    /* 1. Enlarged Left Rail */
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         0, 0, Q_RAIL_W, SIGMA_FB_H, COL_RAIL_BG);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         Q_RAIL_W, 0, 1, SIGMA_FB_H, COL_LINE);

    /* Rail header */
    sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                            14, 33, "PILOT", &g_sigma_font_24, 1, COL_TEXT_BRIGHT);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         0, Q_HDR_H, Q_RAIL_W, 1, COL_LINE);

    /* Scrollable Dynamic Module Rows (pixel offset + clipping) */
    g_menu.rail_scroll_px = clamp_int(g_menu.rail_scroll_px, 0, max_rail_scroll_px());
    if (g_menu.mod_count == 0u) {
        sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                14, Q_RAIL_VP_Y + 42, sigma_tr("No modules", "未检测到模块", "Keine Module"),
                                &g_sigma_font_18, 0, COL_TEXT_DIM);
    } else {
        int clip0 = Q_RAIL_VP_Y;
        int clip1 = Q_RAIL_VP_Y + Q_RAIL_VP_H;
        for (int idx = 0; idx < (int)g_menu.mod_count; ++idx) {
            int ry = Q_RAIL_VP_Y + idx * Q_ROW_H - g_menu.rail_scroll_px;
            if (ry + Q_ROW_H <= clip0 || ry >= clip1)
                continue;
            int sel = (idx == g_menu.rail_idx);
            if (sel) {
                uint32_t bg = (g_menu.pane == 0) ? COL_SEL_BG : 0xEE111111u;
                sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                          0, ry, Q_RAIL_W, Q_ROW_H, clip0, clip1, bg);
                sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                          0, ry + 4, 4, Q_ROW_H - 8, clip0, clip1,
                                          0xFF000000u | (g_menu.pane == 0 ? COL_ACCENT : COL_ACCENT_DIM));
            }
            const char *name = g_menu.mods[idx].display_title[0]
                                   ? g_menu.mods[idx].display_title
                                   : g_menu.mods[idx].module_name;
            uint32_t tc = sel ? COL_TEXT_BRIGHT : COL_TEXT_MUTED;
            draw_text_truncated_clip(fb, 14, ry + 39, name,
                                     &g_sigma_font_24, Q_RAIL_W - 26,
                                     clip0, clip1, tc);
            if (sigma_rm_missed())
                return;
            if (idx + 1 < (int)g_menu.mod_count) {
                sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                          12, ry + Q_ROW_H - 1, Q_RAIL_W - 24, 1,
                                          clip0, clip1, COL_ROW_DIV);
            }
        }
        int tot_h = (int)g_menu.mod_count * Q_ROW_H;
        if (tot_h > Q_RAIL_VP_H) {
            int track_h = Q_RAIL_VP_H - 12;
            int thumb_h = (track_h * Q_RAIL_VP_H) / tot_h;
            if (thumb_h < 24) thumb_h = 24;
            int max_sc = tot_h - Q_RAIL_VP_H;
            int thumb_y = Q_RAIL_VP_Y + 6 +
                          ((track_h - thumb_h) * g_menu.rail_scroll_px) / (max_sc > 0 ? max_sc : 1);
            sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                                 Q_RAIL_W - 5, thumb_y, 3, thumb_h, 0xFF556677u);
        }
    }

    /* Pinned Bottom "Live UI" entry */
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         0, Q_LIVE_Y - 1, Q_RAIL_W, 1, COL_LINE);
    int live_sel = (g_menu.rail_idx == (int)g_menu.mod_count);
    if (live_sel) {
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             0, Q_LIVE_Y, Q_RAIL_W, SIGMA_FB_H - Q_LIVE_Y, COL_SEL_BG);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             0, Q_LIVE_Y + 4, 4, SIGMA_FB_H - Q_LIVE_Y - 8,
                             0xFF000000u | COL_ACCENT);
    }
    sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                            14, Q_LIVE_Y + 35, sigma_tr("Tools", "功能", "Werkzeuge"),
                            &g_sigma_font_24, 0,
                            live_sel ? COL_TEXT_BRIGHT : COL_ACCENT);

    sigma_argb_draw_chevron_right(fb, SIGMA_FB_W, SIGMA_FB_H,
                                   Q_RAIL_W - 16, (Q_LIVE_Y + SIGMA_FB_H) / 2, COL_ACCENT);

    /* 2. Right Floating Option Panel */
    const PilotUiModuleInfo *mod = active_module();
    if (!mod) {
        int ph = 128;
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, ph, COL_PANEL_BG);
        sigma_argb_stroke_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                               Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, ph, 1, COL_LINE);
        sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                Q_PANEL_X + 18, Q_PANEL_Y + 48,
                                sigma_tr("Tools", "功能", "Werkzeuge"), &g_sigma_font_24, 0, COL_TEXT_BRIGHT);
        sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                Q_PANEL_X + 18, Q_PANEL_Y + 88,
                                sigma_tr("Press OK/Right for settings & bench", "按 OK 或右键进入系统设置和测速", "OK/Rechts: Einstellungen & Test"),
                                &g_sigma_font_18, 0, COL_TEXT_SUB);
        return;
    }

    PilotUiOption *opts = NULL;
    size_t opt_cnt = 0u;
    const char *panel_title = NULL;
    active_options(&opts, &opt_cnt, &panel_title);

    char desc_buf[256];
    int has_desc = active_module_desc(desc_buf, sizeof(desc_buf));
    int desc_h = has_desc ? Q_DESC_H : 0;
    int vp_y = Q_OPT_VP_Y + desc_h;
    int vp_h = opt_viewport_height_for(opt_cnt, desc_h);
    int panel_h = Q_OPT_HDR_H + desc_h + vp_h;

    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, panel_h, COL_PANEL_BG);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, Q_OPT_HDR_H, COL_PANEL_HDR);
    sigma_argb_stroke_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                           Q_PANEL_X, Q_PANEL_Y, Q_PANEL_W, panel_h, 1,
                           g_menu.pane == 1 ? 0xFF113344u : COL_LINE);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         Q_PANEL_X, Q_OPT_VP_Y - 1, Q_PANEL_W, 1, COL_LINE);

    int hdr_x = Q_PANEL_X + 16;
    if (g_menu.sub_depth > 0) {
        sigma_argb_draw_chevron_left(fb, SIGMA_FB_W, SIGMA_FB_H,
                                     hdr_x, Q_PANEL_Y + Q_OPT_HDR_H / 2, COL_ACCENT);
        hdr_x += 18;
    }
    draw_text_truncated_aa(fb, hdr_x, Q_PANEL_Y + 32,
                           panel_title ? panel_title : "",
                           &g_sigma_font_24,
                           Q_PANEL_X + Q_PANEL_W - hdr_x - 14,
                           COL_TEXT_BRIGHT);

    if (has_desc) {
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             Q_PANEL_X + 1, Q_OPT_VP_Y, Q_PANEL_W - 2, Q_DESC_H - 1,
                             COL_DESC_BG);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             Q_PANEL_X + 14, Q_OPT_VP_Y + 14, 6, 6,
                             0xFF000000u | COL_ACCENT);
        draw_text_truncated_aa(fb, Q_PANEL_X + 28, Q_OPT_VP_Y + 24,
                               desc_buf, &g_sigma_font_18,
                               Q_PANEL_W - 42, COL_TEXT_MUTED);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             Q_PANEL_X, vp_y - 1, Q_PANEL_W, 1, COL_LINE);
    }

    if (opt_cnt == 0u) {
        sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                Q_PANEL_X + 18, vp_y + 42,
                                sigma_tr("No quick options", "当前模块无快捷选项", "Keine Schnelloptionen"),
                                &g_sigma_font_18, 0, COL_TEXT_DIM);
        return;
    }

    g_menu.opt_scroll_px = clamp_int(g_menu.opt_scroll_px, 0, max_opt_scroll_px(opt_cnt));
    int clip0 = vp_y;
    int clip1 = vp_y + vp_h;

    for (int idx = 0; idx < (int)opt_cnt; ++idx) {
        int ry = vp_y + idx * Q_OPT_ROW_H - g_menu.opt_scroll_px;
        if (ry + Q_OPT_ROW_H <= clip0 || ry >= clip1)
            continue;

        PilotUiOption *opt = &opts[idx];
        PilotUiResolvedOptionText txt = {0};
        (void)pilot_ui_resolve_option_text(
            mod->module_name, g_menu.sub_path, (size_t)g_menu.sub_depth,
            (size_t)idx, opt, &txt);

        int is_foc = (g_menu.pane == 1 && !g_menu.picker_open && idx == g_menu.opt_idx);
        if (is_foc) {
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      Q_PANEL_X + 1, ry, Q_PANEL_W - 2, Q_OPT_ROW_H,
                                      clip0, clip1, COL_SEL_BG);
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      Q_PANEL_X + 1, ry + 4, 4, Q_OPT_ROW_H - 8,
                                      clip0, clip1, 0xFF000000u | COL_ACCENT);
        } else if (idx + 1 < (int)opt_cnt) {
            sigma_argb_fill_rect_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                      Q_PANEL_X + 14, ry + Q_OPT_ROW_H - 1,
                                      Q_PANEL_W - 28, 1,
                                      clip0, clip1, COL_ROW_DIV);
        }

        char val_buf[48] = "";
        uint32_t vcol = is_foc ? COL_TEXT_BRIGHT : COL_TEXT_MUTED;
        if (opt->kind == PILOT_UI_OPT_BOOL) {
            snprintf(val_buf, sizeof(val_buf), "%s",
                     opt->value ? sigma_tr("On", "开", "Ein") : sigma_tr("Off", "关", "Aus"));
            vcol = opt->value ? COL_ACCENT : COL_TEXT_DIM;
        } else if (opt->kind == PILOT_UI_OPT_ENUM) {
            const char *v = "?";
            if (txt.choices && opt->choice_count > 0u) {
                size_t ci = (opt->value >= 0 && (size_t)opt->value < opt->choice_count)
                                ? (size_t)opt->value
                                : 0u;
                v = txt.choices[ci] ? txt.choices[ci] : "?";
            }
            format_utf8_truncated(val_buf, sizeof(val_buf), v, &g_sigma_font_24, 146);
            if (is_foc)
                vcol = COL_ACCENT;
        } else if (opt->kind == PILOT_UI_OPT_ACTION) {
            const char *act = (txt.action_text && txt.action_text[0]) ? txt.action_text : sigma_tr("Run", "执行", "Ausführen");
            format_utf8_truncated(val_buf, sizeof(val_buf), act, &g_sigma_font_24, 120);
            vcol = is_foc ? COL_ACCENT : COL_TEXT_SUB;
        }

        int chev_pad = 30;
        int vw = val_buf[0] ? sigma_text_width_aa(val_buf, &g_sigma_font_24, 0) : 0;
        int label_max_w = Q_PANEL_W - 28 - chev_pad - vw - (vw > 0 ? 10 : 0);
        if (label_max_w < 96)
            label_max_w = 96;

        draw_text_truncated_clip(fb, Q_PANEL_X + 16, ry + 40,
                                 txt.label ? txt.label : sigma_tr("Option", "选项", "Option"),
                                 &g_sigma_font_24, label_max_w,
                                 clip0, clip1,
                                 is_foc ? COL_TEXT_BRIGHT : COL_TEXT_MUTED);
        if (sigma_rm_missed())
            return;

        if (val_buf[0]) {
            sigma_argb_draw_text_aa_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                         Q_PANEL_X + Q_PANEL_W - chev_pad - vw,
                                         ry + 40, val_buf, &g_sigma_font_24, 0,
                                         clip0, clip1, vcol);
        }
        sigma_argb_draw_chevron_right_clip(fb, SIGMA_FB_W, SIGMA_FB_H,
                                           Q_PANEL_X + Q_PANEL_W - 14,
                                           ry + Q_OPT_ROW_H / 2,
                                           clip0, clip1,
                                           is_foc ? COL_ACCENT : COL_TEXT_SUB);
    }

    int tot_h = (int)opt_cnt * Q_OPT_ROW_H;
    if (tot_h > vp_h) {
        int track_h = vp_h - 12;
        int thumb_h = (track_h * vp_h) / tot_h;
        if (thumb_h < 24) thumb_h = 24;
        int max_sc = tot_h - vp_h;
        int thumb_y = vp_y + 6 +
                      ((track_h - thumb_h) * g_menu.opt_scroll_px) / (max_sc > 0 ? max_sc : 1);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             Q_PANEL_X + Q_PANEL_W - 5, thumb_y, 3, thumb_h, 0xFF556677u);
    }

    /* 3. Overlay Option Picker Popup (Sub-submenu) */
    if (g_menu.picker_open &&
        g_menu.picker_opt_row >= 0 &&
        g_menu.picker_opt_row < (int)opt_cnt) {
        paint_overlay_picker(fb, mod, &opts[g_menu.picker_opt_row],
                             g_menu.picker_opt_row, panel_h);
    }
}

static void paint_live_full(uint32_t *fb)
{
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H, L_VP_X, L_VP_Y, L_VP_W, L_VP_H, COL_FULL_BG);

    /* Top bar */
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H, 0, 0, SIGMA_FB_W, L_HDR_H, COL_SIDEBAR_BG);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H, 0, L_HDR_H, SIGMA_FB_W, 1, COL_LINE);

    sigma_argb_draw_chevron_left(fb, SIGMA_FB_W, SIGMA_FB_H, 14, L_HDR_H / 2, COL_ACCENT);
    sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H, 30, 32,
                            sigma_tr("Quick Menu", "快捷菜单", "Schnellmenü"),
                            &g_sigma_font_24, 0, COL_TEXT_BRIGHT);

    /* Left rail */
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         0, L_HDR_H + 1, L_RAIL_W, SIGMA_FB_H - (L_HDR_H + 1), COL_SIDEBAR_BG);
    sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                         L_RAIL_W, 0, 1, SIGMA_FB_H, COL_LINE);

    int visible = L_VP_H / L_ROW_H;
    g_menu.first_tab = clamp_int(g_menu.first_tab, g_menu.live_idx - visible + 1, g_menu.live_idx);
    for (int i = g_menu.first_tab; i < g_live_page_count; ++i) {
        int ry = L_VP_Y + (i - g_menu.first_tab) * L_ROW_H;
        if (ry + L_ROW_H > SIGMA_FB_H)
            break;
        int sel = (i == g_menu.live_idx);
        if (sel) {
            sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H, 0, ry, L_RAIL_W, L_ROW_H,
                                 g_menu.live_focus ? COL_SIDEBAR_BG : COL_SEL_BG);
            sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H, 0, ry, 4, L_ROW_H,
                                 0xFF000000u | (g_menu.live_focus == 0 ? COL_ACCENT : COL_ACCENT_DIM));
        }
        draw_text_truncated_aa(fb, 14, ry + 38,
                               live_page_title(&g_live_pages[i]),
                               &g_sigma_font_24, L_RAIL_W - 22,
                               sel ? COL_TEXT_BRIGHT : COL_TEXT_MUTED);
        sigma_argb_fill_rect(fb, SIGMA_FB_W, SIGMA_FB_H,
                             12, ry + L_ROW_H - 1, L_RAIL_W - 24, 1, COL_LINE);
    }

    SigmaLiveUiPage *pg = active_live_page();
    if (pg) {
        const char *ptitle = live_page_title(pg);
        const char *psub = live_page_subtitle(pg);
        sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                L_VP_X + 16, 32,
                                ptitle,
                                &g_sigma_font_24, 0, COL_TEXT_BRIGHT);
        if (psub && psub[0]) {
            int tw = sigma_text_width_aa(ptitle, &g_sigma_font_24, 0);
            sigma_argb_draw_text_aa(fb, SIGMA_FB_W, SIGMA_FB_H,
                                    L_VP_X + 28 + tw, 32,
                                    psub, &g_sigma_font_18, 0, COL_TEXT_SUB);
        }
        const SigmaLiveUiDrawCtx ctx = {
            .fb = fb,
            .fb_w = SIGMA_FB_W,
            .fb_h = SIGMA_FB_H,
            .x = L_VP_X,
            .y = L_VP_Y,
            .w = L_VP_W,
            .h = L_VP_H,
        };
        if (g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
            g_live_pages_v2[g_menu.live_idx].on_render) {
            const SigmaUiDrawCtx v2ctx = {
                .fb = fb,
                .fb_w = SIGMA_FB_W,
                .fb_h = SIGMA_FB_H,
                .x = L_VP_X,
                .y = L_VP_Y,
                .w = L_VP_W,
                .h = L_VP_H,
            };
            g_live_pages_v2[g_menu.live_idx].on_render(
                &v2ctx, &k_sdk_draw_ops,
                g_live_pages_v2[g_menu.live_idx].user);
        } else if (pg->on_render) {
            pg->on_render(&ctx, pg->user);
        }
    }
}

static int is_worker_safe_live_page(const SigmaLiveUiPage *pg)
{
    if (!pg || !pg->id)
        return 0;
    return strcmp(pg->id, "pilot_overview") == 0 ||
           strcmp(pg->id, "sd_bench") == 0 ||
           strcmp(pg->id, "module_mgr") == 0 ||
           strcmp(pg->id, "bg_tasks") == 0;
}

static void paint_menu_argb_body(void)
{
    if (g_menu.view == VIEW_QUICK_PILOT)
        paint_quick_pilot(g_argb_fb);
    else
        paint_live_full(g_argb_fb);
    if (!sigma_rm_missed())
        draw_focus(g_argb_fb);
}

static void paint_menu_argb_ui(void *unused)
{
    (void)unused;
    sigma_lv_sync_ui();
    paint_menu_argb_body();
}

#include "sigma_frames.inc"

static int render_menu_pixels(uint16_t *pixels, uint16_t w, uint16_t h,
                              int *dx_out, int *dy_out, int *dw_out, int *dh_out)
{
    if (!pixels || w < SIGMA_FB_W || h < SIGMA_FB_H || !g_argb_fb)
        return 0;

    uint64_t start = monotonic_ms();
    unsigned epoch = __atomic_load_n(&desc_epoch, __ATOMIC_ACQUIRE);
    int dx = 0, dy = 0, dw = SIGMA_FB_W, dh = SIGMA_FB_H;
    int painted_ok = 0;
    int allow_worker = (g_menu.view == VIEW_QUICK_PILOT) ||
                       is_worker_safe_live_page(active_live_page());

    if (allow_worker) {
        int picker_only = same_quick_page(epoch) && g_menu.picker_open && last_frame.picker != NULL;
        /* Try painting on the menu worker first. If every string is cached,
         * avoid waiting for Sony's UI thread even across module switches. */
        sigma_rm_begin_no_dispatch();
        if (picker_only) {
            paint_overlay_picker(g_argb_fb, active_module(), last_frame.picker,
                                 g_menu.picker_opt_row, 0);
            if (!sigma_rm_missed())
                draw_focus(g_argb_fb);
        } else {
            paint_menu_argb_body();
        }
        if (!sigma_rm_end_no_dispatch()) {
            painted_ok = 1;
            ++nav_stats.warm;
            if (picker_only) {
                int ch_cnt = picker_choice_count(last_frame.picker);
                dx = P_X;
                dy = P_Y;
                dw = P_W;
                dh = P_HDR_H + picker_viewport_height(ch_cnt);
                ++nav_stats.picker;
            }
        }
    }

    if (!painted_ok) {
        if (pilot_canvas_run_on_ui(paint_menu_argb_ui, NULL) != PILOT_STATUS_OK) {
            last_frame.valid = 0;
            ++nav_stats.failed;
            return 0;
        }
        dx = 0;
        dy = 0;
        dw = SIGMA_FB_W;
        dh = SIGMA_FB_H;
    }

    remember_frame(epoch);
    uint64_t painted = monotonic_ms();
    sigma_argb_to_rgba4444_rect(g_argb_fb, pixels, SIGMA_FB_W, SIGMA_FB_H, dx, dy, dw, dh);
    account_frame(start, painted, monotonic_ms());
    *dx_out = dx;
    *dy_out = dy;
    *dw_out = dw;
    *dh_out = dh;
    return 1;
}

static void render_menu(void)
{
    if (!g_menu.open)
        return;
    g_menu.dirty = 0;

    if (!g_argb_fb) {
        g_argb_fb = (uint32_t *)malloc((size_t)SIGMA_FB_W * SIGMA_FB_H * sizeof(uint32_t));
        if (!g_argb_fb)
            return;
    }
    if (!g_rgba_fb) {
        g_rgba_fb = (uint16_t *)calloc((size_t)SIGMA_FB_W * SIGMA_FB_H, sizeof(uint16_t));
        if (!g_rgba_fb)
            return;
    }

    int dx = 0, dy = 0, dw = SIGMA_FB_W, dh = SIGMA_FB_H;
    if (!render_menu_pixels(g_rgba_fb, SIGMA_FB_W, SIGMA_FB_H, &dx, &dy, &dw, &dh))
        return;

    if (!g_canvas)
        g_canvas = pilot_shared_canvas();
    if (!g_canvas_ext_resolved) {
        g_canvas_ext = pilot_shared_canvas_ext();
        g_canvas_ext_resolved = 1;
    }

    if (g_canvas && !g_using_fallback) {
        if (!g_layer) {
            if (g_canvas->create(&g_layer) != PILOT_STATUS_OK)
                g_layer = 0;
        }
        if (g_layer) {
            const PilotCanvasLayerFrame frame = {
                .x = 0, .y = 0,
                .width = SIGMA_FB_W, .height = SIGMA_FB_H,
                .alpha = 255u,
            };
            PilotStatus st = g_canvas_ext && g_canvas_ext->blit_rect
                ? g_canvas_ext->blit_rect(g_layer, &frame, g_rgba_fb, SIGMA_FB_W, dx, dy, dw, dh)
                : g_canvas->blit(g_layer, &frame, g_rgba_fb, SIGMA_FB_W);
            if (st == PILOT_STATUS_OK)
                return;
        }
    }

    g_using_fallback = 1;
    (void)pilot_canvas_overlay_set_rgba4444(g_rgba_fb, SIGMA_FB_W, SIGMA_FB_H,
                                            0, 0, SIGMA_FB_W, SIGMA_FB_H, 255u);
}

/* ---------- Lifecycle & Event Handling ---------- */

void sigma_menu_set_api(const PilotApi *api)
{
    g_api = api;
}

void sigma_menu_init(void)
{
    memset(&g_menu, 0, sizeof(g_menu));
    g_live_page_count = 0;
    sigma_live_sd_bench_init(g_api);
    sigma_live_modules_init(g_api);
    (void)sigma_ui_register_page_v2(&k_overview_page);
    const PilotUiRegistryOps *ops = pilot_ui_registry_ops();
    if (ops && ops->register_observer)
        (void)ops->register_observer(on_registry_lang_changed, on_registry_desc_changed, NULL);
}

static void trace_open(const char *view, uint64_t lookup, uint64_t start)
{
    if (!g_api || !g_api->mlog || !g_api->mlog->print) return;
    char msg[144];
    snprintf(msg, sizeof(msg), "SIGMA_OPEN %s registry_ms=%llu render_ms=%llu warm=%d",
             view, (unsigned long long)lookup,
             (unsigned long long)(monotonic_ms() - start), g_menu.warm_batch);
    g_api->mlog->print(g_api->mlog, msg);
}

void sigma_menu_open(void)
{
    last_frame.valid = 0;
    memset(&nav_stats, 0, sizeof(nav_stats));
    uint64_t start = monotonic_ms();
    refresh_pilot_modules();
    uint64_t lookup = monotonic_ms() - start;
    restore_sticky_memory();
    g_menu.open         = 1;
    g_menu.view         = VIEW_QUICK_PILOT;
    g_menu.touch_active = 0;
    g_menu.last_tick_ms = monotonic_ms();
    if (sigma_lv_hide_is_installed())
        sigma_lv_set_hidden_deferred(1);
    else
        sigma_lv_set_hidden(1);
    start = monotonic_ms();
    render_menu();
    trace_open("quick", lookup, start);
}

void sigma_menu_close(void)
{
    if (g_menu.view == VIEW_LIVE_FULL)
        leave_live_view();
    save_sticky_memory();
    last_frame.valid    = 0;
    g_menu.open         = 0;
    g_menu.dirty        = 0;
    g_menu.picker_open  = 0;
    g_menu.touch_active = 0;
    if (g_canvas && g_layer) {
        (void)g_canvas->destroy(g_layer);
        g_layer = 0;
    }
    if (g_using_fallback) {
        (void)pilot_canvas_overlay_clear();
        g_using_fallback = 0;
    }
    /* Keep g_argb_fb and g_rgba_fb allocated across open/close to avoid page faults. */
    sigma_lv_set_hidden(0);
    report_frames();
}

int sigma_menu_is_open(void)
{
    return g_menu.open;
}

int sigma_menu_get_sniffer_log(void)
{
    return g_menu.sniffer_log;
}

void sigma_menu_set_sniffer_log(int enabled)
{
    g_menu.sniffer_log = enabled ? 1 : 0;
}

void sigma_menu_render_if_dirty(void)
{
    if (!g_menu.open || !g_menu.dirty) return;
    int trace = g_menu.trace_live && g_menu.view == VIEW_LIVE_FULL;
    g_menu.trace_live = 0;
    uint64_t start = trace ? monotonic_ms() : 0;
    render_menu();
    if (trace) trace_open("full", 0, start);
}

/* Cache the same TextRM alpha masks used for painting. One short batch per
 * idle iteration, never rasterize the entire font or hold a page open. */
static const char *const warm24[] = {
    "PILOT", "功能", "SigmaUI 设置", "快捷菜单", "SD 卡测速", "系统设置",
    "开始测速", "当前", "开", "关", "长按 Fn", "调整选中", "切换值",
    "关闭", "开启", "无"
};
static const char *const warm18[] = {
    "顺序写入", "64MB", "128MB", "256MB", "目标 E:", "平均", "最低", "峰值",
    "MB/s", "选择容量后，点击开始测速", "拨轮选择   OK 确认   左键返回", "完成后自动删除临时文件"
};
#define ARRAY_LEN_UI(a) (sizeof(a) / sizeof((a)[0]))
enum { WARM_BATCH = 4, WARM_COUNT = ARRAY_LEN_UI(warm24) + OV_COUNT + ARRAY_LEN_UI(warm18) };
static void warm_text_ui(void *unused)
{
    (void)unused;
    size_t start = (size_t)g_menu.warm_batch * WARM_BATCH;
    for (size_t i = start; i < start + WARM_BATCH && i < WARM_COUNT; ++i) {
        if (i < ARRAY_LEN_UI(warm24))
            sigma_rm_text_width(warm24[i], &g_sigma_font_24);
        else if (i < ARRAY_LEN_UI(warm24) + OV_COUNT)
            sigma_rm_text_width(ov_label(i - ARRAY_LEN_UI(warm24)), &g_sigma_font_24);
        else
            sigma_rm_text_width(warm18[i - ARRAY_LEN_UI(warm24) - OV_COUNT], &g_sigma_font_18);
    }
}

void sigma_menu_tick(void)
{
    if (!g_menu.open) {
        if (g_menu.warm_batch < 0 || g_menu.warm_batch * WARM_BATCH >= WARM_COUNT) return;
        uint64_t now = monotonic_ms();
        if (now - g_menu.last_tick_ms < 80u) return;
        g_menu.last_tick_ms = now;
        if (pilot_canvas_run_on_ui(warm_text_ui, NULL) == PILOT_STATUS_OK)
            ++g_menu.warm_batch;
        else
            g_menu.warm_batch = -1;
        return;
    }
    if (g_menu.view != VIEW_LIVE_FULL) return;

    uint64_t now = monotonic_ms();
    if (now - g_menu.last_tick_ms < 90ull)
        return;

    SigmaLiveUiPage *pg = active_live_page();
    g_menu.last_tick_ms = now;
    if (pg && pg->needs_redraw && pg->needs_redraw(pg->user)) {
        render_menu();
    }
}

/* ---------- Touch Drag-Scroll & Tap Dispatch ---------- */

static void handle_quick_tap(int tx, int ty, int *should_close)
{
    if (g_menu.picker_open) {
        PilotUiOption *opts = NULL;
        size_t opt_cnt = 0u;
        active_options(&opts, &opt_cnt, NULL);
        if (!opts || g_menu.picker_opt_row < 0 || g_menu.picker_opt_row >= (int)opt_cnt) {
            g_menu.picker_open = 0;
            return;
        }
        int ch_cnt = picker_choice_count(&opts[g_menu.picker_opt_row]);
        int vp_h = picker_viewport_height(ch_cnt);
        int card_h = P_HDR_H + vp_h;

        /* Tap outside picker or on header cancels/closes picker */
        if (tx < P_X || tx >= P_X + P_W || ty < P_Y || ty >= P_Y + card_h ||
            ty < P_VP_Y) {
            g_menu.picker_open = 0;
            return;
        }

        int idx = (ty - P_VP_Y + g_menu.picker_scroll_px) / P_ROW_H;
        if (idx >= 0 && idx < ch_cnt) {
            g_menu.picker_idx = idx;
            commit_picker_choice(idx);
        }
        return;
    }

    if (tx < Q_RAIL_W) {
        if (ty < Q_HDR_H)
            return;
        if (ty >= Q_LIVE_Y) {
            enter_live_view();
            return;
        }
        if (ty >= Q_RAIL_VP_Y && ty < Q_RAIL_VP_Y + Q_RAIL_VP_H) {
            int idx = (ty - Q_RAIL_VP_Y + g_menu.rail_scroll_px) / Q_ROW_H;
            if (idx >= 0 && idx < (int)g_menu.mod_count)
                select_module_index(idx, 1);
        }
        return;
    }

    const PilotUiModuleInfo *mod = active_module();
    if (!mod) {
        if (tx >= Q_PANEL_X && tx < Q_PANEL_X + Q_PANEL_W &&
            ty >= Q_PANEL_Y && ty < Q_PANEL_Y + 128) {
            enter_live_view();
        } else {
            *should_close = 1;
        }
        return;
    }

    PilotUiOption *opts = NULL;
    size_t opt_cnt = 0u;
    active_options(&opts, &opt_cnt, NULL);
    int desc_h = opt_desc_height();
    int vp_y = Q_OPT_VP_Y + desc_h;
    int vp_h = opt_viewport_height_for(opt_cnt, desc_h);
    int panel_h = Q_OPT_HDR_H + desc_h + vp_h;

    if (tx < Q_PANEL_X || tx >= Q_PANEL_X + Q_PANEL_W ||
        ty < Q_PANEL_Y || ty >= Q_PANEL_Y + panel_h) {
        *should_close = 1;
        return;
    }

    if (ty < Q_OPT_VP_Y) {
        if (g_menu.sub_depth > 0)
            (void)pop_submenu();
        else
            g_menu.pane = 0;
        save_sticky_memory();
        return;
    }

    if (ty < vp_y) {
        /* Tap on the status/desc bar: ignore cleanly. */
        return;
    }

    if (opt_cnt > 0u) {
        int idx = (ty - vp_y + g_menu.opt_scroll_px) / Q_OPT_ROW_H;
        if (idx >= 0 && idx < (int)opt_cnt) {
            g_menu.pane = 1;
            open_picker_for_row(idx);
        }
    }
}

static SigmaTouchZone quick_touch_zone_at(int tx, int ty)
{
    if (g_menu.picker_open) {
        PilotUiOption *opts = NULL;
        size_t opt_cnt = 0u;
        active_options(&opts, &opt_cnt, NULL);
        if (opts && g_menu.picker_opt_row >= 0 && g_menu.picker_opt_row < (int)opt_cnt) {
            int ch_cnt = picker_choice_count(&opts[g_menu.picker_opt_row]);
            int vp_h = picker_viewport_height(ch_cnt);
            if (tx >= P_X && tx < P_X + P_W && ty >= P_VP_Y && ty < P_VP_Y + vp_h)
                return ZONE_PICKER;
        }
        return ZONE_NONE;
    }

    if (tx < Q_RAIL_W && ty >= Q_RAIL_VP_Y && ty < Q_RAIL_VP_Y + Q_RAIL_VP_H)
        return ZONE_RAIL;

    if (active_module() != NULL) {
        PilotUiOption *opts = NULL;
        size_t opt_cnt = 0u;
        active_options(&opts, &opt_cnt, NULL);
        int desc_h = opt_desc_height();
        int vp_y = Q_OPT_VP_Y + desc_h;
        int vp_h = opt_viewport_height_for(opt_cnt, desc_h);
        if (opt_cnt > 0u && tx >= Q_PANEL_X && tx < Q_PANEL_X + Q_PANEL_W &&
            ty >= vp_y && ty < vp_y + vp_h) {
            return ZONE_PANEL;
        }
    }
    return ZONE_NONE;
}

static void switch_live_page(int next_idx)
{
    if (g_live_page_count <= 0 || next_idx == g_menu.live_idx)
        return;
    SigmaLiveUiPage *old_pg = active_live_page();
    if (old_pg && old_pg->on_leave)
        old_pg->on_leave(old_pg->user);
    g_menu.live_idx   = next_idx;
    g_menu.live_focus = 0;
    SigmaLiveUiPage *new_pg = active_live_page();
    if (new_pg && new_pg->on_enter)
        new_pg->on_enter(new_pg->user);
}

static void handle_touch_event(const SigmaInputEvent *ev, int *should_close)
{
    uint32_t phase = ev->words[0];
    int tx = (int)(int32_t)ev->words[1];
    int ty = (int)(int32_t)ev->words[2];

    if (g_menu.touch_active && ev->words[3] != g_menu.finger) return;
    if (phase == SIGMA_TOUCH_DOWN) {
        g_menu.finger = ev->words[3];
        g_menu.touch_active  = 1;
        g_menu.touch_dragged = 0;
        g_menu.touch_down_x  = tx;
        g_menu.touch_down_y  = ty;
        g_menu.touch_last_y  = ty;
        if (g_menu.view == VIEW_QUICK_PILOT) {
            g_menu.touch_zone = quick_touch_zone_at(tx, ty);
        } else {
            g_menu.touch_zone = (tx < L_RAIL_W) ? ZONE_LIVE_RAIL : ZONE_LIVE_VP;
        }
        g_menu.pressed_row = -1;
        g_menu.pressed = touch_target(tx, ty);
        if (g_menu.pressed.w) g_menu.dirty = 1;
        if (g_menu.view == VIEW_LIVE_FULL && g_menu.touch_zone == ZONE_LIVE_VP &&
            !page_controls() &&
            g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
            g_live_pages_v2[g_menu.live_idx].on_event) {
            SigmaUiEvent sev = {
                .struct_size = sizeof(SigmaUiEvent),
                .action      = SIGMA_UI_ACT_TOUCH_DOWN,
                .delta       = 1,
                .x           = tx,
                .y           = ty,
                .ts_ms       = ev->ts_ms,
            };
            if (g_live_pages_v2[g_menu.live_idx].on_event(
                    &sev, g_live_pages_v2[g_menu.live_idx].user))
                g_menu.dirty = 1;
        }
        return;
    }

    if (phase == SIGMA_TOUCH_MOVE) {
        if (!g_menu.touch_active)
            return;
        if (!g_menu.touch_dragged) {
            int moved = abs_val(tx - g_menu.touch_down_x) + abs_val(ty - g_menu.touch_down_y);
            if (moved < 14 && (!g_menu.pressed.w || contains_point(g_menu.pressed, tx, ty)))
                return;
            g_menu.touch_dragged = 1;
            g_menu.dirty = 1;
        }

        int dy = ty - g_menu.touch_last_y;
        g_menu.touch_last_y = ty;
        if (dy == 0)
            return;

        if (g_menu.touch_zone == ZONE_RAIL) {
            g_menu.rail_scroll_px = clamp_int(g_menu.rail_scroll_px - dy, 0,
                                              max_rail_scroll_px());
            g_menu.dirty = 1;
        } else if (g_menu.touch_zone == ZONE_PANEL) {
            PilotUiOption *opts = NULL;
            size_t opt_cnt = 0u;
            active_options(&opts, &opt_cnt, NULL);
            g_menu.opt_scroll_px = clamp_int(g_menu.opt_scroll_px - dy, 0,
                                             max_opt_scroll_px(opt_cnt));
            g_menu.dirty = 1;
        } else if (g_menu.touch_zone == ZONE_PICKER) {
            PilotUiOption *opts = NULL;
            size_t opt_cnt = 0u;
            active_options(&opts, &opt_cnt, NULL);
            if (opts && g_menu.picker_opt_row >= 0 && g_menu.picker_opt_row < (int)opt_cnt) {
                int ch_cnt = picker_choice_count(&opts[g_menu.picker_opt_row]);
                g_menu.picker_scroll_px = clamp_int(g_menu.picker_scroll_px - dy, 0,
                                                    max_picker_scroll_px(ch_cnt));
                g_menu.dirty = 1;
            }
        } else if (g_menu.touch_zone == ZONE_LIVE_VP &&
                   g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
                   g_live_pages_v2[g_menu.live_idx].on_event) {
            SigmaUiEvent sev = {
                .struct_size = sizeof(SigmaUiEvent),
                .action      = SIGMA_UI_ACT_TOUCH_MOVE,
                .delta       = dy,
                .x           = tx,
                .y           = ty,
                .ts_ms       = ev->ts_ms,
            };
            if (g_live_pages_v2[g_menu.live_idx].on_event(
                    &sev, g_live_pages_v2[g_menu.live_idx].user))
                g_menu.dirty = 1;
        }
        return;
    }

    if (phase == SIGMA_TOUCH_UP) {
        if (!g_menu.touch_active)
            return;
        int was_drag = g_menu.touch_dragged ||
            abs_val(tx - g_menu.touch_down_x) + abs_val(ty - g_menu.touch_down_y) >= 14 ||
            (g_menu.pressed.w && !contains_point(g_menu.pressed, tx, ty));
        g_menu.dirty = 1;
        g_menu.touch_active  = 0;
        g_menu.touch_dragged = 0;
        g_menu.touch_zone    = ZONE_NONE;
        if (was_drag) {
            if (g_menu.view == VIEW_LIVE_FULL && !page_controls() &&
                g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
                g_live_pages_v2[g_menu.live_idx].on_event) {
                SigmaUiEvent sev = {
                    .struct_size = sizeof(SigmaUiEvent),
                    .action      = SIGMA_UI_ACT_TOUCH_UP,
                    .delta       = 0, /* drag ended: clear hover, do not activate */
                    .x           = tx,
                    .y           = ty,
                    .ts_ms       = ev->ts_ms,
                };
                (void)g_live_pages_v2[g_menu.live_idx].on_event(
                    &sev, g_live_pages_v2[g_menu.live_idx].user);
            }
            return;
        }
        if (!g_menu.pressed.w) {
            g_menu.touch_zone = g_menu.view == VIEW_QUICK_PILOT
                ? quick_touch_zone_at(tx, ty) : ZONE_NONE;
            SigmaUiRect released = touch_target(tx, ty);
            g_menu.touch_zone = ZONE_NONE;
            if (released.w) return;
        }

        if (g_menu.view == VIEW_QUICK_PILOT) {
            handle_quick_tap(tx, ty, should_close);
        } else {
            if (tx < L_RAIL_W && ty < L_HDR_H) {
                leave_live_view();
            } else if (tx < L_RAIL_W && ty >= L_HDR_H + 1) {
                int row = g_menu.first_tab + (ty - L_VP_Y) / L_ROW_H;
                if (row >= 0 && row < g_live_page_count) {
                    if (row == g_menu.live_idx) {
                        content_back();
                        g_menu.live_focus = 0;
                    } else switch_live_page(row);
                }
            } else if (page_controls()) {
                SigmaUiRect r;
                int i = control_at(tx, ty, &r);
                if (i >= 0 && g_menu.pressed.w) activate_control(i);
                else if (i < 0 && g_menu.live_focus) content_back();
            } else {
                g_menu.live_focus = 1;
                if (g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
                    g_live_pages_v2[g_menu.live_idx].on_event) {
                    SigmaUiEvent sev = {
                        .struct_size = sizeof(SigmaUiEvent),
                        .action      = SIGMA_UI_ACT_TOUCH_UP,
                        .delta       = 1,
                        .x           = tx,
                        .y           = ty,
                        .ts_ms       = ev->ts_ms,
                    };
                    (void)g_live_pages_v2[g_menu.live_idx].on_event(
                        &sev, g_live_pages_v2[g_menu.live_idx].user);
                } else {
                    SigmaLiveUiPage *pg = active_live_page();
                    if (pg && pg->on_event)
                        (void)pg->on_event(ev, pg->user);
                }
            }
        }
        g_menu.dirty = 1;
    }
}

/* ---------- Physical Key & 3-Dial Dispatch ---------- */

static void handle_quick_key(int move_v, int move_h, int dial_nav, int dial_val,
                             int press_ok, int press_back,
                             int *should_close, uint32_t *close_key_out)
{
    if (g_menu.picker_open) {
        PilotUiOption *opts = NULL;
        size_t opt_cnt = 0u;
        active_options(&opts, &opt_cnt, NULL);
        if (!opts || g_menu.picker_opt_row < 0 || g_menu.picker_opt_row >= (int)opt_cnt) {
            g_menu.picker_open = 0;
            return;
        }
        int ch_cnt = picker_choice_count(&opts[g_menu.picker_opt_row]);
        int step = (move_v != 0) ? move_v : ((dial_nav != 0) ? dial_nav : dial_val);
        if (step != 0 && ch_cnt > 0) {
            g_menu.picker_idx = wrap_index(g_menu.picker_idx, step, ch_cnt);
            ensure_picker_visible(ch_cnt);
            return;
        }
        if (press_ok) {
            commit_picker_choice(g_menu.picker_idx);
            return;
        }
        if (press_back || move_h < 0) {
            g_menu.picker_open = 0;
            return;
        }
        return;
    }

    int rail_total = (int)g_menu.mod_count + 1; /* +1 pinned Live UI row */
    int nav_v = (move_v != 0) ? move_v : dial_nav;

    if (g_menu.pane == 0) {
        if (nav_v != 0) {
            int next = wrap_index(g_menu.rail_idx, nav_v, rail_total);
            select_module_index(next, 0);
            return;
        }
        if (press_ok || move_h > 0 || dial_val != 0) {
            if (g_menu.rail_idx == (int)g_menu.mod_count) {
                enter_live_view();
                return;
            }
            const PilotUiModuleInfo *mod = active_module();
            if (mod && mod->option_count > 0u) {
                g_menu.pane = 1;
                ensure_opt_visible();
                save_sticky_memory();
            }
            return;
        }
        if (move_h < 0 || press_back) {
            if (press_back && active_trigger_key() == SIGMA_KEY_MENU && close_key_out)
                *close_key_out = SIGMA_KEY_MENU;
            *should_close = 1;
        }
        return;
    }

    /* pane == 1: right floating option panel (all leaf options open safe picker!) */
    PilotUiOption *opts = NULL;
    size_t opt_cnt = 0u;
    active_options(&opts, &opt_cnt, NULL);

    if (nav_v != 0 && opt_cnt > 0u) {
        g_menu.opt_idx = wrap_index(g_menu.opt_idx, nav_v, (int)opt_cnt);
        ensure_opt_visible();
        save_sticky_memory();
        return;
    }

    if (press_back || move_h < 0) {
        if (!pop_submenu()) {
            g_menu.pane = 0;
            save_sticky_memory();
        }
        return;
    }

    if (!opts || opt_cnt == 0u)
        return;
    g_menu.opt_idx = clamp_int(g_menu.opt_idx, 0, (int)opt_cnt - 1);

    if (press_ok || move_h > 0 || dial_val != 0)
        open_picker_for_row(g_menu.opt_idx);
}

static void handle_live_key(const SigmaInputEvent *ev,
                            int move_v, int move_h, int dial_nav, int dial_val,
                            int press_ok, int press_back)
{
    if (navigate_page(move_v ? move_v : dial_nav, move_h, dial_val, press_ok, press_back))
        return;
    if (g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
        g_live_pages_v2[g_menu.live_idx].on_event) {
        SigmaUiEvent sev = {
            .struct_size = sizeof(SigmaUiEvent),
            .action      = SIGMA_UI_ACT_NONE,
            .delta       = 1,
            .x           = 0,
            .y           = 0,
            .ts_ms       = ev ? ev->ts_ms : 0u,
        };
        if (move_v < 0)      sev.action = SIGMA_UI_ACT_UP;
        else if (move_v > 0) sev.action = SIGMA_UI_ACT_DOWN;
        else if (move_h < 0) sev.action = SIGMA_UI_ACT_LEFT;
        else if (move_h > 0) sev.action = SIGMA_UI_ACT_RIGHT;
        else if (press_ok)   sev.action = SIGMA_UI_ACT_OK;
        else if (press_back) sev.action = SIGMA_UI_ACT_MENU;
        else if (dial_nav != 0) {
            sev.action = SIGMA_UI_ACT_DIAL_NAV;
            sev.delta  = dial_nav;
        } else if (dial_val != 0) {
            sev.action = SIGMA_UI_ACT_DIAL_VAL;
            sev.delta  = dial_val;
        }
        if (sev.action != SIGMA_UI_ACT_NONE &&
            g_live_pages_v2[g_menu.live_idx].on_event(
                &sev, g_live_pages_v2[g_menu.live_idx].user)) {
            return;
        }
    }

    SigmaLiveUiPage *pg = active_live_page();
    if (pg && pg->on_event && pg->on_event(ev, pg->user))
        return;
    if (press_back || move_h < 0)
        g_menu.live_focus = 0;
}

int sigma_menu_handle_event(const SigmaInputEvent *ev, uint32_t *close_key_out)
{
    if (close_key_out)
        *close_key_out = 0u;
    if (!ev || !g_menu.open)
        return g_menu.open;

    if (ev->source == SIGMA_SRC_TOUCH) {
        int should_close = 0;
        handle_touch_event(ev, &should_close);
        if (should_close) {
            sigma_menu_close();
            return 0;
        }
        return 1;
    }

    if (ev->source != SIGMA_SRC_APP_INPUT)
        return g_menu.open;

    uint32_t code = ev->words[0];
    int move_v = 0;
    int move_h = 0;
    int dial_nav = 0;
    int dial_val = 0;
    int press_ok = 0;
    int press_back = 0;
    int press_trig_close = 0;

    int dial_id = -1;
    if (code == SIGMA_DIAL_FRONT)      dial_id = SIGMA_DIAL_ID_FRONT;
    else if (code == SIGMA_DIAL_REAR)  dial_id = SIGMA_DIAL_ID_REAR;
    else if (code == SIGMA_DIAL_WHEEL) dial_id = SIGMA_DIAL_ID_WHEEL;

    if (dial_id >= 0) {
        int32_t d = (int32_t)ev->words[2];
        if (d == 0)
            return 1;
        int role = sigma_ui_get_dial_role(dial_id);
        if (role == SIGMA_DIAL_ROLE_NONE)
            return 1;
        if (role == SIGMA_DIAL_ROLE_VALUE)
            dial_val = (d > 0) ? 1 : -1;
        else
            dial_nav = (d > 0) ? 1 : -1;
    } else {
        if (ev->words[2] != 1u)
            return 1;
        if (code == SIGMA_KEY_SHUTTER_HALF) {
            sigma_menu_close();
            return 0;
        }
        uint32_t trig_k = active_trigger_key();
        if (code == trig_k && trig_k != SIGMA_KEY_MENU) {
            press_trig_close = 1;
        } else {
            switch (code) {
            case SIGMA_KEY_UP:     move_v = -1; break;
            case SIGMA_KEY_DOWN:   move_v = +1; break;
            case SIGMA_KEY_LEFT:   move_h = -1; break;
            case SIGMA_KEY_RIGHT:  move_h = +1; break;
            case SIGMA_KEY_CENTER: press_ok = 1; break;
            case SIGMA_KEY_MENU:   press_back = 1; break;
            default:               return 1;
            }
        }
    }

    if (press_trig_close) {
        if (close_key_out)
            *close_key_out = code;
        sigma_menu_close();
        return 0;
    }

    g_menu.touch_active = 0;
    int should_close = 0;
    if (g_menu.view == VIEW_QUICK_PILOT) {
        handle_quick_key(move_v, move_h, dial_nav, dial_val,
                         press_ok, press_back, &should_close, close_key_out);
    } else {
        handle_live_key(ev, move_v, move_h, dial_nav, dial_val, press_ok, press_back);
    }

    if (should_close) {
        sigma_menu_close();
        return 0;
    }

    g_menu.dirty = 1;
    return 1;
}
