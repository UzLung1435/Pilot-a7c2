/*
 * Host-side test for the A7C II Live Menu backend.
 *
 * Includes pilot_menu_ui_a7c2_live.c directly so the state machine, manifest
 * parser, localization resolver and view builder can be driven without a
 * camera, without appFw and without the AArch64 toolchain:
 *
 *   cc -std=c11 -Wall -Wextra -Werror -DPILOT_MODEL_A7C2 \
 *      -I ../../patch -I .. -o test_live_menu test_live_menu.c -lpthread -ldl
 *   ./test_live_menu
 */
#include "../pilot_menu_ui_a7c2_live.c"

#include <assert.h>

static int g_change_calls;
static PilotUiOption *g_last_changed;
static int g_user_hits;

static void on_change_cb(PilotUiOption *opt, void *user)
{
    ++g_change_calls;
    g_last_changed = opt;
    if (user)
        (*(int *)user)++;
}

static const char *const k_modes[] = { "STD", "HIGH", "LOW" };

static PilotUiOption g_sub2_opts[] = {
    {
        .label = "DEEP LEAF",
        .kind = PILOT_UI_OPT_BOOL,
        .value = 0,
        .on_change = on_change_cb,
    },
};

static PilotUiOption g_sub_opts[] = {
    {
        .label = "SUB BOOL",
        .kind = PILOT_UI_OPT_BOOL,
        .value = 1,
        .on_change = on_change_cb,
    },
    {
        .label = "SUB MODE",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 0,
        .choices = k_modes,
        .choice_count = 3,
        .on_change = on_change_cb,
    },
    {
        .label = "DEEPER",
        .kind = PILOT_UI_OPT_SUBMENU,
        .value = 0,
        .sub_options = g_sub2_opts,
        .sub_count = 1,
    },
};

static PilotUiOption g_a_opts[] = {
    {
        .label = "FEATURE_FALLBACK",
        .kind = PILOT_UI_OPT_BOOL,
        .value = 0,
        .on_change = on_change_cb,
        .user = &g_user_hits,
    },
    {
        .label = "MODE_FALLBACK",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 1,
        .choices = k_modes,
        .choice_count = 3,
        .on_change = on_change_cb,
    },
    {
        .label = "RESET_FALLBACK",
        .kind = PILOT_UI_OPT_ACTION,
        .value = 0,
        .action_text = "APPLY",
        .on_change = on_change_cb,
    },
    {
        .label = "ADVANCED_FALLBACK",
        .kind = PILOT_UI_OPT_SUBMENU,
        .value = 0,
        .sub_options = g_sub_opts,
        .sub_count = 3,
    },
};

static const PilotUiOptionText k_en_sub[] = {
    { .label = "SUB BOOL" },
    { .label = "SUB MODE", .choices = k_modes },
    { .label = "DEEPER" },
};

static const PilotUiOptionText k_en_items[] = {
    { .label = "FEATURE" },
    { .label = "MODE", .choices = k_modes },
    { .label = "RESET", .action_text = "APPLY" },
    { .label = "ADVANCED", .sub_texts = k_en_sub, .sub_text_count = 3 },
};

static const PilotUiOptionText k_zh_items[] = {
    { .label = "功能" },
    { .label = "模式", .choices = k_modes },
    { .label = "重置", .action_text = "应用" },
    { .label = "高级设置", .sub_texts = k_en_sub, .sub_text_count = 3 },
};

static const PilotUiLangTexts k_langs[] = {
    { .language = "en", .items = k_en_items, .item_count = 4 },
    { .language = "zh", .items = k_zh_items, .item_count = 4 },
};

static PilotUiMenuSpec g_a_spec = {
    .struct_size = sizeof(g_a_spec),
    .options = g_a_opts,
    .option_count = 4,
    .langs = k_langs,
    .lang_count = 2,
};

static int g_b_user;
static PilotUiOption g_b_opts[] = {
    {
        .label = "B SWITCH",
        .kind = PILOT_UI_OPT_BOOL,
        .value = 0,
        .on_change = on_change_cb,
        .user = &g_b_user,
    },
};

/* Manifest write recorder. */
static char g_written[4096];
static int g_write_calls;
static int g_write_result = 1;
static char g_written_path[96];

static int write_recorder(const char *path, const char *data, size_t len)
{
    ++g_write_calls;
    assert(len < sizeof(g_written));
    memcpy(g_written, data, len);
    g_written[len] = '\0';
    snprintf(g_written_path, sizeof(g_written_path), "%s", path);
    return g_write_result;
}

/* key_status original recorder (used by the hook tests). */
static int g_orig_key_calls;
static uint32_t g_orig_last_key;
static uint32_t g_orig_last_status;
static uint32_t g_orig_seen[16];

