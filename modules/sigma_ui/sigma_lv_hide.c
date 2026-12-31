#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_ui.h"
#include "pilot_canvas.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

typedef void (*LvUpdateFn)(void *presenter, uint32_t flag);
typedef void (*UpdateFrameFn)(void *ws);
typedef void (*WidgetSetAlphaFn)(void *widget, uint8_t alpha);
typedef uint8_t (*WidgetGetAlphaFn)(const void *widget);
typedef void (*WidgetSetModeFn)(void *widget, int mode);
typedef int (*WidgetGetModeFn)(const void *widget);
typedef void (*MpSyncFn)(void *widget);
typedef void *(*WgtSysGetInstFn)(void);
typedef void (*WgtSysNotifyDrawFn)(void *sys);

static LvUpdateFn         g_next_lv_update;
static UpdateFrameFn      g_next_update_frame;
static WidgetSetAlphaFn   g_set_alpha;
static WidgetGetAlphaFn   g_get_alpha;
static WidgetSetModeFn    g_set_mode;
static WidgetGetModeFn    g_get_mode;
static MpSyncFn           g_mp_sync;
static WgtSysGetInstFn    g_wgt_sys_inst;
static WgtSysNotifyDrawFn g_wgt_notify_draw;

static const PilotApi    *g_lv_api;
static uintptr_t          g_appfw_base;
static int                g_installed;
static int                g_want_hide;
static int                g_applied_hide;
static void              *g_lv_presenter;

static void              *g_saved_widgets[SIGMA_LV_MAX_WIDGETS];
static uint8_t            g_saved_alpha[SIGMA_LV_MAX_WIDGETS];
static int                g_saved_mode[SIGMA_LV_MAX_WIDGETS];
static uint8_t            g_saved_is_mp[SIGMA_LV_MAX_WIDGETS];
static uint8_t            g_saved_valid[SIGMA_LV_MAX_WIDGETS];
static uint64_t           g_saved_count;

static void lv_logf(const char *msg)
{
    if (g_lv_api && g_lv_api->mlog && g_lv_api->mlog->print)
        (void)g_lv_api->mlog->print(g_lv_api->mlog, msg);
}

static uintptr_t find_appfw_base(void)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp)
        return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long lo = 0, hi = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s %llx", &lo, &hi, perms, &off) == 4) {
            if (off == 0 && perms[2] == 'x' && strstr(line, SIGMA_APPFW_MODULE)) {
                base = (uintptr_t)lo;
                break;
            }
        }
    }
    fclose(fp);
    return base;
}

static int is_mp_widget(const void *w)
{
    if (!w || !g_appfw_base)
        return 0;
    uintptr_t vt_addr = *(const uintptr_t *)w;
    if (vt_addr < g_appfw_base + APPFW_MP_VT_LO_OFF ||
        vt_addr >= g_appfw_base + APPFW_MP_VT_HI_OFF) {
        return 0;
    }
    const uintptr_t *vt = (const uintptr_t *)vt_addr;
    return vt[APPFW_MP_VT_SLOT_SYNC] == (g_appfw_base + APPFW_MP_SLOT_SYNC_FN_OFF);
}

#ifndef APPFW_VIEW_WIDGET_STRIDE
#define APPFW_VIEW_WIDGET_STRIDE sizeof(void *)
#endif

static uint64_t lv_widget_count(const uint8_t *view)
{
#ifdef APPFW_LV_LCD_WIDGET_COUNT
    (void)view;
    return (uint64_t)APPFW_LV_LCD_WIDGET_COUNT;
#else
    return *(const uint64_t *)(view + APPFW_VIEW_WIDGET_COUNT_OFF);
#endif
}

static void *lv_widget_at(uint8_t *view, uint64_t idx)
{
    void *w = NULL;
    memcpy(&w, view + APPFW_VIEW_WIDGETS_OFF + idx * APPFW_VIEW_WIDGET_STRIDE, sizeof(w));
    return w;
}

static void enforce_mp_hidden_ui(void *presenter)
{
    if (!presenter || !g_set_mode || !g_mp_sync)
        return;

    uint8_t *view = *(uint8_t **)((uint8_t *)presenter + APPFW_PRESENTER_VIEW_OFF);
    if (!view)
        return;
    uint64_t count = lv_widget_count(view);
    if (count == 0u || count > SIGMA_LV_MAX_WIDGETS)
        return;

    uint64_t limit = g_saved_count < count ? g_saved_count : count;
    for (uint64_t i = 0u; i < limit; ++i) {
        if (!g_saved_valid[i] || !g_saved_is_mp[i])
            continue;
        void *w = lv_widget_at(view, i);
        if (!w || w != g_saved_widgets[i])
            continue;
        int cur_mode = g_get_mode ? g_get_mode(w) : -1;
        uint16_t cached_vis = *(const uint16_t *)((const uint8_t *)w + APPFW_MP_CACHED_VIS_OFF);
        if (cur_mode != SIGMA_WIDGET_MODE_HIDE) {
            g_set_mode(w, SIGMA_WIDGET_MODE_HIDE);
            g_mp_sync(w);
        } else if (cached_vis != 0u) {
            g_mp_sync(w);
        }
    }
}

