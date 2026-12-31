#include "../sigma_menu.c"
#include <assert.h>

static int trigger, roles[SIGMA_DIAL_ID_COUNT], writes;
static const char *test_language = "en";
const char *pilot_ui_get_language_code_v1(void) { return test_language; }
int sigma_ui_get_trigger_setting(void) { return trigger; }
void sigma_ui_set_trigger_setting(int v) { trigger = v; ++writes; }
int sigma_ui_get_dial_role(int id) { return roles[id]; }
void sigma_ui_set_dial_role(int id, int v) { roles[id] = v; ++writes; }

int sigma_input_get_trigger(void) { return trigger; }
int sigma_lv_hide_is_installed(void) { return 1; }
void sigma_lv_set_hidden_deferred(int hidden) { (void)hidden; }
void sigma_lv_sync_ui(void) {}
void sigma_lv_set_hidden(int hidden) { (void)hidden; }
static void key(uint32_t code)
{
    SigmaInputEvent ev = {.source = SIGMA_SRC_APP_INPUT, .words = {code, 0, 1}};
    assert(sigma_menu_handle_event(&ev, NULL));
}

static void touch(int phase, int x, int y)
{
    SigmaInputEvent ev = {.source = SIGMA_SRC_TOUCH,
        .words = {phase, x, y}};
    int close = 0;
    handle_touch_event(&ev, &close);
    assert(!close);
}

static void tap(int item)
{
    SigmaUiRect r;
    assert(control_rect(item, &r));
    int x = r.x + 12, y = r.y + 12;
    touch(SIGMA_TOUCH_DOWN, x, y);
    assert(g_menu.pressed.w == r.w);
    touch(SIGMA_TOUCH_UP, x, y);
}

static void test_scrolled_options(void)
{
    static PilotUiOption opts[12];
    g_menu.mod_count = 1;
    g_menu.rail_idx = 0;
    g_menu.pane = 1;
    strcpy(g_menu.mods[0].module_name, "test.so");
    g_menu.mods[0].options = opts;
    g_menu.mods[0].option_count = 12;
    desc_cache[0].epoch = desc_epoch;
    strcpy(desc_cache[0].text, "status");
    g_menu.opt_scroll_px = 93;
    int y = Q_OPT_VP_Y + Q_DESC_H;
    touch(SIGMA_TOUCH_DOWN, Q_PANEL_X + 10, y + 2);
    assert(g_menu.pressed.y == y && g_menu.pressed.h == 35);
    touch(SIGMA_TOUCH_MOVE, Q_PANEL_X + 10, y - 18);
    SigmaUiRect moved = touch_target(Q_PANEL_X + 10, y + 2);
    assert(moved.y == y && moved.h == 15);
    touch(SIGMA_TOUCH_UP, Q_PANEL_X + 10, y - 18);
    assert(g_menu.opt_scroll_px == 113 && !g_menu.picker_open);
    touch(SIGMA_TOUCH_DOWN, Q_PANEL_X + 10, y + 22);
    assert(g_menu.pressed.y == y + 15 && g_menu.pressed.h == Q_OPT_ROW_H);
    g_menu.touch_active = 0;
    g_menu.sub_depth = 1;
    g_menu.sub_opts[0] = opts;
    g_menu.sub_counts[0] = 12;
    g_menu.opt_idx = 0;
    for (int i = 1; i < 12; ++i) {
        key(SIGMA_KEY_DOWN);
        int top = i * Q_OPT_ROW_H - g_menu.opt_scroll_px;
        assert(g_menu.opt_idx == i && top >= 0 && top+Q_OPT_ROW_H <= Q_OPT_VP_MAX_H);
    }
    opts[11].kind = PILOT_UI_OPT_ENUM;
    opts[11].choice_count = 12;
    g_menu.picker_open = 1;
    g_menu.picker_opt_row = 11;
    g_menu.picker_scroll_px = 71;
    touch(SIGMA_TOUCH_DOWN, P_X+5, P_VP_Y+2);
    assert(g_menu.pressed.y == P_VP_Y && g_menu.pressed.h == 45);
    touch(SIGMA_TOUCH_MOVE, P_X+5, P_VP_Y-18);
    moved = touch_target(P_X+5, P_VP_Y+2);
    assert(moved.y == P_VP_Y && moved.h == 25);
    remember_frame(desc_epoch);
    assert(same_quick_page(desc_epoch));
    assert(!same_quick_page(desc_epoch+1));
    g_menu.picker_open = 0;
    assert(!same_quick_page(desc_epoch));
}