static uint8_t fake_orig_key(void *self, uint32_t key, uint32_t *ev)
{
    (void)self;
    if (g_orig_key_calls < 16)
        g_orig_seen[g_orig_key_calls] = ev ? ev[2] : 0xFFFFFFFFu;
    ++g_orig_key_calls;
    g_orig_last_key = key;
    g_orig_last_status = ev ? ev[2] : 0xFFFFFFFFu;
    return 0;
}

static int g_dispatch_calls;
static uint32_t g_dispatch_a4[16];
static uint32_t g_dispatch_status[16];

static int64_t fake_dispatch(void *ux, void *ev, uint32_t a3, uint32_t a4)
{
    (void)ux;
    (void)a3;
    if (g_dispatch_calls < 16) {
        g_dispatch_a4[g_dispatch_calls] = a4;
        g_dispatch_status[g_dispatch_calls] =
            ev ? ((const uint32_t *)ev)[2] : 0xFFFFFFFFu;
    }
    ++g_dispatch_calls;
    return 0;
}

static void reset_ui(void)
{
    memset(&g_ui, 0, sizeof(g_ui));
    g_menu_pending = 0;
    g_menu_press_ms = 0;
    memset(g_menu_press_event, 0, sizeof(g_menu_press_event));
    g_last_screen = A7C2_LIVE_MAIN_SCREEN;
}

static void press(uint32_t key)
{
    assert(live_handle_key_locked(key, 1u) == 1);
}

static void setup_world(void)
{
    static const char *manifest =
        "{\"modules\":{\"A.so\":true,\"B.so\":false,\"C.so\":true}}";

    g_live_test_write_hook = write_recorder;
    assert(live_parse_manifest(manifest));
    assert(g_mod_count == 3);
    assert(g_mod_enabled[0] == 1 && g_mod_enabled[1] == 0 &&
           g_mod_enabled[2] == 1);
    assert(pilot_ui_register_menu_v1("A.so", &g_a_spec) == PILOT_STATUS_OK);
    assert(pilot_ui_register_options_v1("B.so", g_b_opts, 1) ==
           PILOT_STATUS_OK);
}

/* ------------------------------------------------------------------ */

static void test_manifest_parsing(void)
{
    printf("test: manifest parsing\n");

    assert(live_parse_manifest("{\"modules\":[\"X.so\",\"Y.so\"]}"));
    assert(g_mod_count == 2);
    assert(g_mod_enabled[0] == 1 && g_mod_enabled[1] == 1);
    assert(strcmp(g_mod_names[0], "X.so") == 0);
    assert(strcmp(g_mod_names[1], "Y.so") == 0);

    assert(live_parse_manifest(
        "{\"modules\":[{\"name\":\"X.so\",\"enabled\":true},"
        "{\"name\":\"Y.so\",\"enabled\":false}]}"));
    assert(g_mod_count == 2);
    assert(g_mod_enabled[0] == 1 && g_mod_enabled[1] == 0);

    assert(live_parse_manifest(
        "{\"modules\":{\"X.so\":true,\"Y.so\":false}}"));
    assert(g_mod_count == 2);
    assert(g_mod_enabled[0] == 1 && g_mod_enabled[1] == 0);

    assert(live_parse_manifest("[\"X.so\"]"));
    assert(g_mod_count == 1 && g_mod_enabled[0] == 1);

    /* malformed / unsafe manifests are rejected, never partially loaded */
    assert(!live_parse_manifest("not json"));
    assert(!live_parse_manifest("{\"modules\":[\"../x.so\"]}"));
    assert(!live_parse_manifest("{\"modules\":[\"X.txt\"]}"));
    assert(g_mod_count == 1); /* unchanged from the last good parse */
    printf("  ok\n");
}

