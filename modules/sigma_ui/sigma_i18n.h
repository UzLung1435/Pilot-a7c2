#ifndef SIGMA_I18N_H
#define SIGMA_I18N_H

#include <string.h>
#include "pilot_ui.h"

typedef enum {
    SIGMA_LANG_EN,
    SIGMA_LANG_ZH,
    SIGMA_LANG_DE,
} SigmaLang;

static inline SigmaLang sigma_language_from_code(const char *code)
{
    if (code && strcmp(code, "zh") == 0) return SIGMA_LANG_ZH;
    if (code && strcmp(code, "de") == 0) return SIGMA_LANG_DE;
    return SIGMA_LANG_EN;
}

static inline SigmaLang sigma_language(void)
{
    return sigma_language_from_code(pilot_ui_get_language_code());
}

static inline const char *sigma_tr(const char *en, const char *zh, const char *de)
{
    SigmaLang lang = sigma_language();
    return lang == SIGMA_LANG_DE ? de : lang == SIGMA_LANG_ZH ? zh : en;
}

#endif /* SIGMA_I18N_H */
