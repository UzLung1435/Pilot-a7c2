// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "editor.h"
#include "reference.h"
#include "pilot_sigma_ui.h"
#include "targets/a6700.h"
#include <time.h>
#include <stdatomic.h>

// ILCE-6700 2.00. All graphics calls run on the LCD presenter thread.
#define LIVE_SCREEN 0
#define LIVE_RTTI 0x4ccb1e8
#define LIVE_TEXT_IDX APPFW_LV_LCD_TEXT_IDX
#define LIVE_UPDATE APPFW_LV_LCD_VTABLE_UPDATE_OFF
static Editor editor;
static void start_photo_locked(void);
static uint8_t *still_presenter;
static _Atomic int still_available;
static _Atomic int close_requested;
static uintptr_t fw;
static _Atomic(uint8_t *) manager;
// The standard ACTION callback has no controller argument. Queue the
// request only for the duration of the current 0x293 confirm, then open
// after menu_ui finishes redrawing the action row.
static void start_editor(int chart, uint8_t *ctrl);
static uint32_t (*menu_confirm)(void *, void *);
static int *pending_action;
static uint32_t module_row;
typedef uint32_t *(*GetId)(void);

static uint32_t focused_row(void)
{
    if (!fw) return 0;
    uint32_t *group = ((GetId)(fw + APPFW_GET_CUR_GROUP_OFF))();
    if (!group || *group != PILOT_GROUP_ID) return 0;
    uint32_t *item = ((GetId)(fw + APPFW_293_GET_FOCUSED_ITEM_OFF))();
    return item && *item >= 0x1f00 && *item < 0x1f10 ? *item : 0;
}

static uint32_t confirm_action(void *ctrl, void *event)
{
    uint32_t focused = focused_row();
    int action = -1;
    int *outer = pending_action;
    pending_action = &action;
    uint32_t result = menu_confirm(ctrl, event);
    pending_action = outer;
    // Only a confirm on the parent list precedes our two leaf actions.
    // Stock menu_ui rebuilds the root list when leaving Live View.
    if (action >= 0) start_editor(action, ctrl);
    else if (focused && result) module_row = focused;
    return result;
}

static uint8_t *open_live(uint8_t *ctrl)
{
    if (!ctrl) return NULL;
    uint8_t *mgr = *(uint8_t **)(ctrl + APPFW_260_MGR_OFF);
    if (!mgr || *(void **)(mgr + 0x2a8) != ctrl || *(void **)(mgr + 0x2b0)) return NULL;
    uint32_t *group = ((GetId)(fw + APPFW_GET_CUR_GROUP_OFF))();
    uint32_t *item = ((GetId)(fw + APPFW_GET_CUR_ITEM_OFF))();
    uint32_t *row = ((GetId)(fw + APPFW_GET_SEL_ROW_OFF))();
    if (!group || *group != PILOT_GROUP_ID || !item || !row) return NULL;
    if (module_row) *item = *row = module_row;
    uint32_t a[4] = {LIVE_SCREEN}, b[4] = {0x42b}, c[4] = {0x42b};
    typedef void (*Open)(void *, void *, void *, void *);
    ((Open)(fw + APPFW_293_GENERIC_OPEN_OFF))(ctrl, a, b, c);
    return mgr;
}

static uint8_t *live_controller(void)
{
    uint8_t *mgr = manager;
    if (!mgr) return NULL;
    uint8_t *ctrl = *(uint8_t **)(mgr + 0x2a8);
    if (!ctrl || !*(uintptr_t **)ctrl || (*(uintptr_t **)ctrl)[-1] != fw + LIVE_RTTI ||
        *(uint8_t **)(ctrl + 0x11b28) != mgr)
        return NULL;
    return ctrl;
}
static void close_live(void)
{
    uint8_t *mgr = manager;
    uint8_t *ctrl = live_controller();
    manager = NULL; // Native close can synchronously dispatch another frame.
    if (ctrl && mgr) {
        typedef void (*Close)(void *, void *);
        ((Close)(*(uintptr_t **)mgr)[4])(mgr, ctrl + 0x11b20);
    }
}

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

