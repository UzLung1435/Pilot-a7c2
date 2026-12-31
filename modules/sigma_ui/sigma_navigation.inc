/* Shared navigation for fullscreen pages and touch feedback for both menus. */
static const SigmaUiControls *page_controls(void)
{
    return g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count
        ? g_live_pages_v2[g_menu.live_idx].controls : NULL;
}

static int contains_point(SigmaUiRect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static int control_rect(int i, SigmaUiRect *r)
{
    const SigmaUiControls *c = page_controls();
    if (!c) return 0;
    void *user = g_live_pages[g_menu.live_idx].user;
    return i >= 0 && i < c->count(user) && c->bounds(i, r, user);
}

static int control_at(int x, int y, SigmaUiRect *out)
{
    const SigmaUiControls *c = page_controls();
    if (!c) return -1;
    void *user = g_live_pages[g_menu.live_idx].user;
    int count = c->count(user);
    for (int i = 0; i < count; ++i) {
        SigmaUiRect r;
        if (c->bounds(i, &r, user) && contains_point(r, x, y)) {
            *out = r;
            return i;
        }
    }
    return -1;
}

static void move_control(int step)
{
    const SigmaUiControls *c = page_controls();
    if (!c) return;
    void *user = g_live_pages[g_menu.live_idx].user;
    int n = c->count(user);
    int i = step ? g_menu.control + step : (c->initial ? c->initial(user) : 0);
    for (int k = 0; k < n; ++k, i += step < 0 ? -1 : 1) {
        SigmaUiRect r;
        int idx = wrap_index(i, 0, n);
        if (c->bounds(idx, &r, user)) {
            g_menu.control = idx;
            return;
        }
    }
    g_menu.control = -1;
}

static void activate_control(int i)
{
    SigmaUiRect r;
    if (!control_rect(i, &r)) return;
    g_menu.live_focus = 1;
    g_menu.control = i;
    const SigmaUiControls *c = page_controls();
    c->activate(i, g_live_pages[g_menu.live_idx].user);
    if (c->initial) move_control(0);
}

static void content_back(void)
{
    const SigmaUiControls *c = page_controls();
    if (c && c->back && c->back(g_live_pages[g_menu.live_idx].user))
        move_control(0);
    else
        g_menu.live_focus = 0;
}

static void switch_live_page(int next_idx);

static int navigate_page(int step, int horizontal, int value, int ok, int back)
{
    if (!g_menu.live_focus) {
        if (step && g_live_page_count)
            switch_live_page(wrap_index(g_menu.live_idx, step, g_live_page_count));
        else if (back || horizontal < 0)
            leave_live_view();
        else if (ok || horizontal > 0 || value) {
            g_menu.live_focus = 1;
            move_control(0);
            if (!page_controls() &&
                g_menu.live_idx >= 0 && g_menu.live_idx < g_live_page_count &&
                g_live_pages_v2[g_menu.live_idx].on_event) {
                SigmaUiEvent sev = {
                    .struct_size = sizeof(SigmaUiEvent),
                    .action      = SIGMA_UI_ACT_RIGHT,
                    .delta       = -1, /* focus entered from left rail */
                };
                (void)g_live_pages_v2[g_menu.live_idx].on_event(
                    &sev, g_live_pages_v2[g_menu.live_idx].user);
            }
        }
        return 1;
    }
    const SigmaUiControls *c = page_controls();
    if (!c) return 0;
    if (back || horizontal < 0) content_back();
    else if ((horizontal > 0 || value) && g_menu.control >= 0 && c->can_expand &&
             c->can_expand(g_menu.control, g_live_pages[g_menu.live_idx].user))
        activate_control(g_menu.control);
    else if (step || value) move_control(step ? step : value);
    else if (ok) activate_control(g_menu.control);
    return 1;
}

static SigmaUiRect row_rect(int x, int w, int top, int height, int row_h, int scroll, int y)
{
    int start = top + (y - top + scroll) / row_h * row_h - scroll;
    int end = start + row_h;
    if (start < top) start = top;
    if (end > top + height) end = top + height;
    return (SigmaUiRect){x, start, w, end - start};
}

static SigmaUiRect pressed_option(int x, int w, int top, int height, int row_h, int scroll, int y)
{
    if (g_menu.pressed_row < 0)
        g_menu.pressed_row = (y - top + scroll) / row_h;
    int start = top + g_menu.pressed_row * row_h - scroll;
    if (start >= top + height || start + row_h <= top) return (SigmaUiRect){0};
    return row_rect(x, w, top, height, row_h, scroll, start);
}

static SigmaUiRect touch_target(int x, int y)
{
    SigmaUiRect r = {0};
    if (g_menu.view == VIEW_LIVE_FULL) {
        if (x < L_RAIL_W) {
            if (y < L_HDR_H) return (SigmaUiRect){0, 0, L_RAIL_W, L_HDR_H};
            if (y >= L_VP_Y && g_menu.first_tab + (y - L_VP_Y) / L_ROW_H < g_live_page_count)
                return row_rect(0, L_RAIL_W, L_VP_Y, L_VP_H, L_ROW_H, 0, y);
        } else {
            (void)control_at(x, y, &r);
        }
        return r;
    }
    switch (g_menu.touch_zone) {
    case ZONE_RAIL:
        if ((y - Q_RAIL_VP_Y + g_menu.rail_scroll_px) / Q_ROW_H < (int)g_menu.mod_count)
            return row_rect(0, Q_RAIL_W, Q_RAIL_VP_Y, Q_RAIL_VP_H, Q_ROW_H, g_menu.rail_scroll_px, y);
        break;
    case ZONE_PICKER:
    case ZONE_PANEL: {
        PilotUiOption *opts = NULL;
        size_t count = 0;
        active_options(&opts, &count, NULL);
        if (g_menu.touch_zone == ZONE_PICKER) {
            int row = g_menu.picker_opt_row;
            if (!opts || row < 0 || (size_t)row >= count) return r;
            int h = picker_viewport_height(picker_choice_count(&opts[row]));
            return pressed_option(P_X, P_W, P_VP_Y, h, P_ROW_H, g_menu.picker_scroll_px, y);
        }
        int desc = opt_desc_height();
        return pressed_option(Q_PANEL_X, Q_PANEL_W, Q_OPT_VP_Y + desc,
                        opt_viewport_height_for(count, desc),
                        Q_OPT_ROW_H, g_menu.opt_scroll_px, y);
    }
    default:
        if (!g_menu.picker_open && x < Q_RAIL_W && y >= Q_LIVE_Y)
            return (SigmaUiRect){0, Q_LIVE_Y, Q_RAIL_W, SIGMA_FB_H - Q_LIVE_Y};
        break;
    }
    return r;
}

static void draw_focus(uint32_t *fb)
{
    SigmaUiRect r;
    int pressed = g_menu.touch_active && !g_menu.touch_dragged && g_menu.pressed.w;
    if (g_menu.touch_active && g_menu.view == VIEW_QUICK_PILOT && g_menu.pressed_row >= 0) {
        r = touch_target(g_menu.touch_down_x, g_menu.touch_down_y);
        pressed = 1;
    } else if (pressed) r = g_menu.pressed;
    else if (g_menu.view != VIEW_LIVE_FULL || !g_menu.live_focus ||
             !control_rect(g_menu.control, &r)) return;
    if (r.w >= 6 && r.h >= 6)
        sigma_argb_stroke_rect(fb, SIGMA_FB_W, SIGMA_FB_H, r.x, r.y, r.w, r.h,
                               pressed ? 3 : 2, pressed ? 0xFF99DDFFu : 0xFF3399DDu);
}
