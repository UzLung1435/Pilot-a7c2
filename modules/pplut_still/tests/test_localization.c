/* Host-only: test the actual option table and menu registration.
 * Never invoke pilot_module_init or a hardware callback. */
#include "../pilot_pplut_still.c"
#include "../../menu_ui/pilot_fn.h"
#define PILOT_MODULE_NAME_CAPACITY 65u
#include "../../menu_ui/pilot_ui_registry_core.inc"

#include <assert.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
static const char *const codes[] = { "en", "zh", "de" };
static const char *const labels[][6] = {
    { "Still PPLUT1-4", "CP S-Log3", "Still 3D LUT", "LUT debug mode", "Live View 3D LUT", "Diagnostic snapshot" },
    { "拍照 PPLUT1-4", "CP S-Log3", "拍照3D LUT", "LUT调试模式", "取景3D LUT", "诊断快照" },
    { "Foto-PPLUT1-4", "CP S-Log3", "Foto-3D-LUT", "LUT-Debugmodus", "Live View 3D-LUT", "Diagnose-Snapshot" },
};
static const char *const tz[][6] = {
    { "0:Crop+both ports", "1:Crop+P0 only", "2:Crop+P1 only", "3:Orig. width+P0", "4:Orig. width+P1", "5:Load bypass only" },
    { "0:Crop+双口", "1:Crop+仅P0", "2:Crop+仅P1", "3:原宽+仅P0", "4:原宽+仅P1", "5:仅加载Bypass" },
    { "0:Crop+P0/P1", "1:Crop+nur P0", "2:Crop+nur P1", "3:Orig.-Breite+P0", "4:Orig.-Breite+P1", "5:Nur Bypass laden" },
};
static const char *const lv[][3] = {
    { "0:Off (pass-through)", "1:On (single frame)", "2:On (stream)" },
    { "0:关闭(直通)", "1:开启(单帧)", "2:开启(流)" },
    { "0:Aus (direkt)", "1:An (Einzelbild)", "2:An (Stream)" },
};
static const char *const actions[] = { "Log", "记录", "Protokoll" };
static const char *const toggle_messages[][2][3] = {
    { { "CP S-Log3: OFF", "CP S-Log3: ON", "CP S-Log3: FAIL" },
      { "Still 3D LUT: OFF", "Still 3D LUT: ON", "Still 3D LUT: FAIL" } },
    { { "CP S-Log3: 关闭", "CP S-Log3: 开启", "CP S-Log3: 失败" },
      { "拍照3D LUT: 关闭", "拍照3D LUT: 开启", "拍照3D LUT: 失败" } },
    { { "CP S-Log3: AUS", "CP S-Log3: AN", "CP S-Log3: FEHLER" },
      { "Foto-3D-LUT: AUS", "Foto-3D-LUT: AN", "Foto-3D-LUT: FEHLER" } },
};
static const char *const prefixes[][2] = {
    { "Mode", "LV" }, { "模式", "取景" }, { "Modus", "Live View" },
};
static const char *const failures[] = { " FAIL", " 失败", " Fehler" };

static void check_text(size_t lang, size_t row, const char *label,
                       const char *const *choices, const char *action)
{
    assert(label && strcmp(label, labels[lang][row]) == 0);
    if (row == 3 || row == 4) {
        size_t count = row == 3 ? COUNT(tz[0]) : COUNT(lv[0]);
        const char *const *expected = row == 3 ? tz[lang] : lv[lang];
        assert(choices);
        for (size_t i = 0; i < count; ++i) {
            assert(strcmp(choices[i], expected[i]) == 0);
            assert(choices[i][0] == '0' + (int)i && choices[i][1] == ':');
        }
    } else {
        assert(!choices);
    }
    if (row == 5)
        assert(action && strcmp(action, actions[lang]) == 0);
    else
        assert(!action);
}

static void check_options(void)
{
    const PilotUiOptionKind kinds[] = {
        PILOT_UI_OPT_BOOL, PILOT_UI_OPT_BOOL, PILOT_UI_OPT_BOOL,
        PILOT_UI_OPT_ENUM, PILOT_UI_OPT_ENUM, PILOT_UI_OPT_ACTION,
    };
    const int32_t defaults[] = { 1, 1, 1, 0, 1, 0 };
    void (*const callbacks[])(PilotUiOption *, void *) = {
        on_toggle_changed, on_cc_exp_changed, on_tz_exp_changed,
        on_tz_mode_changed, on_lv_mode_changed, on_diag_snapshot,
    };
    for (size_t row = 0; row < COUNT(g_options); ++row) {
        assert(g_options[row].kind == kinds[row]);
        assert(g_options[row].value == defaults[row]);
        assert(g_options[row].on_change == callbacks[row]);
    }
    assert(g_options[3].choice_count == COUNT(tz[0]));
    assert(g_options[4].choice_count == COUNT(lv[0]));
}

