/*
 * Present registered options in the active language without modifying them.
 *
 * Himpq's upstream version #includes "../pilot_canvas/localization.h" and
 * relies on field names from that tree's canvas module.  This Pilot tree has a
 * different canvas localization.h (and no desqueeze/video_modes modules), so
 * the re-based MenuUI uses a self-contained translation table here instead.
 * Behaviour is the same: only the label / choices pointers are swapped, the
 * caller-owned PilotUiOption array is never mutated.
 */
typedef struct {
    const char *label;
    const char *const *choices;
} PilotOptionText;

/* Option strings that actually appear in this Pilot tree.  Unknown labels
 * pass through unchanged, which keeps third-party modules safe. */
typedef struct {
    const char *en;
    const char *zh;
} PilotUiLangPair;

static const PilotUiLangPair k_pilot_option_labels[] = {
    { "Language",             "语言" },
    { "English",              "English" },
    { "Pilot menu theme",     "Pilot 菜单主题" },
    { "Pilot overlay",        "Pilot 叠加显示" },
    { "Run",                  "执行" },
    { "Enable",               "启用" },
    { "Theme",                "主题" },
    { "Overlay",              "叠加" },
    { "Dark",                 "深色" },
    { "Light",                "浅色" },
    { "On",                   "开" },
    { "Off",                  "关" },
    { "Scope Mode",           "示波器模式" },
    { "Size",                 "尺寸" },
    { "Gamma Curve",          "伽马曲线" },
    { "WB Calib",             "白平衡校准" },
    { "Lock Pos",             "锁定位置" },
    { "False Color",          "伪色模式" },
    { "Display Mode",         "显示模式" },
    { "Show Status Bar",      "显示状态栏" },
    { "DISP Page",            "显示方式" },
    { "Open Gate",            "开门模式" },
    { "De-Squeeze Display",   "反挤压显示" },
};

static const char *const k_pilot_onoff_en[] = { "Off", "On" };
static const char *const k_pilot_onoff_zh[] = { "关", "开" };
static const char *const k_pilot_theme_en[] = { "Dark", "Light" };
static const char *const k_pilot_theme_zh[] = { "深色", "浅色" };

static int option_text_matches(const char *text, const char *en, const char *zh)
{
    return text && (strcmp(text, en) == 0 || strcmp(text, zh) == 0);
}

static const char *pilot_lang_lookup(const char *label, PilotMenuLang lang)
{
    if (!label)
        return label;
    for (size_t i = 0; i < sizeof(k_pilot_option_labels) /
                           sizeof(k_pilot_option_labels[0]); ++i) {
        const PilotUiLangPair *p = &k_pilot_option_labels[i];
        if (strcmp(label, p->en) == 0 || strcmp(label, p->zh) == 0)
            return lang == PILOT_LANG_ZH ? p->zh : p->en;
    }
    return label;
}

static const char *const *option_localized_choices(const PilotUiOption *opt,
                                                    const char *const *en,
                                                    const char *const *zh,
                                                    size_t count,
                                                    PilotMenuLang lang)
{
    if (opt->kind != PILOT_UI_OPT_ENUM || !opt->choices || opt->choice_count != count)
        return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (!option_text_matches(opt->choices[i], en[i], zh[i]))
            return opt->choices;
    }
    return lang == PILOT_LANG_ZH ? zh : en;
}

static PilotOptionText pilot_option_text(const char *module, const PilotUiOption *opt)
{
    const PilotMenuLang lang = g_menu_lang;
    PilotOptionText text = { pilot_lang_lookup(opt->label, lang), NULL };
    (void)module;

    if (opt->kind != PILOT_UI_OPT_ENUM || !opt->choices)
        return text;

    if (opt->choice_count == 2u) {
        const char *const *localized = option_localized_choices(
            opt, k_pilot_onoff_en, k_pilot_onoff_zh, 2u, lang);
        if (localized)
            return (PilotOptionText){ text.label, localized };
        localized = option_localized_choices(
            opt, k_pilot_theme_en, k_pilot_theme_zh, 2u, lang);
        if (localized)
            return (PilotOptionText){ text.label, localized };
    }
    text.choices = opt->choices;
    return text;
}
