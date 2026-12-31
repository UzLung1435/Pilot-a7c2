/* Present registered options in the active language without modifying them. */
#include "../pilot_canvas/localization.h"

typedef struct {
    const char *label;
    const char *const *choices;
    const char *action_text;
} PilotOptionText;

#include "../desqueeze/localization.h"

static int option_text_matches(const char *text, const char *en, const char *zh, const char *de)
{
    return text && (strcmp(text, en) == 0 || strcmp(text, zh) == 0 || (de && strcmp(text, de) == 0));
}

static const char *const *option_localized_choices(const PilotUiOption *opt,
                                                    const char *const *en,
                                                    const char *const *zh,
                                                    const char *const *de,
                                                    size_t count,
                                                    PilotMenuLang lang)
{
    if (opt->kind != PILOT_UI_OPT_ENUM || !opt->choices || opt->choice_count != count)
        return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (!option_text_matches(opt->choices[i], en[i], zh[i], de ? de[i] : NULL))
            return opt->choices;
    }
    if (lang == PILOT_LANG_DE && de) return de;
    return lang == PILOT_LANG_ZH ? zh : en;
}

static PilotOptionText pilot_legacy_option_text(const char *module, const PilotUiOption *opt)
{
    PilotMenuLang lang = g_menu_lang;
    if ((unsigned)lang >= PILOT_LANG_COUNT) lang = PILOT_LANG_EN;
    PilotOptionText text = {opt->label, NULL, pilot_ui_action_text(opt)};
    if (opt->kind == PILOT_UI_OPT_ENUM)
        text.choices = opt->choices;

#define LABEL(field) \
    if (option_text_matches(opt->label, en->field, zh->field, de ? de->field : NULL)) \
        return (PilotOptionText){current->field, text.choices, text.action_text}
#define ENUM(field, names) \
    if (option_text_matches(opt->label, en->field, zh->field, de ? de->field : NULL)) { \
        const char *const *localized = option_localized_choices( \
            opt, en->names, zh->names, de ? de->names : NULL, sizeof(en->names) / sizeof(en->names[0]), lang); \
        return (PilotOptionText){current->field, localized ? localized : text.choices, text.action_text}; \
    }

    if (strcmp(module, "pilot_canvas.so") == 0) {
        const PilotCanvasStrings *en = &k_canvas_strings[PILOT_LANG_EN];
        const PilotCanvasStrings *zh = &k_canvas_strings[PILOT_LANG_ZH];
        const PilotCanvasStrings *de = &k_canvas_strings[PILOT_LANG_DE];
        const PilotCanvasStrings *current = &k_canvas_strings[lang];
        if (opt->kind == PILOT_UI_OPT_SUBMENU) {
            LABEL(menu_scope);
            LABEL(menu_fc);
            LABEL(menu_focal);
            LABEL(menu_status);
            LABEL(menu_global);
        }
        ENUM(menu_focus_distance, onoff_choices);
        ENUM(opt_scope_mode, mode_choices);
        ENUM(opt_scope_renderer, scope_renderer_choices);
        ENUM(opt_size, size_choices);
        LABEL(opt_gamma);
        ENUM(opt_wb_calib, wb_choices);
        ENUM(opt_lock_pos, lock_choices);
        ENUM(opt_fc_mode, fc_choices);
        ENUM(opt_focal_mode, focal_choices);
        ENUM(opt_status_show, onoff_choices);
        ENUM(opt_disp_mode, disp_choices);
    } else if (strcmp(module, "pilot_desqueeze.so") == 0) {
        const DesqueezeStrings *en = &k_dsq_strings[PILOT_UI_LANG_EN];
        const DesqueezeStrings *zh = &k_dsq_strings[PILOT_UI_LANG_ZH];
        const DesqueezeStrings *de = &k_dsq_strings[PILOT_UI_LANG_DE];
        const DesqueezeStrings *current = &k_dsq_strings[lang];
        ENUM(opt_mode, mode_names);
        ENUM(opt_src, src_names);
        LABEL(opt_lcd);
        LABEL(opt_evf);
        LABEL(opt_hdmi);
    }
#undef ENUM
#undef LABEL
    return text;
}
