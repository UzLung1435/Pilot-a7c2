/*
 * Bilingual text for the Pilot Screen Colour module.
 * Choice strings come from the generated table so they cannot drift away from
 * the jackZhou TEMP_STEPS / safe COLOR_PROFILES subset and the fine-adjust
 * composition used by gen_tables.py.
 */
#ifndef PILOT_SCREEN_COLOR_LOCALIZATION_H
#define PILOT_SCREEN_COLOR_LOCALIZATION_H

#include "pilot_ui.h"
#include "screen_color_tables.h"

typedef struct {
    const char *const *temp_choices;
    const char *const *profile_choices;
    const char *title;
    const char *desc_fmt;      /* enabled, temperature, profile */
    const char *desc_off;
    const char *toast_fmt;     /* temperature, profile */
    const char *toast_off;
    const char *status_engine;
    const char *status_stock;
    const char *status_fmt;    /* b, g, r gains */
    const char *row_enable;
    const char *row_temp;
    const char *row_profile;
    const char *row_tint;
    const char *row_contrast;
    const char *row_mid;
} ScStrings;

static const ScStrings k_sc_strings[2] = {
    [PILOT_UI_LANG_EN] = {
        .temp_choices    = SC_TEMP_LABELS_EN,
        .profile_choices = SC_PROFILE_LABELS_EN,
        .title           = "LCD Screen Colour",
        .desc_fmt        = "Screen colour: %s | %s | %s",
        .desc_off        = "Screen colour: OFF (stock panel)",
        .toast_fmt       = "Screen colour: %s / %s",
        .toast_off       = "Screen colour restored to stock",
        .status_engine   = "CP engine: installed",
        .status_stock    = "CP engine: stock",
        .status_fmt      = "R/G/B gain (Q7): %u / %u / %u",
        .row_enable      = "Enabled",
        .row_temp        = "Colour Temp (A-B)",
        .row_profile     = "Colour Profile",
        .row_tint        = "Tint (G-M)",
        .row_contrast    = "Contrast",
        .row_mid         = "Midtones",
    },
    [PILOT_UI_LANG_ZH] = {
        .temp_choices    = SC_TEMP_LABELS_ZH,
        .profile_choices = SC_PROFILE_LABELS_ZH,
        .title           = "屏幕色彩",
        .desc_fmt        = "屏幕色彩：%s | %s | %s",
        .desc_off        = "屏幕色彩：关闭（原厂直通）",
        .toast_fmt       = "屏幕色彩：%s / %s",
        .toast_off       = "屏幕色彩已恢复原厂",
        .status_engine   = "CP 引擎：已装载",
        .status_stock    = "CP 引擎：原厂",
        .status_fmt      = "R/G/B 增益 (Q7)：%u / %u / %u",
        .row_enable      = "启用",
        .row_temp        = "色温 (A-B)",
        .row_profile     = "色彩模式",
        .row_tint        = "色调 (G-M)",
        .row_contrast    = "对比度",
        .row_mid         = "中间调",
    },
};

static inline const ScStrings *sc_str(const char *lang_code)
{
    int is_zh = (lang_code && lang_code[0] == 'z' && lang_code[1] == 'h');
    return &k_sc_strings[is_zh ? PILOT_UI_LANG_ZH : PILOT_UI_LANG_EN];
}

static const PilotUiOptionText k_sc_texts_en[7] = {
    { .label = "Enable Screen Colour" },
    { .label = "Colour Temp (A-B)", .choices = SC_TEMP_LABELS_EN },
    { .label = "Colour Profile",    .choices = SC_PROFILE_LABELS_EN },
    { .label = "Tint (G-M)",        .choices = SC_TINT_LABELS_EN },
    { .label = "Contrast",          .choices = SC_CONTRAST_LABELS_EN },
    { .label = "Midtones",          .choices = SC_MID_LABELS_EN },
    { .label = "Apply / Refresh",   .action_text = "Apply" },
};

static const PilotUiOptionText k_sc_texts_zh[7] = {
    { .label = "启用屏幕色彩" },
    { .label = "色温 (A-B)", .choices = SC_TEMP_LABELS_ZH },
    { .label = "色彩模式",   .choices = SC_PROFILE_LABELS_ZH },
    { .label = "色调 (G-M)", .choices = SC_TINT_LABELS_ZH },
    { .label = "对比度",     .choices = SC_CONTRAST_LABELS_ZH },
    { .label = "中间调",     .choices = SC_MID_LABELS_ZH },
    { .label = "应用 / 刷新", .action_text = "应用" },
};

static const PilotUiLangTexts k_sc_langs[] = {
    { .language = "en", .items = k_sc_texts_en, .item_count = 7u },
    { .language = "zh", .items = k_sc_texts_zh, .item_count = 7u },
};

#endif /* PILOT_SCREEN_COLOR_LOCALIZATION_H */