typedef void (*WidgetFn)(void *);
typedef void (*MouseButton)(void *, uint8_t, uint8_t, const void *);
static struct {
    WidgetFn text, draw, freeze, sprite, frame, notify;
    void *(*system)(void);
    void (*parent)(void *, void *);
    void (*node)(void *, void *);
    void (*init_sprite)(void *, void *, uint16_t);
    void (*count)(void *, uint16_t);
    void (*color)(void *, uint16_t, const uint8_t *);
    void (*rect)(void *, uint16_t, const float *);
    void (*size)(void *, uint16_t, float, float);
    void (*move)(void *, const float *);
    void (*clip)(void *, float, float);
    void (*font)(void *, const uint32_t *, uint8_t);
    void (*string)(void *, const char *);
    void (*visible)(void *, _Bool);
    unsigned (*length)(void *);
    unsigned (*source)(void *);
    int (*release)(unsigned, void *);
    int (*receive)(unsigned, void **, long);
    void (*update)(void *, uint32_t);
    void (*still[3])(void *, uint32_t);
    void (*motion)(void *, uint8_t, int16_t, int16_t, const void *);
    MouseButton press, lift;
} ux;

enum { COMPARE = PARAMS, NODES };
static struct {
    void *host;
    unsigned revision;
    int shown;
    _Alignas(16) uint8_t text[NODES][0x400], sprite[0x200], gauge[0xc20], footer[0x56d0];
    char lines[NODES][72];
} live_panel, photo_panel, *panel = &live_panel;

static void label(int id, int x, int y, int width, const char *s)
{
    void *node = panel->text[id];
    const float pos[] = {x, y};
    static const uint32_t fonts[] = {0x0207a018, 0x0207a000};
    static const uint32_t chinese[] = {0x0207a02b, 0x0207a000};
    snprintf(panel->lines[id], sizeof panel->lines[id], "%s", s);
    ux.move(node, pos);
    ux.clip(node, width, 36);
    ux.font(node, (unsigned char)s[0] >= 128 ? chinese : fonts, 2);
    ux.string(node, panel->lines[id]);
    ux.draw(node);
    ux.freeze(node);
    ux.visible(node, 1);
}

enum { HIGHLIGHT, FOOTER, BORDER, RECT_COUNT=6, CHART_COLS=6, CHART_ROWS=4,
       CHART_COUNT=CHART_COLS*CHART_ROWS, CHART_GAP=5, CHART_PAD=8, PARAM_Y=359 };
static void rect(int i, int x, int y, int w, int h, int color)
{
    const float pos[] = {x, y};
    static const uint8_t colors[][4] = {
        [HIGHLIGHT]={192,68,0,255},
        [FOOTER]={0,0,0,255}, [BORDER]={96,96,96,255}
    };
    ux.rect(panel->sprite, i, pos);
    ux.size(panel->sprite, i, w, h);
    ux.color(panel->sprite, i, colors[color]);
}

static void mount_controls(uint8_t *host)
{
    // Widget construction context shared by view_string and view_gauge_vertical.
    if (!panel->host) {
        uintptr_t ctx[5] = {0};
        memcpy(ctx, host + 0x1b8, 16);
        memcpy(ctx + 4, host + 0x1c8, 4);
        ((void (*)(void *, void *))(fw + 0x196b87c))(panel->gauge, ctx);
        ((void (*)(void *, void *))(fw + 0x196916c))(panel->footer, ctx);
        ux.sprite(panel->sprite);
        for (int i = 0; i < NODES; ++i)
            ux.text(panel->text[i]);
    }
    ux.init_sprite(host, panel->sprite, RECT_COUNT + 1 + CHART_COUNT);
    ux.parent(panel->gauge, host);
    ux.parent(panel->footer, host);
    for (int i = 0; i < NODES; ++i)
        ux.node(host, panel->text[i]);
    panel->host = host;
    panel->shown = 0;
}

enum { GAUGE_X = 554, GAUGE_Y = 87, GAUGE_W = 85, GAUGE_H = 168, TICK = 8 };