static void test_view_and_localization(void)
{
    LiveView v;
    LiveOptReg *reg;
    LiveText t;
    size_t path[4] = { 0, 0, 0, 0 };

    printf("test: view model, localization and submenu text\n");
    reset_ui();
    g_ui.open = 1;
    live_build_view(&v);
    assert(v.open == 1);
    assert(v.left_total == 4);
    assert(strcmp(v.left[0], "PILOT") == 0);
    /* Left column shows display names without the .so suffix. */
    assert(strcmp(v.left[1], "A") == 0);
    assert(strcmp(v.left[2], "B") == 0);
    assert(strcmp(v.left[3], "C") == 0);
    assert(v.right_is_pilot == 1);
    assert(v.right_cursor == -1);

    g_ui.left_cursor = 1;
    live_build_view(&v);
    assert(v.right_is_pilot == 0);
    assert(strcmp(v.right_title, "A") == 0);
    assert(v.right_total == 5);
    assert(v.rows[0].is_enable_row == 1);
    assert(strcmp(v.rows[0].label, "ENABLED") == 0);
    assert(strcmp(v.rows[0].value, "ON") == 0);
    assert(strcmp(v.rows[1].label, "FEATURE") == 0);
    assert(strcmp(v.rows[1].value, "OFF") == 0);
    assert(strcmp(v.rows[2].label, "MODE") == 0);
    assert(strcmp(v.rows[2].value, "HIGH") == 0);
    assert(strcmp(v.rows[3].label, "RESET") == 0);
    assert(strcmp(v.rows[3].value, "APPLY") == 0);
    assert(strcmp(v.rows[4].label, "ADVANCED") == 0);
    assert(strcmp(v.rows[4].value, ">") == 0);
    assert(v.rows[4].is_submenu == 1);

    /* Module B registered through the non-localized API. */
    g_ui.left_cursor = 2;
    live_build_view(&v);
    assert(v.right_total == 2); /* enable + 1 option */
    assert(strcmp(v.rows[0].value, "OFF") == 0);
    assert(strcmp(v.rows[1].label, "B SWITCH") == 0);

    /* Module C never registered options: only the enable row exists. */
    g_ui.left_cursor = 3;
    live_build_view(&v);
    assert(v.right_total == 1);
    assert(v.rows[0].is_enable_row == 1);
    assert(strcmp(v.rows[0].value, "ON") == 0);

    /* Language is resolved at render time from the registered text tables. */
    reg = live_find_reg("A.so");
    assert(reg && reg->spec == &g_a_spec);
    g_menu_lang = PILOT_UI_LANG_EN;
    t = live_resolve_text(reg, 0, path, 0, &g_a_opts[0]);
    assert(strcmp(t.label, "FEATURE") == 0);
    g_menu_lang = PILOT_UI_LANG_ZH;
    t = live_resolve_text(reg, 0, path, 0, &g_a_opts[0]);
    assert(strcmp(t.label, "功能") == 0);
    assert(strcmp(pilot_ui_get_language_code_v1(), "zh") == 0);
    t = live_resolve_text(reg, 0, path, 1, &g_a_opts[1]);
    assert(strcmp(t.label, "模式") == 0);
    assert(t.choices == k_modes);
    g_menu_lang = PILOT_UI_LANG_EN;
    assert(strcmp(pilot_ui_get_language_code_v1(), "en") == 0);

    /* Nested text tables: depth 1 label for SUB BOOL. */
    path[0] = 3; /* ADVANCED */
    t = live_resolve_text(reg, 1, path, 0, &g_sub_opts[0]);
    assert(t.label && strcmp(t.label, "SUB BOOL") == 0);
    g_menu_lang = PILOT_UI_LANG_ZH;
    t = live_resolve_text(reg, 1, path, 0, &g_sub_opts[0]);
    /* zh has no sub_texts: falls back to the en submenu text table. */
    assert(t.label && strcmp(t.label, "SUB BOOL") == 0);
    g_menu_lang = PILOT_UI_LANG_EN;

    /* UTF-8 text survives the view builder now that native TextSprite draws. */
    g_ui.left_cursor = 1;
    g_ui.depth = 0;
    live_build_view(&v);
    {
        char zh[12];
        live_clean_text(zh, sizeof(zh), "功能", sizeof(zh) - 1u);
        assert(strcmp(zh, "功能") == 0);
    }

    /* Switching to Chinese localizes the menu chrome and module texts. */
    g_menu_lang = PILOT_UI_LANG_ZH;
    live_build_view(&v);
    assert(strcmp(v.rows[0].label, "启用") == 0);
    assert(strcmp(v.rows[0].value, "开") == 0);
    assert(strcmp(v.rows[1].label, "功能") == 0);

    /* The PILOT overview has two rows: LANGUAGE and FONT SIZE. */
    g_menu_lang = PILOT_UI_LANG_EN;
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.open = 1;
    g_ui.left_cursor = 0;
    g_ui.focus = 0;
    live_activate_locked(); /* enter the right pane (LANGUAGE row) */
    assert(g_ui.focus == 1 && g_ui.right_cursor == 0);
    live_build_view(&v);
    assert(v.right_is_pilot == 1 && v.right_cursor == 0 && v.right_total == 2);
    live_activate_locked(); /* toggle EN -> ZH */
    assert(g_menu_lang == PILOT_UI_LANG_ZH);
    assert(strcmp(live_str()->enabled, "启用") == 0);
    live_activate_locked(); /* toggle ZH -> EN */
    assert(g_menu_lang == PILOT_UI_LANG_EN);
    {
        /* Touch: tap the LANGUAGE row of the overview toggles it as well. */
        LiveLayout lay;

        g_screen_w = 640;
        g_screen_h = 480;
        live_layout(640, 480, &lay);
        live_touch_tap_locked(lay.right_x + 10, lay.rows_y + 10);
        assert(g_menu_lang == PILOT_UI_LANG_ZH);
        live_touch_tap_locked(lay.right_x + 10, lay.rows_y + 10);
        assert(g_menu_lang == PILOT_UI_LANG_EN);
    }
    /* FONT SIZE opens a choice popup (NORMAL / LARGE / XL), just like ENUM. */
    g_font_level = 0;
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 1);
    live_activate_locked(); /* open the popup; value not applied yet */
    assert(g_ui.popup == 1 && g_ui.popup_font == 1);
    assert(g_ui.popup_cursor == 0 && g_font_level == 0);
    live_build_view(&v);
    assert(v.popup == 1 && v.popup_total == 3 && v.popup_current == 0);
    assert(strcmp(v.popup_title, "FONT SIZE") == 0);
    assert(strcmp(v.popup_rows[0], "NORMAL") == 0);
    assert(strcmp(v.popup_rows[1], "LARGE") == 0);
    assert(strcmp(v.popup_rows[2], "XL") == 0);
    press(LIVE_KEY_DOWN);
    assert(g_ui.popup_cursor == 1 && g_font_level == 0);
    press(LIVE_KEY_ENTER); /* confirm LARGE */
    assert(g_ui.popup == 0 && g_ui.popup_font == 0 && g_font_level == 1);
    assert(live_ui_scale_pct() == 120);
    assert(live_logical_w() == 533 && live_logical_h() == 400);
    assert(live_right_visible_now() < 10);
    assert(live_left_visible_now() < 12);

    /* Reopen: cursor starts at the current level; ENTER on it just closes. */
    live_activate_locked();
    assert(g_ui.popup == 1 && g_ui.popup_cursor == 1);
    press(LIVE_KEY_ENTER);
    assert(g_ui.popup == 0 && g_font_level == 1);
    live_activate_locked();
    press(LIVE_KEY_DOWN);
    press(LIVE_KEY_ENTER);
    assert(g_font_level == 2);
    assert(live_ui_scale_pct() == 140);
    assert(live_right_visible_now() < 7);
    assert(live_left_visible_now() < 10);

    /* LEFT cancels the font popup without changing the value. */
    live_activate_locked();
    assert(g_ui.popup_cursor == 2);
    press(LIVE_KEY_LEFT);
    assert(g_ui.popup == 0 && g_ui.popup_font == 0 && g_font_level == 2);

    /* Touch: tap the FONT SIZE row to open the popup, then tap XL row. */
    g_font_level = 0;
    g_ui.focus = 1;
    g_ui.right_cursor = 1;
    {
        LiveLayout lay;
        LivePopupLayout pl;
        int px;
        int py;

        live_layout(640, 480, &lay);
        px = lay.right_x + lay.right_w / 2;
        py = lay.rows_y + lay.line_h + lay.line_h / 2;
        live_touch_tap_locked(px, py);
        assert(g_ui.popup == 1 && g_ui.popup_font == 1);
        live_build_view(&v);
        assert(v.popup == 1 && v.popup_total == 3);
        live_popup_layout(&lay, 3, &pl);
        px = pl.x + pl.w / 2;
        py = pl.rows_y + 2 * pl.row_h + pl.row_h / 2;
        live_touch_tap_locked(px, py);
        assert(g_ui.popup == 0 && g_font_level == 2);
    }
    g_font_level = 0;
    printf("  ok\n");
}

