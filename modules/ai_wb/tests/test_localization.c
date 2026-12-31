/* Host-only test: no AI backend, camera transport or configuration writes. */
#include "../localization.h"
#include "../../menu_ui/pilot_fn.h"
/* Registry host contract, also defined by the native MenuUI host. */
#define PILOT_MODULE_NAME_CAPACITY 65u
#include "../../menu_ui/pilot_ui_registry_core.inc"

#include <assert.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const char *const labels[][4] = {
    { "AI WB", "Strength", "Max Shift", "Mode" },
    { "AI 白平衡", "融合强度", "最大幅度", "算法模式" },
    { "KI-WB", "Stärke", "Max. Korrektur", "Modus" },
};
static const char *const strengths[][5] = {
    { "Auto", "25%", "50%", "75%", "100%" },
    { "自动", "25%", "50%", "75%", "100%" },
    { "Auto", "25%", "50%", "75%", "100%" },
};
static const char *const shifts[] = { "±10%", "±15%", "±25%" };
static const char *const modes[][3] = {
    { "Fast", "Balanced", "Multi-stage" },
    { "快速", "均衡", "多级" },
    { "Schnell", "Ausgewogen", "Mehrstufig" },
};

static void check_choices(const char *const *actual,
                          const char *const *expected, size_t count)
{
    assert(actual);
    for (size_t i = 0; i < count; ++i) {
        assert(actual[i] && strcmp(actual[i], expected[i]) == 0);
    }
}

static void check_text(size_t lang, size_t row, const char *label,
                       const char *const *choices)
{
    assert(label && strcmp(label, labels[lang][row]) == 0);
    switch (row) {
    case 0: assert(!choices); break;
    case 1: check_choices(choices, strengths[lang], COUNT(strengths[0])); break;
    case 2: check_choices(choices, shifts, COUNT(shifts)); break;
    case 3: check_choices(choices, modes[lang], COUNT(modes[0])); break;
    default: assert(0);
    }
}

int main(void)
{
    static const char *const codes[] = { "en", "zh", "de" };
    assert(COUNT(kUiLangs) == COUNT(codes));
    assert(COUNT(kStrengthChoicesEn) == COUNT(strengths[0]));
    assert(COUNT(kStrengthChoicesZh) == COUNT(strengths[0]));
    assert(COUNT(kShiftChoices) == COUNT(shifts));
    assert(COUNT(kModeChoicesEn) == COUNT(modes[0]));
    assert(COUNT(kModeChoicesZh) == COUNT(modes[0]));
    assert(COUNT(kModeChoicesDe) == COUNT(modes[0]));
    for (size_t lang = 0; lang < COUNT(codes); ++lang) {
        assert(strcmp(kUiLangs[lang].language, codes[lang]) == 0);
        assert(kUiLangs[lang].item_count == COUNT(labels[0]));
        for (size_t row = 0; row < COUNT(labels[0]); ++row) {
            const PilotUiOptionText *text =
                reg_find_lang_item_path(&kUiLangs[lang], NULL, 0, row);
            assert(text);
            check_text(lang, row, text->label, text->choices);
        }
        assert(!reg_find_lang_item_path(&kUiLangs[lang], NULL, 0, COUNT(labels[0])));
    }

    /* UI-only fixtures use the same ordinal choices as the production menu. */
    PilotUiOption options[] = {
        { .label = "AI WB", .kind = PILOT_UI_OPT_BOOL },
        { .label = "Strength", .kind = PILOT_UI_OPT_ENUM, .choices = kStrengthChoicesEn, .choice_count = 5u },
        { .label = "Max Shift", .kind = PILOT_UI_OPT_ENUM, .choices = kShiftChoices, .choice_count = 3u },
        { .label = "Mode", .kind = PILOT_UI_OPT_ENUM, .choices = kModeChoicesEn, .choice_count = 3u },
    };
    const PilotUiMenuSpec spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = options, .option_count = COUNT(options),
        .langs = kUiLangs, .lang_count = COUNT(kUiLangs),
    };
    const char *name = "pilot_ai_wb.so";
    assert(reg_register_menu(name, &spec) == PILOT_STATUS_OK);

    int seen[3] = {0, 0, 0};
    for (int id = 0; id < PILOT_UI_LANG_COUNT; ++id) {
        assert(reg_set_language(id, 0, NULL) == PILOT_STATUS_OK);
        const char *code = reg_get_language_code();
        size_t lang = 0;  /* For languages not provided by AI WB, expect English. */
        for (size_t i = 0; i < COUNT(codes); ++i) {
            if (strcmp(code, codes[i]) == 0) {
                lang = i;
                seen[i] = 1;
                break;
            }
        }
        for (size_t row = 0; row < COUNT(options); ++row) {
            PilotUiResolvedOptionText text = {0};
            assert(reg_resolve_option_text(name, NULL, 0, row, &options[row],
                                           &text) == PILOT_STATUS_OK);
            check_text(lang, row, text.label, text.choices);
        }
    }
    assert(seen[0] && seen[1]);

    /* A module without a translation must still resolve to English. */
    PilotUiMenuSpec fallback_spec = spec;
    fallback_spec.lang_count = 1u;
    const char *fallback_name = "ai_wb_en_only_test";
    assert(reg_register_menu(fallback_name, &fallback_spec) == PILOT_STATUS_OK);
    assert(reg_set_language(PILOT_UI_LANG_ZH, 0, NULL) == PILOT_STATUS_OK);
    for (size_t row = 0; row < COUNT(options); ++row) {
        PilotUiResolvedOptionText text = {0};
        assert(reg_resolve_option_text(fallback_name, NULL, 0, row, &options[row],
                                       &text) == PILOT_STATUS_OK);
        check_text(0, row, text.label, text.choices);
    }
    assert(reg_set_language(-1, 0, NULL) == PILOT_STATUS_INVALID_ARGUMENT);
    assert(reg_set_language(PILOT_UI_LANG_COUNT, 0, NULL) == PILOT_STATUS_INVALID_ARGUMENT);
    assert(reg_set_language(PILOT_UI_LANG_EN, 0, NULL) == PILOT_STATUS_OK);

    puts("AI WB localization: en/zh/de captions and choice order OK");
    puts("Registry: registration, language switching and English fallback OK");
    if (!seen[2])
        puts("Note: upstream registry does not expose de yet; German table checked directly.");
    else
        puts("Registry: German language resolution OK");
    return 0;
}
