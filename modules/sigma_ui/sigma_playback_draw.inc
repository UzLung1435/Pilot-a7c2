/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 */
/* Sigma quick panel at (230,16), with transparent padding for DDD alignment. */
#define PB_UI_W 416u
#define PB_UI_H 404u
#define PB_UI_X 224
#define PB_UI_Y 16
enum { PB_LEFT = 6, PB_WIDTH = 398, PB_RIGHT = PB_LEFT + PB_WIDTH,
       PB_HEADER = 48, PB_DESC = 36, PB_BODY = PB_HEADER + PB_DESC,
       PB_ROW = 64, PB_UI_ROWS = 5 };

static struct {
    PilotUxOverlay ov;
    int ov_ready, selected;
    uint32_t fb[PB_UI_W * PB_UI_H];
    uint16_t rgba[PB_UI_W * PB_UI_H];
} panel;
static SigmaPbView view;
extern const SigmaUiDrawOps *sigma_ui_draw_ops_v1(void);

/* SDK text coordinates are baselines. Binary search UTF-8 boundaries so
 * long uncached labels do not rasterize every prefix. */
static void pb_label(const SigmaUiDrawOps *ops, const SigmaUiDrawCtx *ctx,
                     int x, int y, int right, const char *str, int font, uint32_t color)
{
    int max_w = right - x;
    if (!str[0] || max_w <= 0) return;
    char buf[160];
    if (ops->measure_text(str, font) > max_w) {
        int dots_w = ops->measure_text("...", font);
        if (dots_w > max_w) return;
        size_t lo = 0u, hi = strlen(str);
        if (hi > sizeof(buf) - 4u) hi = sizeof(buf) - 4u;
        while (lo < hi) {
            size_t mid = lo + (hi - lo + 1u) / 2u;
            size_t end = mid;
            while (end > lo && ((unsigned char)str[end] & 0xc0u) == 0x80u)
                --end;
            if (end == lo) {
                const char *next = str + lo;
                sigma_utf8_next(&next);
                end = (size_t)(next - str);
                if (end <= lo || end > hi) break;
            }
            memcpy(buf, str, end);
            buf[end] = '\0';
            if (ops->measure_text(buf, font) <= max_w - dots_w)
                lo = end;
            else
                hi = end - 1u;
        }
        memcpy(buf, str, lo);
        memcpy(buf + lo, "...", 4u);
        str = buf;
    }
    ops->draw_text(ctx, x, y, str, font, color);
}

static void pb_draw_progress(const SigmaUiDrawOps *ops, const SigmaUiDrawCtx *ctx)
{
    const int left = PB_LEFT + 16, right = PB_RIGHT - 16;
    const int small = SIGMA_UI_FONT_18, large = SIGMA_UI_FONT_24;
    const uint32_t bright = 0xEEF4F8u, muted = 0xBBCCD4u;
    char buf[64];
    pb_label(ops, ctx, left, PB_BODY + 76, right, view.detail, small, muted);
    uint32_t pct = view.total ?
        (uint32_t)(100ull * view.completed / view.total) : 0;
    if (view.completed > view.total && view.total) pct = 100;
    int width = right - left;
    ops->fill_rect(ctx, left, PB_BODY + 104, width, 6, 0xFF222222u);
    if (pct) ops->fill_rect(ctx, left, PB_BODY + 104, width * pct / 100, 6, 0xFF2288CCu);
    snprintf(buf, sizeof(buf), "%u%%", pct);
    pb_label(ops, ctx, left, PB_BODY + 154, right, buf, large, bright);
    snprintf(buf, sizeof(buf), "%.1f / %.1f MB",
         view.completed / 1048576.0, view.total / 1048576.0);
    pb_label(ops, ctx, right - ops->measure_text(buf, small), PB_BODY + 152, right, buf, small, muted);
}

/* One geometry shared by paint and hit testing; coordinates are panel-local. */
#include "sigma_playback_retry.inc"
enum { PB_ACTION_W = 76, PB_ACTION_H = 44,
       PB_ACTION_X = PB_RIGHT - 16 - PB_ACTION_W, PB_ACTION_Y = PB_BODY + 10 };

