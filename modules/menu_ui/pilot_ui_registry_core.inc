/*
 * Shared UI option / description / language registry core.
 * Pure POSIX + optional Sony Fsys (resolved via dlsym); zero appFw or libObj
 * offsets so any body (A6700, A7C2, FX30, ...) and any UI host (native MenuUI,
 * SigmaUI, custom Live UI) can share a single source of truth.
 */
#include "pilot_ui_registry.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PILOT_REG_CATALOG_MAX
#define PILOT_REG_CATALOG_MAX 64u
#endif
#ifndef PILOT_REG_ACTIVE_MAX
#define PILOT_REG_ACTIVE_MAX 32u
#endif
#ifndef PILOT_REG_NAME_CAP
#define PILOT_REG_NAME_CAP 65u
#endif
#ifndef PILOT_REG_MAX_OBSERVERS
#define PILOT_REG_MAX_OBSERVERS 8u
#endif

typedef struct {
    char module_name[PILOT_REG_NAME_CAP];
    char desc[256];
    int active;
} PilotRegDescEntry;

typedef struct {
    char module_name[PILOT_REG_NAME_CAP];
    PilotUiOption *options;
    size_t count;
    const PilotUiLangTexts *langs;
    size_t lang_count;
    PilotUiLangChangeFn on_lang_change;
    void *lang_user;
} PilotRegOptEntry;

typedef struct {
    PilotUiLangChangeFn on_lang;
    PilotUiRegistryDescObserverFn on_desc;
    void *user;
} PilotRegObserver;

static const char *const k_reg_lang_codes[PILOT_UI_LANG_COUNT] = {
    "en",
    "zh",
    "de",
};

static pthread_mutex_t g_reg_lock = PTHREAD_MUTEX_INITIALIZER;
static PilotRegOptEntry g_reg_opts[PILOT_REG_ACTIVE_MAX];
static size_t g_reg_opt_count;
static PilotRegDescEntry g_reg_descs[PILOT_REG_ACTIVE_MAX];
static size_t g_reg_desc_count;
static PilotRegObserver g_reg_observers[PILOT_REG_MAX_OBSERVERS];
static size_t g_reg_observer_count;

static PilotUiRegistryLegacyFallbackFn g_reg_legacy_fn;
static void *g_reg_legacy_user;

static int g_reg_lang = PILOT_UI_LANG_EN;
static uint32_t g_reg_version = 1u;
static char g_reg_drive_letter = 'E';
static const PilotApi *g_reg_api;
static char g_reg_cfg_dir[64] = "pilot_ui_registry";

static void reg_init_drive_letter_locked(void)
{
    if (g_reg_api && g_reg_api->get_module_dir) {
        const char *probe = g_reg_cfg_dir[0] ? g_reg_cfg_dir : "pilot_ui_registry";
        char dir[128];
        if (g_reg_api->get_module_dir(probe, dir, sizeof(dir)) == PILOT_STATUS_OK &&
            ((dir[0] >= 'A' && dir[0] <= 'Z') ||
             (dir[0] >= 'a' && dir[0] <= 'z'))) {
            g_reg_drive_letter = dir[0];
            return;
        }
    }
    typedef char (*fsys_drive_fn)(void);
    fsys_drive_fn fn = (fsys_drive_fn)dlsym(RTLD_DEFAULT, "Fsys_GetDriveLetter");
    if (fn) {
        char d = fn();
        if ((d >= 'A' && d <= 'Z') || (d >= 'a' && d <= 'z'))
            g_reg_drive_letter = d;
    }
}

static void reg_set_drive_letter(char drive_letter)
{
    if (!((drive_letter >= 'A' && drive_letter <= 'Z') ||
          (drive_letter >= 'a' && drive_letter <= 'z')))
        return;
    pthread_mutex_lock(&g_reg_lock);
    g_reg_drive_letter = drive_letter;
    pthread_mutex_unlock(&g_reg_lock);
}

static char reg_get_drive_letter(void)
{
    pthread_mutex_lock(&g_reg_lock);
    reg_init_drive_letter_locked();
    char d = g_reg_drive_letter;
    pthread_mutex_unlock(&g_reg_lock);
    return d;
}

static const char *reg_skip_ws(const char *p)
{
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        ++p;
    return p;
}

static const char *reg_parse_json_str(const char *p, char *out, size_t cap)
{
    p = reg_skip_ws(p);
    if (!p || *p != '"')
        return NULL;
    ++p;
    size_t n = 0u;
    while (*p && *p != '"') {
        char ch = *p++;
        if (ch == '\\' && *p) {
            char esc = *p++;
            ch = (esc == 'n') ? '\n' : (esc == 't') ? '\t' : esc;
        }
        if (n + 1u < cap)
            out[n++] = ch;
    }
    out[n] = '\0';
    return (*p == '"') ? (p + 1) : NULL;
}

