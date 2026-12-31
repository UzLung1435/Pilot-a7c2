#define PILOT_MENU_DEBUG_FILL 1
#include "../pilot_menu_ui.c"
#include <assert.h>
#include <stdlib.h>
#include <sys/mman.h>

static uint32_t test_group = PILOT_GROUP_ID;
static uint32_t test_row, test_item, test_index;
static unsigned test_focus_commits, test_enters, test_detail_factories;
static int test_patch_failure;
static uint8_t test_ctrl[0x1D000] __attribute__((aligned(16)));
static uintptr_t test_vtable[VIEW_VTABLE_SLOTS];
static uint8_t test_ok_node[0x38] __attribute__((aligned(16)));

static uint32_t *get_group(void) { return &test_group; }
static uint32_t *get_row(void) { return &test_row; }
static uint32_t *get_item(void) { return &test_item; }
static uint32_t get_index(void *cursor)
{
    assert(cursor == test_ctrl + APPFW_293_CURSOR_OBJ_OFF);
    return test_index;
}
static void focus_item(void *cursor, uint32_t item)
{
    assert(cursor == test_ctrl + APPFW_293_CURSOR_OBJ_OFF);
    assert(item >= PILOT_ITEM_ID_BASE && item < PILOT_ITEM_ID_BASE + 4u);
    test_index = 12u + item - PILOT_ITEM_ID_BASE;
    test_item = item;
    ++test_focus_commits;
}
static void native_enter(void *ctrl, const uint32_t *source)
{
    assert(ctrl == test_ctrl && source);
    ++test_enters;
    /* Reproduce native reactivation replacing the global item before view
     * creation; callers must restore through the cursor after this call. */
    test_item = PILOT_ITEM_ID_BASE;
    test_index = 12;
}

static void install_function(uintptr_t offset, void (*function)(void))
{
    uint8_t *destination = (uint8_t *)(g_appfw_base + offset);
    uintptr_t address = (uintptr_t)function;
#if defined(__x86_64__)
    destination[0] = 0x48; destination[1] = 0xB8; /* movabs rax, address */
    memcpy(destination + 2, &address, 8);
    destination[10] = 0xFF; destination[11] = 0xE0; /* jmp rax */
#else
#error Run this host harness with an x86_64 compiler.
#endif
}

static PilotStatus test_log(const char *message)
{
    puts(message);
    return PILOT_STATUS_OK;
}
static PilotStatus test_patch(uintptr_t address, const void *expected,
                              const void *replacement, size_t size)
{
    if (test_patch_failure)
        return PILOT_STATUS_CONFLICT;
    assert(memcmp((void *)address, expected, size) == 0);
    memcpy((void *)address, replacement, size);
    return PILOT_STATUS_OK;
}
static unsigned test_orig_1c3_confirms;
static unsigned test_1c3_view_updates;
static char test_last_toggle_str[64];
static char test_last_action_str[64];
static char test_last_status_str[160];
static char test_last_slot1_str[512];
static int test_toggle_sprite_dummy;
static int test_action_sprite_dummy;
static int test_status_sprite_dummy;
static int test_slot1_sprite_dummy;
static uint8_t test_1c3_view[0x980];
static char test_written_path[128];
static char test_written_json[8192];
static size_t test_written_len;
static int test_fsys_fail_write;
static int test_fsys_flushed;
static int test_fsys_handle_dummy;
static int64_t fake_size = 1024;
static int test_manifest_read_error;
int Fsys_Seek(void *handle, int64_t offset, int whence, int64_t *size)
{
    assert(handle == &test_fsys_handle_dummy && !offset && whence == SEEK_END);
    *size = fake_size;
    return 0;
}
int Fsys_Read(void *handle, void *buf, size_t len)
{
    (void)handle; (void)buf; (void)len;
    return -1;
}

__attribute__((visibility("default")))
int Fsys_Open(const char *path, void **handle_out, int flags)
{
    if (flags == 1 && (strstr(path, ".so") || test_manifest_read_error)) {
        *handle_out = &test_fsys_handle_dummy;
        return 0;
    }
    if (test_fsys_fail_write || flags != 0xE)
        return -1;
    snprintf(test_written_path, sizeof(test_written_path), "%s", path ? path : "");
    test_written_len = 0;
    test_written_json[0] = '\0';
    test_fsys_flushed = 0;
    *handle_out = &test_fsys_handle_dummy;
    return 0;
}

__attribute__((visibility("default")))
int Fsys_Write(void *handle, const void *buf, size_t len)
{
    if (handle != &test_fsys_handle_dummy || test_written_len + len >= sizeof(test_written_json))
        return -1;
    memcpy(test_written_json + test_written_len, buf, len);
    test_written_len += len;
    test_written_json[test_written_len] = '\0';
    return (int)len;
}

__attribute__((visibility("default")))
int Fsys_Flush(void *handle)
{
    if (handle != &test_fsys_handle_dummy)
        return -1;
    test_fsys_flushed = 1;
    return 0;
}

__attribute__((visibility("default")))
int Fsys_Close(void *handle)
{
    return (handle == &test_fsys_handle_dummy) ? 0 : -1;
}