static void test_enable_toggle(void)
{
    char needle[64];

    printf("test: enable toggle (manifest write + rollback)\n");
    reset_ui();
    g_ui.open = 1;
    g_ui.left_cursor = 1;
    g_ui.focus = 1;
    g_ui.right_cursor = 0;
    g_write_calls = 0;
    g_write_result = 1;

    live_activate_locked();
    assert(g_mod_enabled[0] == 0);
    assert(g_write_calls == 1);
    assert(strstr(g_written, "\"A.so\": false") != NULL);
    assert(strstr(g_written, "\"B.so\": false") != NULL);
    assert(strstr(g_written, "\"C.so\": true") != NULL);
    assert(strstr(g_written, "\"modules\"") != NULL);
    snprintf(needle, sizeof(needle), "%c:/pilot/modules.json", g_drive_letter);
    assert(strcmp(g_written_path, needle) == 0);

    /* Failure to persist must roll the in-memory state back. */
    g_write_result = 0;
    live_activate_locked();
    assert(g_mod_enabled[0] == 0);
    assert(g_write_calls == 2);

    /* And the next success toggles it back on. */
    g_write_result = 1;
    live_activate_locked();
    assert(g_mod_enabled[0] == 1);
    assert(strstr(g_written, "\"A.so\": true") != NULL);

    /* B is currently disabled in the manifest: toggling is allowed. */
    g_ui.left_cursor = 2;
    g_ui.right_cursor = 0;
    live_activate_locked();
    assert(g_mod_enabled[1] == 1);
    /* Matches upstream menu_ui format_modules_json(): the written manifest is
     * always the pretty object map, even when every module is enabled. */
    assert(strstr(g_written, "\"modules\": {") != NULL);
    assert(strstr(g_written, "\"A.so\": true") != NULL);
    assert(strstr(g_written, "\"B.so\": true") != NULL);
    assert(strstr(g_written, "\"C.so\": true") != NULL);
    assert(strstr(g_written, "\"modules\": [") == NULL);
    printf("  ok\n");
}