static void show_gauge(int visible, int n)
{
    // Native signed -9..9 scale, LCD edits limited to -7..7.
    uint8_t *p = panel->gauge + 0x1d0;
    const int pos[] = {GAUGE_X, GAUGE_Y, GAUGE_W, GAUGE_H};
    const int settings[] = {0, n, 0};
    memcpy(p + 0x18, pos, sizeof pos);
    memcpy(p + 0x30, settings, sizeof settings);
    p[0x2c] = visible;
    ((WidgetFn)(fw + 0x196b808))(panel->gauge);
    ((WidgetFn)(fw + 0x196be10))(panel->gauge);
}

// view_footer_guide preset 15 resolves Delete/Reset, MENU/Cancel and
// Center/OK through the camera's own language and button resources.
static void show_footer(int visible)
{
    uint8_t *p = panel->footer + 0x1d0;
    const int pos[] = {148, 435, 484, 40};
    memcpy(p + 0x18, pos, sizeof pos);
    *(uint32_t *)(p + 0x30) = 15;
    p[0x2c] = visible;
    ((WidgetFn)(fw + 0x1969044))(panel->footer);
    ((WidgetFn)(fw + 0x1969918))(panel->footer);
}

// The firmware expands its 40px guide to a 54px touch target.
enum { COMPARE_X = 8, COMPARE_Y = 427, COMPARE_W = 134, COMPARE_H = 53 };
static void keycap(int i, int x, int y, int w, int h, int active)
{
    int fill = active ? HIGHLIGHT : FOOTER;
    rect(i, x+3, y, w-6, h, BORDER);
    rect(i+1, x, y+3, w, h-6, BORDER);
    rect(i+2, x+4, y+2, w-8, h-4, fill);
    rect(i+3, x+2, y+4, w-4, h-8, fill);
}

static void render_editor(uint8_t *host, const Editor *e)
{
    const LcdStrings *strings = lcd_ui_strings(e->language);
    if (panel->host != host ||
        ((*(uintptr_t *)(panel->text[0] + 0x18) & ~(uintptr_t)3) != (uintptr_t)host + 0x100))
        mount_controls(host);
    if (panel->shown && panel->revision == e->revision) return;
    panel->revision = e->revision;
    panel->shown = 1;
    rect(0, 0, PARAM_Y, 640, 480 - PARAM_Y, FOOTER);
    rect(1, 8 + 78 * e->focus, PARAM_Y, 78, 48, HIGHLIGHT);
    keycap(2, COMPARE_X, COMPARE_Y, COMPARE_W, COMPARE_H, e->compare);
    int count = RECT_COUNT;
    if (e->chart) {
        // Mirror the gauge clearance on the left to center the grid on the LCD.
        const int width = 640, margin = width - GAUGE_X + CHART_PAD;
        const int gap_x = 4;
        const int w = (width - 2 * margin - (CHART_COLS - 1) * gap_x) / CHART_COLS;
        const int h = (PARAM_Y - 2 * CHART_PAD - (CHART_ROWS - 1) * CHART_GAP) / CHART_ROWS;
        const int left = (width - CHART_COLS * w - (CHART_COLS - 1) * gap_x) / 2;
        const int top = (PARAM_Y - CHART_ROWS * h - (CHART_ROWS - 1) * CHART_GAP) / 2;
        rect(count++, 0, 0, width, PARAM_Y, FOOTER);
        for (int i = 0; i < CHART_COUNT; ++i) {
            const float pos[] = {left + (w + gap_x) * (i % CHART_COLS),
                                 top + (h + CHART_GAP) * (i / CHART_COLS)};
            ux.rect(panel->sprite, count, pos);
            ux.size(panel->sprite, count, w, h);
            ux.color(panel->sprite, count, patches[i]);
            ++count;
        }
    }
    ux.count(panel->sprite, count);
    ux.visible(panel->sprite, 1);
    char text[72];
    for (int i = 0; i < PARAMS; ++i) {
        snprintf(text, sizeof text, "%s%+d", strings->short_names[i], e->values[i]);
        label(i, 17 + 78 * i, PARAM_Y + 9, 71, text);
    }
    const char *compare = e->unconfirmed ? strings->unconfirmed : strings->compare;
    label(COMPARE, e->language == LCD_LANG_ZH ? 34 : 28, COMPARE_Y + 12, 112, compare);
    show_footer(1);
    show_gauge(1, e->compare ? 0 : e->values[e->focus]);
}

