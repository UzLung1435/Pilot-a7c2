#ifndef PILOT_PPLUT_STILL_LOCALIZATION_H
#define PILOT_PPLUT_STILL_LOCALIZATION_H

#include "../menu_ui/pilot_ui_registry.h"

#include <stdio.h>

/* Choice indices are part of the existing module's mode selection. */
static const char *const kTzModeChoicesEn[6] = {
    "0:Crop+both ports", "1:Crop+P0 only", "2:Crop+P1 only",
    "3:Orig. width+P0", "4:Orig. width+P1", "5:Load bypass only",
};
static const char *const kTzModeChoicesZh[6] = {
    "0:Crop+双口", "1:Crop+仅P0", "2:Crop+仅P1",
    "3:原宽+仅P0", "4:原宽+仅P1", "5:仅加载Bypass",
};
static const char *const kTzModeChoicesDe[6] = {
    "0:Crop+P0/P1", "1:Crop+nur P0", "2:Crop+nur P1",
    "3:Orig.-Breite+P0", "4:Orig.-Breite+P1", "5:Nur Bypass laden",
};

static const char *const kLvModeChoicesEn[3] = {
    "0:Off (pass-through)", "1:On (single frame)", "2:On (stream)",
};
static const char *const kLvModeChoicesZh[3] = {
    "0:关闭(直通)", "1:开启(单帧)", "2:开启(流)",
};
static const char *const kLvModeChoicesDe[3] = {
    "0:Aus (direkt)", "1:An (Einzelbild)", "2:An (Stream)",
};

static const PilotUiOptionText kTextsEn[6] = {
    { .label = "Still PPLUT1-4" },
    { .label = "CP S-Log3" },
    { .label = "Still 3D LUT" },
    { .label = "LUT debug mode", .choices = kTzModeChoicesEn },
    { .label = "Live View 3D LUT", .choices = kLvModeChoicesEn },
    { .label = "Diagnostic snapshot", .action_text = "Log" },
};

static const PilotUiOptionText kTextsZh[6] = {
    { .label = "拍照 PPLUT1-4" },
    { .label = "CP S-Log3" },
    { .label = "拍照3D LUT" },
    { .label = "LUT调试模式", .choices = kTzModeChoicesZh },
    { .label = "取景3D LUT", .choices = kLvModeChoicesZh },
    { .label = "诊断快照", .action_text = "记录" },
};

static const PilotUiOptionText kTextsDe[6] = {
    { .label = "Foto-PPLUT1-4" },
    { .label = "CP S-Log3" },
    { .label = "Foto-3D-LUT" },
    { .label = "LUT-Debugmodus", .choices = kTzModeChoicesDe },
    { .label = "Live View 3D-LUT", .choices = kLvModeChoicesDe },
    { .label = "Diagnose-Snapshot", .action_text = "Protokoll" },
};

static const PilotUiLangTexts kUiLangs[] = {
    { .language = "en", .items = kTextsEn, .item_count = 6u },
    { .language = "zh", .items = kTextsZh, .item_count = 6u },
    { .language = "de", .items = kTextsDe, .item_count = 6u },
};

typedef struct {
    /* Status order is OFF, ON, FAIL. */
    const char *cc_status[3];
    const char *photo_status[3];
    const char *mode_prefix;
    const char *lv_prefix;
    const char *fail_suffix;
} PplutToastTexts;

static const PplutToastTexts kToastTexts[] = {
    {
        { "CP S-Log3: OFF", "CP S-Log3: ON", "CP S-Log3: FAIL" },
        { "Still 3D LUT: OFF", "Still 3D LUT: ON", "Still 3D LUT: FAIL" },
        "Mode", "LV", " FAIL",
    },
    {
        { "CP S-Log3: 关闭", "CP S-Log3: 开启", "CP S-Log3: 失败" },
        { "拍照3D LUT: 关闭", "拍照3D LUT: 开启", "拍照3D LUT: 失败" },
        "模式", "取景", " 失败",
    },
    {
        { "CP S-Log3: AUS", "CP S-Log3: AN", "CP S-Log3: FEHLER" },
        { "Foto-3D-LUT: AUS", "Foto-3D-LUT: AN", "Foto-3D-LUT: FEHLER" },
        "Modus", "Live View", " Fehler",
    },
};

_Static_assert(sizeof(kUiLangs) / sizeof(kUiLangs[0]) ==
               sizeof(kToastTexts) / sizeof(kToastTexts[0]),
               "PPLUT menu and toast languages must match");

static inline size_t pplut_language_index(const char *code)
{
    for (size_t i = 0; i < sizeof(kUiLangs) / sizeof(kUiLangs[0]); ++i)
        if (pilot_ui_str_eq(code, kUiLangs[i].language))
            return i;
    return 0u; /* English fallback, including absent/unknown language codes. */
}

static inline const char *pplut_toggle_toast(const char *code, int photo,
                                            int enabled, int result)
{
    const PplutToastTexts *t = &kToastTexts[pplut_language_index(code)];
    size_t status = result != 0 ? 2u : (enabled ? 1u : 0u);
    return photo ? t->photo_status[status] : t->cc_status[status];
}

static inline int pplut_mode_toast(char *out, size_t capacity, const char *code,
                                   int lv, int mode, int result)
{
    size_t lang = pplut_language_index(code);
    const PplutToastTexts *t = &kToastTexts[lang];
    size_t row = lv ? 4u : 3u;
    int count = lv ? 3 : 6;
    if (mode < 0 || mode >= count)
        mode = 0;
    return snprintf(out, capacity, "%s %s%s", lv ? t->lv_prefix : t->mode_prefix,
                    kUiLangs[lang].items[row].choices[mode],
                    result == 0 ? "" : t->fail_suffix);
}

#endif
