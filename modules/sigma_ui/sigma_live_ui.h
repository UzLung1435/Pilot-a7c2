#ifndef SIGMA_LIVE_UI_H
#define SIGMA_LIVE_UI_H

#include "sigma_ui.h"

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t *fb;
    int       fb_w;
    int       fb_h;
    int       x;
    int       y;
    int       w;
    int       h;
} SigmaLiveUiDrawCtx;

typedef struct SigmaLiveUiPage {
    uint32_t    struct_size;
    const char *id;
    const char *title;
    const char *subtitle;
    void (*on_enter)(void *user);
    void (*on_leave)(void *user);
    void (*on_render)(const SigmaLiveUiDrawCtx *ctx, void *user);
    /* Return 1 if event consumed by page, 0 to let SigmaUI host handle navigation */
    int  (*on_event)(const SigmaInputEvent *ev, void *user);
    int  (*needs_redraw)(void *user);
    void *user;
} SigmaLiveUiPage;

#define SIGMA_LIVE_UI_REGISTER_SYMBOL "sigma_live_ui_register_v1"

typedef int (*SigmaLiveUiRegisterFn)(const SigmaLiveUiPage *page);

static inline int sigma_live_ui_register(const SigmaLiveUiPage *page)
{
    if (!page || page->struct_size < sizeof(SigmaLiveUiPage) ||
        !page->id || !page->id[0] || !page->on_render)
        return 0;

    union {
        void *object;
        SigmaLiveUiRegisterFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, SIGMA_LIVE_UI_REGISTER_SYMBOL);
    if (!resolved.object)
        return 0;
    return resolved.function(page);
}

#include "pilot_sigma_ui.h"
int sigma_ui_register_page_v2(const SigmaUiPageV2 *page);
void sigma_live_sd_bench_init(const PilotApi *api);
void sigma_live_modules_init(const PilotApi *api);

#ifdef __cplusplus
}
#endif

#endif /* SIGMA_LIVE_UI_H */
