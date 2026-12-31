#ifndef PILOT_MENU_UI_LOCALIZATION_H
#define PILOT_MENU_UI_LOCALIZATION_H

#include <stddef.h>
#include <string.h>

typedef enum {
    PILOT_LANG_EN = 0,
    PILOT_LANG_ZH = 1,
    PILOT_LANG_DE = 2,
    PILOT_LANG_COUNT = 3
} PilotMenuLang;

typedef struct PilotMenuStrings {
    const char *version_title;
    const char *status_fmt;
    const char *status_enabled;
    const char *status_disabled;
    const char *no_description;
    const char *module_toggle_fmt;
    const char *toggle_on;
    const char *toggle_off;
    const char *module_info_switch;
    const char *option_default;
    const char *action_default;
    const char *lang_option_label;
    const char *busy_default;
    const char *prev_page;
    const char *next_page;
    const char *size_error_msg;
    const char *active_limit_msg;
    const char *manifest_error_title;
    const char *manifest_error_desc;
    const char *debug_dummy_title;
    const char *debug_dummy_desc;
} PilotMenuStrings;

static const char *const k_pilot_lang_names[PILOT_LANG_COUNT] = {
    "English",
    "简体中文",
    "Deutsch",
};

static const char *const k_pilot_lang_codes[PILOT_LANG_COUNT] = {
    "en",
    "zh",
    "de",
};

static const PilotMenuStrings k_pilot_menu_strings[PILOT_LANG_COUNT] = {
    [PILOT_LANG_EN] = {
        .version_title        = "Pilot Version",
        .status_fmt           = "Status: %s\nPath: %c:/pilot/%.64s",
        .status_enabled       = "Enabled",
        .status_disabled      = "Disabled",
        .no_description       = "No description.",
        .module_toggle_fmt    = "Module Switch: %s",
        .toggle_on            = "On",
        .toggle_off           = "Off",
        .module_info_switch   = "Module Info & Switch",
        .option_default       = "Option",
        .action_default       = "Run",
        .lang_option_label    = "Language",
        .busy_default         = "Processing...",
        .prev_page            = "Previous Page",
        .next_page            = "Next Page",
        .size_error_msg       = "Check files: 2 MiB each, 8 MiB total.",
        .active_limit_msg     = "Limit reached (max 32 enabled).",
        .manifest_error_title = "modules.json Error",
        .manifest_error_desc  = "Cannot read or parse modules.json.\nOriginal file was preserved.",
        .debug_dummy_title    = "Debug Dummy Module",
        .debug_dummy_desc     = "UI-only placeholder row for\n64-module pagination testing.\nDoes not modify modules.json.",
    },
    [PILOT_LANG_DE] = {
        .version_title        = "Pilot-Version",
        .status_fmt           = "Status: %s\nPfad: %c:/pilot/%.64s",
        .status_enabled       = "Aktiviert",
        .status_disabled      = "Deaktiviert",
        .no_description       = "Keine Beschreibung.",
        .module_toggle_fmt    = "Modul: %s",
        .toggle_on            = "Ein",
        .toggle_off           = "Aus",
        .module_info_switch   = "Modulinfo & Schalter",
        .option_default       = "Option",
        .action_default       = "Ausführen",
        .lang_option_label    = "Sprache",
        .busy_default         = "Verarbeitung...",
        .prev_page            = "Vorherige Seite",
        .next_page            = "Nächste Seite",
        .size_error_msg       = "Max. 2 MiB je Datei, 8 MiB gesamt.",
        .active_limit_msg     = "Max. 32 aktive Module erreicht.",
        .manifest_error_title = "Fehler in modules.json",
        .manifest_error_desc  = "modules.json nicht lesbar\noder ungültig.\nOriginaldatei unverändert.",
        .debug_dummy_title    = "Testmodul",
        .debug_dummy_desc     = "Seitentest mit 64 Modulen.\nmodules.json bleibt unverändert.",
    },
    [PILOT_LANG_ZH] = {
        .version_title        = "Pilot 版本",
        .status_fmt           = "状态: %s\n路径: %c:/pilot/%.64s",
        .status_enabled       = "已启用",
        .status_disabled      = "已停用",
        .no_description       = "暂无说明。",
        .module_toggle_fmt    = "模块开关: %s",
        .toggle_on            = "开",
        .toggle_off           = "关",
        .module_info_switch   = "模块信息与开关",
        .option_default       = "选项",
        .action_default       = "执行",
        .lang_option_label    = "语言",
        .busy_default         = "处理中...",
        .prev_page            = "上一页",
        .next_page            = "下一页",
        .size_error_msg       = "请检查模块文件，单个限 2 MiB，合计限 8 MiB。",
        .active_limit_msg     = "已达上限（最多同时启用 32 个模块）。",
        .manifest_error_title = "modules.json 错误",
        .manifest_error_desc  = "modules.json 读取、解析失败或超限。\n已保留原配置文件，禁止回写。",
        .debug_dummy_title    = "调试占位模块",
        .debug_dummy_desc     = "仅用于测试 64 项分页浏览，\n不会写入 modules.json。",
    },
};

static inline const PilotMenuStrings *pilot_menu_get_strings(PilotMenuLang lang)
{
    size_t idx = ((size_t)lang < (size_t)PILOT_LANG_COUNT) ? (size_t)lang : 0u;
    return &k_pilot_menu_strings[idx];
}

static inline int pilot_menu_parse_lang(const char *val, PilotMenuLang *out)
{
    if (!val || !out)
        return 0;
    if ((!strncmp(val, "de", 2) && strchr(" \t\r\n", val[2]) != NULL) ||
        (val[0] == '2' && strchr(" \t\r\n", val[1]) != NULL)) {
        *out = PILOT_LANG_DE;
        return 1;
    }
    if (strncmp(val, "zh", 2) == 0 || val[0] == '1') {
        *out = PILOT_LANG_ZH;
        return 1;
    }
    if (strncmp(val, "en", 2) == 0 || val[0] == '0') {
        *out = PILOT_LANG_EN;
        return 1;
    }
    return 0;
}

#endif
