#ifndef PILOT_UI_H
#define PILOT_UI_H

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
    PILOT_UI_PAGE_DETAIL = 0,
    PILOT_UI_PAGE_LIST = 1
} PilotUiPageKind;

typedef enum {
    PILOT_UI_COMP_TEXT = 1,
    PILOT_UI_COMP_SUBMENU = 2,
    PILOT_UI_COMP_TOGGLE = 3
} PilotUiComponentKind;

typedef struct PilotUiPage PilotUiPage;

typedef struct PilotUiComponent {
    PilotUiComponentKind kind;
    const char *label;
    const char *value;
    const PilotUiPage *target_page;
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} PilotUiComponent;

struct PilotUiPage {
    PilotUiPageKind kind;
    const char *title;
    const char *content;
    const char *summary;
    const PilotUiComponent *components;
    size_t component_count;
    void (*on_select)(const PilotUiPage *page, size_t index, void *user);
    const PilotUiPage *(*build_dynamic)(void *user);
    void *user_data;
};

/*
 * Plain-text Live View overlay service exported by pilot_menu_ui.so.
 * The provider validates an AP view_string widget and passes the message to
 * its native setString(const char*) path. Native parameters are restored
 * after each text render; the message does not enable a background control.
 * The default profile is small, left-aligned text near the bottom left of
 * Live View. LCD and EVF use their own native display coordinates.
 *
 * duration_ms == 0 keeps the text visible until pilot_ui_clear_text().
 * Text is UTF-8 and limited to 159 bytes.
 * The service has one shared message; each show call replaces its contents.
 * The provider is resolved at call time, so modules do not need a link-time
 * dependency on pilot_menu_ui.so. Add pilot_menu_ui.so to modules.json and
 * load it before callers. Missing provider returns PILOT_STATUS_NOT_FOUND;
 * an unavailable Live View hook returns PILOT_STATUS_DISABLED.
 * Example: pilot_ui_show_text("Sensor mode ready", 3000u);
 */
#define PILOT_UI_TEXT_SHOW_SYMBOL "pilot_ui_text_show_v1"
#define PILOT_UI_TEXT_CLEAR_SYMBOL "pilot_ui_text_clear_v1"

typedef PilotStatus (*PilotUiTextShowFn)(const char *text,
                                         uint32_t duration_ms);
typedef PilotStatus (*PilotUiTextClearFn)(void);

static inline PilotStatus pilot_ui_show_text(const char *text,
                                             uint32_t duration_ms)
{
    if (!text || !text[0])
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiTextShowFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_TEXT_SHOW_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(text, duration_ms);
}

static inline PilotStatus pilot_ui_clear_text(void)
{
    union {
        void *object;
        PilotUiTextClearFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_TEXT_CLEAR_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function();
}

/*
 * Declarative per-module option menu API exported by pilot_menu_ui.so.
 * Modules register an array of PilotUiOption entries at init time. When the
 * user selects that module in the Pilot menu, pilot_menu_ui opens 0x1C3
 * directly into an interactive option list (with the module's Enable toggle
 * as item 0, followed by the module's options and a Back item).
 * The caller owns the options array (static storage) for the module lifetime.
 */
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
    const char *action_text;
    void (*on_change)(struct PilotUiOption *opt, void *user);
    void *user;
} PilotUiOption;

#define PILOT_UI_REGISTER_OPTIONS_SYMBOL "pilot_ui_register_options_v1"

typedef PilotStatus (*PilotUiRegisterOptionsFn)(const char *module_name,
                                                PilotUiOption *options,
                                                size_t option_count);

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

/*
 * Generic localized menu registration API exported by pilot_menu_ui.so.
 * Modules pass their static PilotUiOption array together with per-language
 * text tables keyed by language code (e.g. "en", "zh").  The Live Menu
 * resolves the active language at render time, so switching languages does
 * not require touching module state.  Nested SUBMENU option arrays may carry
 * their own PilotUiOptionText.sub_texts / sub_text_count, which is how a
 * multi-level settings menu is declared without writing any drawing code.
 *
 * When running against an older pilot_menu_ui.so that lacks
 * pilot_ui_register_menu_v1, this wrapper falls back to applying the startup
 * language once and calling pilot_ui_register_options_v1.
 */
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