static void apply_lv_visibility_ui(void *presenter, int want_hide)
{
    if (!presenter || !g_set_alpha)
        return;

    uint8_t *view = *(uint8_t **)((uint8_t *)presenter + APPFW_PRESENTER_VIEW_OFF);
    if (!view)
        return;
    uint64_t count = lv_widget_count(view);
    if (count == 0u || count > SIGMA_LV_MAX_WIDGETS)
        return;

    int was_applied = g_applied_hide;

    if (want_hide) {
        unsigned mp_count = 0u;
        g_saved_count = count;
        for (uint64_t i = 0u; i < count; ++i) {
            if (i == APPFW_LV_LCD_TEXT_IDX)
                continue;
            void *w = lv_widget_at(view, i);
            if (!w)
                continue;
            int mp = is_mp_widget(w);
            if (!g_saved_valid[i] || g_saved_widgets[i] != w) {
                g_saved_widgets[i] = w;
                g_saved_alpha[i]   = g_get_alpha ? g_get_alpha(w) : 255u;
                g_saved_mode[i]    = g_get_mode ? g_get_mode(w) : 0;
                g_saved_is_mp[i]   = mp ? 1u : 0u;
                g_saved_valid[i]   = 1u;
            }
            if (g_saved_is_mp[i] && g_set_mode && g_mp_sync) {
                ++mp_count;
                if (!g_get_mode || g_get_mode(w) != SIGMA_WIDGET_MODE_HIDE) {
                    g_set_mode(w, SIGMA_WIDGET_MODE_HIDE);
                    g_mp_sync(w);
                } else if (*(const uint16_t *)((const uint8_t *)w + APPFW_MP_CACHED_VIS_OFF) != 0u) {
                    g_mp_sync(w);
                }
            } else {
                g_set_alpha(w, 0u);
            }
        }
        g_applied_hide = 1;
        if (was_applied != g_applied_hide) {
            char buf[96];
            snprintf(buf, sizeof(buf), "SIGMA_LV_HIDE_APPLY hide=1 count=%llu mp=%u",
                     (unsigned long long)count, mp_count);
            lv_logf(buf);
        }
    } else if (g_applied_hide) {
        unsigned mp_count = 0u;
        for (uint64_t i = 0u; i < count; ++i) {
            if (i == APPFW_LV_LCD_TEXT_IDX)
                continue;
            void *w = lv_widget_at(view, i);
            if (g_saved_valid[i] && g_saved_widgets[i] == w && w) {
                if (g_saved_is_mp[i] && g_set_mode && g_mp_sync) {
                    ++mp_count;
                    g_set_mode(w, g_saved_mode[i]);
                    g_mp_sync(w);
                } else {
                    g_set_alpha(w, g_saved_alpha[i]);
                }
            }
            g_saved_valid[i]   = 0u;
            g_saved_is_mp[i]   = 0u;
            g_saved_widgets[i] = NULL;
        }
        g_saved_count = 0u;
        g_applied_hide = 0;
        if (was_applied != g_applied_hide) {
            char buf[96];
            snprintf(buf, sizeof(buf), "SIGMA_LV_HIDE_APPLY hide=0 count=%llu mp=%u",
                     (unsigned long long)count, mp_count);
            lv_logf(buf);
        }
    }
}

static void sigma_lv_update_hook(void *presenter, uint32_t flag)
{
    __atomic_store_n(&g_lv_presenter, presenter, __ATOMIC_RELEASE);
    if (g_next_lv_update)
        g_next_lv_update(presenter, flag);

    int want = __atomic_load_n(&g_want_hide, __ATOMIC_ACQUIRE);
    if (want || g_applied_hide)
        apply_lv_visibility_ui(presenter, want);
}

static void sigma_update_frame_hook(void *ws)
{
    void *presenter = __atomic_load_n(&g_lv_presenter, __ATOMIC_ACQUIRE);
    int want = __atomic_load_n(&g_want_hide, __ATOMIC_ACQUIRE);
    if (presenter) {
        if (want != g_applied_hide)
            apply_lv_visibility_ui(presenter, want);
        else if (want && g_applied_hide)
            enforce_mp_hidden_ui(presenter);
    }

    if (g_next_update_frame)
        g_next_update_frame(ws);
}

