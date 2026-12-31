#ifndef PILOT_UI_REGISTRY_H
#define PILOT_UI_REGISTRY_H

#include "../../patch/pilot.h"

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PILOT_UI_OPT_BOOL = 0,
    PILOT_UI_OPT_ENUM = 1,
    PILOT_UI_OPT_ACTION = 2,
    PILOT_UI_OPT_SUBMENU = 3
} PilotUiOptionKind;

typedef struct PilotUiOption {
    const char *label;
    PilotUiOptionKind kind;
    int32_t value;
    union {
        const char *const *choices;
        struct PilotUiOption *sub_options;
    };
    union {
        size_t choice_count;
        size_t sub_count;
    };
    union {
        const char *action_text; /* ACTION and SUBMENU */
        /* BOOL and ENUM share the v1 pointer slot on 64-bit targets. */
        struct {
            uint16_t fn_id;         /* 0 disables Fn, 1..254 are module-local IDs */
            uint8_t fn_modes;       /* 0 defaults to both banks */
            uint8_t fn_format;      /* 0 uses the option label and choices */
            uint32_t fn_setup_rid; /* 0 uses the value caption */
        };
    };
    void (*on_change)(struct PilotUiOption *opt, void *user);
    void *user;
} PilotUiOption;

static inline const char *pilot_ui_action_text(const PilotUiOption *opt)
{
    return opt && (opt->kind == PILOT_UI_OPT_ACTION || opt->kind == PILOT_UI_OPT_SUBMENU)
        ? opt->action_text : NULL;
}

typedef struct PilotUiOptionText {
    const char *label;
    const char *const *choices;
    const char *action_text;
    const struct PilotUiOptionText *sub_texts;
    size_t sub_text_count;
} PilotUiOptionText;

typedef struct PilotUiLangTexts {
    const char *language;
    const PilotUiOptionText *items;
    size_t item_count;
} PilotUiLangTexts;

typedef void (*PilotUiLangChangeFn)(const char *lang_code,
                                    int lang_id,
                                    void *user);

typedef struct PilotUiMenuSpec {
    uint32_t struct_size;
    PilotUiOption *options;
    size_t option_count;
    const PilotUiLangTexts *langs;
    size_t lang_count;
    PilotUiLangChangeFn on_lang_change;
    void *lang_user;
} PilotUiMenuSpec;

typedef struct PilotUiModuleInfo {
    char module_name[65];
    char display_title[64];
    PilotUiOption *options;
    size_t option_count;
} PilotUiModuleInfo;

typedef struct PilotUiResolvedOptionText {
    const char *label;
    const char *const *choices;
    const char *action_text;
} PilotUiResolvedOptionText;

enum {
    PILOT_UI_LANG_EN = 0,
    PILOT_UI_LANG_ZH = 1,
    PILOT_UI_LANG_DE = 2,
    PILOT_UI_LANG_COUNT = 3
};

#define PILOT_UI_REGISTER_OPTIONS_SYMBOL   "pilot_ui_register_options_v1"
#define PILOT_UI_REGISTER_MENU_V2_SYMBOL "pilot_ui_register_menu_v2"
#define PILOT_UI_REGISTER_MENU_SYMBOL      "pilot_ui_register_menu_v1"
#define PILOT_UI_GET_MODULE_OPTIONS_SYMBOL "pilot_ui_get_module_options_v1"
#define PILOT_UI_LIST_MODULES_SYMBOL       "pilot_ui_list_modules_v1"
#define PILOT_UI_RESOLVE_OPT_TEXT_SYMBOL   "pilot_ui_resolve_option_text_v1"
#define PILOT_UI_SET_MOD_DESC_SYMBOL       "pilot_ui_set_module_desc_v1"
#define PILOT_UI_GET_MOD_DESC_SYMBOL       "pilot_ui_get_module_desc_v1"
#define PILOT_UI_GET_LANG_SYMBOL           "pilot_ui_get_language_v1"
#define PILOT_UI_GET_LANG_CODE_SYMBOL      "pilot_ui_get_language_code_v1"
#define PILOT_UI_SET_LANG_SYMBOL           "pilot_ui_set_language_v1"
#define PILOT_UI_REGISTRY_VERSION_SYMBOL   "pilot_ui_registry_version_v1"
#define PILOT_UI_REGISTRY_OPS_SYMBOL       "pilot_ui_registry_ops_v1"

typedef PilotStatus (*PilotUiRegisterOptionsFn)(const char *module_name,
                                                PilotUiOption *options,
                                                size_t option_count);
typedef PilotStatus (*PilotUiRegisterMenuFn)(const char *module_name,
                                             const PilotUiMenuSpec *spec);
typedef PilotStatus (*PilotUiGetModuleOptionsFn)(const char *module_name,
                                                 PilotUiOption **out_options,
                                                 size_t *out_count);
typedef PilotStatus (*PilotUiListModulesFn)(PilotUiModuleInfo *out_list,
                                            size_t max_count,
                                            size_t *out_count);
