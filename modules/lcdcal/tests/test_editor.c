// SPDX-License-Identifier: GPL-3.0-only
#define PILOT_CPMEM_LOCK_PATH "build/lcdcal-tests/alloc.lock"
#include "../src/lcdcal.c"
#include <assert.h>
#include <stdlib.h>

static int writes, reject, cancel_preview, pending;
static char config[192];
static PilotStatus write_config(const PilotFileApi *file, const char *path, const char *data)
{
    (void)file;
    assert(!strcmp(path, "config.txt"));
    ++writes;
    if (reject) return PILOT_STATUS_IO;
    snprintf(config, sizeof config, "%s", data);
    return PILOT_STATUS_OK;
}

#include "mock_display.h"

int vmod_cp_dcache_flush_range(const PilotApi *api, uint32_t start, uint32_t end)
{
    assert(api == pilot && start < end);
    return 1;
}

static PilotStatus editor_read(uint64_t addr, void *out, size_t n)
{
    if (addr == REFRESH && pending) {
        uint32_t busy = 1;
        memcpy(out, &busy, 4);
        --pending;
        return PILOT_STATUS_OK;
    }
    return read_cp(addr, out, n);
}

static PilotStatus editor_write(uint64_t addr, const void *data, size_t n)
{
    if (cancel_preview && display_state && addr == display_state) {
        cancel_preview = 0;
        assert(editor_step(&editor, KEY_MENU, 1));
    }
    return write_cp(addr, data, n);
}

static LcdTransform current_transform(void)
{
    const LcdDisplay *d = (const void *)(memory + display_state);
    assert(display_state && d->generation == d->receipt.live_generation);
    return d->slot[d->generation & 1].value;
}

static void *system_instance(void)
{
    return NULL;
}
static void notify(void *p)
{
    (void)p;
}

static int closed;
static void close_page(void *mgr, void *handle)
{
    assert(!manager && *(uint8_t **)((uint8_t *)mgr + 0x2a8) + 0x11b20 == handle);
    update_frame(NULL);
    closed++;
}

static void run_editor(void)
{
    uintptr_t methods[5] = {[4] = (uintptr_t)close_page};
    uintptr_t type[2] = {LIVE_RTTI, 0};
    _Alignas(8) uint8_t ctrl[0x11b30] = {0}, mgr[0x2b0] = {0};
    *(uintptr_t **)mgr = methods;
    *(uint8_t **)(mgr + 0x2a8) = ctrl;
    *(uintptr_t **)ctrl = type + 1;
    *(uint8_t **)(ctrl + 0x11b28) = mgr;
    manager = mgr;
    closed = 0;
    // The native page can leave on the OK frame before the worker saves.
    int early = editor.phase == CONFIRM && !reject;
    if (early) {
        update_frame(NULL);
        assert(!manager && closed == 1 && editor.phase == CONFIRM);
    }
    edit_live(NULL);
    assert(close_requested && closed == early);
    update_frame(NULL);
    assert(!manager && closed == 1 && editor.phase == CLOSED);
}

// The original manager reuses controller storage across DISP changes.
static void test_still_view(void)
{
    _Alignas(8) uint8_t mgr[0x2b8] = {0};
    uintptr_t controller[] = {0x4d36ef8, 0};
    uintptr_t presenter[] = {0x4c694f8, 0};
    uintptr_t view_type[] = {0x49fac70, 0};
    uintptr_t string_type[44] = {0x4a07250, [43] = APPFW_VIEW_STRING_UPDATE_OFF};
    uintptr_t *ctrl = controller + 1, *text = string_type + 1;
    uint8_t *view = calloc(1, 0xa05e00 + 24 * sizeof(void *));
    assert(view);
    void *pr[] = {presenter + 1, view};
    *(void **)view = view_type + 1;
    *(uintptr_t *)(view + 0x5dd0) = 24;
    ((void **)(view + 0xa05e00))[18] = &text;
    *(void **)(mgr + 0x278) = pr;
    *(void **)(mgr + 0x2a8) = &ctrl;
    manager = mgr;
    assert(photo_host() == (uint8_t *)&text);
    manager = NULL;
    still_presenter = (uint8_t *)pr;
    assert(photo_host() == (uint8_t *)&text);
    string_type[43] = 0;
    assert(!photo_host());
    string_type[43] = APPFW_VIEW_STRING_UPDATE_OFF;
    still_presenter = NULL;
    manager = mgr;
    editor = (Editor){.phase = BROWSE};
    playback_frame(&editor);
    assert(editor.photo && editor_step(&editor, KEY_COMPARE, 1));
    assert(editor_step(&editor, KEY_COMPARE, 0) && !editor.compare);
    assert(editor.phase == EDITING && pilot_lcdcal_editing_v1());
    *(void **)(mgr + 0x2b0) = &ctrl;
    assert(!photo_host());
    playback_frame(&editor);
    assert(editor.phase == CANCEL && !pilot_lcdcal_editing_v1());
    *(void **)(mgr + 0x2b0) = NULL;
    controller[0] = 0x4d353e0;
    assert(!photo_host());
    presenter[0] = 0x4c68ca0;
    assert(!photo_host()); // the new layout has not been loaded yet
    manager = NULL;
    panel = &live_panel;
    editor = (Editor){0};
    free(view);
}