static void test_navigation_and_options(void)
{
    LiveView v;

    printf("test: navigation, option kinds and multi-level submenus\n");
    reset_ui();
    g_change_calls = 0;
    g_last_changed = NULL;
    g_user_hits = 0;
    g_b_user = 0;
    g_ui.open = 1;
    live_build_view(&v);
    assert(g_ui.left_cursor == 0 && g_ui.focus == 0);

    press(LIVE_KEY_DOWN);
    assert(g_ui.left_cursor == 1);
    press(LIVE_KEY_DOWN);
    assert(g_ui.left_cursor == 2);
    press(LIVE_KEY_UP);
    assert(g_ui.left_cursor == 1);
    press(LIVE_KEY_UP);
    press(LIVE_KEY_UP);
    assert(g_ui.left_cursor == 0); /* clamped at PILOT */

    press(LIVE_KEY_DOWN); /* A.so */
    press(LIVE_KEY_ENTER);
    assert(g_ui.focus == 1 && g_ui.right_cursor == 0 && g_ui.depth == 0);

    /* BOOL */
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 1);
    live_activate_locked();
    assert(g_a_opts[0].value == 1);
    assert(g_change_calls == 1 && g_last_changed == &g_a_opts[0]);
    assert(g_user_hits == 1);
    live_build_view(&v);
    assert(strcmp(v.rows[1].value, "ON") == 0);
    live_activate_locked();
    assert(g_a_opts[0].value == 0);
    assert(g_user_hits == 2);

    /* ENUM opens a choice popup; the value changes only on confirm. */
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 2);
    assert(g_a_opts[1].value == 1);
    {
        int before = g_change_calls;

        live_activate_locked();
        assert(g_ui.popup == 1 && g_ui.popup_cursor == 1);
        assert(g_a_opts[1].value == 1);
        assert(g_change_calls == before);
        live_build_view(&v);
        assert(v.popup == 1 && v.popup_total == 3 && v.popup_current == 1);
        assert(strcmp(v.popup_title, "MODE") == 0);
        assert(strcmp(v.popup_rows[0], "STD") == 0);
        assert(strcmp(v.popup_rows[1], "HIGH") == 0);
        assert(strcmp(v.popup_rows[2], "LOW") == 0);

        /* UP/DOWN move inside the popup, not in the menu behind it */
        press(LIVE_KEY_DOWN);
        assert(g_ui.popup_cursor == 2 && g_ui.right_cursor == 2);
        live_build_view(&v);
        assert(v.popup_cursor == 2);
        press(LIVE_KEY_UP);
        press(LIVE_KEY_UP);
        assert(g_ui.popup_cursor == 0 && g_a_opts[1].value == 1);

        /* LEFT (cancel) closes without changing the value/calling back */
        press(LIVE_KEY_LEFT);
        assert(g_ui.popup == 0 && g_a_opts[1].value == 1);
        assert(g_change_calls == before);

        /* RIGHT also opens the popup; DOWN + ENTER commits LOW */
        press(LIVE_KEY_RIGHT);
        assert(g_ui.popup == 1 && g_ui.popup_cursor == 1);
        press(LIVE_KEY_DOWN);
        press(LIVE_KEY_ENTER);
        assert(g_ui.popup == 0 && g_a_opts[1].value == 2);
        assert(g_change_calls == before + 1);
        live_build_view(&v);
        assert(v.popup == 0);
        assert(strcmp(v.rows[2].value, "LOW") == 0);

        /* Confirming the current choice closes without an on_change call. */
        live_activate_locked();
        assert(g_ui.popup == 1 && g_ui.popup_cursor == 2);
        press(LIVE_KEY_ENTER);
        assert(g_ui.popup == 0 && g_a_opts[1].value == 2);
        assert(g_change_calls == before + 1);
    }

    /* ACTION increments value, action text stays on screen */
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 3);
    assert(g_a_opts[2].value == 0);
    live_activate_locked();
    assert(g_a_opts[2].value == 1);
    live_build_view(&v);
    assert(strcmp(v.rows[3].value, "APPLY") == 0);
    live_activate_locked();
    assert(g_a_opts[2].value == 2);

    /* SUBMENU push */
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 4);
    live_activate_locked();
    assert(g_ui.depth == 1 && g_ui.right_cursor == 0);
    live_build_view(&v);
    assert(v.right_total == 3);
    assert(strcmp(v.right_title, "ADVANCED") == 0);
    assert(strcmp(v.rows[0].label, "SUB BOOL") == 0);
    assert(strcmp(v.rows[0].value, "ON") == 0);
    assert(strcmp(v.rows[1].label, "SUB MODE") == 0);
    assert(strcmp(v.rows[2].value, ">") == 0);

    /* change a SUBMENU option */
    live_activate_locked();
    assert(g_sub_opts[0].value == 0);
    press(LIVE_KEY_DOWN);
    live_activate_locked();
    assert(g_ui.popup == 1 && g_ui.popup_cursor == 0);
    assert(g_sub_opts[1].value == 0);
    press(LIVE_KEY_DOWN);
    press(LIVE_KEY_ENTER);
    assert(g_ui.popup == 0 && g_sub_opts[1].value == 1);
    live_build_view(&v);
    assert(strcmp(v.rows[1].value, "HIGH") == 0);

    /* second-level SUBMENU */
    press(LIVE_KEY_DOWN);
    assert(g_ui.right_cursor == 2);
    live_activate_locked();
    assert(g_ui.depth == 2 && g_ui.right_cursor == 0);
    live_build_view(&v);
    assert(v.right_total == 1);
    assert(strcmp(v.right_title, "DEEPER") == 0);
    assert(strcmp(v.rows[0].label, "DEEP LEAF") == 0);
    live_activate_locked();
    assert(g_sub2_opts[0].value == 1);

    /* LEFT pops one level and restores the parent cursor */
    press(LIVE_KEY_LEFT);
    assert(g_ui.depth == 1 && g_ui.right_cursor == 2);
    press(LIVE_KEY_LEFT);
    assert(g_ui.depth == 0 && g_ui.right_cursor == 4 && g_ui.focus == 1);
    live_build_view(&v);
    assert(v.right_total == 5);
    press(LIVE_KEY_LEFT);
    assert(g_ui.focus == 0);
    assert(g_ui.left_cursor == 1);

    /* DELETE acts as back as well */
    press(LIVE_KEY_ENTER);
    assert(g_ui.focus == 1);
    press(LIVE_KEY_DOWN); /* row 1: FEATURE */
    press(LIVE_KEY_ENTER);
    assert(g_a_opts[0].value == 1); /* flipped again */
    press(LIVE_KEY_DOWN);
    press(LIVE_KEY_DOWN);
    press(LIVE_KEY_DOWN); /* ADVANCED */
    press(LIVE_KEY_ENTER);
    assert(g_ui.depth == 1);
    press(LIVE_KEY_DELETE);
    assert(g_ui.depth == 0 && g_ui.right_cursor == 4);
    press(LIVE_KEY_DELETE);
    assert(g_ui.focus == 0);

    /* Moving the left cursor resets the right-page state */
    press(LIVE_KEY_DOWN); /* B.so */
    assert(g_ui.left_cursor == 2 && g_ui.depth == 0 && g_ui.focus == 0);
    press(LIVE_KEY_RIGHT);
    assert(g_ui.focus == 1 && g_ui.right_cursor == 0);
    press(LIVE_KEY_RIGHT);   /* RIGHT also activates: toggles enable */
    assert(g_mod_enabled[1] == 0); /* toggled from 1 back to 0 */
    press(LIVE_KEY_DOWN);
    live_activate_locked();  /* B SWITCH 0 -> 1 */
    assert(g_b_opts[0].value == 1 && g_b_user == 1);

    /* Dial increments move the cursor without changing values */
    reset_ui();
    g_ui.open = 1;
    g_ui.focus = 1;
    g_ui.left_cursor = 1;
    live_handle_key_locked(LIVE_KEY_WHEEL, 24);
    assert(g_ui.right_cursor == 1);
    live_handle_key_locked(LIVE_KEY_WHEEL, (uint32_t)-24);
    assert(g_ui.right_cursor == 0);
    printf("  ok\n");
}