int main(void)
{
    sigma_menu_init();
    assert(g_live_page_count == 3);
    test_language = "de";
    assert(!strcmp(live_page_title(&g_live_pages[0]), "SD-Kartentest"));
    assert(!strcmp(live_page_title(&g_live_pages[1]), "Module"));
    assert(!strcmp(live_page_title(&g_live_pages[2]), "Systemeinst."));
    assert(!strcmp(ov_label(OV_LOG), "Eingabeprotokoll"));
    test_language = "zh";
    assert(!strcmp(live_page_title(&g_live_pages[0]), "SD 卡测速"));
    test_language = "en";
    assert(!strcmp(live_page_title(&g_live_pages[0]), "SD Benchmark"));
    g_menu.open = 1;
    roles[SIGMA_DIAL_ID_FRONT] = SIGMA_DIAL_ROLE_VALUE;
    roles[SIGMA_DIAL_ID_REAR] = SIGMA_DIAL_ROLE_NAV;
    touch(SIGMA_TOUCH_DOWN, 18, Q_LIVE_Y + 10);
    assert(g_menu.dirty && g_menu.pressed.w == Q_RAIL_W);
    static uint32_t frame[SIGMA_FB_W * SIGMA_FB_H];
    draw_focus(frame);
    assert(frame[Q_LIVE_Y * SIGMA_FB_W] == 0xFF99DDFFu);
    touch(SIGMA_TOUCH_UP, 18, Q_LIVE_Y + 10);
    assert(g_menu.view == VIEW_LIVE_FULL && !g_menu.live_focus);
    assert(!strcmp(active_live_page()->id, "sd_bench"));
    key(SIGMA_DIAL_REAR);
    assert(!strcmp(active_live_page()->id, "module_mgr"));
    key(SIGMA_DIAL_REAR);
    assert(!strcmp(active_live_page()->id, "pilot_overview"));
    key(SIGMA_DIAL_WHEEL);
    key(SIGMA_KEY_CENTER);
    assert(g_menu.live_focus && g_menu.control == 0);
    navigate_page(-1, 0, 0, 0, 0);
    assert(g_menu.control == 3);
    draw_focus(frame);
    assert(frame[(SIGMA_CONTENT_Y + 368) * SIGMA_FB_W + SIGMA_CONTENT_X + 16] == 0xFF3399DDu);
    key(SIGMA_KEY_LEFT);
    assert(!g_menu.live_focus);
    tap(2);
    assert(g_menu.control == 2);
    SigmaUiRect button;
    assert(control_rect(3, &button));
    touch(SIGMA_TOUCH_DOWN, button.x + 4, button.y + 4);
    touch(SIGMA_TOUCH_MOVE, button.x + 40, button.y + 4);
    touch(SIGMA_TOUCH_UP, button.x + 40, button.y + 4);
    assert(g_menu.control == 2);
    navigate_page(0, 0, 0, 0, 1);
    navigate_page(1, 0, 0, 0, 0);
    navigate_page(1, 0, 0, 0, 0);
    assert(!g_menu.live_focus && page_controls() == &overview_controls);
    key(SIGMA_KEY_RIGHT);
    key(SIGMA_DIAL_FRONT);
    assert(g_ov.choosing);
    key(SIGMA_KEY_MENU);
    assert(!g_ov.choosing && g_menu.live_focus);
    key(SIGMA_KEY_LEFT);
    assert(!g_menu.live_focus);
    roles[SIGMA_DIAL_ID_FRONT] = SIGMA_DIAL_ROLE_NAV;
    for (int row = 0; row < OV_COUNT; ++row) {
        int before = writes;
        tap(row);
        assert(g_ov.choosing && g_menu.control == 0);
        assert(overview_list_y() + overview_count(NULL) * OV_H <= SIGMA_FB_H);
        navigate_page(0, 0, -1, 0, 0);
        assert(g_menu.control == overview_count(NULL) - 1);
        navigate_page(0, 0, 0, 0, 1);
        assert(!g_ov.choosing && !overview_value(row) && writes == before);
        tap(row);
        tap(1);
        assert(!g_ov.choosing && overview_value(row) == 1);
        before = writes;
        navigate_page(0, 0, 0, 1, 0);
        navigate_page(0, 0, 0, 1, 0);
        assert(!g_ov.choosing && writes == before && overview_value(row) == 1);
        navigate_page(0, 1, 0, 0, 0);
        navigate_page(-1, 0, 0, 0, 0);
        assert(overview_value(row) == 1);
        navigate_page(0, 0, 0, 1, 0);
        assert(!overview_value(row));
    }
    navigate_page(0, -1, 0, 0, 0);
    assert(!g_menu.live_focus);
    navigate_page(0, 0, 0, 0, 1);
    assert(g_menu.view == VIEW_QUICK_PILOT);
    SigmaUiPageV2 old = k_overview_page;
    old.struct_size = offsetof(SigmaUiPageV2, controls);
    assert(sigma_ui_register_page_v2(&old));
    assert(!page_controls());
    test_scrolled_options();
    /* Verify desc change for a non-active module does not invalidate the active frame. */
    g_menu.open = 1;
    g_menu.view = VIEW_QUICK_PILOT;
    g_menu.mod_count = 2;
    g_menu.rail_idx = 0;
    strcpy(g_menu.mods[0].module_name, "active.so");
    strcpy(g_menu.mods[1].module_name, "other.so");
    strcpy(desc_cache[0].module_name, "active.so");
    strcpy(desc_cache[1].module_name, "other.so");
    desc_cache[0].epoch = desc_epoch;
    desc_cache[1].epoch = desc_epoch;
    unsigned ep_before = desc_epoch;
    on_registry_desc_changed("other.so", "bg update", 1, NULL);
    assert(desc_epoch == ep_before && desc_cache[1].epoch == 0u && desc_cache[0].epoch == ep_before);
    on_registry_desc_changed("active.so", "fg update", 1, NULL);
    assert(desc_epoch == ep_before + 1u && desc_cache[0].epoch == 0u);
    /* Verify exact fast ARGB -> RGBA4444 conversion matches reference rounding. */
    uint32_t sample_argb[256];
    uint16_t sample_rgba[256];
    for (int i = 0; i < 256; ++i)
        sample_argb[i] = ((uint32_t)i << 24) | ((uint32_t)(255 - i) << 16) |
                         ((uint32_t)((i * 3) & 255) << 8) | (uint32_t)i;
    sigma_argb_to_rgba4444(sample_argb, sample_rgba, 256, 1);
    for (int i = 0; i < 256; ++i) {
        uint32_t c = sample_argb[i];
        uint32_t a4 = (((c >> 24) & 0xFFu) * 15u + 127u) / 255u;
        uint16_t exp = a4 == 0u ? 0u : (uint16_t)(
            (((((c >> 16) & 0xFFu) * 15u + 127u) / 255u) << 12) |
            (((((c >>  8) & 0xFFu) * 15u + 127u) / 255u) << 8) |
            ((((c         & 0xFFu) * 15u + 127u) / 255u) << 4) | a4);
        assert(sample_rgba[i] == exp);
    }
    puts("navigation, scrolled options, desc isolation, fast convert, touch, SD, overview, V2 compatibility OK");
}
