#ifndef CREATIVE_LOOK_LOCALIZATION_H
#define CREATIVE_LOOK_LOCALIZATION_H

#include "pilot_ui.h"

typedef struct {
    const char *module_title;
    const char *slot_labels[6];
    const char *default_choice;
    const char *rescan_label;
    const char *rescan_action;
    const char *force_reset_label;
    const char *force_reset_action;
    const char *dir_not_found;
} ClStrings;

static const ClStrings CL_STR_EN = {
    .module_title = "Creative Look",
    .slot_labels = { "Custom 1", "Custom 2", "Custom 3", "Custom 4", "Custom 5", "Custom 6" },
    .default_choice = "Default (stock)",
    .rescan_label = "Rescan .a7look folder",
    .rescan_action = "Rescan",
    .force_reset_label = "Force reset module lock",
    .force_reset_action = "Reset",
    .dir_not_found = "Folder: SD:/pilot/data/creativelook/a7look/",
};

static const ClStrings CL_STR_ZH = {
    .module_title = "创意外观滤镜",
    .slot_labels = { "自定义槽 1", "自定义槽 2", "自定义槽 3", "自定义槽 4", "自定义槽 5", "自定义槽 6" },
    .default_choice = "默认（原厂行为）",
    .rescan_label = "重新扫描滤镜目录",
    .rescan_action = "扫描",
    .force_reset_label = "强制刷新模块锁",
    .force_reset_action = "重置",
    .dir_not_found = "目录：SD:/pilot/data/creativelook/a7look/",
};

static inline const ClStrings *cl_str_for_lang(int lang_id)
{
    return (lang_id == PILOT_UI_LANG_ZH) ? &CL_STR_ZH : &CL_STR_EN;
}

#endif /* CREATIVE_LOOK_LOCALIZATION_H */