static uint32_t dispatch_action(void *ctrl, void *event)
{
    assert(ctrl && pending_action && *pending_action == -1);
    if (event) {
        PilotUiOption *opt = event;
        opt->value++;
        opt->on_change(opt, opt->user);
        assert(*pending_action == (opt == options + 1));
        assert(opt->value == 0);
    }
    return 42;
}

static void test_menu_actions(void)
{
    _Alignas(8) uint8_t ctrl[0x11b30] = {0}, mgr[0x2b8] = {0};
    *(void **)(ctrl + APPFW_260_MGR_OFF) = mgr;
    assert(!open_live(ctrl));
    *(void **)(mgr + 0x2a8) = ctrl;
    *(void **)(mgr + 0x2b0) = ctrl;
    assert(!open_live(ctrl));
    menu_confirm = dispatch_action;
    editor.phase = EDITING;
    assert(confirm_action(ctrl, NULL) == 42 && !pending_action);
    for (int i = 0; i < 2; ++i) {
        assert(options[i].kind == PILOT_UI_OPT_SUBMENU);
        assert(confirm_action(ctrl, &options[i]) == 42 && !pending_action);
        assert(editor.phase == EDITING);
    }
    // No final draw after MENU. A new action must clear only completed work.
    editor.phase = CANCEL;
    manager = mgr;
    live_panel.shown = 1;
    confirm_action(ctrl, options);
    assert(editor.phase == CANCEL && manager == mgr);
    close_requested = 1;
    confirm_action(ctrl, options + 1);
    assert(!manager && !live_panel.shown && !close_requested && editor.phase == CLOSED);
    assert(editor.chart); // reached the new action, native open disabled in this fixture
}

static void test_buttons(void)
{
    const uint32_t exits[] = {KEY_HALF, KEY_FULL, KEY_POWER, 0x71c9, 0x71ca};
    const uint32_t dials[] = {DIAL_REAR, DIAL_FRONT, DIAL_WHEEL, 0x10000016};
    const uint32_t blocked[] = {KEY_C1, 0x7095, 0x1f0, 0x70ec, 0x0f000004};
    for (unsigned i = 0; i < sizeof exits / sizeof *exits; i++) {
        Editor e = {.phase = EDITING};
        assert(!editor_step(&e, exits[i], 1) && e.phase == CANCEL);
    }
    Editor e = {.phase = EDITING};
    for (unsigned i = 0; i < sizeof dials / sizeof *dials; i++) {
        assert(editor_step(&e, dials[i], 30) && e.values[TEMP] == 1);
        assert(editor_step(&e, dials[i], -30) && e.values[TEMP] == 0);
    }
    for (unsigned i = 0; i < sizeof blocked / sizeof *blocked; i++)
        assert(editor_step(&e, blocked[i], 1) && e.phase == EDITING);
    for (unsigned i = 0; i < sizeof blocked / sizeof *blocked; i++) {
        assert(editor_step(&e, blocked[i], 0));
        Editor idle = {0};
        assert(!editor_step(&idle, blocked[i], 1));
    }
    assert(editor_step(&e, KEY_MENU, 1) && e.phase == CANCEL);
    assert(!editor_step(&e, KEY_MENU, 0));
    assert(!editor_step(&e, KEY_OK, 1) && e.phase == CANCEL);
}

