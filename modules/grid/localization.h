/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 */
#ifndef PILOT_GRID_LOCALIZATION_H
#define PILOT_GRID_LOCALIZATION_H

#include "pilot_ui.h"

typedef struct GridStrings {
    const char *opt_mode;
    const char *opt_alpha;
    const char *toast_unavailable;
    const char *desc_off;
    const char *desc_on;
    const char *desc_unavailable;
} GridStrings;

/* The banner buffer is 160 bytes, so every string here stays well under that.
 *
 * The toast_* strings are ASCII on purpose, in all languages. They go through
 * the MenuUI banner, which renders with Sony's native recording-time font
 * (RID 0x0207A018). That font carries digits and Latin only, so any CJK
 * character there renders as a tofu box. SigmaUI draws its own pre-rasterised
 * YaHei glyphs instead, which is why desc_* and the menu labels can safely stay
 * translated: those are shown in the SigmaUI overlay, not in the banner. */
static const GridStrings k_grid_strings[PILOT_UI_LANG_COUNT] = {
    [PILOT_UI_LANG_EN] = {
        .opt_mode          = "Composition Guide",
        .opt_alpha         = "Guide Opacity",
        .toast_unavailable = "Grid: pilot_canvas not loaded",
        .desc_off          = "Off",
        .desc_on           = "Guide on",
        .desc_unavailable  = "Needs pilot_canvas.so 0.5.0+",
    },
    [PILOT_UI_LANG_DE] = {
        .opt_mode          = "Gitternetz",
        .opt_alpha         = "Deckkraft",
        .toast_unavailable = "Gitter: pilot_canvas fehlt",
        .desc_off          = "Aus",
        .desc_on           = "Gitternetz ein",
        .desc_unavailable  = "Erfordert pilot_canvas.so ab 0.5.0",
    },
    [PILOT_UI_LANG_ZH] = {
        .opt_mode          = "构图网格",
        .opt_alpha         = "网格不透明度",
        /* ASCII only: the banner font has no CJK glyphs (see note above). */
        .toast_unavailable = "Grid: pilot_canvas not loaded",
        .desc_off          = "已关闭",
        .desc_on           = "网格已开启",
        .desc_unavailable  = "需要 pilot_canvas.so 0.5.0 及以上",
    },
};

static inline const GridStrings *grid_ui_str(void)
{
    int lang = pilot_ui_get_language();
    return &k_grid_strings[(unsigned)lang < PILOT_UI_LANG_COUNT ? lang : PILOT_UI_LANG_EN];
}

/* Choice labels for the mode picker. These are shown in the SigmaUI overlay,
 * which draws its own YaHei glyphs, so CJK is safe here. */
static const char *const k_grid_mode_choices_en[GRID_MODE_COUNT] = {
    "Off", "Thirds", "Golden", "Diagonal", "1:1 Square",
    "2.39:1 Cinema", "2.35:1 Cinema", "Center Cross",
};

static const char *const k_grid_mode_choices_de[GRID_MODE_COUNT] = {
    "Aus", "Drittelregel", "Goldener Schnitt", "Drittel + Diagonalen",
    "1:1 Quadrat", "2,39:1 Kino", "2,35:1 Kino", "Mittelkreuz",
};

static const char *const k_grid_mode_choices_zh[GRID_MODE_COUNT] = {
    "关闭", "三分线", "黄金分割", "三分线+对角", "1:1 方形",
    "2.39:1 电影", "2.35:1 电影", "中心十字",
};

static const char *const k_grid_alpha_choices_en[GRID_ALPHA_COUNT] = {
    "25%", "50%", "75%", "100%",
};

static const char *const k_grid_alpha_choices_zh[GRID_ALPHA_COUNT] = {
    "25%", "50%", "75%", "100%",
};

static const PilotUiOptionText k_grid_texts_en[2] = {
    { .label   = "Composition Guide",
      .choices = k_grid_mode_choices_en },
    { .label   = "Guide Opacity",
      .choices = k_grid_alpha_choices_en },
};

static const PilotUiOptionText k_grid_texts_zh[2] = {
    { .label   = "构图网格",
      .choices = k_grid_mode_choices_zh },
    { .label   = "网格不透明度",
      .choices = k_grid_alpha_choices_zh },
};

static const PilotUiOptionText k_grid_texts_de[2] = {
    { .label = "Gitternetz", .choices = k_grid_mode_choices_de },
    { .label = "Deckkraft", .choices = k_grid_alpha_choices_en },
};

static const PilotUiLangTexts k_grid_langs[] = {
    { .language = "en", .items = k_grid_texts_en, .item_count = 2u },
    { .language = "de", .items = k_grid_texts_de, .item_count = 2u },
    { .language = "zh", .items = k_grid_texts_zh, .item_count = 2u },
};

#endif /* PILOT_GRID_LOCALIZATION_H */