int sigma_lv_hide_install(const PilotApi *api)
{
    if (__atomic_load_n(&g_installed, __ATOMIC_ACQUIRE))
        return 1;
    if (!api || !api->memory_read || !api->memory_patch)
        return 0;

    uintptr_t base = find_appfw_base();
    if (!base)
        return 0;

    union { void *p; WidgetSetAlphaFn f; } u_sa;
    union { void *p; WidgetGetAlphaFn f; } u_ga;
    union { void *p; WidgetSetModeFn f; } u_sm;
    union { void *p; WidgetGetModeFn f; } u_gm;
    union { void *p; WgtSysGetInstFn f; } u_wi;
    union { void *p; WgtSysNotifyDrawFn f; } u_nd;

    u_sa.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_SET_ALPHA);
    u_ga.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_GET_ALPHA);
    u_sm.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_SET_MODE);
    u_gm.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_GET_MODE);
    u_wi.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_WIDGET_SYSTEM);
    u_nd.p = dlsym(RTLD_DEFAULT, SIGMA_SYM_NOTIFY_DRAW);

    g_set_alpha       = u_sa.f;
    g_get_alpha       = u_ga.f;
    g_set_mode        = u_sm.f;
    g_get_mode        = u_gm.f;
    g_wgt_sys_inst    = u_wi.f;
    g_wgt_notify_draw = u_nd.f;

    if (!g_set_alpha)
        return 0;

    g_lv_api     = api;
    g_appfw_base = base;
    g_mp_sync    = (MpSyncFn)(base + APPFW_MP_SYNC_FN_OFF);

    uintptr_t slot = base + APPFW_LV_LCD_VTABLE_UPDATE_OFF;
    uintptr_t cur = 0u;
    if (api->memory_read(slot, &cur, sizeof(cur)) != PILOT_STATUS_OK || !cur)
        return 0;
    if (cur != (uintptr_t)sigma_lv_update_hook) {
        g_next_lv_update = (LvUpdateFn)cur;
        uintptr_t repl = (uintptr_t)sigma_lv_update_hook;
        if (api->memory_patch(slot, &cur, &repl, sizeof(repl)) != PILOT_STATUS_OK) {
            g_next_lv_update = NULL;
            return 0;
        }
    }

    uintptr_t ugot = base + APPFW_GOT_UPDATE_FRAME;
    uintptr_t ucur = 0u;
    if (api->memory_read(ugot, &ucur, sizeof(ucur)) == PILOT_STATUS_OK && ucur &&
        ucur != (uintptr_t)sigma_update_frame_hook) {
        g_next_update_frame = (UpdateFrameFn)ucur;
        uintptr_t urepl = (uintptr_t)sigma_update_frame_hook;
        if (api->memory_patch(ugot, &ucur, &urepl, sizeof(urepl)) != PILOT_STATUS_OK)
            g_next_update_frame = NULL;
    }

    __atomic_store_n(&g_installed, 1, __ATOMIC_RELEASE);
    return 1;
}

static void lv_visibility_ui_task(void *user)
{
    (void)user;
    void *presenter = __atomic_load_n(&g_lv_presenter, __ATOMIC_ACQUIRE);
    int want = __atomic_load_n(&g_want_hide, __ATOMIC_ACQUIRE);
    if (presenter)
        apply_lv_visibility_ui(presenter, want);
}

int sigma_lv_hide_is_installed(void)
{
    return __atomic_load_n(&g_installed, __ATOMIC_ACQUIRE);
}

void sigma_lv_set_hidden_deferred(int hidden)
{
    int h = hidden ? 1 : 0;
    __atomic_store_n(&g_want_hide, h, __ATOMIC_RELEASE);
    if (pilot_canvas_set_text_suppressed(h) != PILOT_STATUS_OK &&
        g_wgt_sys_inst && g_wgt_notify_draw) {
        void *sys = g_wgt_sys_inst();
        if (sys)
            g_wgt_notify_draw(sys);
    }
}

void sigma_lv_sync_ui(void)
{
    void *presenter = __atomic_load_n(&g_lv_presenter, __ATOMIC_ACQUIRE);
    int want = __atomic_load_n(&g_want_hide, __ATOMIC_ACQUIRE);
    if (presenter && want != g_applied_hide)
        apply_lv_visibility_ui(presenter, want);
}

void sigma_lv_set_hidden(int hidden)
{
    int h = hidden ? 1 : 0;
    __atomic_store_n(&g_want_hide, h, __ATOMIC_RELEASE);
    PilotStatus sup_st = pilot_canvas_set_text_suppressed(h);
    if (__atomic_load_n(&g_lv_presenter, __ATOMIC_ACQUIRE))
        (void)pilot_canvas_run_on_ui(lv_visibility_ui_task, NULL);
    else if (sup_st != PILOT_STATUS_OK && g_wgt_sys_inst && g_wgt_notify_draw) {
        void *sys = g_wgt_sys_inst();
        if (sys)
            g_wgt_notify_draw(sys);
    }
}