int main(void)
{
    assert(!photo_entry(KEY_C1, 1, 1) && !photo_entry(KEY_COMPARE, 1, 0));
    assert(!photo_entry(KEY_COMPARE, 0, 1) && !photo_entry(KEY_COMPARE, 2, 1));
    assert(photo_entry(PILOT_A6700_PLAYBACK_C2, 1, 1));
    Editor direct = {0};
    begin_photo(&direct);
    assert(direct.phase == EDITING && direct.photo && direct.opening_c2);
    assert(editor_step(&direct, KEY_COMPARE, 1) && !direct.compare);
    assert(editor_step(&direct, KEY_COMPARE, 0) && !direct.opening_c2);
    assert(editor_step(&direct, KEY_COMPARE, 1) && direct.compare);
    assert(editor_step(&direct, KEY_COMPARE, 0) && !direct.compare);
    assert(direct.c2_down == 1 && direct.c2_up == 1);
    test_buttons();
    test_menu_actions();
    test_still_view();
    PilotFileApi file = {.struct_size = sizeof file, .write = write_config};
    PilotCpMemApi cp = {.struct_size = sizeof cp, .read = editor_read, .patch = patch_cp, .write = editor_write};
    PilotApi api = {
        .struct_size = sizeof api, .abi_version = PILOT_ABI_VERSION, .file = &file, .cp_mem = &cp};
    pilot = &api;
    ux.system = system_instance;
    ux.notify = notify;
    ux.frame = notify;
    // Minimal FW 2.00 signatures. test_display.py separately runs stock code.
    memcpy(memory + 0x54cac8, "\xf0\xb5\x03\xaf\x2d\xe9\x00\x0b\xda\xb0\x4a\xf2\xd0\x78\x04\x46", 16);
    memcpy(memory + LCD_CALL - 20, "\x55\xa8\x49\x46\x7d\xf2\xb5\xf7\x4f\xa8\x49\x46"
                                  "\x7d\xf2\xd7\xf3\x05\xa8\x49\x46\x7e\xf2\x2d\xf0", 24);
    memcpy(memory + LCD_EVENT - 2, "\x20\x46\x1e\xf0\x02\xfe\x01\x34\x05\x2c\xf5\xd1", 12);
    memory[ROUTE] = memory[LCD_ON] = memory[MODE] = 1;
    assert(menu.option_count == 2 && options[0].kind == PILOT_UI_OPT_SUBMENU);
    assert(options[0].on_change == adjust && options[1].on_change == adjust_chart);
    Editor ref = {.phase = EDITING, .chart = 1};
    assert(editor_step(&ref, KEY_C1, 1) && ref.chart);
    assert(editor_step(&ref, KEY_C1, 0) && ref.chart);

    assert(!editor_step(&ref, KEY_PLAY, 1) && ref.phase == BROWSE && !ref.chart);
    assert(editor_step(&ref, KEY_DELETE, 1));
    assert(!editor_step(&ref, KEY_RIGHT, 1) && !ref.focus);
    assert(!editor_step(&ref, KEY_COMPARE, 1) && ref.phase == BROWSE);
    assert(!editor_step(&ref, KEY_COMPARE, 0));
    ref.photo = 1;
    assert(!editor_step(&ref, KEY_C1, 1) && ref.phase == BROWSE);
    assert(editor_step(&ref, KEY_COMPARE, 1) && ref.phase == EDITING);
    assert(editor_step(&ref, KEY_COMPARE, 2) && !ref.compare);
    assert(editor_step(&ref, KEY_COMPARE, 0) && !ref.compare);
    assert(!ref.c2_down && !ref.c2_up && !ref.opening_c2);
    assert(editor_step(&ref, KEY_UP, 1) && ref.values[TEMP] == 1);
    assert(editor_step(&ref, KEY_COMPARE, 1) && ref.compare);
    assert(editor_step(&ref, KEY_COMPARE, 0) && !ref.compare && ref.values[TEMP] == 1);
    assert(editor_step(&ref, KEY_MENU, 1) && ref.phase == CANCEL);
    ref = (Editor){.phase = BROWSE, .photo = 1};
    assert(!editor_step(&ref, KEY_LEFT, 1));
    assert(editor_step(&ref, KEY_COMPARE, 1) && ref.phase == EDITING);
    assert(editor_step(&ref, KEY_COMPARE, 0) && !ref.compare);
    assert(editor_step(&ref, KEY_LEFT, 1) && ref.focus == BLUE);
    assert(editor_step(&ref, KEY_DOWN, 1) && ref.values[BLUE] == -1);
    assert(editor_step(&ref, KEY_OK, 1) && ref.phase == CONFIRM);
    ref = (Editor){.phase = BROWSE};
    assert(!editor_step(&ref, KEY_HALF, 1) && ref.phase == CANCEL);
    editor.phase = EDITING;
    motion(NULL, 0, 600, 375, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.focus == BLUE);
    motion(NULL, 0, 587, 46, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.values[BLUE] == 0);
    // Tap a tick, then drag past both limits without changing the focus.
    motion(NULL, 0, 587, 155, NULL);
    press(NULL, 0, 1, NULL);
    assert(editor.values[BLUE] == 2);
    motion(NULL, 0, 590, 99, NULL);
    assert(editor.values[BLUE] == 7);
    motion(NULL, 0, 590, 171, NULL);
    assert(editor.values[BLUE] == 0);
    motion(NULL, 0, 590, 195, NULL);
    assert(editor.values[BLUE] == -3);
    motion(NULL, 0, 25, 380, NULL);
    assert(editor.focus == BLUE && editor.values[BLUE] == -7);
    lift(NULL, 0, 1, NULL);
    motion(NULL, 0, 590, 163, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.values[BLUE] == 1);
    motion(NULL, 0, 550, 330, NULL);
    press(NULL, 0, 1, NULL);
    assert(!editor.compare);
    lift(NULL, 0, 1, NULL);
    motion(NULL, 0, 39, 454, NULL);
    press(NULL, 0, 1, NULL);
    assert(editor.compare);
    motion(NULL, 0, 600, 100, NULL);
    lift(NULL, 0, 1, NULL);
    assert(!editor.compare && editor.values[BLUE] == 1);
    motion(NULL, 0, 240, 453, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.values[BLUE] == 0);
    motion(NULL, 0, 433, 453, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.phase == CANCEL);
    editor.phase = EDITING;
    motion(NULL, 0, 582, 453, NULL);
    press(NULL, 0, 1, NULL);
    lift(NULL, 0, 1, NULL);
    assert(editor.phase == CONFIRM);
    editor = (Editor){.phase = ARMED};
    assert(!editor_step(&editor, KEY_OK, 1));
    editor.phase = EDITING;
    for (int i = 0; i < PARAMS; ++i) {
        assert(editor.focus == i);
        for (int j = 0; j < 10; ++j)
            editor_step(&editor, KEY_UP, 1);
        assert(editor.values[i] == 7);
        for (int j = 0; j < 20; ++j)
            editor_step(&editor, DIAL_WHEEL, -24);
        assert(editor.values[i] == -7);
        editor_step(&editor, KEY_RIGHT, 1);
        editor_step(&editor, KEY_RIGHT, 0);
    }
    assert(editor.focus == 0);
    assert(editor_step(&editor, 0x1f8, 1)); // Native Delete / Reset
    for (int i = 0; i < PARAMS; ++i) assert(editor.values[i] == 0);
    editor_step(&editor, DIAL_FRONT, 30);
    editor_step(&editor, KEY_COMPARE, 1);
    assert(editor.compare && editor.values[TEMP] == 1);
    editor_step(&editor, KEY_COMPARE, 0);
    assert(!editor.compare && editor.c2_down == editor.c2_up && editor.c2_up);
    editor_step(&editor, KEY_OK, 1);
    assert(!editor_step(&editor, KEY_OK, 0));

    run_editor();
    assert(writes == 1 && applied[TEMP] == 1 && selected[TEMP] == 1);
    assert(strstr(config, "temp=1\n") && !strstr(config, "panel="));
    pending = 2;
    assert(refresh_idle(&cp) && !pending);
    pending = 50;
    assert(!refresh_idle(&cp) && !pending);
    LcdTransform saved = current_transform(), actual;
    cancel_preview = 1;
    editor.phase = EDITING;
    editor_step(&editor, KEY_DOWN, 1);
    run_editor();
    actual = current_transform();
    assert(!cancel_preview && writes == 1 && !memcmp(&actual, &saved, sizeof saved));
    assert(applied[TEMP] == 1 && selected[TEMP] == 1);
    reject = 1;
    editor.phase = EDITING;
    editor_step(&editor, KEY_DOWN, 1);
    editor_step(&editor, KEY_OK, 1);
    run_editor();
    actual = current_transform();
    assert(writes == 2 && !memcmp(&actual, &saved, sizeof saved) && applied[TEMP] == 1);
    editor.phase = EDITING;
    assert(!editor_step(&editor, KEY_HALF, 1) && editor.phase == CANCEL);
    run_editor();
    assert(writes == 2);

    reject = 0;
    for (int i = 0; i < 100; ++i) {
        assert(editor.phase == CLOSED && !manager && !close_requested);
        editor = (Editor){.phase = EDITING, .chart = i & 1};
        memcpy(editor.values, selected, sizeof selected);
        assert(editor_step(&editor, KEY_UP, 1));
        assert(editor_step(&editor, KEY_COMPARE, 1));
        assert(editor_step(&editor, KEY_MENU, 1));
        run_editor();
        actual = current_transform();
        assert(writes == 2 && !memcmp(&actual, &saved, sizeof saved));
    }
    return 0;
}
