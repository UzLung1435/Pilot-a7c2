/* SigmaUI full-screen Live UI page for the Creative Look module.
 *
 * Included at the end of pilot_creative_look.c.  Six slot rows; OK opens a
 * file-picker sub-list drawn and driven by this module (cursor / scroll / touch
 * are self-contained), because SigmaUI's navigate_page() routes key events to
 * page->on_event when page->controls is NULL.
 *
 * Also note: the six MenuUI enum options automatically appear in SigmaUI's
 * quick menu picker; this page is an additional visual browser.
 */

enum {
    CL_PAGE_X = SIGMA_CONTENT_X + 12,
    CL_PAGE_W = SIGMA_CONTENT_W - 24,
    CL_MAIN_TOP = 126,
    CL_MAIN_ROW_H = 50,
    CL_LIST_TOP = 142,
    CL_LIST_ROW_H = 42,
    CL_LIST_VIS = 6
};

static int g_cl_page_focus = 0;
static int g_cl_list_mode = 0;
static int g_cl_list_slot = 0;
static int g_cl_list_cursor = 0;
static int g_cl_list_scroll = 0;
static unsigned g_cl_page_epoch;

static int wrap_int(int v, int lo, int hi)
{
    int span = hi - lo;
    if (span <= 0)
        return lo;
    while (v < lo) v += span;
    while (v >= hi) v -= span;
    return v;
}

static void cl_list_clamp_cursor(void)
{
    int max_c = (int)g_file_count;
    if (g_cl_list_cursor < 0)
        g_cl_list_cursor = 0;
    if (g_cl_list_cursor > max_c)
        g_cl_list_cursor = max_c;
    if (g_cl_list_cursor < g_cl_list_scroll)
        g_cl_list_scroll = g_cl_list_cursor;
    if (g_cl_list_cursor >= g_cl_list_scroll + CL_LIST_VIS)
        g_cl_list_scroll = g_cl_list_cursor - CL_LIST_VIS + 1;
    if (g_cl_list_scroll < 0)
        g_cl_list_scroll = 0;
}

static void cl_step_slot_value(int slot, int step)
{
    if (step == 0 || slot < 0 || slot >= CL_SLOTS)
        return;
    int total = (int)g_file_count + 1;
    int cur = cl_slot_selected_value(slot);
    int next = wrap_int(cur + step, 0, total);
    cl_set_slot_choice(slot, next);
}

static void cl_page_on_enter(void *user)
{
    (void)user;
    g_cl_list_mode = 0;
    if (g_cl_page_focus < 0 || g_cl_page_focus >= CL_SLOTS)
        g_cl_page_focus = 0;
    sigma_ui_request_redraw(CL_PAGE_ID);
}

static void cl_page_on_leave(void *user)
{
    (void)user;
    g_cl_list_mode = 0;
}

static int cl_page_needs_redraw(void *user)
{
    (void)user;
    unsigned epoch;
    pthread_mutex_lock(&g_lock);
    epoch = g_epoch;
    pthread_mutex_unlock(&g_lock);
    if (epoch == g_cl_page_epoch)
        return 0;
    g_cl_page_epoch = epoch;
    return 1;
}

