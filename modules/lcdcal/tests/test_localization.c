// SPDX-License-Identifier: GPL-3.0-only
#include "../src/localization.h"
#include <assert.h>
#include <stdio.h>

// Mock the real Menu UI language-code export. Link with -rdynamic.
static const char *selected_code;
const char *pilot_ui_get_language_code_v1(void)
{
    return selected_code;
}

PilotStatus pilot_ui_register_options_v1(const char *module, PilotUiOption *options,
                                        size_t count)
{
    assert(!strcmp(module, "pilot_lcdcal.so"));
    assert(count == 2 && options[0].label && options[1].label);
    return PILOT_STATUS_OK;
}

// Exercise the real inline fallback resolver as well as the text table.
// A current Menu UI instead supplies its registry export.
static void test_menu_registration(const PilotUiLangTexts *expected)
{
    PilotUiOption options[2] = {
        {.kind = PILOT_UI_OPT_SUBMENU}, {.kind = PILOT_UI_OPT_SUBMENU}
    };
    const PilotUiMenuSpec spec = {
        .struct_size = sizeof spec, .options = options, .option_count = 2,
        .langs = lcd_menu_langs,
        .lang_count = sizeof lcd_menu_langs / sizeof *lcd_menu_langs
    };
    assert(pilot_ui_register_menu("pilot_lcdcal.so", &spec) == PILOT_STATUS_OK);
    for (size_t i = 0; i < 2; i++)
        assert(!strcmp(options[i].label, expected->items[i].label));
}

int main(void)
{
    static const char *const codes[] = {"en", "zh", "de"};
    assert(sizeof lcd_menu_langs / sizeof *lcd_menu_langs == LCD_LANG_COUNT);
    for (unsigned i = 0; i < LCD_LANG_COUNT; i++) {
        selected_code = codes[i];
        assert(lcd_ui_language() == (LcdLanguage)i);
        const PilotUiLangTexts *menu = &lcd_menu_langs[i];
        assert(!strcmp(menu->language, codes[i]) && menu->item_count == 2);
        test_menu_registration(menu);
        for (size_t j = 0; j < menu->item_count; j++) {
            assert(menu->items[j].label && menu->items[j].label[0]);
            assert(strlen(menu->items[j].label) < 64);
        }
        const LcdStrings *s = lcd_ui_strings((LcdLanguage)i);
        assert(s->compare && s->unconfirmed && s->retry);
        assert(strlen(s->compare) < 72 && strlen(s->unconfirmed) < 72);
        assert(strlen(s->retry) < 160);
        for (int p = 0; p < PARAMS; p++) {
            assert(s->short_names[p] && s->short_names[p][0]);
            assert(strlen(s->short_names[p]) <= 2);
        }
        for (int j = 0; j < LCD_STATUS_COUNT; j++) {
            const char *t = lcd_status_toast((LcdLanguage)i, (LcdStatus)j);
            assert(t && *t && strlen(t) < 160);
            if (i != LCD_LANG_DE) assert(!strcmp(t, lcd_status_log((LcdStatus)j)));
            else assert(strcmp(t, lcd_status_log((LcdStatus)j)));
        }
    }

    assert(!strcmp(lcd_menu_langs[LCD_LANG_DE].items[0].label, "Live-View / Foto"));
    assert(!strcmp(lcd_menu_langs[LCD_LANG_DE].items[1].label, "Referenzfarbkarte"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_DE)->compare, "C2 Vergl."));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_DE)->unconfirmed, "Unbestätigt"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_DE)->retry, "Vorschau unbestätigt. OK: erneut"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_DE)->short_names[TINT], "F"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_DE)->short_names[CONTRAST], "K"));
    assert(!strcmp(lcd_status_toast(LCD_LANG_DE, LCD_STATUS_NOT_SAVED),
                   "LCD-Einstellungen nicht gespeichert"));
    assert(!strcmp(lcd_status_toast(LCD_LANG_DE, LCD_STATUS_RESTORE_FAILED),
                   "LCD-Wiederherstellung fehlgeschlagen"));

    // English and Chinese regression checks.
    assert(!strcmp(lcd_menu_langs[LCD_LANG_EN].items[0].label, "Live View / Photo"));
    assert(!strcmp(lcd_menu_langs[LCD_LANG_ZH].items[1].label, "参考色卡"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_EN)->compare, "C2 Compare"));
    assert(!strcmp(lcd_ui_strings(LCD_LANG_ZH)->retry, "预览未确认，按 OK 重试"));
    assert(!strcmp(lcd_status_log(LCD_STATUS_DISCARDED),
                   "LCD preview unconfirmed, draft discarded"));
    selected_code = "fr";
    assert(lcd_ui_language() == LCD_LANG_EN);
    test_menu_registration(&lcd_menu_langs[LCD_LANG_EN]);
    selected_code = "";
    assert(lcd_ui_language() == LCD_LANG_EN);
    selected_code = NULL;
    assert(lcd_ui_language() == LCD_LANG_EN);
    assert(lcd_ui_strings((LcdLanguage)-1) == lcd_ui_strings(LCD_LANG_EN));
    puts("LCDCal localization: en/zh/de, fallback, captions and statuses OK");
}