static void hide_controls(void)
{
    for (int i = 0; i < NODES; ++i)
        ux.visible(panel->text[i], 0);
    ux.visible(panel->sprite, 0);
    show_gauge(0, 0);
    show_footer(0);
    panel->shown = 0;
}

static void show_controls(uint8_t *host, const Editor *e)
{
    // Use the same full-screen Live View host as Pilot's banner. Restore
    // the native parameters immediately so the next stock update owns them.
    uint8_t *p = host + APPFW_VIEW_STRING_PARAM_OFF;
    uint8_t saved[0x32c];
    memcpy(saved, p, sizeof saved);
    const int geometry[] = {0, 0, 640, 480};
    memcpy(p + LV_TEXT_GEOMETRY_OFF, geometry, sizeof geometry);
    p[LV_TEXT_VISIBLE_OFF] = 1;
    *(uint32_t *)(p + LV_TEXT_RID_OFF) = UINT32_MAX;
    *(const char **)(p + LV_TEXT_CSTR_OFF) = " ";
    *(uint32_t *)(p + LV_TEXT_ARG_COUNT_OFF) = 0;
    ((WidgetFn)(fw + APPFW_VIEW_STRING_UPDATE_OFF))(host);
    memcpy(p, saved, sizeof saved);
    render_editor(host, e);
}

static void update_lcd(void *presenter, uint32_t flag)
{
    ux.update(presenter, flag);
    still_presenter = NULL;
    still_available = 0;
    pthread_mutex_lock(&lock);
    Editor e = editor;
    pthread_mutex_unlock(&lock);
    if (e.phase != ARMED && e.phase != EDITING && !panel->shown) return;
    if (e.photo || e.phase == BROWSE) return;
    panel = &live_panel;
    uint8_t *view = ((uint8_t **)presenter)[1];
    if (!view || *(uintptr_t *)(view + 0x5dd0) <= LIVE_TEXT_IDX) return;
    uint8_t *host = ((uint8_t **)(view + 0xa05e00))[LIVE_TEXT_IDX];
    if (!host || (*(uintptr_t **)host)[42] != fw + APPFW_VIEW_STRING_UPDATE_OFF) return;
    if (e.phase != ARMED && e.phase != EDITING) {
        hide_controls();
        return;
    }
    show_controls(host, &e);
    pthread_mutex_lock(&lock);
    if (editor.phase == ARMED) editor.phase = EDITING;
    pthread_mutex_unlock(&lock);
}

// Only borrow the stock single-still view. Navigation, decode and scaling
// remain owned by playback. Never attach to the index, movie or dialog view.
static int has_type(void *object, uintptr_t offset)
{
    return object && *(uintptr_t **)object && (*(uintptr_t **)object)[-1] == fw + offset;
}

static uint8_t *photo_host(void)
{
    // FW 2.00 reuses the same storage for all three DISP layouts. Match
    // both slots, the view and the spare text widget before mounting.
    static const struct { uintptr_t controller, presenter, count, text; } still[] = {
        {0x4d353e0, 0x4c68ca0, 59, 49}, // scr7102_0001, information
        {0x4d36ef8, 0x4c694f8, 24, 18}, // scr7102_0002, image only
        {0x4d38108, 0x4c694e0, 62, 51}, // scr7102_0003, histogram
    };
    uint8_t *mgr = manager;
    uint8_t *presenter = mgr ? *(uint8_t **)(mgr + 0x278) : still_presenter;
    if (!presenter || (mgr && *(void **)(mgr + 0x2b0))) return NULL;
    for (unsigned i = 0; i < sizeof still / sizeof *still; ++i) {
        if (!has_type(presenter, still[i].presenter)) continue;
        if (mgr && !has_type(*(void **)(mgr + 0x2a8), still[i].controller)) return NULL;
        uint8_t *view = ((uint8_t **)presenter)[1];
        if (!has_type(view, 0x49fac70) || *(uintptr_t *)(view + 0x5dd0) != still[i].count)
            return NULL;
        uint8_t *node = ((uint8_t **)(view + 0xa05e00))[still[i].text];
        if (has_type(node, 0x4a07250) && (*(uintptr_t **)node)[42] == fw + APPFW_VIEW_STRING_UPDATE_OFF)
            return node;
    }
    return NULL;
}