static int cl_page_on_event(const SigmaUiEvent *ev, void *user)
{
    (void)user;
    if (!ev)
        return 0;

    int step = 0;
    switch (ev->action) {
    case SIGMA_UI_ACT_UP:   step = -1; break;
    case SIGMA_UI_ACT_DOWN: step = 1; break;
    case SIGMA_UI_ACT_DIAL_NAV:
        if (ev->delta > 0) step = 1;
        else if (ev->delta < 0) step = -1;
        break;
    default: break;
    }

    if (g_cl_list_mode) {
        switch (ev->action) {
        case SIGMA_UI_ACT_UP:
        case SIGMA_UI_ACT_DOWN:
        case SIGMA_UI_ACT_DIAL_NAV:
            if (step != 0) {
                g_cl_list_cursor = wrap_int(g_cl_list_cursor + step, 0, (int)g_file_count + 1);
                cl_list_clamp_cursor();
            }
            return 1;
        case SIGMA_UI_ACT_DIAL_VAL:
            if (ev->delta != 0) {
                g_cl_list_cursor = wrap_int(g_cl_list_cursor + (ev->delta > 0 ? 1 : -1),
                                            0, (int)g_file_count + 1);
                cl_list_clamp_cursor();
            }
            return 1;
        case SIGMA_UI_ACT_LEFT:
            g_cl_list_cursor = wrap_int(g_cl_list_cursor - CL_LIST_VIS, 0, (int)g_file_count + 1);
            cl_list_clamp_cursor();
            return 1;
        case SIGMA_UI_ACT_RIGHT:
            g_cl_list_cursor = wrap_int(g_cl_list_cursor + CL_LIST_VIS, 0, (int)g_file_count + 1);
            cl_list_clamp_cursor();
            return 1;
        case SIGMA_UI_ACT_OK:
            cl_set_slot_choice(g_cl_list_slot, g_cl_list_cursor);
            g_cl_list_mode = 0;
            return 1;
        case SIGMA_UI_ACT_MENU:
        case SIGMA_UI_ACT_BACK:
            g_cl_list_mode = 0;
            return 1;
        case SIGMA_UI_ACT_TOUCH_UP:
        case SIGMA_UI_ACT_TOUCH_DOWN: {
            int x = ev->x, y = ev->y;
            /* Cancel button in top-right corner */
            if (x >= CL_PAGE_X + CL_PAGE_W - 124 && x <= CL_PAGE_X + CL_PAGE_W &&
                y >= 54 && y <= 92) {
                g_cl_list_mode = 0;
                return 1;
            }
            int rel = (y - CL_LIST_TOP) / CL_LIST_ROW_H;
            if (y >= CL_LIST_TOP && y < CL_LIST_TOP + CL_LIST_VIS * CL_LIST_ROW_H &&
                rel >= 0 && rel < CL_LIST_VIS) {
                int idx = g_cl_list_scroll + rel;
                if (idx >= 0 && idx <= (int)g_file_count) {
                    g_cl_list_cursor = idx;
                    cl_set_slot_choice(g_cl_list_slot, g_cl_list_cursor);
                    g_cl_list_mode = 0;
                }
            }
            return 1;
        }
        default:
            return 1; /* keep picker modal while open */
        }
    }

    /* Main six-slot view */
    switch (ev->action) {
    case SIGMA_UI_ACT_UP:
    case SIGMA_UI_ACT_DOWN:
    case SIGMA_UI_ACT_DIAL_NAV:
        if (step != 0)
            g_cl_page_focus = wrap_int(g_cl_page_focus + step, 0, CL_SLOTS);
        return 1;
    case SIGMA_UI_ACT_DIAL_VAL:
        if (ev->delta > 0) cl_step_slot_value(g_cl_page_focus, 1);
        else if (ev->delta < 0) cl_step_slot_value(g_cl_page_focus, -1);
        return 1;
    case SIGMA_UI_ACT_LEFT:
        cl_step_slot_value(g_cl_page_focus, -1);
        return 1;
    case SIGMA_UI_ACT_RIGHT:
        cl_step_slot_value(g_cl_page_focus, 1);
        return 1;
    case SIGMA_UI_ACT_OK:
        g_cl_list_slot = g_cl_page_focus;
        g_cl_list_cursor = cl_slot_selected_value(g_cl_list_slot);
        g_cl_list_scroll = 0;
        cl_list_clamp_cursor();
        g_cl_list_mode = 1;
        return 1;
    case SIGMA_UI_ACT_MENU:
    case SIGMA_UI_ACT_BACK:
        return 0; /* let SigmaUI hand focus back / close the page */
    case SIGMA_UI_ACT_TOUCH_UP:
    case SIGMA_UI_ACT_TOUCH_DOWN: {
        int x = ev->x, y = ev->y;
        if (x >= CL_PAGE_X && x < CL_PAGE_X + CL_PAGE_W &&
            y >= CL_MAIN_TOP && y < CL_MAIN_TOP + CL_SLOTS * CL_MAIN_ROW_H) {
            int row = (y - CL_MAIN_TOP) / CL_MAIN_ROW_H;
            if (row >= 0 && row < CL_SLOTS) {
                g_cl_page_focus = row;
                g_cl_list_slot = row;
                g_cl_list_cursor = cl_slot_selected_value(row);
                g_cl_list_scroll = 0;
                cl_list_clamp_cursor();
                g_cl_list_mode = 1;
            }
        }
        return 1;
    }
    default:
        return 1;
    }
}