typedef PilotStatus (*PilotUiResolveOptTextFn)(const char *module_name,
                                               const size_t *sub_path,
                                               size_t sub_depth,
                                               size_t row_idx,
                                               const PilotUiOption *opt,
                                               PilotUiResolvedOptionText *out_text);
typedef PilotStatus (*PilotUiSetModDescFn)(const char *module_name,
                                           const char *desc);
typedef PilotStatus (*PilotUiGetModDescFn)(const char *module_name,
                                           char *out_desc,
                                           size_t capacity);
typedef int (*PilotUiGetLangFn)(void);
typedef const char *(*PilotUiGetLangCodeFn)(void);
typedef PilotStatus (*PilotUiSetLangFn)(int lang_id);
typedef uint32_t (*PilotUiRegistryVersionFn)(void);

typedef void (*PilotUiRegistryLegacyFallbackFn)(
    const char *module_name,
    const PilotUiOption *opt,
    int lang_id,
    PilotUiResolvedOptionText *in_out_text,
    void *user);

typedef void (*PilotUiRegistryDescObserverFn)(
    const char *module_name,
    const char *desc,
    int active,
    void *user);

/*
 * Shared service vtable exported by whichever registry host initializes first
 * (standalone pilot_ui_registry.so or fallback pilot_menu_ui.so). Both native
 * Setup UI and custom Live UIs resolve this table so they never split state.
 */
typedef struct PilotUiRegistryOps {
    uint32_t struct_size;
    PilotStatus (*register_options)(const char *module_name,
                                    PilotUiOption *options,
                                    size_t option_count);
    PilotStatus (*register_menu)(const char *module_name,
                                 const PilotUiMenuSpec *spec);
    PilotStatus (*get_module_options)(const char *module_name,
                                      PilotUiOption **out_options,
                                      size_t *out_count);
    PilotStatus (*list_modules)(PilotUiModuleInfo *out_list,
                                size_t max_count,
                                size_t *out_count);
    PilotStatus (*resolve_option_text)(const char *module_name,
                                       const size_t *sub_path,
                                       size_t sub_depth,
                                       size_t row_idx,
                                       const PilotUiOption *opt,
                                       PilotUiResolvedOptionText *out_text);
    PilotStatus (*set_module_desc)(const char *module_name,
                                   const char *desc);
    PilotStatus (*get_module_desc)(const char *module_name,
                                   char *out_desc,
                                   size_t capacity);
    int (*get_language)(void);
    const char *(*get_language_code)(void);
    PilotStatus (*set_language)(int lang_id, int persist, int *saved_out);
    uint32_t (*version)(void);
    void (*load_lang_config)(const PilotApi *api, const char *preferred_mod_dir);
    void (*set_legacy_text_resolver)(PilotUiRegistryLegacyFallbackFn fn,
                                     void *user);
    PilotStatus (*register_observer)(PilotUiLangChangeFn on_lang,
                                     PilotUiRegistryDescObserverFn on_desc,
                                     void *user);
    int (*read_module_meta)(const char *module_name,
                            char *title_out,
                            size_t title_cap,
                            char *desc_out,
                            size_t desc_cap);
    void (*format_default_title)(const char *module_name,
                                 char *out,
                                 size_t cap);
    void (*set_drive_letter)(char drive_letter);
    char (*get_drive_letter)(void);
} PilotUiRegistryOps;

typedef const PilotUiRegistryOps *(*PilotUiRegistryOpsFn)(void);

static inline const PilotUiRegistryOps *pilot_ui_registry_ops(void)
{
    union {
        void *object;
        PilotUiRegistryOpsFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTRY_OPS_SYMBOL);
    if (!resolved.object)
        return NULL;
    return resolved.function();
}

static inline int pilot_ui_str_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b) {
        if (*a != *b)
            return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static inline PilotStatus pilot_ui_register_options(const char *module_name,
                                                    PilotUiOption *options,
                                                    size_t option_count)
{
    if (!module_name || !module_name[0] || (!options && option_count))
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiRegisterOptionsFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_OPTIONS_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, options, option_count);
}

static inline PilotStatus pilot_ui_get_module_options(const char *module_name,
                                                      PilotUiOption **out_options,
                                                      size_t *out_count)
{
    if (!module_name || !module_name[0] || !out_options || !out_count)
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiGetModuleOptionsFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_GET_MODULE_OPTIONS_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, out_options, out_count);
}

static inline PilotStatus pilot_ui_list_modules(PilotUiModuleInfo *out_list,
                                                size_t max_count,
                                                size_t *out_count)
{
    if (!out_count || (max_count > 0u && !out_list))
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiListModulesFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_LIST_MODULES_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(out_list, max_count, out_count);
}