// AppFw owns a persistent presenter pool. A page change reuses its slot,
// so always recheck the concrete presenter and layout on the UI thread.
static void update_still(void *presenter, uint32_t flag, unsigned layout)
{
    ux.still[layout](presenter, flag);
    still_presenter = presenter;
}

static void update_info(void *p, uint32_t flag) { update_still(p, flag, 0); }
static void update_image(void *p, uint32_t flag) { update_still(p, flag, 1); }
static void update_histogram(void *p, uint32_t flag) { update_still(p, flag, 2); }

static void playback_frame(const Editor *e)
{
    uint8_t *host = photo_host();
    if (e->phase == BROWSE) {
        if (panel->shown && live_controller()) hide_controls();
        panel->shown = 0;
        if (!!host != e->photo) {
            pthread_mutex_lock(&lock);
            if (editor.phase == BROWSE) editor.photo = !!host;
            pthread_mutex_unlock(&lock);
        }
        return;
    }
    panel = &photo_panel;
    if (e->phase == EDITING) {
        if (host && (!panel->shown || panel->host == host)) {
            if (!panel->shown || e->revision != panel->revision) show_controls(host, e);
        } else {
            pthread_mutex_lock(&lock);
            if (editor.phase == EDITING) editor.phase = CANCEL;
            pthread_mutex_unlock(&lock);
        }
    } else if (panel->shown && host && host == panel->host) {
        hide_controls();
        ((WidgetFn)(fw + APPFW_VIEW_STRING_UPDATE_OFF))(host);
    }
}

// Called under lock only after the worker has finished restoring/saving.
static void finish_editor_locked(void)
{
    live_panel.shown = photo_panel.shown = 0;
    panel = &live_panel;
    editor = (Editor){0};
}

static void update_frame(void *system)
{
    pthread_mutex_lock(&lock);
    Editor e = editor;
    pthread_mutex_unlock(&lock);
    if (e.phase == CLOSED && still_presenter) still_available = photo_host() != NULL;
    if (e.phase == BROWSE || (e.photo && e.phase != CLOSED)) playback_frame(&e);
    else if (panel->shown) {
        if (e.phase == EDITING && e.revision != panel->revision && live_controller())
            render_editor(panel->host, &e);
    }
    ux.frame(system);
    // Pop the native page on the UI thread after the last draw, never from
    // the CP worker. Clear the request before dispatch in case of re-entry.
    int finished = atomic_exchange(&close_requested, 0);
    if (manager) {
        pthread_mutex_lock(&lock);
        int leaving = editor.phase == CONFIRM || editor.phase == CANCEL;
        pthread_mutex_unlock(&lock);
        if (leaving || finished) {
            if (panel == &live_panel && panel->shown && live_controller()) hide_controls();
            close_live();
        }
    }
    if (finished) {
        pthread_mutex_lock(&lock);
        finish_editor_locked();
        pthread_mutex_unlock(&lock);
    }
}

static int receive_input(unsigned queue, void **msg, long timeout)
{
    for (;;) {
        int rc = ux.receive(queue, msg, timeout);
        if (rc || queue != 0x5503e0 || !msg || !*msg || ux.length(*msg) != 32 ||
            ux.source(*msg) == 0x830128)
            return rc;
        uint32_t event[3];
        memcpy(event, *msg, sizeof event);
        if ((event[0] == KEY_C1 || event[0] == KEY_COMPARE) && sigma_ui_is_open())
            return rc;
        pthread_mutex_lock(&lock);
        int eat;
        if (editor.phase == CLOSED && photo_entry(event[0], event[2], still_available)) {
            start_photo_locked();
            eat = editor.phase == EDITING;
        } else {
            eat = editor_step(&editor, event[0], (int32_t)event[2]);
        }
        pthread_mutex_unlock(&lock);
        if (!eat) return rc;
        ux.notify(ux.system());
        ux.release(queue, *msg);
        *msg = NULL;
    }
}

static int touch_x, touch_y;
static enum { NONE, TAP, PARAM_DRAG, GAUGE_DRAG, HOLD_COMPARE } captured;