static void test_key_hook_menu(void)
{
    uint32_t ev[8] = { 0 };
    uint32_t ev_rel[8] = { 0 };
    uint64_t hold = LIVE_LONGPRESS_MS + 50u;

    printf("test: MENU long-press / tap replay key hook\n");
    reset_ui();
    g_orig_key_event = fake_orig_key;
    g_ux_dispatch = fake_dispatch;
    g_orig_key_calls = 0;
    g_dispatch_calls = 0;
    g_ui.open = 0;
    g_menu_pending = 0;

    /* A quick tap: press is deferred, release replays press + release. */
    ev[2] = 1u;
    ev_rel[2] = 0u;
    assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev) == 1u);
    assert(g_orig_key_calls == 0 && g_menu_pending == 1);
    assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev_rel) == 1u);
    assert(g_orig_key_calls == 2);
    assert(g_orig_last_key == LIVE_KEY_MENU);
    assert(g_orig_last_status == 0u);
    assert(g_orig_seen[0] == 1u && g_orig_seen[1] == 0u);
    assert(g_menu_pending == 0);
    /* The stock press/release dispatch is replayed as well (App::main). */
    assert(g_dispatch_calls == 2);
    assert(g_dispatch_status[0] == 1u && g_dispatch_status[1] == 0u);
    assert(g_dispatch_a4[0] == 0u && g_dispatch_a4[1] == 0u);

    /* A long hold: the press stays deferred until the worker's poll opens. */
    assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev) == 1u);
    assert(g_ui.open == 0 && g_menu_pending == 1);
    g_menu_press_ms -= hold;
    live_poll_locked();
    assert(g_ui.open == 1);
    {
        int before = g_orig_key_calls;

        assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev_rel) == 1u);
        assert(g_orig_key_calls == before);
        assert(g_menu_pending == 0);
    }

    /* While open: a MENU press closes and is swallowed; release swallowed. */
    assert(g_ui.open == 1);
    assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev) == 1u);
    assert(g_ui.open == 0);
    assert(g_orig_key_calls == 2);
    assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev_rel) == 1u);
    assert(g_orig_key_calls == 2);

    /* While open: navigation keys are consumed, not forwarded. */
    g_ui.open = 1;
    g_ui.focus = 0;
    g_ui.left_cursor = 0;
    assert(live_key_event_hook(NULL, LIVE_KEY_DOWN, ev) == 1u);
    assert(g_ui.left_cursor == 1);
    assert(g_orig_key_calls == 2);
    /* Release of a consumed navigation key is swallowed too. */
    assert(live_key_event_hook(NULL, LIVE_KEY_DOWN, ev_rel) == 1u);
    assert(g_orig_key_calls == 2);
    /* Unrelated keys pass straight through even while the menu is open. */
    assert(live_key_event_hook(NULL, 0x77u, ev) == 0u);
    assert(g_orig_key_calls == 3);
    g_ui.open = 0;

    /* Closed: normal keys pass straight through. */
    assert(live_key_event_hook(NULL, LIVE_KEY_DOWN, ev) == 0u);
    assert(g_orig_key_calls == 4);
    assert(g_dispatch_calls == 2);

    /* Half-press shutter closes the menu, then is forwarded so the camera's
     * normal AF half-press still happens.  Both UIBIZ 0x1d and raw 0x1f1
     * forms are accepted. */
    g_ui.open = 1;
    g_ui.depth = 2;
    g_ui.popup = 1;
    g_ui.popup_font = 1;
    g_ui.popup_cursor = 1;
    {
        int before = g_orig_key_calls;

        assert(live_key_event_hook(NULL, LIVE_KEY_SHUTTER_HALF, ev) == 0u);
        assert(g_ui.open == 0 && g_ui.depth == 0);
        assert(g_ui.popup == 0 && g_ui.popup_font == 0);
        assert(g_orig_key_calls == before + 1);
        assert(g_orig_last_key == LIVE_KEY_SHUTTER_HALF);
        assert(g_orig_last_status == 1u);
        assert(live_key_event_hook(NULL, LIVE_KEY_SHUTTER_HALF, ev_rel) == 0u);
        assert(g_orig_key_calls == before + 2);
    }
    g_ui.open = 1;
    {
        int before = g_orig_key_calls;

        assert(live_key_event_hook(NULL, 0x1f1u, ev) == 0u);
        assert(g_ui.open == 0);
        assert(g_orig_key_calls == before + 1);
        assert(g_orig_last_key == 0x1f1u);
    }

    /* Off Live View the MENU key is always forwarded immediately, even if
     * it is held longer than the long-press threshold. */
    g_last_screen = 0x346u;
    g_menu_pending = 0;
    {
        int before = g_orig_key_calls;

        assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev) == 0u);
        assert(g_orig_key_calls == before + 1);
        assert(g_orig_last_status == 1u);
        g_menu_press_ms -= hold;
        live_poll_locked();
        assert(g_ui.open == 0);
        assert(live_key_event_hook(NULL, LIVE_KEY_MENU, ev_rel) == 0u);
        assert(g_orig_key_calls == before + 2);
    }
    g_last_screen = A7C2_LIVE_MAIN_SCREEN;
    g_orig_key_event = NULL;
    g_ux_dispatch = NULL;

    /* open_screen switching away while open closes the menu */
    reset_ui();
    g_ui.open = 1;
    g_ui.depth = 2;
    {
        int target = 0x346;
        int64_t r = live_open_screen_hook(NULL, &target, NULL, NULL, 0, 0);

        assert(r == 0);
        assert(g_last_screen == 0x346u);
        assert(g_ui.open == 0 && g_ui.depth == 0);
    }
    printf("  ok\n");
}