/* Defined later in this header (active language query). */
static inline const char *pilot_ui_get_language_code(void);

#define PILOT_UI_REGISTER_MENU_SYMBOL "pilot_ui_register_menu_v1"

typedef PilotStatus (*PilotUiRegisterMenuFn)(const char *module_name,
                                             const PilotUiMenuSpec *spec);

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
        if (items[i].action_text)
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

/*
 * Native modal Processing Dialog (screen 0x260 / scr7187_0004) exported by
 * pilot_menu_ui.so. Shows a dimmed backdrop, native dialog frame, custom
 * message (UTF-8, max 159 bytes), and centered animated processing spinner
 * while a module performs a short hot-switch transition.
 */
#define PILOT_UI_SHOW_BUSY_SYMBOL "pilot_ui_show_busy_v1"
#define PILOT_UI_HIDE_BUSY_SYMBOL "pilot_ui_hide_busy_v1"

typedef PilotStatus (*PilotUiShowBusyFn)(const char *text);
typedef PilotStatus (*PilotUiHideBusyFn)(void);

static inline PilotStatus pilot_ui_show_busy(const char *text)
{
    if (!text || !text[0])
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiShowBusyFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SHOW_BUSY_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(text);
}

static inline PilotStatus pilot_ui_hide_busy(void)
{
    union {
        void *object;
        PilotUiHideBusyFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_HIDE_BUSY_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function();
}

/*
 * Dynamic native UI string resource (RID) override API exported by
 * pilot_menu_ui.so. Replaces TextSprite::setString(uint32_t rid) for the
 * given Sony RID with custom UTF-8 text (max 63 bytes). Pass text == NULL
 * or text[0] == '\0' to clear the override and restore the stock string.
 */
#define PILOT_UI_SET_RID_OVERRIDE_SYMBOL "pilot_ui_set_rid_override_v1"

typedef PilotStatus (*PilotUiSetRidOverrideFn)(uint32_t rid, const char *text);

static inline PilotStatus pilot_ui_set_rid_override(uint32_t rid,
                                                    const char *text)
{
    if (rid == 0u)
        return PILOT_STATUS_INVALID_ARGUMENT;

    union {
        void *object;
        PilotUiSetRidOverrideFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_RID_OVERRIDE_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(rid, text);
}

/*
 * Query the active Menu UI language (0 = English, 1 = Simplified Chinese).
 * Falls back to 0 (English) when pilot_menu_ui.so is not loaded.
 */
#define PILOT_UI_GET_LANG_SYMBOL "pilot_ui_get_language_v1"
#define PILOT_UI_GET_LANG_CODE_SYMBOL "pilot_ui_get_language_code_v1"

enum {
    PILOT_UI_LANG_EN = 0,
    PILOT_UI_LANG_ZH = 1
};

typedef int (*PilotUiGetLangFn)(void);
typedef const char *(*PilotUiGetLangCodeFn)(void);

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
    if (!resolved.object)
        return (pilot_ui_get_language() == PILOT_UI_LANG_ZH) ? "zh" : "en";
    const char *code = resolved.function();
    return (code && code[0]) ? code : "en";
}

/*
 * Dynamically set or update a module's detail description text (0x1C3 page).
 * Pass desc == NULL or "" to clear the runtime override and restore config.json.
 * Updates immediately if the module's detail page is currently visible.
 */
#define PILOT_UI_SET_MOD_DESC_SYMBOL "pilot_ui_set_module_desc_v1"

typedef PilotStatus (*PilotUiSetModDescFn)(const char *module_name,
                                           const char *desc);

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

/*
 * Capability discovery (see pilot_ui_capabilities.h for the full contract).
 * A dependent module MUST NOT assume a service exists just because the inline
 * helper is present in this header: the provider resolves it with dlsym at
 * call time, and the A7C II backend exports a reduced bitmap.  Query first:
 *
 *   if (pilot_ui_has_capability(PILOT_UI_CAP_LV_TEXT))
 *       (void)pilot_ui_show_text("ready", 3000u);
 *
 * Services whose capability bit is clear still resolve, but return
 * PILOT_STATUS_DISABLED instead of pretending to work.
 */
#include "pilot_ui_capabilities.h"

#ifdef __cplusplus
}
#endif

#endif