static int parameter_at(int x, int y)
{
    return x >= 8 && x < 632 && y >= PARAM_Y && y < PARAM_Y + 48 ? (x - 8) / 78 : -1;
}

static void adjust_gauge(int y)
{
    // Match the native pointer, including its two unused ticks at each end.
    int offset = GAUGE_Y + GAUGE_H / 2 - y;
    int n = (offset + (offset < 0 ? -TICK / 2 : TICK / 2)) / TICK;
    if (n > 7) n = 7;
    if (n < -7) n = -7;
    if (editor.values[editor.focus] != n) {
        editor.values[editor.focus] = n;
        ++editor.revision;
    }
}

static void motion(void *s, uint8_t finger, int16_t x, int16_t y, const void *t)
{
    if (!finger) {
        touch_x = x;
        touch_y = y;
    }
    pthread_mutex_lock(&lock);
    int active = editor.phase == EDITING;
    if (active && !finger) {
        int focus = parameter_at(x, y);
        if (captured == GAUGE_DRAG) {
            adjust_gauge(y);
        } else if (captured == PARAM_DRAG && focus >= 0 && editor.focus != focus) {
            editor.focus = focus;
            ++editor.revision;
        }
    }
    pthread_mutex_unlock(&lock);
    if (active && captured) ux.notify(ux.system());
    if (!active && !captured) ux.motion(s, finger, x, y, t);
}

static void press(void *s, uint8_t finger, uint8_t button, const void *t)
{
    pthread_mutex_lock(&lock);
    int active = editor.phase == EDITING;
    if (active && !finger) {
        captured = TAP;
        int focus = parameter_at(touch_x, touch_y);
        if (touch_x >= GAUGE_X && touch_x < GAUGE_X + GAUGE_W &&
            touch_y >= GAUGE_Y && touch_y < GAUGE_Y + GAUGE_H) {
            captured = GAUGE_DRAG;
            adjust_gauge(touch_y);
        } else if (focus >= 0) {
            captured = PARAM_DRAG;
            editor.focus = focus;
            ++editor.revision;
        } else if (touch_y >= 426 && touch_x >= 153 && touch_x < 632) {
            if (touch_x >= 552)
                editor_step(&editor, KEY_OK, 1);
            else if (touch_x >= 362 && touch_x < 536)
                editor_step(&editor, KEY_MENU, 1);
            else if (touch_x < 346)
                editor_step(&editor, KEY_DELETE, 1);
        } else if (touch_x >= COMPARE_X && touch_x < COMPARE_X + COMPARE_W &&
                   touch_y >= COMPARE_Y && touch_y < COMPARE_Y + COMPARE_H) {
            captured = HOLD_COMPARE;
            editor_step(&editor, KEY_COMPARE, 1);
        }
    }
    pthread_mutex_unlock(&lock);
    if (active)
        ux.notify(ux.system());
    else
        ux.press(s, finger, button, t);
}

static void lift(void *s, uint8_t finger, uint8_t button, const void *t)
{
    if (!captured) ux.lift(s, finger, button, t);
    if (!finger && captured == HOLD_COMPARE) {
        pthread_mutex_lock(&lock);
        editor_step(&editor, KEY_COMPARE, 0);
        pthread_mutex_unlock(&lock);
        ux.notify(ux.system());
    }
    if (!finger) captured = NONE;
}