static inline PilotStatus pilot_ui_resolve_option_text(
    const char *module_name,
    const size_t *sub_path,
    size_t sub_depth,
    size_t row_idx,
    const PilotUiOption *opt,
    PilotUiResolvedOptionText *out_text)
{
    if (!module_name || !module_name[0] || !opt || !out_text)
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiResolveOptTextFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_RESOLVE_OPT_TEXT_SYMBOL);
    if (!resolved.object) {
        out_text->label = opt->label;
        out_text->choices = (opt->kind == PILOT_UI_OPT_ENUM) ? opt->choices : NULL;
        out_text->action_text = pilot_ui_action_text(opt);
        return PILOT_STATUS_NOT_FOUND;
    }
    return resolved.function(module_name, sub_path, sub_depth, row_idx, opt, out_text);
}

static inline PilotStatus pilot_ui_set_module_desc(const char *module_name,
                                                   const char *desc)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiSetModDescFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_MOD_DESC_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, desc);
}

static inline PilotStatus pilot_ui_get_module_desc(const char *module_name,
                                                   char *out_desc,
                                                   size_t capacity)
{
    if (!module_name || !module_name[0] || !out_desc || capacity < 2u)
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiGetModDescFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_GET_MOD_DESC_SYMBOL);
    if (!resolved.object) {
        out_desc[0] = '\0';
        return PILOT_STATUS_NOT_FOUND;
    }
    return resolved.function(module_name, out_desc, capacity);
}

static inline int pilot_ui_get_language(void)
{
    union {
        void *object;
        PilotUiGetLangFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_GET_LANG_SYMBOL);
    if (!resolved.object)
        return PILOT_UI_LANG_EN;
    return resolved.function();
}

static inline const char *pilot_ui_get_language_code(void)
{
    union {
        void *object;
        PilotUiGetLangCodeFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_GET_LANG_CODE_SYMBOL);
    if (!resolved.object) {
        int id = pilot_ui_get_language();
        return id == PILOT_UI_LANG_DE ? "de" : id == PILOT_UI_LANG_ZH ? "zh" : "en";
    }
    const char *code = resolved.function();
    return (code && code[0]) ? code : "en";
}

static inline PilotStatus pilot_ui_set_language(int lang_id)
{
    union {
        void *object;
        PilotUiSetLangFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_LANG_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(lang_id);
}

static inline uint32_t pilot_ui_registry_version(void)
{
    union {
        void *object;
        PilotUiRegistryVersionFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTRY_VERSION_SYMBOL);
    if (!resolved.object)
        return 0u;
    return resolved.function();
}

static inline void pilot_ui_apply_lang_texts_fallback(
    PilotUiOption *options, size_t option_count,
    const PilotUiOptionText *items, size_t item_count, int depth)
{
    if (!options || !items || depth > 4)
        return;
    size_t n = (option_count < item_count) ? option_count : item_count;
    for (size_t i = 0; i < n; ++i) {
        if (items[i].label)
            options[i].label = items[i].label;
        if (options[i].kind == PILOT_UI_OPT_ENUM && items[i].choices) {
            options[i].choices = items[i].choices;
        } else if (options[i].kind == PILOT_UI_OPT_SUBMENU &&
                   options[i].sub_options && items[i].sub_texts) {
            pilot_ui_apply_lang_texts_fallback(
                options[i].sub_options, options[i].sub_count,
                items[i].sub_texts, items[i].sub_text_count, depth + 1);
        }
        if (items[i].action_text && (options[i].kind == PILOT_UI_OPT_ACTION ||
                                     options[i].kind == PILOT_UI_OPT_SUBMENU))
            options[i].action_text = items[i].action_text;
    }
}

static inline PilotStatus pilot_ui_register_menu(const char *module_name,
                                                 const PilotUiMenuSpec *spec)
{
    if (!module_name || !module_name[0] || !spec ||
        spec->struct_size < sizeof(PilotUiMenuSpec) ||
        (!spec->options && spec->option_count) ||
        (!spec->langs && spec->lang_count))
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiRegisterMenuFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_MENU_V2_SYMBOL);
    if (!resolved.object)
        resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_MENU_SYMBOL);
    if (resolved.object)
        return resolved.function(module_name, spec);

    if (spec->langs && spec->lang_count > 0u &&
        spec->options && spec->option_count > 0u) {
        const char *lang_code = pilot_ui_get_language_code();
        const PilotUiLangTexts *picked = NULL;
        const PilotUiLangTexts *en_fallback = NULL;
        for (size_t i = 0; i < spec->lang_count; ++i) {
            if (!spec->langs[i].language)
                continue;
            if (pilot_ui_str_eq(spec->langs[i].language, lang_code)) {
                picked = &spec->langs[i];
                break;
            }
            if (!en_fallback &&
                pilot_ui_str_eq(spec->langs[i].language, "en"))
                en_fallback = &spec->langs[i];
        }
        if (!picked)
            picked = en_fallback ? en_fallback : &spec->langs[0];
        if (picked && picked->items)
            pilot_ui_apply_lang_texts_fallback(
                spec->options, spec->option_count,
                picked->items, picked->item_count, 0);
    }
    if (spec->option_count > 0u)
        return pilot_ui_register_options(module_name, spec->options,
                                         spec->option_count);
    return PILOT_STATUS_NOT_FOUND;
}

#ifdef __cplusplus
}
#endif

#endif /* PILOT_UI_REGISTRY_H */
