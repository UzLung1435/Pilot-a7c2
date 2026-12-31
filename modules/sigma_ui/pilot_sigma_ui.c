#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_ui.h"
#include "pilot_compat.h"
#include "pilot_sdk.h"
#include "pilot_mod_util.h"
#include "pilot_ui.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

PILOT_MODULE_META("sigma_ui", "0.1.0-test.7", "live_ui=1 playback=1")

#ifdef PILOT_MODEL_A7C2
__attribute__((visibility("default"), used))
const char pilot_module_model_a7c2[] = "a7c2";
#endif

typedef struct {
    int mode;
    int osd;
    int dial_queue;
    int trigger;
    int dial_front;
    int dial_rear;
    int dial_wheel;
} SigmaConfig;

static const PilotConfigInt k_sigma_cfg_fields[] = {
    { "mode",       offsetof(SigmaConfig, mode),       SIGMA_MODE_MENU,       0, 2 },
    { "osd",        offsetof(SigmaConfig, osd),        0,                     0, 1 },
    { "dial_queue", offsetof(SigmaConfig, dial_queue), 0,                     0, 1 },
    { "trigger",    offsetof(SigmaConfig, trigger),    SIGMA_TRIG_FN_HOLD,    0, SIGMA_TRIG_COUNT - 1 },
    { "dial_front", offsetof(SigmaConfig, dial_front), SIGMA_DIAL_ROLE_VALUE, 0, SIGMA_DIAL_ROLE_COUNT - 1 },
    { "dial_rear",  offsetof(SigmaConfig, dial_rear),  SIGMA_DIAL_ROLE_NAV,   0, SIGMA_DIAL_ROLE_COUNT - 1 },
    { "dial_wheel", offsetof(SigmaConfig, dial_wheel), SIGMA_DIAL_ROLE_NAV,   0, SIGMA_DIAL_ROLE_COUNT - 1 },
};

static const PilotConfigSchema k_sigma_cfg_schema = {
    .fields        = k_sigma_cfg_fields,
    .count         = sizeof(k_sigma_cfg_fields) / sizeof(k_sigma_cfg_fields[0]),
    .object_size   = sizeof(SigmaConfig),
    .text_capacity = 128u,
};

static const PilotApi *g_api;
static PilotSdk        g_sdk_storage;
static const PilotSdk *g_sdk;
static pthread_mutex_t g_cfg_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static SigmaConfig     g_cfg = {
    SIGMA_MODE_MENU, 0, 0, SIGMA_TRIG_FN_HOLD,
    SIGMA_DIAL_ROLE_VALUE, SIGMA_DIAL_ROLE_NAV, SIGMA_DIAL_ROLE_NAV
};

static void mlogf(const char *fmt, ...)
{
    if (!g_api || !g_api->mlog || !g_api->mlog->print)
        return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (void)g_api->mlog->print(g_api->mlog, buf);
}

static void sleep_ms(unsigned int ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}

