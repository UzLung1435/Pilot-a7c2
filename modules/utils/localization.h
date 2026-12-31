/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: MIT
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 */
#ifndef PILOT_UTILS_LOCALIZATION_H
#define PILOT_UTILS_LOCALIZATION_H

#include "pilot_ui.h"

typedef struct UtilsStrings {
    const char *opt_sd_speed;
    const char *opt_shutter_off;
    const char *opt_fl23;
    const char *toast_sd_on;
    const char *toast_sd_off;
    const char *toast_sd_err;
    const char *toast_shutter_on;
    const char *toast_shutter_off;
    const char *toast_shutter_err;
    const char *toast_fl23_on;
    const char *toast_fl23_off;
    const char *toast_fl23_err;
    const char *toast_ei_on;
    const char *toast_ei_off;
    const char *toast_ei_err;
    const char *toast_exp_on;
    const char *toast_exp_off;
    const char *toast_exp_err;
    const char *toast_ftp_on;
    const char *toast_ftp_off;
    const char *toast_ftp_err;
} UtilsStrings;

static const UtilsStrings k_utils_strings[PILOT_UI_LANG_COUNT] = {
    [PILOT_UI_LANG_EN] = {
        .opt_sd_speed      = "Bypass SD Speed Check",
        .opt_shutter_off   = "Dust Curtain",
        .opt_fl23          = "FL2/FL3 Looks",
        .toast_sd_on       = "SD Speed Bypass: On",
        .toast_sd_off      = "SD Speed Bypass: Off",
        .toast_sd_err      = "SD Speed Bypass: Failed",
        .toast_shutter_on  = "Dust Curtain: On",
        .toast_shutter_off = "Dust Curtain: Off",
        .toast_shutter_err = "Dust Curtain: Failed",
        .toast_fl23_on     = "FL2/FL3 Looks: On",
        .toast_fl23_off    = "FL2/FL3 Looks: Off",
        .toast_fl23_err    = "FL2/FL3 Looks: Failed",
        .toast_ei_on       = "Cine EI: On",
        .toast_ei_off      = "Cine EI: Off",
        .toast_ei_err      = "Cine EI: Failed",
        .toast_exp_on      = "Flexible Exposure: On",
        .toast_exp_off     = "Flexible Exposure: Off",
        .toast_exp_err     = "Flexible Exposure: Failed",
        .toast_ftp_on      = "FTP: On",
        .toast_ftp_off     = "FTP: Off",
        .toast_ftp_err     = "FTP: Failed",
    },
    [PILOT_UI_LANG_DE] = {
        .opt_sd_speed      = "SD-Tempo-Prüfung umgehen",
        .opt_shutter_off   = "Staubschutz",
        .opt_fl23          = "FL2/FL3-Looks",
        .toast_sd_on       = "SD-Pruefung umgehen: Ein",
        .toast_sd_off      = "SD-Pruefung umgehen: Aus",
        .toast_sd_err      = "SD-Pruefung umgehen: Fehlgeschlagen",
        .toast_shutter_on  = "Staubschutz: Ein",
        .toast_shutter_off = "Staubschutz: Aus",
        .toast_shutter_err = "Staubschutz: Fehlgeschlagen",
        .toast_fl23_on     = "FL2/FL3-Looks: Ein",
        .toast_fl23_off    = "FL2/FL3-Looks: Aus",
        .toast_fl23_err    = "FL2/FL3-Looks: Fehlgeschlagen",
        .toast_ei_on       = "Cine EI: Ein",
        .toast_ei_off      = "Cine EI: Aus",
        .toast_ei_err      = "Cine EI: Fehlgeschlagen",
        .toast_exp_on      = "Flexible Belichtung: Ein",
        .toast_exp_off     = "Flexible Belichtung: Aus",
        .toast_exp_err     = "Flexible Belichtung: Fehlgeschlagen",
        .toast_ftp_on      = "FTP: Ein",
        .toast_ftp_off     = "FTP: Aus",
        .toast_ftp_err     = "FTP: Fehlgeschlagen",
    },
    [PILOT_UI_LANG_ZH] = {
        .opt_sd_speed      = "跳过 SD 卡速检查",
        .opt_shutter_off   = "防尘帘",
        .opt_fl23          = "FL2/FL3 创意外观",
        .toast_sd_on       = "SD Speed Bypass: On",
        .toast_sd_off      = "SD Speed Bypass: Off",
        .toast_sd_err      = "SD Speed Bypass: Failed",
        .toast_shutter_on  = "Dust Curtain: On",
        .toast_shutter_off = "Dust Curtain: Off",
        .toast_shutter_err = "Dust Curtain: Failed",
        .toast_fl23_on     = "FL2/FL3 Looks: On",
        .toast_fl23_off    = "FL2/FL3 Looks: Off",
        .toast_fl23_err    = "FL2/FL3 Looks: Failed",
        .toast_ei_on       = "Cine EI: On",
        .toast_ei_off      = "Cine EI: Off",
        .toast_ei_err      = "Cine EI: Failed",
        .toast_exp_on      = "Flexible Exposure: On",
        .toast_exp_off     = "Flexible Exposure: Off",
        .toast_exp_err     = "Flexible Exposure: Failed",
        .toast_ftp_on      = "FTP: On",
        .toast_ftp_off     = "FTP: Off",
        .toast_ftp_err     = "FTP: Failed",
    },
};

static inline const UtilsStrings *utils_ui_str(void)
{
    int lang = pilot_ui_get_language();
    return &k_utils_strings[(unsigned)lang < PILOT_UI_LANG_COUNT ? lang : PILOT_UI_LANG_EN];
}

static const PilotUiOptionText k_utils_texts_en[7] = {
    { .label = "Bypass SD Speed Check" },
    { .label = "Dust Curtain" },
    { .label = "Custom 5 Look (ST)" },
    { .label = "Custom 6 Look (ST)" },
    { .label = "Cine EI" },
    { .label = "Flexible Exposure" },
    { .label = "FTP" },
};

static const PilotUiOptionText k_utils_texts_zh[7] = {
    { .label = "跳过 SD 卡速检查" },
    { .label = "防尘帘" },
    { .label = "自定义 5 外观（ST）" },
    { .label = "自定义 6 外观（ST）" },
    { .label = "Cine EI" },
    { .label = "灵活曝光模式" },
    { .label = "FTP" },
};

static const PilotUiOptionText k_utils_texts_de[7] = {
    { .label = "SD-Tempo-Prüfung umgehen" },
    { .label = "Staubschutz" },
    { .label = "Look für Speicher 5 (ST)" },
    { .label = "Look für Speicher 6 (ST)" },
    { .label = "Cine EI" },
    { .label = "Flexible Belichtung" },
    { .label = "FTP" },
};

static const PilotUiLangTexts k_utils_langs[] = {
    { .language = "en", .items = k_utils_texts_en, .item_count = 7u },
    { .language = "de", .items = k_utils_texts_de, .item_count = 7u },
    { .language = "zh", .items = k_utils_texts_zh, .item_count = 7u },
};

#endif /* PILOT_UTILS_LOCALIZATION_H */
