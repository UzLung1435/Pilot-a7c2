// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pilot_ui.h"
#include "calibration.h"

typedef enum { LCD_LANG_EN, LCD_LANG_ZH, LCD_LANG_DE, LCD_LANG_COUNT } LcdLanguage;

static inline LcdLanguage lcd_language_from_code(const char *code)
{
    if (code && !strcmp(code, "zh")) return LCD_LANG_ZH;
    if (code && !strcmp(code, "de")) return LCD_LANG_DE;
    return LCD_LANG_EN;
}

// Use the registry's language code rather than requiring a new SDK enum.
// Stock Menu UI still returns en/zh; the German Menu UI returns de.
static inline LcdLanguage lcd_ui_language(void)
{
    return lcd_language_from_code(pilot_ui_get_language_code());
}

static const PilotUiOptionText lcd_menu_en[] = {
    {.label = "Live View / Photo"}, {.label = "Color Chart"}
};
static const PilotUiOptionText lcd_menu_zh[] = {
    {.label = "取景 / 回放照片"}, {.label = "参考色卡"}
};
static const PilotUiOptionText lcd_menu_de[] = {
    {.label = "Live-View / Foto"}, {.label = "Referenzfarbkarte"}
};
static const PilotUiLangTexts lcd_menu_langs[] = {
    {"en", lcd_menu_en, sizeof lcd_menu_en / sizeof *lcd_menu_en},
    {"zh", lcd_menu_zh, sizeof lcd_menu_zh / sizeof *lcd_menu_zh},
    {"de", lcd_menu_de, sizeof lcd_menu_de / sizeof *lcd_menu_de},
};

typedef struct {
    const char *short_names[PARAMS];
    const char *compare;
    const char *unconfirmed;
    const char *retry;
} LcdStrings;

static const LcdStrings lcd_strings[LCD_LANG_COUNT] = {
    [LCD_LANG_EN] = {
        .short_names = {"T", "Ti", "S", "C", "Ga", "R", "G", "B"},
        .compare = "C2 Compare",
        .unconfirmed = "No preview",
        .retry = "Preview unconfirmed. OK to retry",
    },
    [LCD_LANG_ZH] = {
        .short_names = {"T", "Ti", "S", "C", "Ga", "R", "G", "B"},
        .compare = "对比 C2",
        .unconfirmed = "未确认",
        .retry = "预览未确认，按 OK 重试",
    },
    [LCD_LANG_DE] = {
        .short_names = {"T", "F", "S", "K", "Ga", "R", "G", "B"},
        // Compact captions for the existing 112px compare key.
        .compare = "C2 Vergl.",
        .unconfirmed = "Unbestätigt",
        .retry = "Vorschau unbestätigt. OK: erneut",
    },
};

static inline const LcdStrings *lcd_ui_strings(LcdLanguage lang)
{
    return &lcd_strings[(unsigned)lang < LCD_LANG_COUNT ? lang : LCD_LANG_EN];
}

typedef enum {
    LCD_STATUS_CANCELLED, LCD_STATUS_UNAVAILABLE, LCD_STATUS_CHANGED,
    LCD_STATUS_NOT_SAVED, LCD_STATUS_SAVED, LCD_STATUS_DISCARDED,
    LCD_STATUS_RESTORE_FAILED, LCD_STATUS_COUNT
} LcdStatus;

// Keep English diagnostic log messages unchanged for troubleshooting.
static const char *const lcd_status_en[LCD_STATUS_COUNT] = {
    [LCD_STATUS_CANCELLED] = "LCD cancelled",
    [LCD_STATUS_UNAVAILABLE] = "LCD preview unavailable",
    [LCD_STATUS_CHANGED] = "LCD unavailable or changed",
    [LCD_STATUS_NOT_SAVED] = "LCD settings not saved",
    [LCD_STATUS_SAVED] = "LCD saved",
    [LCD_STATUS_DISCARDED] = "LCD preview unconfirmed, draft discarded",
    [LCD_STATUS_RESTORE_FAILED] = "LCD restore failed",
};
static const char *const lcd_status_de[LCD_STATUS_COUNT] = {
    [LCD_STATUS_CANCELLED] = "LCD-Kalibrierung abgebrochen",
    [LCD_STATUS_UNAVAILABLE] = "LCD-Vorschau nicht verfügbar",
    [LCD_STATUS_CHANGED] = "LCD nicht verfügbar/geändert",
    [LCD_STATUS_NOT_SAVED] = "LCD-Einstellungen nicht gespeichert",
    [LCD_STATUS_SAVED] = "LCD-Einstellungen gespeichert",
    [LCD_STATUS_DISCARDED] = "Vorschau unbestätigt. Entwurf verworfen",
    [LCD_STATUS_RESTORE_FAILED] = "LCD-Wiederherstellung fehlgeschlagen",
};

static inline const char *lcd_status_log(LcdStatus status)
{
    return lcd_status_en[(unsigned)status < LCD_STATUS_COUNT ? status : LCD_STATUS_UNAVAILABLE];
}

// Chinese final error toasts were English upstream; preserve that behavior.
static inline const char *lcd_status_toast(LcdLanguage lang, LcdStatus status)
{
    if ((unsigned)status >= LCD_STATUS_COUNT) status = LCD_STATUS_UNAVAILABLE;
    return lang == LCD_LANG_DE ? lcd_status_de[status] : lcd_status_en[status];
}