static int clamp_i(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void sigma_load_config(void)
{
    if (!g_sdk || !g_sdk->config || !g_sdk->config->load)
        return;
    SigmaConfig loaded = {
        SIGMA_MODE_MENU, 0, 0, SIGMA_TRIG_FN_HOLD,
        SIGMA_DIAL_ROLE_VALUE, SIGMA_DIAL_ROLE_NAV, SIGMA_DIAL_ROLE_NAV
    };
    (void)g_sdk->config->load(g_sdk->config, "settings.cfg", &loaded, &k_sigma_cfg_schema);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg = loaded;
    pthread_mutex_unlock(&g_cfg_lock);
}

static void sigma_save_config(void)
{
    if (!g_sdk || !g_sdk->config || !g_sdk->config->save)
        return;
    pthread_mutex_lock(&g_cfg_lock);
    SigmaConfig snap = g_cfg;
    pthread_mutex_unlock(&g_cfg_lock);
    (void)g_sdk->config->save(g_sdk->config, "settings.cfg", &snap, &k_sigma_cfg_schema);
}

static void on_opt_mode(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = clamp_i(opt->value, SIGMA_MODE_OFF, SIGMA_MODE_SNIFF);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.mode = next;
    pthread_mutex_unlock(&g_cfg_lock);
    if (next != SIGMA_MODE_MENU) {
        sigma_pb_request_close();
        sigma_menu_close();
        sigma_input_set_menu_open(0, 0u);
    }
    sigma_input_set_mode(next);
    sigma_overlay_on_mode_change(next);
    sigma_save_config();
    mlogf("SIGMA_UI_MODE mode=%d", next);
}

static void on_opt_osd(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = opt->value ? 1 : 0;
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.osd = next;
    pthread_mutex_unlock(&g_cfg_lock);
    sigma_overlay_set_enabled(next);
    sigma_save_config();
}

static const char *const k_mode_choices_en[] = {
    "Off",
    "Pilot Quick Menu",
    "Key Sniffer",
};

static const char *const k_mode_choices_zh[] = {
    "关闭",
    "Pilot 快捷菜单",
    "按键嗅探 (Sniffer)",
};

static const char *const k_mode_choices_de[] = {
    "Aus",
    "Pilot-Schnellmenü",
    "Tastentest",
};

static const char *const k_trigger_choices_en[] = {
    "Hold Fn",
    "Hold MENU",
    "Tap C1",
    "Hold C3",
    "Tap Fn",
    "Hold AF-ON",
};

static const char *const k_trigger_choices_zh[] = {
    "长按 Fn",
    "长按 MENU",
    "单按 C1",
    "长按 C3",
    "单按 Fn",
    "长按 AF-ON",
};

static const char *const k_trigger_choices_de[] = {
    "Fn halten",
    "MENU halten",
    "C1 drücken",
    "C3 halten",
    "Fn drücken",
    "AF-ON halten",
};

static const char *const k_dial_role_choices_en[] = {
    "Navigate",
    "Adjust Value",
    "None",
};

static const char *const k_dial_role_choices_zh[] = {
    "调整选中",
    "切换值",
    "无",
};

static const char *const k_dial_role_choices_de[] = {
    "Navigieren",
    "Wert ändern",
    "Keine",
};

static const char *const k_toggle_choices_en[] = {
    "Off",
    "On",
};

static const char *const k_toggle_choices_zh[] = {
    "关闭",
    "开启",
};

static const char *const k_toggle_choices_de[] = {
    "Aus",
    "Ein",
};

static const PilotUiOptionText k_sigma_texts_en[] = {
    { .label = "SigmaUI Mode", .choices = k_mode_choices_en },
    { .label = "Trigger",      .choices = k_trigger_choices_en },
    { .label = "Front Dial",   .choices = k_dial_role_choices_en },
    { .label = "Rear Dial",    .choices = k_dial_role_choices_en },
    { .label = "Control Wheel",.choices = k_dial_role_choices_en },
    { .label = "Sniffer OSD",  .choices = k_toggle_choices_en },
};

static const PilotUiOptionText k_sigma_texts_zh[] = {
    { .label = "SigmaUI 模式", .choices = k_mode_choices_zh },
    { .label = "呼出方式",     .choices = k_trigger_choices_zh },
    { .label = "前拨轮",       .choices = k_dial_role_choices_zh },
    { .label = "后拨轮",       .choices = k_dial_role_choices_zh },
    { .label = "控制转盘",     .choices = k_dial_role_choices_zh },
    { .label = "嗅探 OSD 显示",.choices = k_toggle_choices_zh },
};

static const PilotUiOptionText k_sigma_texts_de[] = {
    { .label = "SigmaUI-Modus", .choices = k_mode_choices_de },
    { .label = "Aufruf", .choices = k_trigger_choices_de },
    { .label = "Vorderes Rad", .choices = k_dial_role_choices_de },
    { .label = "Hinteres Rad", .choices = k_dial_role_choices_de },
    { .label = "Steuerrad", .choices = k_dial_role_choices_de },
    { .label = "Tastentest-Anzeige", .choices = k_toggle_choices_de },
};

static const PilotUiLangTexts k_sigma_langs[] = {
    { .language = "en", .items = k_sigma_texts_en, .item_count = 6 },
    { .language = "zh", .items = k_sigma_texts_zh, .item_count = 6 },
    { .language = "de", .items = k_sigma_texts_de, .item_count = 6 },
};

static void on_opt_trigger(PilotUiOption *opt, void *user);
static void on_opt_dial_front(PilotUiOption *opt, void *user);
static void on_opt_dial_rear(PilotUiOption *opt, void *user);
static void on_opt_dial_wheel(PilotUiOption *opt, void *user);

static PilotUiOption g_sigma_opts[] = {
    {
        .label        = "SigmaUI Mode",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = SIGMA_MODE_MENU,
        .choices      = k_mode_choices_en,
        .choice_count = 3,
        .on_change    = on_opt_mode,
    },
    {
        .label        = "Trigger",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = SIGMA_TRIG_FN_HOLD,
        .choices      = k_trigger_choices_en,
        .choice_count = SIGMA_TRIG_COUNT,
        .on_change    = on_opt_trigger,
    },
    {
        .label        = "Front Dial",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = SIGMA_DIAL_ROLE_VALUE,
        .choices      = k_dial_role_choices_en,
        .choice_count = SIGMA_DIAL_ROLE_COUNT,
        .on_change    = on_opt_dial_front,
    },
    {
        .label        = "Rear Dial",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = SIGMA_DIAL_ROLE_NAV,
        .choices      = k_dial_role_choices_en,
        .choice_count = SIGMA_DIAL_ROLE_COUNT,
        .on_change    = on_opt_dial_rear,
    },
    {
        .label        = "Control Wheel",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = SIGMA_DIAL_ROLE_NAV,
        .choices      = k_dial_role_choices_en,
        .choice_count = SIGMA_DIAL_ROLE_COUNT,
        .on_change    = on_opt_dial_wheel,
    },
    {
        .label        = "Sniffer OSD",
        .kind         = PILOT_UI_OPT_ENUM,
        .value        = 0,
        .choices      = k_toggle_choices_en,
        .choice_count = 2,
        .on_change    = on_opt_osd,
    },
};

static void on_opt_dial_front(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = clamp_i(opt ? opt->value : SIGMA_DIAL_ROLE_VALUE, 0, SIGMA_DIAL_ROLE_COUNT - 1);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.dial_front = next;
    pthread_mutex_unlock(&g_cfg_lock);
    g_sigma_opts[2].value = next;
    sigma_save_config();
    mlogf("SIGMA_UI_DIAL front=%d", next);
}

static void on_opt_dial_rear(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = clamp_i(opt ? opt->value : SIGMA_DIAL_ROLE_NAV, 0, SIGMA_DIAL_ROLE_COUNT - 1);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.dial_rear = next;
    pthread_mutex_unlock(&g_cfg_lock);
    g_sigma_opts[3].value = next;
    sigma_save_config();
    mlogf("SIGMA_UI_DIAL rear=%d", next);
}

static void on_opt_dial_wheel(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = clamp_i(opt ? opt->value : SIGMA_DIAL_ROLE_NAV, 0, SIGMA_DIAL_ROLE_COUNT - 1);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.dial_wheel = next;
    pthread_mutex_unlock(&g_cfg_lock);
    g_sigma_opts[4].value = next;
    sigma_save_config();
    mlogf("SIGMA_UI_DIAL wheel=%d", next);
}

int sigma_ui_get_dial_role(int dial_id)
{
    pthread_mutex_lock(&g_cfg_lock);
    int v = SIGMA_DIAL_ROLE_NAV;
    if (dial_id == SIGMA_DIAL_ID_FRONT) v = g_cfg.dial_front;
    else if (dial_id == SIGMA_DIAL_ID_REAR) v = g_cfg.dial_rear;
    else if (dial_id == SIGMA_DIAL_ID_WHEEL) v = g_cfg.dial_wheel;
    pthread_mutex_unlock(&g_cfg_lock);
    return clamp_i(v, 0, SIGMA_DIAL_ROLE_COUNT - 1);
}

void sigma_ui_set_dial_role(int dial_id, int role)
{
    int next = clamp_i(role, 0, SIGMA_DIAL_ROLE_COUNT - 1);
    if (dial_id == SIGMA_DIAL_ID_FRONT) {
        g_sigma_opts[2].value = next;
        on_opt_dial_front(&g_sigma_opts[2], NULL);
    } else if (dial_id == SIGMA_DIAL_ID_REAR) {
        g_sigma_opts[3].value = next;
        on_opt_dial_rear(&g_sigma_opts[3], NULL);
    } else if (dial_id == SIGMA_DIAL_ID_WHEEL) {
        g_sigma_opts[4].value = next;
        on_opt_dial_wheel(&g_sigma_opts[4], NULL);
    }
}

static void on_opt_trigger(PilotUiOption *opt, void *user)
{
    (void)user;
    int next = clamp_i(opt ? opt->value : SIGMA_TRIG_FN_HOLD, 0, SIGMA_TRIG_COUNT - 1);
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg.trigger = next;
    pthread_mutex_unlock(&g_cfg_lock);
    g_sigma_opts[1].value = next;
    sigma_input_set_trigger(next);
    sigma_save_config();
    mlogf("SIGMA_UI_TRIGGER trig=%d", next);
}

int sigma_ui_get_trigger_setting(void)
{
    pthread_mutex_lock(&g_cfg_lock);
    int v = g_cfg.trigger;
    pthread_mutex_unlock(&g_cfg_lock);
    return v;
}

void sigma_ui_set_trigger_setting(int trigger_mode)
{
    int next = clamp_i(trigger_mode, 0, SIGMA_TRIG_COUNT - 1);
    g_sigma_opts[1].value = next;
    on_opt_trigger(&g_sigma_opts[1], NULL);
}

int sigma_ui_get_osd_setting(void)
{
    pthread_mutex_lock(&g_cfg_lock);
    int v = g_cfg.osd;
    pthread_mutex_unlock(&g_cfg_lock);
    return v;
}

static void log_event(const SigmaInputEvent *ev)
{
    const char *name = sigma_key_name(ev->words[0], ev->source);
    if (ev->source == SIGMA_SRC_INFRA_WRAPPER) {
        mlogf("SIGMA_EVT src=WRAP q=0x%08x sz=%u w0=0x%x(%s) w1=0x%08x w2=0x%08x w3=0x%08x w4=0x%08x",
              ev->queue, ev->msg_size, ev->words[0], name,
              ev->words[1], ev->words[2], ev->words[3], ev->words[4]);
    } else {
        mlogf("SIGMA_EVT src=APP q=0x%08x sz=%u swl=%u k0=0x%04x(%s) w1=0x%x w2=0x%x w3=0x%x w4=0x%x w5=0x%x",
              ev->queue, ev->msg_size, (unsigned)ev->swallowed,
              ev->words[0], name, ev->words[1], ev->words[2],
              ev->words[3], ev->words[4], ev->words[5]);
    }
}

static uint64_t worker_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static void wait_for_canvas_ready(void)
{
    typedef int (*CanvasReadyFn)(void);
    void *sym = dlsym(RTLD_DEFAULT, "pilot_canvas_hooks_ready_v1");
    CanvasReadyFn ready_fn = NULL;
    if (sym && sizeof(ready_fn) == sizeof(sym))
        memcpy(&ready_fn, &sym, sizeof(ready_fn));
    if (ready_fn) {
        for (int i = 0; i < 300; ++i) { /* up to 6s, 20ms step */
            if (ready_fn())
                return;
            sleep_ms(20u);
        }
        return;
    }
    /* Fallback for older pilot_canvas.so without readiness export. */
    sleep_ms(600u);
}

static void *sigma_worker(void *arg)
{
    (void)arg;
    (void)setpriority(PRIO_PROCESS, 0, -10);
    /* Wait for pilot_canvas.so probe & hook installation so SigmaUI chains
     * cleanly over Canvas touch/input GOT slots and tex_overlay is ready. */
    wait_for_canvas_ready();

    uintptr_t next_fn = 0;
    int installed = sigma_input_install(g_api, &next_fn);
    int lv_hide_ok = sigma_lv_hide_install(g_api);
    mlogf("SIGMA_UI_HOOK installed=%d lv_hide=%d next=0x%lx mode=%d trig=%d osd=%d dial=%d",
          installed, lv_hide_ok, (unsigned long)next_fn,
          g_cfg.mode, g_cfg.trigger, g_cfg.osd, g_cfg.dial_queue);

    sigma_menu_set_api(g_api);
    sigma_menu_init();
    sigma_overlay_init();
    sigma_overlay_set_enabled(g_cfg.osd);
    sigma_input_set_watch_dial(g_cfg.dial_queue);
    sigma_input_set_trigger(g_cfg.trigger);
    sigma_input_set_mode(g_cfg.mode);
    sigma_overlay_on_mode_change(g_cfg.mode);

    uint64_t last_dropped = 0;
    uint64_t next_fg_check_ms = 0;
    for (;;) {
        SigmaInputEvent ev;
        int mode = sigma_input_get_mode();
        if (mode == SIGMA_MODE_MENU && sigma_menu_is_open()) {
            uint64_t now = worker_now_ms();
            if (now >= next_fg_check_ms) {
                next_fg_check_ms = now + 100u;
                if (!sigma_input_regular_allowed()) {
                    sigma_menu_close();
                    sigma_input_set_menu_open(0, 0);
                }
            }
        } else {
            next_fg_check_ms = 0;
        }
        if (mode == SIGMA_MODE_MENU && !sigma_menu_is_open() && !sigma_pb_opened()) {
            int hold = sigma_input_poll_hold_trigger();
            if (hold == 2) sigma_pb_open();
            else if (hold == 1) {
                if (sigma_input_regular_allowed()) {
                    sigma_menu_open();
                    mlogf("SIGMA_MENU open (hold)");
                } else sigma_input_set_menu_open(0, 0);
            }
        }
        while (sigma_input_pop(&ev)) {
            if (mode == SIGMA_MODE_MENU) {
                if (sigma_menu_get_sniffer_log())
                    log_event(&ev);
                if (sigma_pb_opened()) { sigma_pb_event(&ev); continue; }
                if (!sigma_menu_is_open()) {
                    int trig = sigma_input_get_trigger();
                    uint32_t tap_key = 0u;
                    if (trig == SIGMA_TRIG_C1_TAP) tap_key = SIGMA_KEY_C1;
                    else if (trig == SIGMA_TRIG_FN_TAP) tap_key = SIGMA_KEY_FN;
                    if (tap_key &&
                        ev.source == SIGMA_SRC_APP_INPUT &&
                        ev.words[0] == tap_key && ev.words[2] == 1u) {
                        if (sigma_input_regular_allowed()) {
                            sigma_menu_open();
                            mlogf("SIGMA_MENU open key=0x%04x", tap_key);
                        } else sigma_input_set_menu_open(0, tap_key);
                    }
                } else {
                    uint32_t close_key = 0u;
                    if (!sigma_menu_handle_event(&ev, &close_key)) {
                        sigma_input_set_menu_open(0, close_key);
                        mlogf("SIGMA_MENU close key=0x%04x", ev.words[0]);
                    }
                }
            } else if (mode == SIGMA_MODE_SNIFF) {
                log_event(&ev);
                sigma_overlay_on_event(&ev, mode);
            }
        }
        if (mode == SIGMA_MODE_MENU) {
            sigma_menu_render_if_dirty();
            sigma_menu_tick();
        }

        sigma_pb_tick();
        uint64_t dropped = sigma_input_dropped_count();
        if (dropped != last_dropped) {
            last_dropped = dropped;
            mlogf("SIGMA_EVT_DROP total=%llu", (unsigned long long)dropped);
        }
        sigma_input_wait(sigma_menu_is_open() ? 12u : 15u);
    }
    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    const size_t needed = offsetof(PilotApi, mlog) + sizeof(api->mlog);
    if (!pm_api_compatible(api, needed) ||
        !(api->feature_flags & PILOT_FEATURE_APPFW_MEMORY) ||
        !api->memory_read || !api->memory_patch) {
        return PILOT_STATUS_UNSUPPORTED;
    }

    pthread_mutex_lock(&g_init_lock);
    if (g_api) {
        pthread_mutex_unlock(&g_init_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_sdk = pilot_sdk_bind(&g_sdk_storage, api);
    pthread_mutex_unlock(&g_init_lock);

    sigma_load_config();
    g_sigma_opts[0].value = g_cfg.mode;
    g_sigma_opts[1].value = g_cfg.trigger;
    g_sigma_opts[2].value = g_cfg.dial_front;
    g_sigma_opts[3].value = g_cfg.dial_rear;
    g_sigma_opts[4].value = g_cfg.dial_wheel;
    g_sigma_opts[5].value = g_cfg.osd;

    const PilotUiMenuSpec menu_spec = {
        .struct_size  = sizeof(PilotUiMenuSpec),
        .options      = g_sigma_opts,
        .option_count = sizeof(g_sigma_opts) / sizeof(g_sigma_opts[0]),
        .langs        = k_sigma_langs,
        .lang_count   = sizeof(k_sigma_langs) / sizeof(k_sigma_langs[0]),
    };
    (void)pilot_ui_register_menu("pilot_sigma_ui.so", &menu_spec);

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return PILOT_STATUS_SYSTEM;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int rc = pthread_create(&th, &attr, sigma_worker, NULL);
    pthread_attr_destroy(&attr);
    return rc == 0 ? PILOT_STATUS_OK : PILOT_STATUS_SYSTEM;
}