static int pb_rows(void)
{
    if (view.kind == SIGMA_PB_LIST && view.count)
        return view.count > PB_UI_ROWS ? PB_UI_ROWS : view.count;
    return view.kind == SIGMA_PB_PROGRESS ? 3 : view.kind == SIGMA_PB_RETRY ? 1 : 2;
}

static inline int pb_paint(const char *title, int progress_only, int start, int root)
{
    SigmaPbKind st = view.kind;


    if (!panel.ov_ready) {
        if (pilot_ux_overlay_init(&panel.ov, "DDD") != 0)
            return -1;
        panel.ov_ready = 1;
    }

    const SigmaUiDrawOps *ops = sigma_ui_draw_ops_v1();
    SigmaUiDrawCtx ctx = {
        .fb = panel.fb, .fb_w = (int)PB_UI_W, .fb_h = (int)PB_UI_H,
        .x = 0, .y = 0, .w = (int)PB_UI_W, .h = (int)PB_UI_H
    };

    if (!ops || !ops->draw_text || !ops->measure_text || !ops->fill_rect ||
        !ops->draw_rect || !ops->draw_hline) return -1;

    if (progress_only) {
        ops->fill_rect(&ctx, PB_LEFT + 1, PB_BODY + 48, PB_WIDTH - 2, 128, 0xDD000000u);
        pb_draw_progress(ops, &ctx);
        sigma_argb_to_rgba4444_rect(ctx.fb, panel.rgba, (int)PB_UI_W, (int)PB_UI_H,
                                    0, PB_BODY + 48, (int)PB_UI_W, 128);
        PilotUxPresentReq req = {
            .ov = &panel.ov, .rgba = panel.rgba, .w = PB_UI_W, .h = PB_UI_H,
            .alpha = 255, .first_row = PB_BODY + 48, .end_row = PB_BODY + 176
        };
        if (req.ov->sym.run_on_ui(pilot_ux_ui_cb, &req) != PILOT_STATUS_OK) return -10;
        return req.rc;
    }
    const uint32_t bright = 0xEEF4F8u, muted = 0xBBCCD4u, sub = 0x8899AAu;
    const int large = SIGMA_UI_FONT_24, small = SIGMA_UI_FONT_18;
    const int left = PB_LEFT + 16, right = PB_RIGHT - 16;
    int count = st == SIGMA_PB_LIST ? view.count : 0;
    int rows = pb_rows();
    int body = root ? PB_HEADER : PB_BODY;
    int height = body + rows * PB_ROW;
    memset(ctx.fb, 0, sizeof(panel.fb));
    ops->fill_rect(&ctx, PB_LEFT, 0, PB_WIDTH, height, 0xDD000000u);
    ops->fill_rect(&ctx, PB_LEFT, 0, PB_WIDTH, PB_HEADER, 0xEE111111u);
    ops->draw_hline(&ctx, PB_LEFT, PB_HEADER - 1, PB_WIDTH, 0xFF222222u);
    sigma_argb_draw_chevron_left(ctx.fb, ctx.fb_w, ctx.fb_h, left, PB_HEADER / 2, 0x2288CCu);
    pb_label(ops, &ctx, left + 18, 32, right, title, large, bright);
    if (!root) {
        ops->fill_rect(&ctx, PB_LEFT + 1, PB_HEADER, PB_WIDTH - 2, PB_DESC - 1, 0xEE0C141Cu);
        ops->fill_rect(&ctx, PB_LEFT + 14, PB_HEADER + 14, 6, 6, 0xFF2288CCu);
        ops->draw_hline(&ctx, PB_LEFT, PB_BODY - 1, PB_WIDTH, 0xFF222222u);

        int meta_x = right - ops->measure_text(view.meta, small);
        if (meta_x < left + 120) meta_x = left + 120;
        pb_label(ops, &ctx, PB_LEFT + 28, PB_HEADER + 24, meta_x - 12, view.description, small, muted);
        pb_label(ops, &ctx, meta_x, PB_HEADER + 24, right, view.meta, small, muted);
    }
    if (count) {
        for (int i = 0; i < rows; ++i) {
            int y = body + i * PB_ROW;
            int selected = start + i == panel.selected;
            const SigmaPbRow *row = &view.rows[start + i];
            if (selected) {
                ops->fill_rect(&ctx, PB_LEFT + 1, y, PB_WIDTH - 2, PB_ROW, 0xFF112233u);
                ops->fill_rect(&ctx, PB_LEFT + 1, y + 4, 4, PB_ROW - 8, 0xFF2288CCu);
            } else if (i + 1 < rows) {
                ops->draw_hline(&ctx, PB_LEFT + 14, y + PB_ROW - 1, PB_WIDTH - 28, 0xFF111111u);
            }
            int value_x = right - ops->measure_text(row->value, small);
            if (value_x < left + 160) value_x = left + 160;
            int end = row->value[0] ? value_x - 14 : right;
            if (root) {
                end = right - 18;
                sigma_argb_draw_chevron_right(ctx.fb, ctx.fb_w, ctx.fb_h, right, y + PB_ROW / 2,
                                               selected ? 0x2288CCu : sub);
            }
            pb_label(ops, &ctx, value_x, y + 38, right, row->value, small, selected ? bright : muted);
            pb_label(ops, &ctx, left, y + (row->detail[0] ? 28 : 40), end,
                     row->label, large, selected ? bright : muted);
            pb_label(ops, &ctx, left, y + 53, end, row->detail, small, selected ? muted : sub);
        }
        if (count > rows) {
            int track = rows * PB_ROW - 12;
            int thumb = track * rows / count;
            if (thumb < 24) thumb = 24;
            int y = body + 6 + start * (track - thumb) / (count - rows);
            ops->fill_rect(&ctx, PB_RIGHT - 5, y, 3, thumb, 0xFF556677u);
        }
    } else if (st == SIGMA_PB_PROGRESS) {
        pb_label(ops, &ctx, left, PB_BODY + 40, right, view.headline, large, bright);
        pb_draw_progress(ops, &ctx);
    } else if (st == SIGMA_PB_RETRY) {
        const int end = PB_ACTION_X - 10;
        pb_label(ops, &ctx, left, PB_BODY + 27, end, view.headline, large, bright);
        pb_label(ops, &ctx, left, PB_BODY + 51, end, view.detail, small, muted);
        ops->fill_rect(&ctx, PB_ACTION_X, PB_ACTION_Y, PB_ACTION_W, PB_ACTION_H, 0xFF112233u);
        ops->draw_rect(&ctx, PB_ACTION_X, PB_ACTION_Y, PB_ACTION_W, PB_ACTION_H, 1, 0xFF2288CCu);
        SigmaLang lang = sigma_language();
        const SigmaAaIcon *caption = lang == SIGMA_LANG_DE ? &pb_retry_de
                                   : lang == SIGMA_LANG_ZH ? &pb_retry_zh : &pb_retry_en;
        sigma_argb_draw_icon_aa(ctx.fb, ctx.fb_w, ctx.fb_h,
            PB_ACTION_X + (PB_ACTION_W - caption->w) / 2,
            PB_ACTION_Y + (PB_ACTION_H - caption->h) / 2, caption, bright);
    } else {
        uint32_t color = st == SIGMA_PB_DONE ? 0x22AA66u : st == SIGMA_PB_ERROR ? 0xFF8877u : bright;
        pb_label(ops, &ctx, left, PB_BODY + 50, right, view.headline, large, color);
        pb_label(ops, &ctx, left, PB_BODY + 80, right, view.detail, small, muted);
        if (st == SIGMA_PB_ERROR || st == SIGMA_PB_DONE) {
            pb_label(ops, &ctx, left, PB_BODY + 113, right, view.hint, small, muted);
        }
    }
    ops->draw_rect(&ctx, PB_LEFT, 0, PB_WIDTH, height, 1, 0xFF113344u);

    sigma_argb_to_rgba4444(panel.fb, panel.rgba, (int)PB_UI_W, (int)PB_UI_H);
    return pilot_ux_overlay_present_rgba4444(&panel.ov, panel.rgba,
                                             PB_UI_W, PB_UI_H, PB_UI_X, PB_UI_Y, 255u);
}
