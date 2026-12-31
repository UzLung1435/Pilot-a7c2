/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 */
#define _GNU_SOURCE
#include "sigma_ui.h"
#include "sigma_i18n.h"
#include "pilot_sigma_ui.h"
#include "pilot_sigma_playback.h"
#include "pilot_ux_layer.h"
#include "pilot_appfw_state.h"
#include <stdatomic.h>
#include <time.h>
#include "sigma_font.h"
#include "sigma_playback_draw.inc"

static const PilotApi *api;
static uintptr_t base;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const SigmaPbTool *tools[SIGMA_PB_MAX_ROWS], *active, *request;
static atomic_int count, opened;
static int dirty, force, hide, close_request, touch = -1, root_index, language;
static int touch_y, touch_scroll;
static uint32_t touch_finger;
static uint64_t paint_ms;
static unsigned frames, errors;
static uint32_t uid;
static uint64_t next_frame;

static uint64_t pb_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

void sigma_pb_init(const PilotApi *a, uintptr_t b)
{
#ifdef PILOT_MODEL_A6700
    api = a;
    base = b;
#else
    (void)a;
    (void)b;
#endif
}

int sigma_pb_in_playback(void)
{
    return base && pilot_appfw_is_playback_sysmode(api, base);
}

int sigma_pb_in_shooting(void)
{
#ifdef PILOT_MODEL_A6700
    return base && pilot_appfw_is_shooting_sysmode(api, base);
#else
    return 1; /* Do not apply A6700 state offsets to an A7C II. */
#endif
}

#ifdef PILOT_MODEL_A6700
/* Read the four decision fields and their mirrors in one bounded SDK read.
 * Do not compare unrelated mutable fields between the two samples. */
static int sigma_read_fg_layout(uint32_t *layout)
{
    uint32_t snapshot[(SIGMA_FG_MENU_OPEN_OFF - SIGMA_FG_LAYOUT_OFF) / 4 + 2];
    if (!api || !api->memory_read || !base ||
        api->memory_read(base + SIGMA_FG_LAYOUT_OFF, snapshot, sizeof(snapshot)) != PILOT_STATUS_OK)
        return 0;
    const size_t det = (SIGMA_FG_DETAIL_OFF - SIGMA_FG_LAYOUT_OFF) / 4;
    const size_t exc = (SIGMA_FG_EXCLUSION_OFF - SIGMA_FG_LAYOUT_OFF) / 4;
    const size_t mnu = (SIGMA_FG_MENU_OPEN_OFF - SIGMA_FG_LAYOUT_OFF) / 4;
    /* Layout 0/1 LCD/EVF, detail 4 OTHER (3 is native QuickNavi),
     * exclusion 0 NOT_MENU, menu-open 0 WITH_INITIALIZE_SHOOT. Overlays
     * can retain the underlying layout; layout alone is not sufficient. */
    if (snapshot[0] > 1 || snapshot[0] != snapshot[1] ||
        snapshot[det] != 4 || snapshot[det+1] != 4 ||
        snapshot[exc] != 0 || snapshot[exc+1] != 0 ||
        snapshot[mnu] != 0 || snapshot[mnu+1] != 0)
        return 0;
    *layout = snapshot[0];
    return 1;
}
#endif
int sigma_regular_foreground(void)
{
#ifdef PILOT_MODEL_A6700
    uint32_t a, b;
    return sigma_read_fg_layout(&a) && sigma_read_fg_layout(&b) && a == b;
#else
    return 1; /* No A6700 state offsets on other models. */
#endif
}

int sigma_pb_available(void)
{
    return count && sigma_pb_in_playback();
}

int sigma_pb_opened(void) { return opened; }