static void cl_page_render(const SigmaUiDrawCtx *ctx, const SigmaUiDrawOps *draw, void *user)
{
    (void)user;
    if (!ctx || !ctx->fb || !draw || !draw->fill_rect || !draw->draw_text)
        return;

    int lang = pilot_ui_get_language();
    const ClStrings *ui = cl_str_for_lang(lang);
    char line[256];
    char sub[256];

    pthread_mutex_lock(&g_lock);
    int installed = g_installed;
    uint32_t mask = g_applied_mask;
    size_t nfiles = g_file_count;
    const char *note = g_status_note;
    int cp_status = g_cp_status;
    snprintf(sub, sizeof(sub), "mask=0x%02X  files=%zu  %s%s%s",
             (unsigned)mask, nfiles, note,
             cp_status < 0 ? "  err=" : "", cp_status < 0 ? "cp" : "");
    (void)cp_status;
    pthread_mutex_unlock(&g_lock);

    draw->fill_rect(ctx, ctx->x, ctx->y, ctx->w, ctx->h, 0xFF14171Cu);

    if (!g_cl_list_mode) {
        snprintf(line, sizeof(line), "%s  |  %s",
                 lang == PILOT_UI_LANG_ZH ? "创意外观滤镜" : "Creative Look Filters",
                 installed ? (lang == PILOT_UI_LANG_ZH ? "已挂载自定义槽" : "Custom active")
                           : (lang == PILOT_UI_LANG_ZH ? "全部默认（原厂）" : "All default"));
        draw->draw_text(ctx, CL_PAGE_X, 72, line, SIGMA_UI_FONT_24, 0xEEF2F8u);
        draw->draw_text(ctx, CL_PAGE_X, 100, sub, SIGMA_UI_FONT_12B, 0x9AA6B4u);

        for (int i = 0; i < CL_SLOTS; ++i) {
            int y = CL_MAIN_TOP + i * CL_MAIN_ROW_H;
            int val = cl_slot_selected_value(i);
            draw->fill_rect(ctx, CL_PAGE_X, y, CL_PAGE_W, CL_MAIN_ROW_H - 4,
                            i == g_cl_page_focus ? 0xFF2A3A5Au : 0xFF1D232Eu);
            draw->draw_text(ctx, CL_PAGE_X + 12, y + 22, ui->slot_labels[i],
                            SIGMA_UI_FONT_18, 0xB8C4D6u);

            const char *opt_text = (val <= 0) ? ui->default_choice : g_files[val - 1].file_name;
            draw->draw_text(ctx, CL_PAGE_X + 126, y + 22, opt_text,
                            SIGMA_UI_FONT_18, 0xFFFFFFu);

            if (val > 0) {
                snprintf(line, sizeof(line), "滤镜: %s", g_files[val - 1].filter_name);
                draw->draw_text(ctx, CL_PAGE_X + 126, y + 40, line,
                                SIGMA_UI_FONT_12B, 0x8ED0FFu);
            }
            draw->fill_rect(ctx, CL_PAGE_X, y + CL_MAIN_ROW_H - 4, CL_PAGE_W, 1, 0xFF343F50u);
        }

        draw->draw_text(ctx, CL_PAGE_X, 438,
                        lang == PILOT_UI_LANG_ZH
                            ? "OK/点击 选文件   左右键/滚轮 切换   BACK 返回"
                            : "OK: choose file   L/R: step   BACK: exit",
                        SIGMA_UI_FONT_18, 0x9FD3A8u);
        draw->draw_text(ctx, CL_PAGE_X, 462,
                        "SD:/pilot/data/creativelook/a7look/",
                        SIGMA_UI_FONT_12B, 0x7F8B9Bu);
        return;
    }

    /* File picker sub-list */
    int slot = g_cl_list_slot;
    snprintf(line, sizeof(line), "%s — %s", ui->slot_labels[slot],
             lang == PILOT_UI_LANG_ZH ? "选择 .a7look 滤镜" : "Choose .a7look filter");
    draw->draw_text(ctx, CL_PAGE_X, 76, line, SIGMA_UI_FONT_24, 0xEEF2F8u);

    draw->fill_rect(ctx, CL_PAGE_X + CL_PAGE_W - 124, 54, 124, 38, 0xFF3A2A2Au);
    draw->draw_rect(ctx, CL_PAGE_X + CL_PAGE_W - 124, 54, 124, 38, 1, 0xFF9E6A5Au);
    draw->draw_text(ctx, CL_PAGE_X + CL_PAGE_W - 110, 78,
                    lang == PILOT_UI_LANG_ZH ? "取消" : "Cancel",
                    SIGMA_UI_FONT_18, 0xFFD2C4u);

    if (g_cl_list_cursor <= (int)nfiles && g_cl_list_cursor > 0)
        snprintf(sub, sizeof(sub), "%s%s", lang == PILOT_UI_LANG_ZH ? "滤镜名: " : "Filter: ",
                 g_files[g_cl_list_cursor - 1].filter_name);
    else
        snprintf(sub, sizeof(sub), "%s", lang == PILOT_UI_LANG_ZH
                     ? "默认：保持该槽原厂外观与标题" : "Default: stock look and title");
    draw->draw_text(ctx, CL_PAGE_X, 114, sub, SIGMA_UI_FONT_18, 0x8ED0FFu);

    for (int r = 0; r < CL_LIST_VIS; ++r) {
        int idx = g_cl_list_scroll + r;
        if (idx > (int)nfiles)
            break;
        int y = CL_LIST_TOP + r * CL_LIST_ROW_H;
        draw->fill_rect(ctx, CL_PAGE_X, y, CL_PAGE_W, CL_LIST_ROW_H - 4,
                        idx == g_cl_list_cursor ? 0xFF2C436B : 0xFF1C222Cu);
        const char *text = (idx == 0) ? ui->default_choice : g_files[idx - 1].file_name;
        draw->draw_text(ctx, CL_PAGE_X + 12, y + 26, text, SIGMA_UI_FONT_18,
                        idx == g_cl_list_cursor ? 0xFFFFFFu : 0xCBD5E1u);
    }

    snprintf(line, sizeof(line), "%d / %zu   %s",
             g_cl_list_cursor, nfiles,
             lang == PILOT_UI_LANG_ZH ? "OK/点击 确认   BACK 取消" : "OK/click confirm  BACK cancel");
    draw->draw_text(ctx, CL_PAGE_X, 432, line, SIGMA_UI_FONT_18, 0x9FD3A8u);
}

static const SigmaUiPageV2 k_cl_live_page = {
    .struct_size = sizeof(SigmaUiPageV2),
    .id          = CL_PAGE_ID,
    .title       = "Creative Look / 创意外观滤镜",
    .subtitle    = "A7C II · Custom 1-6",
    .on_enter    = cl_page_on_enter,
    .on_leave    = cl_page_on_leave,
    .on_render   = cl_page_render,
    .on_event    = cl_page_on_event,
    .needs_redraw = cl_page_needs_redraw,
    .user        = NULL,
    .controls    = NULL,
};