static int install_live(uintptr_t base)
{
    if (!base || !pilot->memory_read || !pilot->memory_patch) return 0;
    // Check the LCD layout, gauge vtable and update method before using offsets.
    static const uint32_t checks[][2] = {{0x4c6dad8, 0x25d4c1c},
                                         {0x4c6f3e0, 0x25f09a4},
                                         {0x4c6f398, 0x25f02c8},
                                         {APPFW_LV_LCD_LAYOUT_GOT_OFF, APPFW_LV_LCD_LAYOUT_OFF},
                                         {0x4e88c00, 0x49fdb80},
                                         {0x49fdce0, 0x1969918},
                                         {0x4e86508, 0x49fe260},
                                         {0x49fe3c0, 0x196be10}};
    for (size_t i = 0; i < sizeof checks / sizeof *checks; ++i) {
        uintptr_t ptr;
        if (pilot->memory_read(base + checks[i][0], &ptr, sizeof ptr) || ptr != base + checks[i][1])
            return 0;
    }
    fw = base;
#define RESOLVE(member, name)                                                                           \
    if (!(ux.member = dlsym(RTLD_DEFAULT, name))) return 0
    RESOLVE(frame, "_ZN2ux6wgtsys12WidgetSystem11updateFrameEv");
    RESOLVE(notify, "_ZN2ux6wgtsys12WidgetSystem10notifyDrawEv");
    RESOLVE(system, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv");
    RESOLVE(text, "_ZN2ux6gfxeng19MultiLineTextSpriteC1Ev");
    RESOLVE(draw, "_ZN2ux6gfxeng10TextSprite8drawTextEv");
    RESOLVE(freeze, "_ZN2ux6gfxeng10TextSprite14freezeDrawTextEv");
    RESOLVE(font, "_ZN2ux6gfxeng10TextSprite7setFontEPjh");
    RESOLVE(string, "_ZN2ux6gfxeng10TextSprite9setStringEPKc");
    RESOLVE(clip, "_ZN2ux6gfxeng10TextSprite11setClipSizeEff");
    RESOLVE(move, "_ZN2ux6gfxeng7Element11setLocalPosERKNS_4core7Vector2E");
    RESOLVE(visible, "_ZN2ux6gfxeng7Element10setVisibleEb");
    RESOLVE(parent, "_ZN2ux6wgtsys6Widget9setParentERNS0_10WidgetBaseE");
    RESOLVE(node, "_ZN2ux6wgtsys6Widget8initNodeERNS_6gfxeng4NodeE");
    RESOLVE(init_sprite, "_ZN2ux6wgtsys6Widget10initSpriteERNS_6gfxeng6SpriteEt");
    RESOLVE(sprite, "_ZN2ux6gfxeng6SpriteC1Ev");
    RESOLVE(count, "_ZN2ux6gfxeng6Sprite13setCurRectNumEt");
    RESOLVE(color, "_ZN2ux6gfxeng6Sprite12setRectColorEtRKN6stella6CColorE");
    RESOLVE(rect, "_ZN2ux6gfxeng6Sprite10setRectPosEtRKNS_4core7Vector2E");
    RESOLVE(size, "_ZN2ux6gfxeng6Sprite11setRectSizeEtff");
    RESOLVE(length, "osal_msg_size");
    RESOLVE(source, "osal_get_msg_src");
    RESOLVE(release, "osal_free_msg");
#undef RESOLVE
    const struct {
        uintptr_t offset, replacement;
        void *previous;
    } hooks[] = {{0x4c6dad8, (uintptr_t)update_info, &ux.still[0]},
                 {0x4c6f3e0, (uintptr_t)update_image, &ux.still[1]},
                 {0x4c6f398, (uintptr_t)update_histogram, &ux.still[2]},
                 {APPFW_GOT_BTN_CONFIRM, (uintptr_t)confirm_action, &menu_confirm},
                 {LIVE_UPDATE, (uintptr_t)update_lcd, &ux.update},
                 {0x4f20060, (uintptr_t)update_frame, &ux.frame},
                 {0x4f1fb78, (uintptr_t)receive_input, &ux.receive},
                 {0x4f200a8, (uintptr_t)motion, &ux.motion},
                 {0x4f208d0, (uintptr_t)press, &ux.press},
                 {0x4f1ff70, (uintptr_t)lift, &ux.lift}};
    size_t i = 0;
    for (; i < sizeof hooks / sizeof *hooks; ++i) {
        uintptr_t addr = base + hooks[i].offset, old;
        if (pilot->memory_read(addr, &old, sizeof old) || !old || old == hooks[i].replacement) break;
        memcpy(hooks[i].previous, &old, sizeof old);
        if (pilot->memory_patch(addr, &old, &hooks[i].replacement, sizeof old)) break;
    }
    if (i == sizeof hooks / sizeof *hooks) return 1;
    while (i) {
        --i;
        pilot->memory_patch(base + hooks[i].offset, &hooks[i].replacement, hooks[i].previous,
                            sizeof(uintptr_t));
    }
    return 0;
}