static int add_tool(const SigmaPbTool *tool)
{
    if (!tool || tool->size != sizeof(*tool) || !tool->id || !tool->id[0] ||
        !tool->title || !tool->enter || !tool->leave || !tool->snapshot || !tool->activate)
        return -1;
    pthread_mutex_lock(&lock);
    int rc = -1;
    if (count < SIGMA_PB_MAX_ROWS) {
        for (int i = 0; i < count; ++i)
            if (!strcmp(tools[i]->id, tool->id)) goto done;
        tools[count++] = tool;
        if (!active) dirty = 1;
        rc = 0;
    }
done:
    pthread_mutex_unlock(&lock);
    return rc;
}

static void change_page(const SigmaPbTool *tool)
{
    if (active) {
        active->leave();
        if (api && api->mlog && api->mlog->print) {
            char line[128];
            snprintf(line, sizeof(line), "SIGMA_PB %.40s frames=%u paint_ms=%llu errors=%u",
                     active->id, frames, (unsigned long long)paint_ms, errors);
            api->mlog->print(api->mlog, line);
        }
    }
    frames = errors = 0;
    paint_ms = 0;
    active = tool;
    panel.selected = tool ? 0 : root_index;
    touch = -1;
    memset(&view, 0, sizeof(view));
    force = dirty = 1;
    if (active) active->enter(uid);
}

void sigma_pb_request_close(void)
{
    pthread_mutex_lock(&lock);
    request = NULL;
    if (opened) close_request = 1;
    pthread_mutex_unlock(&lock);
}

static void close_panel(uint32_t key)
{
    change_page(NULL);
    opened = 0;
    hide = panel.ov_ready;
    request = NULL;
    touch_scroll = 0;
    sigma_input_set_menu_open(0, key);
}

static void remove_tool(const SigmaPbTool *tool)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < count; ++i) {
        if (tools[i] != tool) continue;
        if (request == tool) request = NULL;
        if (active == tool) { active->leave(); active = NULL; close_request = 1; }
        --count;
        memmove(tools + i, tools + i + 1, (count - i) * sizeof(*tools));
        tools[count] = NULL;
        if (opened && !count) close_request = 1;
        if (!active) { dirty = force = 1; touch = -1; }
        break;
    }
    pthread_mutex_unlock(&lock);
}