/* A 12-choice ENUM exercises the popup window scrolling and touch selection. */
static const char *const k_many_choices[] = {
    "C00", "C01", "C02", "C03", "C04", "C05", "C06", "C07",
    "C08", "C09", "C10", "C11",
};

static PilotUiOption g_many_enum_opts[] = {
    {
        .label = "MANY",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 0,
        .choices = k_many_choices,
        .choice_count = 12,
        .on_change = on_change_cb,
    },
};

static void test_enum_popup_scrolling_and_touch(void)
{
    LiveView v;
    LiveLayout ml;
    LivePopupLayout pl;
    int before;
    int x, y;

    printf("test: ENUM popup scrolling and touch selection\n");
    {
        LiveLayout lay;
        LivePopupLayout pp;

        /* The popup stays inside 640x480 for any choice count. */
        live_layout(640, 480, &lay);
        for (int total = 1; total <= 20; ++total) {
            live_popup_layout(&lay, total, &pp);
            assert(pp.x >= 0 && pp.y >= 0);
            assert(pp.x + pp.w <= 640 && pp.y + pp.h <= 480);
            assert(pp.rows_y >= pp.y && pp.hint_y + 24 <= pp.y + pp.h);
        }
    }
    assert(pilot_ui_register_options_v1("C.so", g_many_enum_opts, 1) ==
           PILOT_STATUS_OK);
    reset_ui();
    g_ui.open = 1;
    g_ui.focus = 1;
    g_ui.left_cursor = 3; /* C.so: ENABLED + MANY */
    g_ui.right_cursor = 1;
    live_build_view(&v);
    assert(v.right_total == 2);
    assert(strcmp(v.rows[1].label, "MANY") == 0);

    before = g_change_calls;
    live_activate_locked();
    assert(g_ui.popup == 1 && g_ui.popup_cursor == 0);
    live_build_view(&v);
    assert(v.popup == 1 && v.popup_total == 12 && v.popup_top == 0);
    assert(v.popup_cursor == 0 && v.popup_current == 0);
    assert(strcmp(v.popup_rows[0], "C00") == 0);
    assert(strcmp(v.popup_rows[LIVE_POPUP_VISIBLE - 1], "C07") == 0);

    for (int i = 0; i < 8; ++i)
        press(LIVE_KEY_DOWN);
    assert(g_ui.popup_cursor == 8);
    live_build_view(&v);
    assert(v.popup_top == 1);
    assert(strcmp(v.popup_rows[0], "C01") == 0);
    assert(strcmp(v.popup_rows[LIVE_POPUP_VISIBLE - 1], "C08") == 0);

    /* Touch the 3rd visible row (choice C03) -> commits that choice. */
    live_layout(640, 480, &ml);
    live_popup_layout(&ml, 12, &pl);
    x = pl.x + pl.pad + 5;
    y = pl.rows_y + 2 * pl.row_h + pl.row_h / 2;
    live_touch_tap_locked(x, y);
    assert(g_ui.popup == 0 && g_many_enum_opts[0].value == 3);
    assert(g_change_calls == before + 1);

    /* Reopen and tap outside the popup: cancelled, value unchanged. */
    live_activate_locked();
    assert(g_ui.popup == 1 && g_ui.popup_cursor == 3);
    live_touch_tap_locked(2, 2);
    assert(g_ui.popup == 0 && g_many_enum_opts[0].value == 3);
    assert(g_change_calls == before + 1);

    /* Tapping another row from the scrolled window commits it too. */
    live_activate_locked();
    live_build_view(&v);
    assert(v.popup_top == 0); /* cursor 3 still fits at top == 0 */
    live_popup_layout(&ml, 12, &pl);
    x = pl.x + pl.pad + 5;
    y = pl.rows_y + (LIVE_POPUP_VISIBLE - 1) * pl.row_h + pl.row_h / 2;
    live_touch_tap_locked(x, y);
    assert(g_ui.popup == 0 && g_many_enum_opts[0].value == 7);
    assert(g_change_calls == before + 2);

    /* Restore the no-options state of C for any later test. */
    reset_ui();
    printf("  ok\n");
}

