#ifndef PILOT_AI_WB_LOCALIZATION_H
#define PILOT_AI_WB_LOCALIZATION_H

#include "../menu_ui/pilot_ui_registry.h"

/* Stable option/choice order: these captions never change stored values. */
static const char *const kStrengthChoicesEn[5] = { "Auto", "25%", "50%", "75%", "100%" };
static const char *const kStrengthChoicesZh[5] = { "自动", "25%", "50%", "75%", "100%" };
static const char *const kShiftChoices[3]      = { "±10%", "±15%", "±25%" };
static const char *const kModeChoicesEn[3]     = { "Fast", "Balanced", "Multi-stage" };
static const char *const kModeChoicesZh[3]     = { "快速", "均衡", "多级" };
static const char *const kModeChoicesDe[3]     = { "Schnell", "Ausgewogen", "Mehrstufig" };

static const PilotUiOptionText kTextsEn[4] = {
    { .label = "AI WB" },
    { .label = "Strength",  .choices = kStrengthChoicesEn },
    { .label = "Max Shift", .choices = kShiftChoices },
    { .label = "Mode",      .choices = kModeChoicesEn },
};

static const PilotUiOptionText kTextsZh[4] = {
    { .label = "AI 白平衡" },
    { .label = "融合强度", .choices = kStrengthChoicesZh },
    { .label = "最大幅度", .choices = kShiftChoices },
    { .label = "算法模式", .choices = kModeChoicesZh },
};

static const PilotUiOptionText kTextsDe[4] = {
    { .label = "KI-WB" },
    { .label = "Stärke",         .choices = kStrengthChoicesEn },
    { .label = "Max. Korrektur", .choices = kShiftChoices },
    { .label = "Modus",          .choices = kModeChoicesDe },
};

static const PilotUiLangTexts kUiLangs[3] = {
    { .language = "en", .items = kTextsEn, .item_count = 4u },
    { .language = "zh", .items = kTextsZh, .item_count = 4u },
    { .language = "de", .items = kTextsDe, .item_count = 4u },
};

#endif