static int reg_read_json_str_field(const char *json, const char *key,
                                   char *out, size_t cap)
{
    if (!json || !key || !out || cap < 2u)
        return 0;
    char needle[48];
    int n = snprintf(needle, sizeof(needle), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(needle))
        return 0;
    const char *p = strstr(json, needle);
    if (!p)
        return 0;
    p = strchr(p + n, ':');
    if (!p)
        return 0;
    if (reg_parse_json_str(p + 1, out, cap) && out[0])
        return 1;
    out[0] = '\0';
    return 0;
}

static int reg_read_fsys(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap < 2u)
        return 0;
    typedef int (*fsys_open_fn)(const char *, void **, int);
    typedef int (*fsys_read_fn)(void *, void *, size_t);
    typedef int (*fsys_close_fn)(void *);
    fsys_open_fn f_open = (fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    fsys_read_fn f_read = (fsys_read_fn)dlsym(RTLD_DEFAULT, "Fsys_Read");
    fsys_close_fn f_close = (fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    if (!f_open || !f_read || !f_close)
        return 0;

    void *h = NULL;
    if (f_open(path, &h, 1) != 0 || !h)
        return 0;

    size_t total = 0u;
    int err = 0;
    while (total + 1u < cap) {
        int n = f_read(h, buf + total, cap - 1u - total);
        if (n < 0) {
            err = 1;
            break;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    if (f_close(h) != 0)
        err = 1;
    buf[total] = '\0';
    return (!err && total > 0u) ? 1 : 0;
}

static int reg_write_fsys(const char *path, const char *data, size_t len)
{
    if (!path || (!data && len))
        return 0;
    typedef int (*fsys_open_fn)(const char *, void **, int);
    typedef int (*fsys_write_fn)(void *, const void *, size_t);
    typedef int (*fsys_flush_fn)(void *);
    typedef int (*fsys_close_fn)(void *);
    fsys_open_fn f_open = (fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    fsys_write_fn f_write = (fsys_write_fn)dlsym(RTLD_DEFAULT, "Fsys_Write");
    fsys_flush_fn f_flush = (fsys_flush_fn)dlsym(RTLD_DEFAULT, "Fsys_Flush");
    fsys_close_fn f_close = (fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    if (!f_open || !f_write || !f_flush || !f_close)
        return 0;

    void *h = NULL;
    if (f_open(path, &h, 0xE) != 0 || !h)
        return 0;

    int ok = 1;
    size_t written = 0u;
    while (written < len) {
        int n = f_write(h, data + written, len - written);
        if (n <= 0 || (size_t)n > len - written) {
            ok = 0;
            break;
        }
        written += (size_t)n;
    }
    if (ok && f_flush(h) != 0)
        ok = 0;
    if (f_close(h) != 0)
        ok = 0;
    return ok;
}

static int reg_parse_lang_value(const char *val, int *out_lang)
{
    if (!val || !out_lang)
        return 0;
    if ((!strncmp(val, "de", 2) && strchr(" \t\r\n", val[2]) != NULL) ||
        (val[0] == '2' && strchr(" \t\r\n", val[1]) != NULL)) {
        *out_lang = PILOT_UI_LANG_DE;
        return 1;
    }
    if (strncmp(val, "zh", 2) == 0 || val[0] == '1') {
        *out_lang = PILOT_UI_LANG_ZH;
        return 1;
    }
    if (strncmp(val, "en", 2) == 0 || val[0] == '0') {
        *out_lang = PILOT_UI_LANG_EN;
        return 1;
    }
    return 0;
}

static void reg_load_lang_config(const PilotApi *api, const char *preferred_dir)
{
    pthread_mutex_lock(&g_reg_lock);
    if (api)
        g_reg_api = api;
    if (preferred_dir && preferred_dir[0])
        snprintf(g_reg_cfg_dir, sizeof(g_reg_cfg_dir), "%.63s", preferred_dir);
    reg_init_drive_letter_locked();
    char drive = g_reg_drive_letter;
    char dir_name[64];
    snprintf(dir_name, sizeof(dir_name), "%.63s", g_reg_cfg_dir);
    pthread_mutex_unlock(&g_reg_lock);

    char buf[128] = "";
    int loaded = 0;

    char path[128];
    snprintf(path, sizeof(path), "%c:/pilot/modules/%.63s/config.txt",
             drive, dir_name);
    if (reg_read_fsys(path, buf, sizeof(buf))) {
        loaded = 1;
    } else if (strcmp(dir_name, "pilot_menu_ui") != 0) {
        snprintf(path, sizeof(path),
                 "%c:/pilot/modules/pilot_menu_ui/config.txt", drive);
        if (reg_read_fsys(path, buf, sizeof(buf)))
            loaded = 1;
    }

    if (!loaded && api && api->file && api->file->read) {
        if (api->file->read(api->file, "config.txt", buf, sizeof(buf)) == PILOT_STATUS_OK)
            loaded = 1;
    }
    if (!loaded)
        return;

    const char *p = strstr(buf, "lang=");
    if (!p)
        return;
    int parsed = PILOT_UI_LANG_EN;
    if (reg_parse_lang_value(p + 5, &parsed)) {
        pthread_mutex_lock(&g_reg_lock);
        g_reg_lang = parsed;
        pthread_mutex_unlock(&g_reg_lock);
    }
}

static int reg_save_lang_config(int lang_id)
{
    size_t idx = ((size_t)lang_id < (size_t)PILOT_UI_LANG_COUNT)
                     ? (size_t)lang_id
                     : 0u;
    char buf[32];
    snprintf(buf, sizeof(buf), "lang=%s\n", k_reg_lang_codes[idx]);

    pthread_mutex_lock(&g_reg_lock);
    reg_init_drive_letter_locked();
    char drive = g_reg_drive_letter;
    char dir_name[64];
    snprintf(dir_name, sizeof(dir_name), "%.63s", g_reg_cfg_dir);
    const PilotApi *api = g_reg_api;
    pthread_mutex_unlock(&g_reg_lock);

    char path[128];
    snprintf(path, sizeof(path), "%c:/pilot/modules/%.63s/config.txt",
             drive, dir_name);
    if (reg_write_fsys(path, buf, strlen(buf)))
        return 1;
    if (api && api->file && api->file->write &&
        api->file->write(api->file, "config.txt", buf) == PILOT_STATUS_OK) {
        return 1;
    }
    return 0;
}

static PilotRegOptEntry *reg_find_opt_locked(const char *module_name)
{
    if (!module_name || !module_name[0])
        return NULL;
    for (size_t i = 0u; i < g_reg_opt_count; ++i) {
        if (strcmp(g_reg_opts[i].module_name, module_name) == 0)
            return &g_reg_opts[i];
    }
    return NULL;
}

static PilotRegDescEntry *reg_find_desc_locked(const char *module_name)
{
    if (!module_name || !module_name[0])
        return NULL;
    for (size_t i = 0u; i < g_reg_desc_count; ++i) {
        if (strcmp(g_reg_descs[i].module_name, module_name) == 0)
            return &g_reg_descs[i];
    }
    return NULL;
}

static void reg_format_default_title(const char *module_name,
                                     char *out, size_t cap)
{
    if (!module_name || !out || cap < 2u)
        return;
    const char *start = module_name;
    if (strncmp(start, "pilot_", 6) == 0 && start[6] != '\0')
        start += 6;
    snprintf(out, cap, "%.63s", start);
    size_t len = strlen(out);
    if (len > 3u && strcmp(out + len - 3u, ".so") == 0)
        out[len - 3u] = '\0';
}

static int reg_read_module_meta_internal(const char *module_name,
                                         int lang_id,
                                         char drive,
                                         char *title_out, size_t title_cap,
                                         char *desc_out, size_t desc_cap)
{
    if (title_out && title_cap)
        title_out[0] = '\0';
    if (desc_out && desc_cap)
        desc_out[0] = '\0';
    if (!module_name || !module_name[0])
        return 0;

    char base[PILOT_REG_NAME_CAP];
    snprintf(base, sizeof(base), "%.64s", module_name);
    size_t len = strlen(base);
    if (len >= 3u && strcmp(base + len - 3u, ".so") == 0)
        base[len - 3u] = '\0';

    char base_no_pilot[PILOT_REG_NAME_CAP] = "";
    if (strncmp(base, "pilot_", 6) == 0)
        snprintf(base_no_pilot, sizeof(base_no_pilot), "%.58s", base + 6);

    size_t lidx = ((size_t)lang_id < (size_t)PILOT_UI_LANG_COUNT)
                      ? (size_t)lang_id
                      : 0u;
    const char *lang_code = k_reg_lang_codes[lidx];
    char title_lang_key[24];
    char desc_lang_key1[24];
    char desc_lang_key2[24];
    snprintf(title_lang_key, sizeof(title_lang_key), "title_%s", lang_code);
    snprintf(desc_lang_key1, sizeof(desc_lang_key1), "description_%s", lang_code);
    snprintf(desc_lang_key2, sizeof(desc_lang_key2), "desc_%s", lang_code);

    const char *names[3] = {module_name, base, base_no_pilot};
    char path[192];
    char json[2048];
    for (size_t i = 0u; i < 3u; ++i) {
        if (!names[i] || !names[i][0])
            continue;
        snprintf(path, sizeof(path), "%c:/pilot/modules/%.64s/config.json",
                 drive, names[i]);
        if (!reg_read_fsys(path, json, sizeof(json)))
            continue;
        if (title_out && title_cap > 1u) {
            if (!reg_read_json_str_field(json, title_lang_key, title_out, title_cap))
                (void)reg_read_json_str_field(json, "title", title_out, title_cap);
        }
        if (desc_out && desc_cap > 1u) {
            if (!reg_read_json_str_field(json, desc_lang_key1, desc_out, desc_cap) &&
                !reg_read_json_str_field(json, desc_lang_key2, desc_out, desc_cap) &&
                !reg_read_json_str_field(json, "description", desc_out, desc_cap))
                (void)reg_read_json_str_field(json, "desc", desc_out, desc_cap);
        }
        return 1;
    }
    return 0;
}

static int reg_read_module_meta(const char *module_name,
                                char *title_out, size_t title_cap,
                                char *desc_out, size_t desc_cap)
{
    pthread_mutex_lock(&g_reg_lock);
    reg_init_drive_letter_locked();
    int lang_id = g_reg_lang;
    char drive = g_reg_drive_letter;
    pthread_mutex_unlock(&g_reg_lock);
    return reg_read_module_meta_internal(module_name, lang_id, drive,
                                         title_out, title_cap,
                                         desc_out, desc_cap);
}

#include "pilot_fn_registry.inc"

static PilotStatus reg_register_menu_locked(const char *module_name,
                                          const PilotUiMenuSpec *spec, int inline_fn)
{
    if (strlen(module_name) >= PILOT_REG_NAME_CAP) return PILOT_STATUS_RANGE;
    PilotRegOptEntry *reg = reg_find_opt_locked(module_name);
    PilotUiOption *pending[PILOT_FN_LIMIT] = {0};
    if (inline_fn) {
        PilotStatus st = collect_fn_options(pending, spec->options, spec->option_count, 0);
        if (st != PILOT_STATUS_OK) return st;
        size_t needed = g_fn_count;
        for (size_t i = 1; i < PILOT_FN_LIMIT; ++i)
            if (pending[i]) ++needed;
        for (size_t h = 1; h <= g_fn_count; ++h)
            if (g_fn_registry[h].owner == reg && pending[g_fn_registry[h].local_id]) --needed;
        if (needed >= PILOT_FN_LIMIT) return PILOT_STATUS_RANGE;
    }

    if (!reg) {
        if (g_reg_opt_count >= PILOT_REG_ACTIVE_MAX)
            return PILOT_STATUS_RANGE;
        reg = &g_reg_opts[g_reg_opt_count++];
        snprintf(reg->module_name, sizeof(reg->module_name), "%.64s",
                 module_name);
    }
    for (size_t h = 1; h <= g_fn_count; ++h) {
        if (g_fn_registry[h].owner != reg) continue;
        uint8_t id = g_fn_registry[h].local_id;
        g_fn_registry[h].option = pending[id];
        pending[id] = NULL;
    }
    for (size_t id = 1; id < PILOT_FN_LIMIT; ++id) {
        if (!pending[id]) continue;
        size_t h = ++g_fn_count;
        g_fn_registry[h].owner = reg;
        g_fn_registry[h].local_id = id;
        g_fn_registry[h].option = pending[id];
    }
    reg->options = spec->options;
    reg->count = spec->option_count;
    reg->langs = spec->langs;
    reg->lang_count = spec->lang_count;
    reg->on_lang_change = spec->on_lang_change;
    reg->lang_user = spec->lang_user;
    ++g_reg_version;
    return PILOT_STATUS_OK;
}

static PilotStatus reg_register_options(const char *module_name,
                                        PilotUiOption *options,
                                        size_t option_count)
{
    if (!module_name || !module_name[0] || (!options && option_count))
        return PILOT_STATUS_INVALID_ARGUMENT;

    const PilotUiMenuSpec spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = options,
        .option_count = option_count,
    };
    pthread_mutex_lock(&g_reg_lock);
    PilotStatus st = reg_register_menu_locked(module_name, &spec, 0);
    pthread_mutex_unlock(&g_reg_lock);
    return st;
}

static PilotStatus reg_register_menu_impl(const char *module_name,
                                     const PilotUiMenuSpec *spec, int inline_fn)
{
    if (!module_name || !module_name[0] || !spec ||
        spec->struct_size < sizeof(PilotUiMenuSpec) ||
        (!spec->options && spec->option_count) ||
        (!spec->langs && spec->lang_count))
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_reg_lock);
    PilotStatus st = reg_register_menu_locked(module_name, spec, inline_fn);
    PilotUiLangChangeFn cb = spec->on_lang_change;
    void *user = spec->lang_user;
    int lang = g_reg_lang;
    pthread_mutex_unlock(&g_reg_lock);
    if (st != PILOT_STATUS_OK)
        return st;

    if (cb) {
        size_t idx = ((size_t)lang < (size_t)PILOT_UI_LANG_COUNT) ? (size_t)lang : 0u;
        cb(k_reg_lang_codes[idx], lang, user);
    }
    return PILOT_STATUS_OK;
}

static PilotStatus reg_register_menu(const char *module_name, const PilotUiMenuSpec *spec)
{
    return reg_register_menu_impl(module_name, spec, 0);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_menu_v2(const char *module_name, const PilotUiMenuSpec *spec)
{
    return reg_register_menu_impl(module_name, spec, 1);
}

static PilotStatus reg_get_module_options(const char *module_name,
                                          PilotUiOption **out_options,
                                          size_t *out_count)
{
    if (!module_name || !module_name[0] || !out_options || !out_count)
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_reg_lock);
    PilotRegOptEntry *reg = reg_find_opt_locked(module_name);
    if (!reg) {
        *out_options = NULL;
        *out_count = 0u;
        pthread_mutex_unlock(&g_reg_lock);
        return PILOT_STATUS_NOT_FOUND;
    }
    *out_options = reg->options;
    *out_count = reg->count;
    pthread_mutex_unlock(&g_reg_lock);
    return PILOT_STATUS_OK;
}

static PilotStatus reg_list_modules(PilotUiModuleInfo *out_list,
                                    size_t max_count,
                                    size_t *out_count)
{
    if (!out_count || (max_count > 0u && !out_list))
        return PILOT_STATUS_INVALID_ARGUMENT;

    PilotRegOptEntry snap[PILOT_REG_ACTIVE_MAX];
    size_t snap_count = 0u;

    pthread_mutex_lock(&g_reg_lock);
    reg_init_drive_letter_locked();
    int lang_id = g_reg_lang;
    char drive = g_reg_drive_letter;
    for (size_t i = 0u; i < g_reg_opt_count && snap_count < PILOT_REG_ACTIVE_MAX; ++i) {
        if (!g_reg_opts[i].options || g_reg_opts[i].count == 0u)
            continue;
        snap[snap_count++] = g_reg_opts[i];
    }
    pthread_mutex_unlock(&g_reg_lock);

    size_t limit = (max_count < snap_count) ? max_count : snap_count;
    for (size_t i = 0u; i < limit; ++i) {
        PilotUiModuleInfo *dst = &out_list[i];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->module_name, sizeof(dst->module_name), "%.64s",
                 snap[i].module_name);
        dst->options = snap[i].options;
        dst->option_count = snap[i].count;

        (void)reg_read_module_meta_internal(snap[i].module_name, lang_id, drive,
                                            dst->display_title,
                                            sizeof(dst->display_title),
                                            NULL, 0u);
        if (!dst->display_title[0]) {
            reg_format_default_title(snap[i].module_name,
                                     dst->display_title,
                                     sizeof(dst->display_title));
        }
    }

    *out_count = limit;
    return PILOT_STATUS_OK;
}

static const PilotUiOptionText *reg_find_lang_item_path(
    const PilotUiLangTexts *lt, const size_t *sub_path,
    size_t sub_depth, size_t row_idx)
{
    if (!lt || !lt->items)
        return NULL;
    const PilotUiOptionText *items = lt->items;
    size_t count = lt->item_count;
    for (size_t d = 0u; d < sub_depth; ++d) {
        size_t idx = sub_path ? sub_path[d] : 0u;
        if (idx >= count || !items[idx].sub_texts)
            return NULL;
        count = items[idx].sub_text_count;
        items = items[idx].sub_texts;
    }
    return (row_idx < count) ? &items[row_idx] : NULL;
}

static PilotStatus reg_resolve_option_text(
    const char *module_name,
    const size_t *sub_path,
    size_t sub_depth,
    size_t row_idx,
    const PilotUiOption *opt,
    PilotUiResolvedOptionText *out_text)
{
    if (!module_name || !module_name[0] || !opt || !out_text ||
        (sub_depth > 0u && !sub_path)) {
        return PILOT_STATUS_INVALID_ARGUMENT;
    }

    out_text->label = opt->label;
    out_text->choices = (opt->kind == PILOT_UI_OPT_ENUM) ? opt->choices : NULL;
    out_text->action_text = pilot_ui_action_text(opt);

    pthread_mutex_lock(&g_reg_lock);
    int lang_id = g_reg_lang;
    PilotRegOptEntry *reg = reg_find_opt_locked(module_name);
    if (!reg || !reg->langs || reg->lang_count == 0u) {
        PilotUiRegistryLegacyFallbackFn legacy_fn = g_reg_legacy_fn;
        void *legacy_user = g_reg_legacy_user;
        pthread_mutex_unlock(&g_reg_lock);
        if (legacy_fn)
            legacy_fn(module_name, opt, lang_id, out_text, legacy_user);
        return PILOT_STATUS_OK;
    }

    size_t lidx = ((size_t)lang_id < (size_t)PILOT_UI_LANG_COUNT) ? (size_t)lang_id : 0u;
    const char *lang_code = k_reg_lang_codes[lidx];
    const PilotUiLangTexts *picked = NULL;
    const PilotUiLangTexts *en_lt = NULL;
    for (size_t i = 0u; i < reg->lang_count; ++i) {
        if (!reg->langs[i].language)
            continue;
        if (!picked && strcmp(reg->langs[i].language, lang_code) == 0)
            picked = &reg->langs[i];
        if (!en_lt && strcmp(reg->langs[i].language, "en") == 0)
            en_lt = &reg->langs[i];
    }
    if (!picked)
        picked = en_lt ? en_lt : &reg->langs[0];

    const PilotUiOptionText *t =
        reg_find_lang_item_path(picked, sub_path, sub_depth, row_idx);
    const PilotUiOptionText *t_en =
        (en_lt && en_lt != picked)
            ? reg_find_lang_item_path(en_lt, sub_path, sub_depth, row_idx)
            : NULL;

    if (t && t->label)
        out_text->label = t->label;
    else if (t_en && t_en->label)
        out_text->label = t_en->label;

    if (opt->kind == PILOT_UI_OPT_ENUM) {
        if (t && t->choices)
            out_text->choices = t->choices;
        else if (t_en && t_en->choices)
            out_text->choices = t_en->choices;
    }
    if (t && t->action_text)
        out_text->action_text = t->action_text;
    else if (t_en && t_en->action_text)
        out_text->action_text = t_en->action_text;

    pthread_mutex_unlock(&g_reg_lock);
    return PILOT_STATUS_OK;
}

static PilotStatus reg_set_module_desc(const char *module_name, const char *desc)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;

    PilotRegObserver obs[PILOT_REG_MAX_OBSERVERS];
    size_t obs_count = 0u;
    int active = (desc && desc[0]) ? 1 : 0;
    char desc_copy[256] = "";

    pthread_mutex_lock(&g_reg_lock);
    PilotRegDescEntry *reg = reg_find_desc_locked(module_name);
    if (!reg) {
        if (!active) {
            pthread_mutex_unlock(&g_reg_lock);
            return PILOT_STATUS_OK;
        }
        if (g_reg_desc_count >= PILOT_REG_ACTIVE_MAX) {
            pthread_mutex_unlock(&g_reg_lock);
            return PILOT_STATUS_RANGE;
        }
        reg = &g_reg_descs[g_reg_desc_count++];
        snprintf(reg->module_name, sizeof(reg->module_name), "%.64s",
                 module_name);
    }

    if (active) {
        snprintf(reg->desc, sizeof(reg->desc), "%.255s", desc);
        memcpy(desc_copy, reg->desc, sizeof(desc_copy));
        reg->active = 1;
    } else {
        reg->desc[0] = '\0';
        reg->active = 0;
    }
    ++g_reg_version;

    for (size_t i = 0u; i < g_reg_observer_count && obs_count < PILOT_REG_MAX_OBSERVERS; ++i) {
        if (g_reg_observers[i].on_desc)
            obs[obs_count++] = g_reg_observers[i];
    }
    pthread_mutex_unlock(&g_reg_lock);

    for (size_t i = 0u; i < obs_count; ++i)
        obs[i].on_desc(module_name, desc_copy, active, obs[i].user);
    return PILOT_STATUS_OK;
}

static PilotStatus reg_get_module_desc(const char *module_name,
                                       char *out_desc,
                                       size_t capacity)
{
    if (!module_name || !module_name[0] || !out_desc || capacity < 2u)
        return PILOT_STATUS_INVALID_ARGUMENT;

    out_desc[0] = '\0';
    pthread_mutex_lock(&g_reg_lock);
    PilotRegDescEntry *reg = reg_find_desc_locked(module_name);
    if (reg && reg->active && reg->desc[0]) {
        snprintf(out_desc, capacity, "%s", reg->desc);
        pthread_mutex_unlock(&g_reg_lock);
        return PILOT_STATUS_OK;
    }
    reg_init_drive_letter_locked();
    int lang_id = g_reg_lang;
    char drive = g_reg_drive_letter;
    pthread_mutex_unlock(&g_reg_lock);

    if (reg_read_module_meta_internal(module_name, lang_id, drive,
                                      NULL, 0u, out_desc, capacity) &&
        out_desc[0]) {
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_NOT_FOUND;
}

static int reg_get_language(void)
{
    pthread_mutex_lock(&g_reg_lock);
    int v = g_reg_lang;
    pthread_mutex_unlock(&g_reg_lock);
    return v;
}

static const char *reg_get_language_code(void)
{
    int v = reg_get_language();
    size_t idx = ((size_t)v < (size_t)PILOT_UI_LANG_COUNT) ? (size_t)v : 0u;
    return k_reg_lang_codes[idx];
}

static PilotStatus reg_set_language(int lang_id, int persist, int *saved_out)
{
    if (saved_out)
        *saved_out = 0;
    if (lang_id < 0 || lang_id >= PILOT_UI_LANG_COUNT)
        return PILOT_STATUS_INVALID_ARGUMENT;

    PilotUiLangChangeFn cbs[PILOT_REG_ACTIVE_MAX];
    void *users[PILOT_REG_ACTIVE_MAX];
    size_t cb_count = 0u;
    PilotRegObserver obs[PILOT_REG_MAX_OBSERVERS];
    size_t obs_count = 0u;

    pthread_mutex_lock(&g_reg_lock);
    int changed = (g_reg_lang != lang_id);
    g_reg_lang = lang_id;
    if (changed) {
        ++g_reg_version;
        for (size_t i = 0u; i < g_reg_opt_count && cb_count < PILOT_REG_ACTIVE_MAX; ++i) {
            if (g_reg_opts[i].on_lang_change) {
                cbs[cb_count] = g_reg_opts[i].on_lang_change;
                users[cb_count] = g_reg_opts[i].lang_user;
                ++cb_count;
            }
        }
        for (size_t i = 0u; i < g_reg_observer_count && obs_count < PILOT_REG_MAX_OBSERVERS; ++i) {
            if (g_reg_observers[i].on_lang)
                obs[obs_count++] = g_reg_observers[i];
        }
    }
    pthread_mutex_unlock(&g_reg_lock);

    int saved = 1;
    if (persist && changed) {
        saved = reg_save_lang_config(lang_id);
        if (saved_out)
            *saved_out = saved;
    } else if (persist) {
        if (saved_out)
            *saved_out = 1;
    }

    if (changed) {
        const char *code = k_reg_lang_codes[(size_t)lang_id];
        for (size_t i = 0u; i < cb_count; ++i)
            cbs[i](code, lang_id, users[i]);
        for (size_t i = 0u; i < obs_count; ++i)
            obs[i].on_lang(code, lang_id, obs[i].user);
    }

    return (persist && !saved) ? PILOT_STATUS_IO : PILOT_STATUS_OK;
}

static uint32_t reg_version(void)
{
    pthread_mutex_lock(&g_reg_lock);
    uint32_t v = g_reg_version;
    pthread_mutex_unlock(&g_reg_lock);
    return v;
}

static void reg_set_legacy_text_resolver(PilotUiRegistryLegacyFallbackFn fn,
                                         void *user)
{
    pthread_mutex_lock(&g_reg_lock);
    g_reg_legacy_fn = fn;
    g_reg_legacy_user = user;
    pthread_mutex_unlock(&g_reg_lock);
}

static PilotStatus reg_register_observer(PilotUiLangChangeFn on_lang,
                                         PilotUiRegistryDescObserverFn on_desc,
                                         void *user)
{
    if (!on_lang && !on_desc)
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_reg_lock);
    for (size_t i = 0u; i < g_reg_observer_count; ++i) {
        if (g_reg_observers[i].on_lang == on_lang &&
            g_reg_observers[i].on_desc == on_desc &&
            g_reg_observers[i].user == user) {
            pthread_mutex_unlock(&g_reg_lock);
            return PILOT_STATUS_OK;
        }
    }
    if (g_reg_observer_count >= PILOT_REG_MAX_OBSERVERS) {
        pthread_mutex_unlock(&g_reg_lock);
        return PILOT_STATUS_RANGE;
    }
    g_reg_observers[g_reg_observer_count++] = (PilotRegObserver){
        .on_lang = on_lang,
        .on_desc = on_desc,
        .user = user,
    };
    pthread_mutex_unlock(&g_reg_lock);
    return PILOT_STATUS_OK;
}

static const PilotUiRegistryOps g_reg_local_ops = {
    .struct_size = sizeof(PilotUiRegistryOps),
    .register_options = reg_register_options,
    .register_menu = reg_register_menu,
    .get_module_options = reg_get_module_options,
    .list_modules = reg_list_modules,
    .resolve_option_text = reg_resolve_option_text,
    .set_module_desc = reg_set_module_desc,
    .get_module_desc = reg_get_module_desc,
    .get_language = reg_get_language,
    .get_language_code = reg_get_language_code,
    .set_language = reg_set_language,
    .version = reg_version,
    .load_lang_config = reg_load_lang_config,
    .set_legacy_text_resolver = reg_set_legacy_text_resolver,
    .register_observer = reg_register_observer,
    .read_module_meta = reg_read_module_meta,
    .format_default_title = reg_format_default_title,
    .set_drive_letter = reg_set_drive_letter,
    .get_drive_letter = reg_get_drive_letter,
};

#ifndef PILOT_UI_REGISTRY_NO_EXPORTS
__attribute__((visibility("default")))
const PilotUiRegistryOps *pilot_ui_registry_ops_v1(void);

static const PilotUiRegistryOps *reg_active_ops(void)
{
    static const PilotUiRegistryOps *cached;
    static __thread int resolving;
    const PilotUiRegistryOps *cur = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
    if (cur)
        return cur;
    if (resolving)
        return &g_reg_local_ops;

    resolving = 1;
    union {
        void *object;
        PilotUiRegistryOpsFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTRY_OPS_SYMBOL);
    const PilotUiRegistryOps *picked = &g_reg_local_ops;
    if (resolved.object) {
        const PilotUiRegistryOps *ext = resolved.function();
        if (ext && ext->struct_size >= sizeof(PilotUiRegistryOps) &&
            ext != &g_reg_local_ops) {
            picked = ext;
        }
    }
    resolving = 0;
    __atomic_store_n(&cached, picked, __ATOMIC_RELEASE);
    return picked;
}

__attribute__((visibility("default")))
const PilotUiRegistryOps *pilot_ui_registry_ops_v1(void)
{
    return reg_active_ops();
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_options_v1(const char *module_name,
                                         PilotUiOption *options,
                                         size_t option_count)
{
    const PilotUiRegistryOps *ops = reg_active_ops();
    PilotStatus st = ops->register_options(module_name, options, option_count);
    if (st == PILOT_STATUS_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "PILOT_UI_OPT_REG mod=%.63s count=%zu",
                 module_name, option_count);
#ifdef PILOT_UI_REGISTRY_ON_LOG
        PILOT_UI_REGISTRY_ON_LOG(msg);
#else
        (void)msg;
#endif
    }
    return st;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_menu_v1(const char *module_name,
                                      const PilotUiMenuSpec *spec)
{
    const PilotUiRegistryOps *ops = reg_active_ops();
    PilotStatus st = ops->register_menu(module_name, spec);
    if (st == PILOT_STATUS_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "PILOT_UI_MENU_REG mod=%.63s count=%zu langs=%zu",
                 module_name, spec->option_count, spec->lang_count);
#ifdef PILOT_UI_REGISTRY_ON_LOG
        PILOT_UI_REGISTRY_ON_LOG(msg);
#else
        (void)msg;
#endif
    }
    return st;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_get_module_options_v1(const char *module_name,
                                             PilotUiOption **out_options,
                                             size_t *out_count)
{
    return reg_active_ops()->get_module_options(module_name, out_options, out_count);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_list_modules_v1(PilotUiModuleInfo *out_list,
                                     size_t max_count,
                                     size_t *out_count)
{
    return reg_active_ops()->list_modules(out_list, max_count, out_count);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_resolve_option_text_v1(
    const char *module_name,
    const size_t *sub_path,
    size_t sub_depth,
    size_t row_idx,
    const PilotUiOption *opt,
    PilotUiResolvedOptionText *out_text)
{
    return reg_active_ops()->resolve_option_text(
        module_name, sub_path, sub_depth, row_idx, opt, out_text);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_module_desc_v1(const char *module_name,
                                          const char *desc)
{
    return reg_active_ops()->set_module_desc(module_name, desc);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_get_module_desc_v1(const char *module_name,
                                          char *out_desc,
                                          size_t capacity)
{
    return reg_active_ops()->get_module_desc(module_name, out_desc, capacity);
}

__attribute__((visibility("default")))
int pilot_ui_get_language_v1(void)
{
    return reg_active_ops()->get_language();
}

__attribute__((visibility("default")))
const char *pilot_ui_get_language_code_v1(void)
{
    return reg_active_ops()->get_language_code();
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_language_v1(int lang_id)
{
    return reg_active_ops()->set_language(lang_id, 1, NULL);
}

__attribute__((visibility("default")))
uint32_t pilot_ui_registry_version_v1(void)
{
    return reg_active_ops()->version();
}
#endif /* PILOT_UI_REGISTRY_NO_EXPORTS */
