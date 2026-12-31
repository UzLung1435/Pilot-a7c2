/* SigmaUI full-screen Live UI page for the Screen Colour module.
 *
 * Included at the end of pilot_screen_color.c.  The quick-menu side uses the
 * ordinary Pilot UI registry; this page mirrors all six settings with
 * keyboard / dial / touch controls plus a live status and Q7 gain bars.
 */
enum {
    SC_ROW_ENABLE = 0, SC_ROW_TEMP, SC_ROW_PROFILE, SC_ROW_TINT,
    SC_ROW_CONTRAST, SC_ROW_MID, SC_ROW_COUNT = 6
};

enum { SC_PAGE_X = SIGMA_CONTENT_X + 12, SC_PAGE_W = SIGMA_CONTENT_W - 24,
       SC_PAGE_TOP = 112, SC_PAGE_ROW_H = 50 };

static int g_sc_page_row;
static unsigned g_sc_page_epoch;

static const char *const *sc_fine_choices(int row, size_t *count)
{
    int zh = (pilot_ui_get_language() == PILOT_UI_LANG_ZH);
    switch (row) {
    case SC_ROW_TEMP:
        *count = SC_TEMP_COUNT;
        return zh ? SC_TEMP_LABELS_ZH : SC_TEMP_LABELS_EN;
    case SC_ROW_PROFILE:
        *count = SC_PROFILE_COUNT;
        return zh ? SC_PROFILE_LABELS_ZH : SC_PROFILE_LABELS_EN;
    case SC_ROW_TINT:
        *count = SC_TINT_COUNT;
        return zh ? SC_TINT_LABELS_ZH : SC_TINT_LABELS_EN;
    case SC_ROW_CONTRAST:
        *count = SC_CONTRAST_COUNT;
        return zh ? SC_CONTRAST_LABELS_ZH : SC_CONTRAST_LABELS_EN;
    case SC_ROW_MID:
        *count = SC_MID_COUNT;
        return zh ? SC_MID_LABELS_ZH : SC_MID_LABELS_EN;
    default:
        *count = 0u;
        return NULL;
    }
}

static int sc_field_for_row(int row)
{
    static const int map[SC_ROW_COUNT] = {
        SC_FIELD_ENABLED, SC_FIELD_TEMP, SC_FIELD_PROFILE, SC_FIELD_TINT,
        SC_FIELD_CONTRAST, SC_FIELD_MID
    };
    return (row >= 0 && row < SC_ROW_COUNT) ? map[row] : -1;
}

static int sc_row_value(int row, struct sc_config snap)
{
    switch (row) {
    case SC_ROW_ENABLE:   return snap.enabled;
    case SC_ROW_TEMP:     return snap.temp;
    case SC_ROW_PROFILE:  return snap.profile;
    case SC_ROW_TINT:     return snap.tint;
    case SC_ROW_CONTRAST: return snap.contrast;
    case SC_ROW_MID:      return snap.mid;
    default: return 0;
    }
}

static int sc_page_count(void *user)
{
    (void)user;
    return SC_ROW_COUNT;
}

static int sc_page_bounds(int index, SigmaUiRect *rect, void *user)
{
    (void)user;
    if (!rect || index < 0 || index >= SC_ROW_COUNT)
        return 0;
    *rect = (SigmaUiRect){ SC_PAGE_X, SC_PAGE_TOP + index * SC_PAGE_ROW_H,
                           SC_PAGE_W, SC_PAGE_ROW_H - 4 };
    return 1;
}

static int sc_page_initial(void *user)
{
    (void)user;
    return g_sc_page_row;
}

static void sc_page_activate(int index, void *user)
{
    (void)user;
    struct sc_config snap = sc_snapshot();
    g_sc_page_row = index;
    size_t count = 0u;
    int field = sc_field_for_row(index);
    if (field < 0)
        return;
    if (field == SC_FIELD_ENABLED) {
        sc_set_field(field, !snap.enabled);
        return;
    }
    (void)sc_fine_choices(index, &count);
    if (count > 0u)
        sc_set_field(field, (sc_row_value(index, snap) + 1) % (int)count);
}

static int sc_page_back(void *user)
{
    (void)user;
    return 0;
}

static int sc_page_can_expand(int index, void *user)
{
    (void)user;
    return index >= 0 && index < SC_ROW_COUNT;
}

static const SigmaUiControls k_sc_page_controls = {
    .count      = sc_page_count,
    .bounds     = sc_page_bounds,
    .initial    = sc_page_initial,
    .activate   = sc_page_activate,
    .back       = sc_page_back,
    .can_expand = sc_page_can_expand,
};

static int sc_page_needs_redraw(void *user)
{
    (void)user;
    unsigned epoch;
    pthread_mutex_lock(&g_lock);
    epoch = g_epoch;
    pthread_mutex_unlock(&g_lock);
    if (epoch == g_sc_page_epoch)
        return 0;
    g_sc_page_epoch = epoch;
    return 1;
}

