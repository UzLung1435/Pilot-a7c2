// SPDX-License-Identifier: GPL-3.0-only
// Avoid C23 scanf/strtol redirects when cross-building for camera glibc 2.25.
#define _DEFAULT_SOURCE
#include "pilot_ui.h"
#include "pilot_config.h"
#include "pilot_mod_util.h"
#include "../../video_modes/video_mode_patches.h"
#include "vph.h"
#include <pthread.h>

#ifndef PILOT_MODEL_A6700
#error LCD panel commands require ILCE-6700
#endif
PILOT_MODULE_META("lcdcal", "0.2.0-test.1", "lcd=1,chart=1,playback=1")
PILOT_DECLARE_MODULE_MODEL();

static const PilotApi *pilot;

static int sync_panel(const PilotCpMemApi *cp, uint32_t start, uint32_t end)
{
    if (pilot && pilot->cp_mem == cp && vmod_cp_dcache_flush_range(pilot, start, end))
        return 1;
    pm_emit_log(pilot, "LCD CP cache sync failed");
    return 0;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int selected[PARAMS], applied[PARAMS];
static Session session;

#include "live.h"
static const char *const keys[] = {"temp","tint","sat","contrast","gamma","red","green","blue"};

static int save(const int *p)
{
    char cfg[192];
    int used = 0;
    for (int i = 0; i < PARAMS; i++)
        used += snprintf(cfg+used, sizeof cfg-used, "%s=%d\n", keys[i], p[i]);
    return pm_config_write(pilot, "config.txt", cfg, sizeof cfg);
}

// SigmaUI and lcdcal can be loaded in either order on the input queue.
__attribute__((visibility("default"))) int pilot_lcdcal_editing_v1(void)
{
    pthread_mutex_lock(&lock);
    int active = editor.phase == EDITING;
    pthread_mutex_unlock(&lock);
    return active;
}

static int live_ready;

static int refresh_idle(const PilotCpMemApi *cp)
{
    for (int i = 0; i < 50; ++i) {
        uint32_t busy;
        if (!word(cp, REFRESH, &busy)) return 0;
        if (!busy) return 1;
        pm_sleep_ms(20);
    }
    return 0;
}

static void log_panel(const PilotCpMemApi *cp, const char *reason)
{
    uint32_t route = ~0u, mode = ~0u, kind = ~0u, flags = ~0u, control = ~0u, busy = ~0u;
    word(cp, ROUTE, &route);
    word(cp, MODE, &mode);
    word(cp, KIND, &kind);
    word(cp, SOURCE + 0x82ac, &flags);
    word(cp, SOURCE + 0x53e4, &control);
    word(cp, REFRESH, &busy);
    char msg[180];
    snprintf(msg, sizeof msg, "LCD %s route=%u mode=%u kind=%u flags=%x ctrl=%x refresh=%u",
             reason, route, mode, kind, flags, control, busy);
    pm_emit_log(pilot, msg);
}

#include "display_ap.h"

static int preview(const int *values)
{
    const PilotCpMemApi *cp = pilot->cp_mem;
    if (!PM_CP_HAS(cp, read)) return 0;
    if (!refresh_idle(cp)) {
        log_panel(cp, "busy before edit");
        return 0;
    }
    return display_preview(cp, values);
}

static void *edit_live(void *unused)
{
    (void)unused;
    uint64_t start = now_ms();
    // selected is the saved starting point. applied tracks what is actually
    // on the LCD, which can still be stock after a cold start.
    int current[PARAMS], zero[PARAMS] = {0};
    memcpy(current, applied, sizeof current);
    LcdStatus status = LCD_STATUS_CANCELLED;
    pm_emit_log(pilot, "LCD preview armed");
    int failed = 0, first = 1, verified = 0;
    uint64_t browsing = 0;
    int last_compare = -1;
    for (;;) {
        pthread_mutex_lock(&lock);
        Editor e = editor;
        if (e.phase == EDITING && e.retry) editor.retry = 0;
        if (e.phase == EDITING && !e.photo && !live_controller()) e.phase = editor.phase = CANCEL;
        pthread_mutex_unlock(&lock);
        if (e.phase == BROWSE) {
            if (!browsing) browsing = now_ms();
            if (now_ms() - browsing > 120000) break;
            if (!e.photo) ux.notify(ux.system());
            pm_sleep_ms(150);
            continue;
        }
        if (e.phase == ARMED) {
            if (now_ms() - start > 10000) {
                failed = 1;
                status = LCD_STATUS_UNAVAILABLE;
                break;
            }
            pm_sleep_ms(30);
            continue;
        }
        // OK commits the snapshot even if the UI already popped the page.
        if (e.phase == CANCEL || e.phase == CLOSED) break;
        const int *target = e.compare && e.phase != CONFIRM ? zero : e.values;
        if (e.unconfirmed && !e.retry) {
            pm_sleep_ms(30);
            continue;
        }
        if (e.retry || (first && session.active) || memcmp(current, target, sizeof current)) {
            if (!preview(target)) {
                // Keep the native page alive. Do not publish more commands
                // until OK, and never save a draft with an unknown result.
                if (session.recovery || session.active) disable_display(pilot->cp_mem);
                pthread_mutex_lock(&lock);
                int staying = editor.phase == EDITING;
                if (staying) {
                    editor.unconfirmed = 1;
                    editor.compare = editor.retry = 0;
                    ++editor.revision;
                }
                pthread_mutex_unlock(&lock);
                if (staying) {
                    pm_emit_log(pilot, "LCD preview unconfirmed, awaiting explicit retry");
                    pm_toast_show("lcdcal", 0, 36, 480, 32,
                                  lcd_ui_strings(e.language)->retry, 2500);
                    ux.notify(ux.system());
                    continue;
                }
                failed = 1;
                status = LCD_STATUS_CHANGED;
                break;
            }
            if (e.retry) {
                pthread_mutex_lock(&lock);
                editor.unconfirmed = editor.retry = 0;
                ++editor.revision;
                pthread_mutex_unlock(&lock);
                ux.notify(ux.system());
            }
            memcpy(current, target, sizeof current);
            if (!verified || last_compare != e.compare) {
                char msg[144];
                snprintf(msg, sizeof msg, "LCD preview compare=%d p=%d,%d,%d,%d,%d,%d,%d,%d",
                         e.compare, current[0], current[1], current[2], current[3],
                         current[4], current[5], current[6], current[7]);
                pm_emit_log(pilot, msg);
            }
            last_compare = e.compare;
            ++verified;
        }
        first = 0;
        if (e.phase == CONFIRM) {
            if (save(current)) {
                failed = 1;
                status = LCD_STATUS_NOT_SAVED;
                break;
            }
            memcpy(applied, current, sizeof applied);
            memcpy(selected, current, sizeof selected);
            status = LCD_STATUS_SAVED;
            break;
        }
        pm_sleep_ms(30);
    }
    pthread_mutex_lock(&lock);
    int unconfirmed = editor.unconfirmed;
    pthread_mutex_unlock(&lock);
    if (unconfirmed) {
        status = LCD_STATUS_DISCARDED;
        memset(applied, 0, sizeof applied);
    } else if (session.recovery || (failed && !first) || memcmp(current, applied, sizeof current)) {
        if (!preview(memcmp(applied, zero, sizeof applied) ? applied : NULL)) {
            failed = 1;
            status = LCD_STATUS_RESTORE_FAILED;
            disable_display(pilot->cp_mem);
            memset(applied, 0, sizeof applied);
        }
    }
    pthread_mutex_lock(&lock);
    Editor last = editor;
    pthread_mutex_unlock(&lock);
    char summary[160];
    snprintf(summary, sizeof summary,
             "LCD photo=%d chart=%d revisions=%u compare=%u/%u reset=%u c3=%u verified=%d",
             last.photo, last.chart, last.revision, last.c2_down, last.c2_up,
             last.resets, last.c3_down, verified);
    pm_emit_log(pilot, summary);
    snprintf(summary, sizeof summary, "LCD end p=%d,%d,%d,%d,%d,%d,%d,%d",
             last.values[0], last.values[1], last.values[2], last.values[3],
             last.values[4], last.values[5], last.values[6], last.values[7]);
    pm_emit_log(pilot, summary);
    pm_emit_log(pilot, lcd_status_log(status));
    close_requested = 1;
    ux.notify(ux.system());
    if (failed) pm_toast_show("lcdcal", 0, 36, 480, 32,
                              lcd_status_toast(last.language, status), 2500);
    return NULL;
}

static void start_photo_locked(void)
{
    editor = (Editor){.language = lcd_ui_language()};
    begin_photo(&editor);
    memcpy(editor.values, selected, sizeof selected);
    pthread_t worker;
    if (pthread_create(&worker, NULL, edit_live, NULL)) {
        editor.phase = CLOSED;
        return;
    }
    pthread_detach(worker);
}

static void start_editor(int chart, uint8_t *ctrl)
{
    pthread_mutex_lock(&lock);
    // The native menu can resume without another Live View frame. Only
    // reclaim a completed worker, never pop the newly active menu page.
    if (atomic_exchange(&close_requested, 0)) {
        manager = NULL;
        finish_editor_locked();
    }
    if (editor.phase != CLOSED) {
        int phase = editor.phase;
        pthread_mutex_unlock(&lock);
        char msg[64];
        snprintf(msg, sizeof msg, "LCD entry busy phase=%d", phase);
        pm_emit_log(pilot, msg);
        return;
    }
    editor = (Editor){.phase = ARMED, .chart = chart, .language = lcd_ui_language()};
    memcpy(editor.values, selected, sizeof selected);
    pthread_mutex_unlock(&lock);

    if (live_ready) manager = open_live(ctrl);
    pthread_t worker;
    if (manager && !pthread_create(&worker, NULL, edit_live, NULL)) {
        pthread_detach(worker);
        return;
    }
    close_live();
    pthread_mutex_lock(&lock);
    editor.phase = CLOSED;
    pthread_mutex_unlock(&lock);
    pm_emit_log(pilot, "LCD controls unavailable");
}

static void adjust(PilotUiOption *opt, void *unused)
{
    (void)unused;
    opt->value = 0;
    if (pending_action) *pending_action = 0;
    else pm_emit_log(pilot, "LCD missing live confirm");
}

static void adjust_chart(PilotUiOption *opt, void *unused)
{
    (void)unused;
    opt->value = 0;
    if (pending_action) *pending_action = 1;
    else pm_emit_log(pilot, "LCD missing chart confirm");
}

static PilotUiOption options[] = {
    {.kind = PILOT_UI_OPT_SUBMENU, .on_change = adjust},
    {.kind = PILOT_UI_OPT_SUBMENU, .on_change = adjust_chart},
};
static const PilotUiMenuSpec menu = {
    .struct_size = sizeof menu,
    .options = options,
    .option_count = 2,
    .langs = lcd_menu_langs,
    .lang_count = sizeof lcd_menu_langs / sizeof *lcd_menu_langs,
};

__attribute__((visibility("default"))) PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!pm_api_compatible(api, sizeof *api)) return PILOT_STATUS_INVALID_ARGUMENT;
    if (pilot) return PILOT_STATUS_OK;
    pilot = api;

    char cfg[192];
    if (pm_config_read(api, "config.txt", cfg, sizeof cfg) == PILOT_STATUS_OK) {
        for (int i = 0; i < PARAMS; i++)
            selected[i] = pm_config_int(cfg, keys[i], 0, -7, 7);
    }
    // Loading a saved selection never changes the panel at startup.
    PilotStatus rc = pilot_ui_register_menu("pilot_lcdcal.so", &menu);
    if (rc != PILOT_STATUS_OK) {
        pilot = NULL;
        return rc;
    }
    live_ready = install_live(pm_find_so_base("appFw.so"));
    if (!live_ready) pm_emit_log(pilot, "LCD native controls unavailable");
    return rc;
}