static void test_scrolling_and_limits(void)
{
    LiveView v;

    printf("test: list scrolling windows\n");
    reset_ui();
    g_ui.open = 1;
    /* Fake a larger manifest by direct state (names already validated). */
    for (size_t i = 3; i < LIVE_MAX_MODULES; ++i) {
        snprintf(g_mod_names[i], sizeof(g_mod_names[i]), "M%02zu.so", i);
        g_mod_enabled[i] = 1;
    }
    g_mod_count = LIVE_MAX_MODULES;
    g_ui.left_cursor = 0;
    live_build_view(&v);
    assert(v.left_top == 0 && v.left_total == (int)LIVE_MAX_MODULES + 1);
    assert(strcmp(v.left[0], "PILOT") == 0);
    g_ui.left_cursor = LIVE_MAX_MODULES; /* last module */
    live_build_view(&v);
    assert(v.left_top + LIVE_LEFT_VISIBLE == v.left_total);
    assert(strcmp(v.left[LIVE_LEFT_VISIBLE - 1], "M63") == 0);

    /* Right rows scroll as well (module A has 5 rows at depth 0). */
    g_mod_count = 3;
    g_ui.left_cursor = 1;
    g_ui.right_cursor = 4;
    live_build_view(&v);
    assert(v.right_total == 5);
    assert(v.right_top >= 0 && v.right_top + LIVE_RIGHT_VISIBLE >= 5);
    printf("  ok\n");
}

int main(void)
{
    test_manifest_parsing();
    setup_world();
    test_view_and_localization();
    test_enable_toggle();
    test_navigation_and_options();
    test_key_hook_menu();
    test_enum_popup_scrolling_and_touch();
    test_scrolling_and_limits();
    printf("ALL LIVE MENU HOST CHECKS PASSED\n");
    return 0;
}