static void sc_page_on_enter(void *user)
{
    (void)user;
    g_sc_page_row = SC_ROW_TEMP;
}

static void sc_page_render(const SigmaUiDrawCtx *ctx, const SigmaUiDrawOps *draw,
                           void *user)
{
    (void)user;
    if (!ctx || !ctx->fb || !draw || !draw->fill_rect || !draw->draw_text)
        return;

    const ScStrings *ui = sc_str(pilot_ui_get_language_code());
    struct sc_config snap = sc_snapshot();
    int cp_status, installed;
    pthread_mutex_lock(&g_lock);
    cp_status = g_cp_status;
    installed = g_engine_installed;
    pthread_mutex_unlock(&g_lock);

    size_t idx = SC_FINE_INDEX((size_t)snap.profile, (size_t)snap.tint,
                               (size_t)snap.contrast, (size_t)snap.mid);
    const uint8_t *cfg = k_sc_fine_cfg[idx];
    char line[128];

    draw->fill_rect(ctx, ctx->x, ctx->y, ctx->w, ctx->h, 0xFF14171Cu);
    snprintf(line, sizeof(line), "%s  |  %s", ui->title,
             installed ? ui->status_engine : ui->status_stock);
    draw->draw_text(ctx, SC_PAGE_X, 70, line, SIGMA_UI_FONT_24, 0xE8EDF4u);
    if (cp_status < 0)
        snprintf(line, sizeof(line), "CP: %d", cp_status);
    else
        snprintf(line, sizeof(line), ui->status_fmt, cfg[0], cfg[1], cfg[2]);
    draw->draw_text(ctx, SC_PAGE_X, 94, line, SIGMA_UI_FONT_18, 0x9AA6B4u);

    const char *labels[SC_ROW_COUNT] = {
        ui->row_enable, ui->row_temp, ui->row_profile, ui->row_tint,
        ui->row_contrast, ui->row_mid
    };
    const char *on = (pilot_ui_get_language() == PILOT_UI_LANG_ZH) ? "开" : "On";
    const char *off = (pilot_ui_get_language() == PILOT_UI_LANG_ZH) ? "关" : "Off";

    for (int i = 0; i < SC_ROW_COUNT; ++i) {
        int y = SC_PAGE_TOP + i * SC_PAGE_ROW_H;
        size_t count = 0u;
        const char *const *choices = sc_fine_choices(i, &count);
        int value = sc_row_value(i, snap);
        const char *text = (i == SC_ROW_ENABLE)
            ? (value ? on : off)
            : (choices && count > 0u && value >= 0 && (size_t)value < count
               ? choices[value] : "?");
        draw->fill_rect(ctx, SC_PAGE_X, y, SC_PAGE_W, SC_PAGE_ROW_H - 4,
                        i == g_sc_page_row ? 0xFF26334Bu : 0xFF1C222Cu);
        draw->draw_text(ctx, SC_PAGE_X + 14, y + 20, labels[i],
                        SIGMA_UI_FONT_18, 0xC9D3E0u);
        draw->draw_text(ctx, SC_PAGE_X + 14, y + 40, text,
                        SIGMA_UI_FONT_18, 0xFFFFFFu);
        draw->fill_rect(ctx, SC_PAGE_X, y + SC_PAGE_ROW_H - 4, SC_PAGE_W, 1,
                        0xFF35404Fu);
    }

    /* Q7 gain bars: R, G, B visual of the composed white point (cfg byte0..2 = R,G,B). */
    const uint8_t q7[3] = { cfg[0], cfg[1], cfg[2] }; /* R, G, B */
    const uint32_t rgb[3] = { 0xFFFF5A5Au, 0xFF5ADB7Au, 0xFF5A8CFFu };
    for (int i = 0; i < 3; ++i) {
        int w = (int)((unsigned)q7[i] * (SC_PAGE_W - 120u) / 128u);
        if (w < 2) w = 2;
        if (w > SC_PAGE_W - 120) w = SC_PAGE_W - 120;
        draw->fill_rect(ctx, SC_PAGE_X + 60, 468 + i * 9, w, 7, rgb[i]);
    }
}

static const SigmaUiPageV2 k_sc_live_page = {
    .struct_size = sizeof(SigmaUiPageV2),
    .id          = "screen_color",
    .title       = "Screen Colour / 屏幕色彩",
    .subtitle    = "A7C II · LCD",
    .on_enter    = sc_page_on_enter,
    .on_leave    = NULL,
    .on_render   = sc_page_render,
    .on_event    = NULL, /* SigmaUiControls routes keys, dials and touch */
    .needs_redraw = sc_page_needs_redraw,
    .user        = NULL,
    .controls    = &k_sc_page_controls,
};