static int toggle_tool(const SigmaPbTool *tool)
{
    int rc = -1;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < count; ++i) {
        if (tools[i] != tool || !sigma_pb_available() || sigma_input_get_mode() != SIGMA_MODE_MENU) continue;
        if (opened) close_request = 1;
        else if (!sigma_input_is_menu_open()) request = tool;
        else break;
        rc = 0;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

__attribute__((visibility("default")))
const SigmaPbHost *sigma_playback_v1(void)
{
    static const SigmaPbHost host = {add_tool, remove_tool, toggle_tool};
    return &host;
}

static uint32_t current_uid(void)
{
    return pilot_appfw_read_playback_unique_id(api, base, NULL, NULL);
}

static void begin(const SigmaPbTool *tool)
{
    hide = 0;
    uid = current_uid();
    root_index = 0;
    opened = 1;
    sigma_input_set_menu_open(1, 0);
    change_page(tool);
}

void sigma_pb_open(void)
{
    pthread_mutex_lock(&lock);
    if (sigma_pb_available()) begin(NULL);
    else sigma_input_set_menu_open(0, SIGMA_KEY_PLAYBACK_C2);
    pthread_mutex_unlock(&lock);
}

static int first_row(void)
{
    return panel.selected >= PB_UI_ROWS ? panel.selected - PB_UI_ROWS + 1 : 0;
}

static void activate(void)
{
    if ((view.kind != SIGMA_PB_LIST && view.kind != SIGMA_PB_RETRY) || force ||
        !sigma_pb_available() || current_uid() != uid) return;
    if (active) {
        active->activate(view.count ? panel.selected : -1);
        force = dirty = 1;
    } else if (panel.selected < view.count && panel.selected < count) {
        root_index = panel.selected;
        change_page(tools[root_index]);
    }
}

static int hit(int x, int y)
{
    x -= PB_UI_X;
    y -= PB_UI_Y;
    int body = active ? PB_BODY : PB_HEADER;
    if (x < PB_LEFT || x >= PB_RIGHT || y < 0 || y >= body + pb_rows() * PB_ROW)
        return -3; /* outside the panel */
    if (active && view.kind == SIGMA_PB_RETRY &&
        x >= PB_ACTION_X && x < PB_ACTION_X + PB_ACTION_W &&
        y >= PB_ACTION_Y && y < PB_ACTION_Y + PB_ACTION_H) return -4;
    if (y < PB_HEADER) return -2;
    if (y < body) return -1;
    int row = (y - body) / PB_ROW;
    if (row >= PB_UI_ROWS || row + first_row() >= view.count) return -1;
    return row + first_row();
}

void sigma_pb_event(const SigmaInputEvent *e)
{
    pthread_mutex_lock(&lock);
    uint32_t k = e->words[0];
    int delta = 0;
    if (close_request) { pthread_mutex_unlock(&lock); return; }
    if (e->source == SIGMA_SRC_TOUCH) {
        int row = hit((int)e->words[1], (int)e->words[2]);
        int y = (int)e->words[2];
        if (k == SIGMA_TOUCH_DOWN) {
            touch = row;
            touch_y = y;
            touch_finger = e->words[3];
            touch_scroll = row >= 0;
        } else if (touch_finger == e->words[3]) {
            if (k == SIGMA_TOUCH_MOVE) {
                if (row != touch || abs(y - touch_y) > 10) touch = -1;
                if (touch_scroll && abs(y - touch_y) >= PB_ROW / 2) {
                    int next = panel.selected + (y < touch_y ? 1 : -1);
                    if (next >= 0 && next < view.count) { panel.selected = next; dirty = 1; }
                    touch_y = y;
                }
            }
            if (k == SIGMA_TOUCH_UP) {
                if (row == -4 && touch == -4 && view.kind == SIGMA_PB_RETRY) activate();
                if (row >= 0 && row == touch) {
                    panel.selected = row;
                    dirty = 1;
                    if (!active) activate();
                }
                if (row == -3 && touch == -3) close_panel(0);
                if (row == -2 && touch == -2) {
                    if (active) change_page(NULL);
                    else close_panel(0);
                }
                touch = -1;
                touch_scroll = 0;
            }
        }
    } else if (k == SIGMA_DIAL_FRONT || k == SIGMA_DIAL_REAR || k == SIGMA_DIAL_WHEEL) {
        int id = k == SIGMA_DIAL_FRONT ? SIGMA_DIAL_ID_FRONT :
                 k == SIGMA_DIAL_REAR ? SIGMA_DIAL_ID_REAR : SIGMA_DIAL_ID_WHEEL;
        if (sigma_ui_get_dial_role(id) != SIGMA_DIAL_ROLE_NONE && e->words[2])
            delta = (int32_t)e->words[2] > 0 ? 1 : -1;
    } else if (e->words[2] == 1) {
        if (active && view.kind == SIGMA_PB_DONE) {
            if (k == SIGMA_KEY_LEFT) change_page(NULL);
            else if (k == SIGMA_KEY_PLAYBACK || k == SIGMA_KEY_SHUTTER_HALF ||
                     k == SIGMA_KEY_SHUTTER_FULL || sigma_pb_exit_key(k))
                close_panel(0);  /* receive hook owns native pass-through or release */
            else close_panel(k);
        } else if (k == SIGMA_KEY_MENU || k == SIGMA_KEY_LEFT) {
            if (active) change_page(NULL);
            else close_panel(k);
        } else if (k == SIGMA_KEY_RIGHT) {
            if (!active || view.kind == SIGMA_PB_RETRY) activate();
        } else if (k == SIGMA_KEY_CENTER) {
            activate();
        } else if (k == SIGMA_KEY_UP) delta = -1;
        else if (k == SIGMA_KEY_DOWN) delta = 1;
        else if (k == SIGMA_KEY_SHUTTER_HALF || k == SIGMA_KEY_SHUTTER_FULL ||
                 k == SIGMA_KEY_PLAYBACK || sigma_pb_exit_key(k)) close_panel(0);
    }
    if (delta && view.count) {
        panel.selected = (panel.selected + delta + view.count) % view.count;
        touch = -1;
        dirty = 1;
    }
    pthread_mutex_unlock(&lock);
}

void sigma_pb_tick(void)
{
    char title[96] = "";
    int paint = 0, partial = 0, root = 0;
    pthread_mutex_lock(&lock);
    if (request) {
        if (!opened && !sigma_input_is_menu_open() && sigma_input_get_mode() == SIGMA_MODE_MENU &&
            sigma_pb_available()) begin(request);
        request = NULL;
    }
    uint64_t now = pb_ms();
    if (opened && (close_request || !sigma_input_is_menu_open() || sigma_input_get_mode() != SIGMA_MODE_MENU ||
                   !sigma_pb_available() || current_uid() != uid)) close_panel(0);
    close_request = 0;
    int clear = opened ? 0 : hide;
    if (opened) {
        SigmaLang lang = sigma_language();
        /* The playback plug-in ABI still takes a Chinese/English boolean. */
        int zh = lang == SIGMA_LANG_ZH;
        if ((int)lang != language) { language = (int)lang; force = dirty = 1; }
        if (!active && dirty) {
            view.kind = SIGMA_PB_LIST;
            view.count = count;
            for (int i = 0; i < count; ++i)
                snprintf(view.rows[i].label, sizeof(view.rows[i].label), "%s", tools[i]->title);
            force = 0;
        } else if (active && (force || now >= next_frame)) {
            SigmaPbKind prev = view.kind;
            if (active->snapshot(&view, force, zh)) {
                partial = !dirty && prev == SIGMA_PB_PROGRESS && view.kind == prev;
                dirty = 1;
                touch = -1;
            }
            if (view.kind != SIGMA_PB_LIST || view.count < 0 || view.count > SIGMA_PB_MAX_ROWS)
                view.count = 0;
            force = 0;
            next_frame = now + (view.kind == SIGMA_PB_PROGRESS ? 150 : 50);
        }
        if (dirty) {
            if (panel.selected >= view.count) panel.selected = 0;
            snprintf(title, sizeof(title), "%s", active ? active->title : sigma_tr("Playback", "回放工具", "Wiedergabe"));
            root = !active;
            paint = 1;
            dirty = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    /* Scene transitions may cancel a queued UI task. Only a completed hide
     * releases the visible layer. All DDD operations stay on this worker. */
    if (clear) {
        int rc = pilot_ux_overlay_hide(&panel.ov);
        if (!rc) hide = 0;
        if (api && api->mlog && api->mlog->print && (!rc || hide == 1)) {
            char msg[80];
            snprintf(msg, sizeof(msg), "SIGMA_PB hide rc=%d attempts=%d", rc, clear);
            api->mlog->print(api->mlog, msg);
        }
        if (rc && hide < 1000000) ++hide;
    }
    if (paint) {
        uint64_t started = pb_ms();
        int rc = pb_paint(title, partial, first_row(), root);
        paint_ms += pb_ms() - started;
        ++frames;
        if (rc) ++errors;
        if (rc) {
            if (api->mlog && api->mlog->print) {
                char msg[80];
                snprintf(msg, sizeof(msg), "SIGMA_PB present rc=%d partial=%d", rc, partial);
                api->mlog->print(api->mlog, msg);
            }
            pthread_mutex_lock(&lock);
            close_panel(0);
            pthread_mutex_unlock(&lock);
        }
    }
}