static uint32_t fake_orig_1c3_confirm(void *ctrl, void *ev)
{
    (void)ctrl; (void)ev;
    ++test_orig_1c3_confirms;
    return 1u;
}
static void fake_orig_1c3_view_update(void *view, uint32_t flag)
{
    (void)view; (void)flag;
    ++test_1c3_view_updates;
}
static void fake_set_string_cstr(void *sprite, const char *str)
{
    if (sprite == &test_toggle_sprite_dummy)
        snprintf(test_last_toggle_str, sizeof(test_last_toggle_str), "%s", str ? str : "");
    else if (sprite == &test_action_sprite_dummy)
        snprintf(test_last_action_str, sizeof(test_last_action_str), "%s", str ? str : "");
    else if (sprite == &test_status_sprite_dummy)
        snprintf(test_last_status_str, sizeof(test_last_status_str), "%s", str ? str : "");
    else if (sprite == &test_slot1_sprite_dummy)
        snprintf(test_last_slot1_str, sizeof(test_last_slot1_str), "%s", str ? str : "");
}

static int picker_controller;
static uint32_t picker_choice;

static const uint32_t *fake_picker_focused(void)
{
    return &picker_choice;
}

static void fake_picker_close(void *ctrl)
{
    assert(ctrl == &picker_controller);
    const uint32_t source = PILOT_OPT_SCREEN_ID;
    pilot_293_ctrl_enter_hook(test_ctrl, &source);
    pilot_293_view_update_hook(g_active_293_view, 1u);
}

static unsigned test_opt_callbacks;
static void test_opt_on_change(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    ++test_opt_callbacks;
}

static unsigned test_lang_cb_calls;
static char test_last_lang_code[16];
static int test_last_lang_id = -1;
static void *test_last_lang_user;
static void test_on_lang_change(const char *lang_code, int lang_id, void *user)
{
    ++test_lang_cb_calls;
    snprintf(test_last_lang_code, sizeof(test_last_lang_code), "%s",
             lang_code ? lang_code : "");
    test_last_lang_id = lang_id;
    test_last_lang_user = user;
}

static unsigned test_293_ctrl_factories;
static uint32_t test_293_ctrl_desc_count;
static void *fake_orig_ctrl_factory_293(void *buf, void *a1, void *a2, void *a3, uint32_t a4)
{
    (void)buf; (void)a1; (void)a2; (void)a3; (void)a4;
    ++test_293_ctrl_factories;
    test_293_ctrl_desc_count = *(const uint32_t *)(g_desc + 0x50ull);
    *(uintptr_t **)test_ctrl = test_vtable;
    return test_ctrl;
}

static void *detail_factory(void *buf, void *a1, void *a2, void *a3, uint32_t a4)
{
    (void)buf; (void)a1; (void)a2; (void)a3; (void)a4;
    ++test_detail_factories;
    uintptr_t table = *(uintptr_t *)(g_appfw_base + APPFW_GOT_CTRL_ITEMS_1C3);
    assert(table == (uintptr_t)g_ctrl_items_1c3);
    assert(*(uintptr_t *)(table + 7u * APPFW_CTRL_ITEM_SIZE) ==
           *(uintptr_t *)g_ctrl_items_1c3_stock);
    return test_ctrl;
}

static unsigned banner_fonts, banner_positions, banner_clips, banner_strings;

static void banner_font(void *sprite, uint32_t *ids, uint8_t count)
{
    assert(sprite && count == 2 && ids[0] == PILOT_LV_TEXT_FONT_RID);
    ++banner_fonts;
}

static void banner_pos(void *sprite, const float *xy)
{
    assert(sprite && xy[0] == 16.f && xy[1] == 404.f);
    ++banner_positions;
}

static void banner_clip(void *sprite, float w, float h)
{
    assert(sprite && w > 0.f && w <= 608.f && h == 36.f);
    ++banner_clips;
}

static void banner_string(void *sprite, const char *text)
{
    assert(sprite && text == g_lv_render_probe->text);
    ++banner_strings;
}

static void test_lv_banner(void)
{
    const char *messages[] = {"加载: (14/14)", "Cine EI 已开启", "Pilot Ready"};
    g_lv_set_text_font = banner_font;
    lv_sprite_pos = banner_pos;
    lv_sprite_clip = banner_clip;
    g_orig_set_string_cstr = banner_string;
    for (unsigned i = 0; i < 3; ++i) {
        const char *text = messages[i];
        struct lv_text_render_probe probe = {
            text, NULL, 0, lv_text_has_non_ascii(text), lv_banner_width(text)
        };
        g_lv_render_probe = &probe;
        pilot_lv_set_string_cstr_hook(&probe, text);
        assert(probe.sprite == &probe && probe.calls == 1);
        assert(banner_fonts == (i == 2));
        assert(banner_positions == i + 1 && banner_clips == i + 1 && banner_strings == i + 1);
        g_lv_render_probe = NULL;
    }
    g_lv_set_text_font = NULL;
    lv_sprite_pos = NULL;
    lv_sprite_clip = NULL;
    g_orig_set_string_cstr = NULL;
}