static void check_messages(size_t lang, const char *code)
{
    char buf[96], expected[96];
    for (int photo = 0; photo < 2; ++photo) {
        for (int enabled = 0; enabled < 2; ++enabled) {
            assert(strcmp(pplut_toggle_toast(code, photo, enabled, 0),
                          toggle_messages[lang][photo][enabled]) == 0);
            assert(strcmp(pplut_toggle_toast(code, photo, enabled, -1),
                          toggle_messages[lang][photo][2]) == 0);
        }
    }
    for (int live = 0; live < 2; ++live) {
        int count = live ? 3 : 6;
        for (int mode = -1; mode <= count; ++mode) {
            int idx = (mode < 0 || mode >= count) ? 0 : mode;
            const char *choice = live ? lv[lang][idx] : tz[lang][idx];
            for (int fail = 0; fail < 2; ++fail) {
                int n = snprintf(expected, sizeof(expected), "%s %s%s",
                                 prefixes[lang][live], choice, fail ? failures[lang] : "");
                assert(n >= 0 && (size_t)n < sizeof(expected));
                int actual = pplut_mode_toast(buf, sizeof(buf), code, live, mode, fail ? -3 : 0);
                assert(actual == n && strcmp(buf, expected) == 0);
            }
        }
        assert(pplut_mode_toast(buf, 4u, code, live, 0, 0) >= 4);
        assert(buf[3] == '\0');
    }
}

int main(void)
{
    check_options();
    assert(COUNT(kUiLangs) == COUNT(codes));
    assert(COUNT(kTzModeChoicesEn) == COUNT(tz[0]));
    assert(COUNT(kTzModeChoicesZh) == COUNT(tz[0]));
    assert(COUNT(kTzModeChoicesDe) == COUNT(tz[0]));
    assert(COUNT(kLvModeChoicesEn) == COUNT(lv[0]));
    assert(COUNT(kLvModeChoicesZh) == COUNT(lv[0]));
    assert(COUNT(kLvModeChoicesDe) == COUNT(lv[0]));
    for (size_t lang = 0; lang < COUNT(codes); ++lang) {
        assert(strcmp(kUiLangs[lang].language, codes[lang]) == 0);
        assert(kUiLangs[lang].item_count == COUNT(g_options));
        for (size_t row = 0; row < COUNT(g_options); ++row) {
            const PilotUiOptionText *text = reg_find_lang_item_path(&kUiLangs[lang], NULL, 0, row);
            assert(text);
            check_text(lang, row, text->label, text->choices, text->action_text);
        }
        check_messages(lang, codes[lang]);
    }
    check_messages(0, "unknown");
    check_messages(0, NULL);
    check_messages(0, "");
    /* Register exactly the production table through the public symbol lookup. */
    assert(register_pplut_menu() == PILOT_STATUS_OK);
    PilotUiOption *options = NULL;
    size_t count = 0;
    assert(reg_get_module_options(MODULE_SO_NAME, &options, &count) == PILOT_STATUS_OK);
    assert(options == g_options && count == COUNT(g_options));
    int seen[3] = {0, 0, 0};
    for (int id = 0; id < PILOT_UI_LANG_COUNT; ++id) {
        assert(reg_set_language(id, 0, NULL) == PILOT_STATUS_OK);
        const char *code = pilot_ui_get_language_code();
        size_t lang = pplut_language_index(code);
        if (strcmp(code, codes[lang]) == 0)
            seen[lang] = 1;
        for (size_t row = 0; row < count; ++row) {
            PilotUiResolvedOptionText text = {0};
            assert(reg_resolve_option_text(MODULE_SO_NAME, NULL, 0, row, &options[row],
                                           &text) == PILOT_STATUS_OK);
            check_text(lang, row, text.label, text.choices, text.action_text);
        }
        check_options();
        check_messages(lang, code);
    }
    assert(seen[0] && seen[1]);
    const PilotUiMenuSpec fallback = {
        .struct_size = sizeof(PilotUiMenuSpec), .options = options, .option_count = count,
        .langs = kUiLangs, .lang_count = 1u,
    };
    assert(reg_register_menu("pplut_en_only_test", &fallback) == PILOT_STATUS_OK);
    assert(reg_set_language(PILOT_UI_LANG_ZH, 0, NULL) == PILOT_STATUS_OK);
    for (size_t row = 0; row < count; ++row) {
        PilotUiResolvedOptionText text = {0};
        assert(reg_resolve_option_text("pplut_en_only_test", NULL, 0, row, &options[row],
                                       &text) == PILOT_STATUS_OK);
        check_text(0, row, text.label, text.choices, text.action_text);
    }
    assert(reg_set_language(-1, 0, NULL) == PILOT_STATUS_INVALID_ARGUMENT);
    assert(reg_set_language(PILOT_UI_LANG_COUNT, 0, NULL) == PILOT_STATUS_INVALID_ARGUMENT);
    assert(reg_set_language(PILOT_UI_LANG_EN, 0, NULL) == PILOT_STATUS_OK);
    puts("PP LUT Still localization: en/zh/de, six options, nine choices, action and toasts OK");
    puts("Registry: production registration, switching, English fallback and unchanged defaults/callbacks OK");
    if (!seen[2])
        puts("Note: upstream registry does not expose de yet; German table and toasts checked directly.");
    else
        puts("Registry: German language resolution OK");
    return 0;
}
