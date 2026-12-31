/* Built-in settings page. Row selection and pending choice are independent. */
enum { OV_TRIGGER, OV_FRONT, OV_REAR, OV_WHEEL, OV_LOG, OV_COUNT };
static const char *ov_label(int row)
{
    switch (row) {
    case OV_TRIGGER: return sigma_tr("Trigger",       "呼出方式", "Aufruf");
    case OV_FRONT:   return sigma_tr("Front Dial",    "前拨轮", "Vorderes Rad");
    case OV_REAR:    return sigma_tr("Rear Dial",     "后拨轮", "Hinteres Rad");
    case OV_WHEEL:   return sigma_tr("Control Wheel", "控制转盘", "Steuerrad");
    case OV_LOG:     return sigma_tr("Input Log",     "输入日志", "Eingabeprotokoll");
    default:         return "";
    }
}
static const int ov_dials[OV_COUNT] = {
    [OV_FRONT] = SIGMA_DIAL_ID_FRONT, [OV_REAR] = SIGMA_DIAL_ID_REAR,
    [OV_WHEEL] = SIGMA_DIAL_ID_WHEEL
};
static struct {
    int row, choosing;
} g_ov;

static int overview_count(void *user)
{
    (void)user;
    if (!g_ov.choosing) return OV_COUNT;
    if (g_ov.row == OV_TRIGGER) return SIGMA_TRIG_COUNT;
    if (g_ov.row == OV_LOG) return 2;
    return SIGMA_DIAL_ROLE_COUNT;
}

static int overview_value(int row)
{
    if (row == OV_TRIGGER) return sigma_ui_get_trigger_setting();
    if (row == OV_LOG) return !!g_menu.sniffer_log;
    return sigma_ui_get_dial_role(ov_dials[row]);
}

static const char *overview_name(int row, int value)
{
    if (row == OV_TRIGGER) return trigger_mode_name(value);
    if (row == OV_LOG) return value ? sigma_tr("On", "开启", "Ein") : sigma_tr("Off", "关闭", "Aus");
    return dial_role_name(value);
}

static void overview_activate(int item, void *user)
{
    (void)user;
    if (!g_ov.choosing) {
        g_ov.row = item;
        g_ov.choosing = 1;
        return;
    }
    int row = g_ov.row;
    if (item != overview_value(row)) {
        if (row == OV_TRIGGER) sigma_ui_set_trigger_setting(item);
        else if (row == OV_LOG) g_menu.sniffer_log = item;
        else sigma_ui_set_dial_role(ov_dials[row], item);
    }
    g_ov.choosing = 0;
}

static int overview_back(void *user)
{
    (void)user;
    int consumed = g_ov.choosing;
    g_ov.choosing = 0;
    return consumed;
}

static void overview_on_enter(void *user)
{
    (void)user;
    g_ov.choosing = 0;
}

enum { OV_X = L_VP_X + 12, OV_W = L_VP_W - 24, OV_TOP = L_VP_Y + 12,
       OV_H = (SIGMA_FB_H - OV_TOP - 54 - 10) / SIGMA_TRIG_COUNT };

static int overview_list_y(void)
{
    return OV_TOP + (g_ov.choosing ? 54 : 0);
}

static int overview_initial(void *user)
{
    (void)user;
    return g_ov.choosing ? overview_value(g_ov.row) : g_ov.row;
}

static int overview_bounds(int i, SigmaUiRect *r, void *user)
{
    (void)user;
    *r = (SigmaUiRect){OV_X, overview_list_y() + i * OV_H, OV_W, OV_H};
    return 1;
}

static void overview_on_render(const SigmaUiDrawCtx *ctx, const SigmaUiDrawOps *draw, void *user)
{
    (void)user;
    (void)draw;
    uint32_t *fb = ctx->fb;
    int w = ctx->fb_w, h = ctx->fb_h;
    int picker = g_ov.choosing;
    int current = picker ? overview_value(g_ov.row) : -1;
    int count = overview_count(NULL);
    int top = overview_list_y();
    if (picker) {
        sigma_argb_draw_chevron_left(fb, w, h, OV_X + 8, OV_TOP + 23, COL_ACCENT);
        sigma_argb_draw_text_aa(fb, w, h, OV_X + 30, OV_TOP + 31,
                                ov_label(g_ov.row), &g_sigma_font_24, 0, COL_TEXT_BRIGHT);
    }
    sigma_argb_fill_rect(fb, w, h, OV_X, top, OV_W, count * OV_H, COL_SIDEBAR_BG);
    for (int i = 0; i < count; ++i) {
        int y = top + i * OV_H;
        if (i)
            sigma_argb_fill_rect(fb, w, h, OV_X + 16, y, OV_W - 32, 1, COL_LINE);
        const char *label = picker ? overview_name(g_ov.row, i) : ov_label(i);
        sigma_argb_draw_text_aa(fb, w, h, OV_X + 16, y + OV_H/2 + 8, label, &g_sigma_font_24,
                                0, COL_TEXT_BRIGHT);
        if (picker && i != current) continue;
        const char *val = picker ? sigma_tr("Current", "当前", "Aktuell") : overview_name(i, overview_value(i));
        int vw = sigma_text_width_aa(val, &g_sigma_font_24, 0);
        sigma_argb_draw_text_aa(fb, w, h, OV_X + OV_W - (picker ? 16 : 36) - vw,
                                y + OV_H/2 + 8, val, &g_sigma_font_24, 0, picker ? COL_GOOD : COL_ACCENT);
        if (!picker)
            sigma_argb_draw_chevron_right(fb, w, h, OV_X + OV_W - 14, y + OV_H / 2, COL_TEXT_SUB);
    }
}

static int overview_can_expand(int index, void *user)
{
    (void)index;
    (void)user;
    return !g_ov.choosing;
}

static const SigmaUiControls overview_controls = {
    .count = overview_count, .bounds = overview_bounds, .initial = overview_initial,
    .activate = overview_activate, .back = overview_back, .can_expand = overview_can_expand,
};

static const SigmaUiPageV2 k_overview_page = {
    .struct_size = sizeof(SigmaUiPageV2),
    .controls = &overview_controls,
    .id = "pilot_overview",
    .title = "System Settings",
    .on_enter = overview_on_enter,
    .on_render = overview_on_render,
};