int main(void)
{
    test_lv_banner();
    void *mapping = mmap(NULL, 0x5000000, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mapping != MAP_FAILED);
    g_appfw_base = (uintptr_t)mapping;
    install_function(APPFW_GET_CUR_GROUP_OFF, (void (*)(void))get_group);
    install_function(APPFW_GET_SEL_ROW_OFF, (void (*)(void))get_row);
    install_function(APPFW_GET_CUR_ITEM_OFF, (void (*)(void))get_item);
    install_function(APPFW_CURSOR_GET_INDEX_OFF, (void (*)(void))get_index);
    install_function(APPFW_CURSOR_FOCUS_ITEM_OFF, (void (*)(void))focus_item);
    install_function(APPFW_293_ON_ENTER_OFF, (void (*)(void))native_enter);
    static const PilotLogApi log_api = {.print = test_log};
    static const PilotApi api = {.log = &log_api, .memory_patch = test_patch};
    g_api = &api;
    test_vtable[2] = g_appfw_base + APPFW_293_ON_ENTER_OFF;
    *(uintptr_t **)test_ctrl = test_vtable;
    assert(pilot_attach_list_lifecycle(test_ctrl));
    pilot_ctrl_enter_fn enter = (pilot_ctrl_enter_fn)(*(uintptr_t **)test_ctrl)[2];
    uint32_t source = PILOT_DETAIL_SCREEN_ID;

    /* Repeated returns through the SAME controller: no factory is called. */
    for (unsigned repeat = 0; repeat < 5; ++repeat) {
        test_row = test_item = PILOT_ITEM_ID_BASE + 2u;
        test_index = 14;
        pilot_save_list_return(test_ctrl, test_item);
        test_row = test_item = 8u; /* detail page changes shared parameters */
        enter(test_ctrl, &source);
        assert(test_row == PILOT_ITEM_ID_BASE + 2u);
        assert(test_item == PILOT_ITEM_ID_BASE + 2u);
        assert(test_index == 14u && !g_return_list_pending);
    }
    assert(test_focus_commits == 5u && test_enters == 5u);

    /* Recreated controller also receives the lifecycle hook. */
    pilot_save_list_return(test_ctrl, PILOT_ITEM_ID_BASE + 1u);
    *(uintptr_t **)test_ctrl = test_vtable;
    assert(pilot_attach_list_lifecycle(test_ctrl));
    enter(test_ctrl, &source);
    assert(test_item == PILOT_ITEM_ID_BASE + 1u && test_index == 13u);

    /* Foreign groups and ordinary list entry retain native behavior. */
    test_group = 0x3BC;
    enter(test_ctrl, &source);
    assert(test_focus_commits == 6u);
    test_group = PILOT_GROUP_ID;
    pilot_clear_list_return();
    source = 0x292;
    enter(test_ctrl, &source);
    assert(test_focus_commits == 6u && test_index == 12u);

    /* Validate the live native tree walker and reject silent patch failure. */
    *(uintptr_t *)g_layout_1c3_stock = 0x8344360u;
    *(uintptr_t *)(g_layout_1c3_stock + 7u * APPFW_LAYOUT_ITEM_SIZE) = 0x8343DB0u;
    *(uintptr_t *)(g_layout_1c3_stock + 12u * APPFW_LAYOUT_ITEM_SIZE) = 0x8343B90u;
    *(uintptr_t *)g_ctrl_items_1c3_stock = 0x8344360u;
    *(uintptr_t *)(g_ctrl_items_1c3_stock + 7u * APPFW_CTRL_ITEM_SIZE) = 0x8343DB0u;
    bind_detail_page_to_layout(&g_pilot_version_page);
    /* Display types survive hiding; the controller alone loses Update. */
    assert(*(uintptr_t *)(g_layout_1c3 + 7u * APPFW_LAYOUT_ITEM_SIZE) == 0x8343DB0u);
    assert(*(uintptr_t *)(g_layout_1c3 + 12u * APPFW_LAYOUT_ITEM_SIZE) == 0x8343B90u);
    assert(*(uintptr_t *)(g_ctrl_items_1c3 + 7u * APPFW_CTRL_ITEM_SIZE) == 0x8344360u);
    uint8_t *cursor = test_ctrl + APPFW_293_CURSOR_OBJ_OFF;
    *(uintptr_t *)(cursor + 0x18u) = (uintptr_t)test_ok_node;
    *(uint64_t *)(cursor + 0x30u) = 1;
    *(uint32_t *)(test_ok_node + 0x20u) = 8u;
    assert(pilot_detail_focus_mask(test_ctrl) == (1u << 8u));
    *(uint32_t *)(test_ok_node + 0x20u) = 7u;
    assert(pilot_detail_focus_mask(test_ctrl) == (1u << 7u));
    *(uint32_t *)(test_ok_node + 0x20u) = 8u;
    g_orig_ctrl_factory_1c3 = detail_factory;
    g_orig_ctrl_items_1c3 = 0x12345678u;
    *(uintptr_t *)(g_appfw_base + APPFW_GOT_CTRL_ITEMS_1C3) = g_orig_ctrl_items_1c3;
    test_item = PILOT_ITEM_ID_BASE;
    assert(pilot_1c3_ctrl_factory_hook(NULL, NULL, NULL, NULL, 0) == test_ctrl);
    assert(test_detail_factories == 1u);
    assert(*(uintptr_t *)(g_appfw_base + APPFW_GOT_CTRL_ITEMS_1C3) ==
           g_orig_ctrl_items_1c3);
    test_patch_failure = 1;
    assert(pilot_1c3_ctrl_factory_hook(NULL, NULL, NULL, NULL, 0) == NULL);
    assert(test_detail_factories == 1u);

    /* Validate module [_ON]/[OFF] labels, description, and detail toggle shell. */
    test_patch_failure = 0;
    g_mods_loaded = 0;
    g_menu_lang = PILOT_LANG_ZH;
    parse_modules_json("{\"modules\":{\"pilot_menu_ui.so\":true,\"pilot_6k.so\":false}}");
    assert(g_mod_count == 2u && g_mod_enabled[0] == 1 && g_mod_enabled[1] == 0);
    snprintf(g_mod_titles[0], sizeof(g_mod_titles[0]), "Menu UI");
    snprintf(g_mod_titles[1], sizeof(g_mod_titles[1]), "6K Mode");
    snprintf(g_mod_desc_bufs[0], sizeof(g_mod_desc_bufs[0]), "Pilot menu");
    snprintf(g_mod_desc_bufs[1], sizeof(g_mod_desc_bufs[1]), "6K oversample");
    g_mods_loaded = 1;
    const PilotUiPage *root = build_root_page(NULL);
    assert(root->component_count == 3u);
    assert(strcmp(root->components[1].label, "Menu UI") == 0);
    assert(strcmp(root->components[1].value, "开") == 0);
    assert(strcmp(root->components[2].label, "6K Mode") == 0);
    assert(strcmp(root->components[2].value, "关") == 0);

    bind_detail_page_to_layout(&g_modules_detail_pages[1]);
    assert(g_detail_has_toggle == 1 && g_detail_module_index == 1);
    assert(*(uintptr_t *)(g_ctrl_items_1c3 + 7u * APPFW_CTRL_ITEM_SIZE) == 0x8343DB0u);
    assert(*(int32_t *)(g_layout_1c3 + 7u * APPFW_LAYOUT_ITEM_SIZE + 0x24u) == 288);
    assert(*(int32_t *)(g_ctrl_items_1c3 + 7u * APPFW_CTRL_ITEM_SIZE + 0x10u) == 288);
    assert(*(uint32_t *)(g_layout_1c3 + 12u * APPFW_LAYOUT_ITEM_SIZE + 0x34u) ==
           PILOT_RID_DETAIL_TOGGLE);

    g_pilot_detail_active = 1;
    g_active_1c3_view = test_1c3_view;
    g_orig_1c3_confirm = fake_orig_1c3_confirm;
    g_orig_view_update_1c3 = fake_orig_1c3_view_update;
    g_orig_set_string_cstr = fake_set_string_cstr;
    pilot_set_string_rid_hook(&test_toggle_sprite_dummy, PILOT_RID_DETAIL_TOGGLE);
    pilot_set_string_rid_hook(&test_status_sprite_dummy, PILOT_RID_SLOT_BASE);
    assert(strcmp(test_last_toggle_str, "模块开关: [OFF]") == 0);

    test_index = 7u;
    assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
    assert(test_orig_1c3_confirms == 0u);
    assert(g_mod_enabled[1] == 1);
    assert(test_fsys_flushed == 1);
    assert(strcmp(test_written_path, "A:/pilot/modules.json") == 0);
    assert(strstr(test_written_json, "\"pilot_menu_ui.so\": true") != NULL);
    assert(strstr(test_written_json, "\"pilot_6k.so\": true") != NULL);
    assert(strcmp(test_last_toggle_str, "模块开关: [_ON]") == 0);
    assert(strcmp(g_root_components[2].value, "开") == 0);
    assert(test_1c3_view_updates == 1u);

    /* Write failure must revert in-memory toggle state. */
    test_fsys_fail_write = 1;
    assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
    assert(g_mod_enabled[1] == 1);
    test_fsys_fail_write = 0;

    test_index = 8u;
    assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
    assert(test_orig_1c3_confirms == 1u);

    /* Validate UTF-8 visual-width truncation for list labels. */
    char trunc_buf[80];
    format_list_label_truncated(trunc_buf, sizeof(trunc_buf), "[_ON] ", "3k_opengate", 20u);
    assert(strcmp(trunc_buf, "[_ON] 3k_opengate") == 0);
    format_list_label_truncated(trunc_buf, sizeof(trunc_buf), "[OFF] ", "hs6k30_6k_ddrcd_ippp_extra", 20u);
    assert(strcmp(trunc_buf, "[OFF] hs6k30_6k_ddrcd_ip..") == 0);
    format_list_label_truncated(trunc_buf, sizeof(trunc_buf), "[_ON] ", "超级长中文模块名称测试溢出", 20u);
    assert(strcmp(trunc_buf, "[_ON] 超级长中文模块名称..") == 0);

    /* Validate per-module native 0x293 option sublist. */
    static const char *const test_modes[] = {"3:2", "16:9", "4:3"};
    static PilotUiOption test_opts[3] = {
        {.label = "Test Toggle", .kind = PILOT_UI_OPT_BOOL, .value = 0, .on_change = test_opt_on_change},
        {.label = "Aspect Mode", .kind = PILOT_UI_OPT_ENUM, .value = 0, .choices = test_modes, .choice_count = 3, .on_change = test_opt_on_change},
        {.label = "Ping Action", .kind = PILOT_UI_OPT_ACTION, .value = 0, .action_text = "Run", .on_change = test_opt_on_change},
    };
    assert(pilot_ui_register_options_v1("pilot_6k.so", test_opts, 3u) == PILOT_STATUS_OK);
    root = build_root_page(NULL);
    assert(root->components[2].target_page == &g_mod_opt_pages[1]);

    g_pending_list_page = &g_mod_opt_pages[1];
    pilot_apply_pending_list_page();
    assert(g_active_page == &g_mod_opt_pages[1] && g_page_stack_depth == 1);
    assert(g_active_page->component_count == 4u);
    assert(strcmp(g_list_strings[0], "Test Toggle") == 0);
    assert(strcmp(g_list_val_strings[0], "关") == 0);
    assert(strcmp(g_list_strings[1], "Aspect Mode") == 0);
    assert(strcmp(g_list_val_strings[1], "3:2") == 0);
    assert(strcmp(g_list_strings[2], "Ping Action") == 0);
    assert(strcmp(g_list_val_strings[2], "Run (0)") == 0);
    assert(strcmp(g_list_strings[3], "模块信息与开关") == 0);
    assert(strcmp(g_list_val_strings[3], "开") == 0);

    pilot_set_string_rid_hook(&test_slot1_sprite_dummy, PILOT_RID_LIST_VAL_BASE + 0u);
    assert(pilot_handle_opt_list_click(test_ctrl, 0u) == 1);
    assert(test_opts[0].value == 1 && test_opt_callbacks == 1u);
    assert(strcmp(test_last_slot1_str, "开") == 0);

    pilot_set_string_rid_hook(&test_slot1_sprite_dummy, PILOT_RID_LIST_VAL_BASE + 1u);
    assert(pilot_handle_opt_list_click(test_ctrl, 1u) == 1);
    assert(test_opts[1].value == 1 && test_opt_callbacks == 2u);
    assert(strcmp(test_last_slot1_str, "16:9") == 0);

    pilot_set_string_rid_hook(&test_slot1_sprite_dummy, PILOT_RID_LIST_VAL_BASE + 2u);
    assert(pilot_handle_opt_list_click(test_ctrl, 2u) == 1);
    assert(test_opts[2].value == 1 && test_opt_callbacks == 3u);
    assert(strcmp(test_last_slot1_str, "Run (1)") == 0);

    /* 模块信息与开关 falls through (returns 0) so generic_open opens 0x1C3. */
    assert(pilot_handle_opt_list_click(test_ctrl, 3u) == 0);

    /* Validate 0x2A7 native option picker descriptor & selection callback. */
    pilot_2a7_prepare_choices("Aspect Mode", test_modes, 3u, 1u);
    assert(pilot_acc_get_group_desc_hook(NULL, PILOT_OPT_GROUP_ID) == g_opt_setting_desc);
    assert(*(uint32_t *)(g_opt_setting_desc + 0x40ull) == 3u);
    assert(pilot_acc_get_setting_val_hook(NULL, PILOT_OPT_GROUP_ID) == 1u);
    assert(pilot_acc_is_row_visible_hook(NULL, PILOT_OPT_CHOICE_KEY_BASE + 2u) == 1u);
    assert(pilot_acc_is_row_visible_hook(NULL, PILOT_OPT_CHOICE_KEY_BASE + 3u) == 0u);
    assert(pilot_acc_item_to_group_hook(NULL, PILOT_OPT_CHOICE_KEY_BASE + 2u) == PILOT_OPT_GROUP_ID);
    g_pilot_2a7_mod_idx = 1u;
    g_pilot_2a7_row_idx = 1u;
    pilot_2a7_apply_selection(2u); /* choose "4:3" */
    assert(test_opts[1].value == 2 && test_opt_callbacks == 4u);
    assert(strcmp(g_list_val_strings[1], "4:3") == 0);

    /* Confirm both language choices with the actual picker hook and a reused
     * list controller. The original list remains open and keeps its focus. */
    assert(pilot_ui_register_menu_v1("pilot_menu_ui.so", &k_menu_ui_spec) == PILOT_STATUS_OK);
    parse_modules_json("{\"modules\":{\"pilot_menu_ui.so\":true,\"pilot_canvas.so\":true,"
                       "\"pilot_desqueeze.so\":true,\"pilot_live_nd.so\":true,"
                       "\"pilot_en_only.so\":true}}");
    static const char *const options_en[] = {"Off", "On"};
    static PilotUiOption canvas_option = {
        .label = "Focus Distance", .kind = PILOT_UI_OPT_ENUM,
        .value = 1, .choices = options_en, .choice_count = 2,
    };
    assert(pilot_ui_register_options_v1("pilot_canvas.so", &canvas_option, 1u) == PILOT_STATUS_OK);
    static const char *const options_zh[] = {"16:9 (常规)", "3:2 (OpenGate)"};
    static PilotUiOption desqueeze_option = {
        .label = "画幅基准", .kind = PILOT_UI_OPT_ENUM,
        .value = 0, .choices = options_zh, .choice_count = 2,
    };
    assert(pilot_ui_register_options_v1("pilot_desqueeze.so", &desqueeze_option, 1u) ==
           PILOT_STATUS_OK);

    /* Generic multi-language registration (including nested submenu & callback) */
    static const char *const lnd_en_modes[] = {"Tripod ND", "Handheld ND"};
    static const char *const lnd_zh_modes[] = {"三脚架 ND", "手持防抖 ND"};
    static PilotUiOption lnd_sub_opts[1] = {
        {.kind = PILOT_UI_OPT_ACTION, .value = 3},
    };
    static PilotUiOption lnd_opts[2] = {
        {.kind = PILOT_UI_OPT_ENUM, .value = 1, .choice_count = 2},
        {.kind = PILOT_UI_OPT_SUBMENU, .sub_options = lnd_sub_opts, .sub_count = 1},
    };
    static const PilotUiOptionText lnd_sub_en[1] = {
        {.label = "Reset", .action_text = "Run"},
    };
    static const PilotUiOptionText lnd_sub_zh[1] = {
        {.label = "重置", .action_text = "执行"},
    };
    static const PilotUiOptionText lnd_en_items[2] = {
        {.label = "Blend Mode", .choices = lnd_en_modes},
        {.label = "Advanced", .sub_texts = lnd_sub_en, .sub_text_count = 1},
    };
    static const PilotUiOptionText lnd_zh_items[2] = {
        {.label = "合成模式", .choices = lnd_zh_modes},
        {.label = "高级设置", .sub_texts = lnd_sub_zh, .sub_text_count = 1},
    };
    static const PilotUiLangTexts lnd_langs[2] = {
        {.language = "en", .items = lnd_en_items, .item_count = 2},
        {.language = "zh", .items = lnd_zh_items, .item_count = 2},
    };
    static int lang_user_tag = 42;
    const PilotUiMenuSpec lnd_spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = lnd_opts,
        .option_count = 2,
        .langs = lnd_langs,
        .lang_count = 2,
        .on_lang_change = test_on_lang_change,
        .lang_user = &lang_user_tag,
    };
    test_lang_cb_calls = 0u;
    assert(pilot_ui_register_menu_v1("pilot_live_nd.so", &lnd_spec) == PILOT_STATUS_OK);
    assert(test_lang_cb_calls == 1u && test_last_lang_user == &lang_user_tag);

    /* Module providing only "en" falls back cleanly when active language is "zh". */
    static PilotUiOption en_only_opts[1] = {
        {.kind = PILOT_UI_OPT_BOOL, .value = 1},
    };
    static const PilotUiOptionText en_only_items[1] = {
        {.label = "English Only"},
    };
    static const PilotUiLangTexts en_only_langs[1] = {
        {.language = "en", .items = en_only_items, .item_count = 1},
    };
    const PilotUiMenuSpec en_only_spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = en_only_opts,
        .option_count = 1,
        .langs = en_only_langs,
        .lang_count = 1,
    };
    assert(pilot_ui_register_menu_v1("pilot_en_only.so", &en_only_spec) == PILOT_STATUS_OK);

    build_root_page(NULL);
    g_pending_list_page = &g_mod_opt_pages[0];
    pilot_apply_pending_list_page();
    g_active_293_view = test_ctrl;
    g_in_pilot_293 = 1;
    g_pilot_detail_active = 0;
    install_function(APPFW_2A7_GET_FOCUSED_OFF, (void (*)(void))fake_picker_focused);
    install_function(APPFW_2A7_CLOSE_OFF, (void (*)(void))fake_picker_close);
    pilot_set_string_rid_hook(&test_action_sprite_dummy, PILOT_RID_LIST_ITEM_BASE);
    pilot_set_string_rid_hook(&test_slot1_sprite_dummy, PILOT_RID_LIST_VAL_BASE);
    const PilotMenuLang sequence[] = {PILOT_LANG_EN, PILOT_LANG_ZH, PILOT_LANG_DE, PILOT_LANG_ZH};
    for (unsigned i = 0; i < sizeof(sequence) / sizeof(sequence[0]); ++i) {
        PilotMenuLang target = sequence[i];
        int zh = target == PILOT_LANG_ZH;
        int de = target == PILOT_LANG_DE;
        char expected_config[16];
        snprintf(expected_config, sizeof(expected_config), "lang=%s\n", k_pilot_lang_codes[target]);
        pilot_save_list_return(test_ctrl, PILOT_ITEM_ID_BASE);
        g_pilot_2a7_mod_idx = 0u;
        g_pilot_2a7_row_idx = 0u;
        g_pilot_2a7_active = 1;
        test_item = PILOT_OPT_GROUP_ID;
        picker_choice = PILOT_OPT_CHOICE_KEY_BASE + target;
        assert(pilot_2a7_confirm_hook(&picker_controller, NULL) == 1u);
        assert(g_menu_lang == target && !g_lang_list_dirty && !g_lang_sprites_dirty);
        assert(strcmp(pilot_ui_get_language_code_v1(), k_pilot_lang_codes[target]) == 0);
        assert(test_lang_cb_calls == 2u + i);
        assert(strcmp(test_last_lang_code, k_pilot_lang_codes[target]) == 0);
        assert(test_last_lang_id == (int)target);
        assert(g_active_page == &g_mod_opt_pages[0] && test_item == PILOT_ITEM_ID_BASE);
        assert(strcmp(test_last_action_str, pilot_menu_get_strings(target)->lang_option_label) == 0);
        assert(strcmp(test_last_slot1_str, k_pilot_lang_names[target]) == 0);
        assert(strcmp(test_written_json, expected_config) == 0);
        const PilotUiPage *canvas = build_module_opt_list_page((void *)(uintptr_t)1);
        assert(strcmp(canvas->components[0].label, de ? "Fokusentfernung" : zh ? "对焦距离" : "Focus Distance") == 0);
        assert(strcmp(canvas->components[0].value, de ? "Ein" : zh ? "开启" : "On") == 0);
        assert(strcmp(canvas_option.label, "Focus Distance") == 0 && canvas_option.choices == options_en);
        const PilotUiPage *desqueeze = build_module_opt_list_page((void *)(uintptr_t)2);
        assert(strcmp(desqueeze->components[0].label, de ? "Ausgangsformat" : zh ? "画幅基准" : "Aspect Base") == 0);
        assert(strcmp(desqueeze->components[0].value, zh ? "16:9 (常规)" : "16:9 (Normal)") == 0);
        assert(strcmp(desqueeze_option.label, "画幅基准") == 0 && desqueeze_option.choices == options_zh);
        const PilotUiPage *live_nd = build_module_opt_list_page((void *)(uintptr_t)3);
        assert(strcmp(live_nd->components[0].label, zh ? "合成模式" : "Blend Mode") == 0);
        assert(strcmp(live_nd->components[0].value, zh ? "手持防抖 ND" : "Handheld ND") == 0);
        assert(strcmp(live_nd->components[1].label, zh ? "高级设置" : "Advanced") == 0);
        assert(lnd_opts[0].label == NULL && lnd_opts[0].choices == NULL);
        g_opt_sub_mod_idx = 3u;
        g_opt_sub_row_path[0] = 1u;
        g_opt_sub_opts[0] = lnd_sub_opts;
        g_opt_sub_counts[0] = 1u;
        g_opt_sub_titles[0] = live_nd->components[1].label;
        g_opt_sub_depth = 1;
        const PilotUiPage *live_nd_sub = build_module_opt_list_page((void *)(uintptr_t)3);
        assert(strcmp(live_nd_sub->components[0].label, zh ? "重置" : "Reset") == 0);
        assert(strcmp(live_nd_sub->components[0].value, zh ? "执行 (3)" : "Run (3)") == 0);
        g_opt_sub_depth = 0;
        const PilotUiPage *en_only = build_module_opt_list_page((void *)(uintptr_t)4);
        assert(strcmp(en_only->components[0].label, "English Only") == 0);
    }

    /* Validate inline v1-fallback helper for new modules running on older MenuUI. */
    pilot_ui_apply_lang_texts_fallback(lnd_opts, 2u, lnd_zh_items, 2u, 0);
    assert(strcmp(lnd_opts[0].label, "合成模式") == 0 && lnd_opts[0].choices == lnd_zh_modes);
    assert(strcmp(lnd_opts[1].label, "高级设置") == 0);
    assert(strcmp(lnd_sub_opts[0].label, "重置") == 0 && strcmp(lnd_sub_opts[0].action_text, "执行") == 0);

    /* Validate 16-slot pagination (5 pages for 64 mods), debug fill toggle,
     * active-cap guard, 64-byte filename preservation, and LV exact match. */
    {
        char big_json[8192];
        size_t pos = 0;

        /* 13 modules + Debug Fill OFF -> 1 page (14 rows); Debug Fill ON -> 5 pages (64 total: 13 real + Debug Mod 01..51) */
        pos = (size_t)snprintf(big_json, sizeof(big_json), "{\"modules\":{");
        for (int i = 0; i < 13; ++i)
            pos += (size_t)snprintf(big_json + pos, sizeof(big_json) - pos,
                                    "\"mod_%02d.so\":true%s", i, i < 12 ? "," : "");
        snprintf(big_json + pos, sizeof(big_json) - pos, "}}");
        assert(parse_modules_json(big_json) == 1 && g_mod_count == 13u);
        g_mods_loaded = 1;
        g_debug_fill_enabled = 0;
        g_root_page_index = 0u;
        const PilotUiPage *p13 = build_root_page(NULL);
        assert(g_root_page_count == 1u && p13->component_count == 14u);

        g_menu_ui_options[1].value = 1;
        on_debug_fill_changed(&g_menu_ui_options[1], NULL);
        assert(g_debug_fill_enabled == 1);
        const PilotUiPage *p13_dbg0 = build_root_page(NULL);
        assert(g_root_page_count == 5u && p13_dbg0->component_count == 16u);
        assert(g_mod_count == 13u); /* dummy rows must not alter real catalog */
        assert(g_root_row_kinds[13] == PILOT_ROOT_ROW_MODULE && g_root_row_mod_idx[13] == 12);
        assert(g_root_row_kinds[14] == PILOT_ROOT_ROW_DEBUG_DUMMY);
        assert(strcmp(p13_dbg0->components[14].label, "Debug Mod 01") == 0);
        assert(g_root_row_kinds[15] == PILOT_ROOT_ROW_NEXT_PAGE);

        g_root_page_index = 4u; /* last page (page 5/5): prev + 8 dummies (44..51) */
        const PilotUiPage *p13_dbg4 = build_root_page(NULL);
        assert(p13_dbg4->component_count == 9u);
        assert(g_root_row_kinds[0] == PILOT_ROOT_ROW_PREV_PAGE);
        assert(strcmp(p13_dbg4->components[8].label, "Debug Mod 51") == 0);
        assert(p13_dbg4->components[8].target_page == &g_debug_dummy_page);

        g_menu_ui_options[1].value = 0;
        on_debug_fill_changed(&g_menu_ui_options[1], NULL);
        assert(g_debug_fill_enabled == 0);

        /* 64 modules (32 enabled + 32 disabled) -> 5 pages; 64-byte filename preserved */
        char long_name[65];
        memset(long_name, 'a', 61);
        memcpy(long_name + 61, ".so", 4);
        assert(strlen(long_name) == 64u);
        pos = (size_t)snprintf(big_json, sizeof(big_json), "{\"modules\":{\"%s\":true,", long_name);
        for (int i = 1; i < 64; ++i)
            pos += (size_t)snprintf(big_json + pos, sizeof(big_json) - pos,
                                    "\"mod_%02d.so\":%s%s", i,
                                    i < 32 ? "true" : "false",
                                    i < 63 ? "," : "");
        snprintf(big_json + pos, sizeof(big_json) - pos, "}}");
        assert(parse_modules_json(big_json) == 1 && g_mod_count == 64u);
        assert(strcmp(g_mod_names[0], long_name) == 0);
        g_root_page_index = 2u;
        const PilotUiPage *p64_2 = build_root_page(NULL);
        assert(g_root_page_count == 5u && p64_2->component_count == 16u);
        assert(g_root_row_kinds[0] == PILOT_ROOT_ROW_PREV_PAGE);
        assert(g_root_row_kinds[1] == PILOT_ROOT_ROW_MODULE && g_root_row_mod_idx[1] == 28);
        assert(g_root_row_kinds[15] == PILOT_ROOT_ROW_NEXT_PAGE);
        assert(strcmp(g_menu_title_paged, "Pilot (3/5)") == 0);

        /* Toggling 33rd module ON must be blocked (active limit = 32) */
        g_active_page = &g_pilot_root_page;
        g_detail_has_toggle = 1;
        g_detail_module_index = 32;
        g_pilot_detail_active = 1;
        test_index = 7u;
        test_written_len = 0;
        assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
        assert(g_mod_enabled[32] == 0 && test_written_len == 0u);

        /* Toggling an enabled module on page 3 (row 1 = mod_28) OFF writes all 64 modules */
        g_detail_module_index = 28;
        assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
        assert(g_mod_enabled[28] == 0 && test_written_len > 0u);
        assert(strstr(test_written_json, "\"mod_63.so\": false") != NULL);
        assert(strcmp(g_root_components[1].value, ui_str()->toggle_off) == 0);

        /* 33 enabled modules rejected; 65 catalog modules rejected */
        pos = (size_t)snprintf(big_json, sizeof(big_json), "{\"modules\":{");
        for (int i = 0; i < 33; ++i)
            pos += (size_t)snprintf(big_json + pos, sizeof(big_json) - pos,
                                    "\"e_%02d.so\":true%s", i, i < 32 ? "," : "");
        snprintf(big_json + pos, sizeof(big_json) - pos, "}}");
        assert(parse_modules_json(big_json) == 0);

        pos = (size_t)snprintf(big_json, sizeof(big_json), "{\"modules\":{");
        for (int i = 0; i < 65; ++i)
            pos += (size_t)snprintf(big_json + pos, sizeof(big_json) - pos,
                                    "\"c_%02d.so\":false%s", i, i < 64 ? "," : "");
        snprintf(big_json + pos, sizeof(big_json) - pos, "}}");
        assert(parse_modules_json(big_json) == 0);

        /* Invalid manifest blocks writeback */
        g_manifest_valid = 0;
        assert(write_modules_json_fsys() == 0);
        g_manifest_valid = 1;

        /* LV exact filename match prevents prefix/substring false positives */
        assert(lv_path_matches_module_name("/tmp_wbshd/pilot/modules/pilot_a.so", "pilot_a.so") == 1);
        assert(lv_path_matches_module_name("/tmp_wbshd/pilot/modules/pilot_ab.so", "pilot_a.so") == 0);
        assert(lv_path_matches_module_name("/tmp_wbshd/pilot/modules/my_pilot_a.so", "pilot_a.so") == 0);

        /* Re-entering Pilot 0x293 from main menu 0x292 after backing out from
         * a later page (e.g. 5/5 with 9 items) must reset g_root_page_index
         * BEFORE g_orig_ctrl_factory_293 builds the controller focus tree, so
         * controller item count and page-0 view (16 items) stay in sync. */
        g_root_page_index = 4u;
        g_pending_list_page = NULL;
        g_return_list_pending = 0;
        g_orig_ctrl_factory_293 = fake_orig_ctrl_factory_293;
        test_293_ctrl_factories = 0u;
        test_293_ctrl_desc_count = 0u;
        assert(pilot_293_ctrl_factory_hook(NULL, NULL, NULL, NULL, 0) == test_ctrl);
        assert(test_293_ctrl_factories == 1u);
        assert(g_root_page_index == 0u);
        assert(test_293_ctrl_desc_count == 16u);
        assert(g_active_page == &g_pilot_root_page && g_active_page->component_count == 16u);
        source = 0x292u;
        enter(test_ctrl, &source);
        assert(g_root_page_index == 0u);
        assert(g_active_page == &g_pilot_root_page && g_active_page->component_count == 16u);
    }

    assert(parse_modules_json("{\"modules\":{\"a.so\":true,\"b.so\":true,\"c.so\":true,\"d.so\":false,\"e.so\":false}}"));
    fake_size = 2 * 1024 * 1024;
    assert(module_budget_allows_enable(3));
    g_mod_enabled[3] = 1;
    assert(!module_budget_allows_enable(4));
    g_detail_module_index = 4;
    test_written_len = 0;
    assert(pilot_1c3_confirm_hook(test_ctrl, NULL) == 1u);
    assert(!g_mod_enabled[4] && !test_written_len);
    g_mods_loaded = 0;
    build_root_page(NULL);
    assert(!g_manifest_valid && !g_mod_count && !write_modules_json_fsys());
    assert(!test_written_len);
    test_manifest_read_error = 1;
    g_mods_loaded = 0;
    build_root_page(NULL);
    assert(!g_manifest_valid && !g_mod_count && !write_modules_json_fsys());
    assert(!test_written_len);
    munmap(mapping, 0x5000000);
    puts("PASS navigation lifecycle, repeated returns, native pass-through, focus diagnostics, patch errors, toggle shell, 16-slot pagination & 64-item debug fill");
    return 0;
}
