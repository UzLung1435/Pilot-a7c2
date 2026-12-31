/* SPDX-License-Identifier: GPL-3.0-only */
#include "../pilot_sigma_ui.c"
#include "../sigma_i18n.h"
#include "../sigma_font_rm.c"
#include <assert.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const char *test_code;
const char *pilot_ui_get_language_code_v1(void) { return test_code; }

int main(void)
{
    const char *codes[] = {"en", "zh", "de", "fr", "", NULL};
    SigmaLang expected[] = {SIGMA_LANG_EN, SIGMA_LANG_ZH, SIGMA_LANG_DE,
                            SIGMA_LANG_EN, SIGMA_LANG_EN, SIGMA_LANG_EN};
    const char *words[] = {"Off", "关闭", "Aus"};
    for (size_t i = 0; i < COUNT(codes); ++i) {
        test_code = codes[i];
        assert(sigma_language() == expected[i]);
        assert(strcmp(sigma_tr(words[0], words[1], words[2]), words[expected[i]]) == 0);
    }

    assert(COUNT(k_sigma_langs) == 3);
    assert(strcmp(k_sigma_langs[2].language, "de") == 0);
    assert(COUNT(k_sigma_texts_de) == COUNT(k_sigma_texts_en));
    assert(COUNT(k_sigma_texts_de) == COUNT(k_sigma_texts_zh));
    assert(COUNT(k_sigma_texts_de) == k_sigma_langs[2].item_count);
    assert(COUNT(k_mode_choices_de) == COUNT(k_mode_choices_en));
    assert(COUNT(k_trigger_choices_de) == SIGMA_TRIG_COUNT);
    assert(COUNT(k_dial_role_choices_de) == SIGMA_DIAL_ROLE_COUNT);
    assert(COUNT(k_toggle_choices_de) == COUNT(k_toggle_choices_en));
    for (size_t i = 0; i < COUNT(k_sigma_texts_de); ++i) {
        assert(k_sigma_texts_de[i].label && k_sigma_texts_de[i].label[0]);
        assert(k_sigma_texts_de[i].choices && k_sigma_texts_de[i].choices[0][0]);
    }
    assert(strcmp(k_trigger_choices_de[SIGMA_TRIG_C1_TAP], "C1 drücken") == 0);
    assert(strcmp(k_dial_role_choices_de[SIGMA_DIAL_ROLE_VALUE], "Wert ändern") == 0);

    assert(!has_non_latin1("ÄÖÜ äöü ß ·"));
    assert(has_non_latin1("System 设置"));
    assert(has_non_latin1("中文"));
    assert(!has_non_latin1("ASCII"));

    /* Preserve the placeholder types and argument order of benchmark messages. */
    test_code = "de";
    char buf[128];
    snprintf(buf, sizeof(buf), sigma_tr("Writing %u / %u MB · Do not remove card",
        "正在写入 %u / %u MB · 切勿拔卡", "Schreibe %u / %u MB · Karte nicht entnehmen"), 128u, 1024u);
    assert(strcmp(buf, "Schreibe 128 / 1024 MB · Karte nicht entnehmen") == 0);

    puts("SigmaUI localization: en/zh/de, fallback, menu choices and format arguments OK");
    return 0;
}
