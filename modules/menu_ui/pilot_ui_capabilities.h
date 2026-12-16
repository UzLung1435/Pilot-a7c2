/*
 * pilot_ui_capabilities.h -- Menu UI dependency capability contract.
 *
 * Himpq's menu_ui is a *dependency provider*: other modules resolve its
 * services with dlsym(RTLD_DEFAULT, ...) at call time, so they never take a
 * link-time dependency on pilot_menu_ui.so.  That works on the A6700 because
 * every advertised service is backed by a concrete piece of menu
 * interception / correction (a cloned table, a factory hook, a GOT hook).
 *
 * On the A7C II the set of backed services is smaller.  Exporting a symbol
 * whose underlying hook does not exist would silently lie to callers, so the
 * provider publishes a capability bitmap and every dependent module can ask
 * "what is actually available on this body?" before using a service.
 *
 * Consumer side (pilot_ui.h includes this file):
 *     uint32_t caps = pilot_ui_capabilities();
 *     if (caps & PILOT_UI_CAP_LV_TEXT) pilot_ui_show_text(...);
 *
 * Provider side (exactly one translation unit per module build):
 *     #define PILOT_UI_CAPABILITY_MASK  (PILOT_UI_CAP_...)
 *     #define PILOT_UI_CAPABILITY_MODEL "a7c2"
 *     #include "pilot_ui_capabilities_provider.inc"
 */
#ifndef PILOT_UI_CAPABILITIES_H
#define PILOT_UI_CAPABILITIES_H

#include <dlfcn.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ABI version of this query.  Bump only when the bitmap meaning changes. */
#define PILOT_UI_CAPS_ABI 1u

enum {
    PILOT_UI_CAP_MENU_ENTRY    = 1u << 0,  /* Pilot row in the native menu   */
    PILOT_UI_CAP_MODULE_LIST   = 1u << 1,  /* module list / enable toggles   */
    PILOT_UI_CAP_OPTIONS       = 1u << 2,  /* per-module option pages        */
    PILOT_UI_CAP_RID_OVERRIDE  = 1u << 3,  /* TextSprite RID text override   */
    PILOT_UI_CAP_LANGUAGE      = 1u << 4,  /* EN/ZH switch + query           */
    PILOT_UI_CAP_MODULE_DESC   = 1u << 5,  /* runtime module description     */
    PILOT_UI_CAP_LV_TEXT       = 1u << 6,  /* Live View plain-text overlay   */
    PILOT_UI_CAP_BUSY_DIALOG   = 1u << 7,  /* native 0x260 busy dialog       */
    PILOT_UI_CAP_DETAIL_PAGE   = 1u << 8,  /* native detail / list page      */
    PILOT_UI_CAP_NAVIGATION    = 1u << 9,  /* confirm/back/left/right hooks  */
    PILOT_UI_CAP_SUBMENU       = 1u << 10, /* nested option containers       */
    PILOT_UI_CAP_LAYOUT_BIND   = 1u << 11, /* cloned layout / name tables    */
    /* A7C II 2.01 Live Menu: a self-drawn two-pane overlay opened by a long
     * press of the physical MENU key on the Live View screen.  The right
     * pane is the selected module's settings page (row 0 = enable toggle,
     * rows 1.. = registered PilotUiOption entries). */
    PILOT_UI_CAP_LIVE_MENU     = 1u << 12,
    PILOT_UI_CAP_ENABLE_TOGGLE = 1u << 13, /* manifest enabled=true/false   */
    PILOT_UI_CAP_LIVE_NAV      = 1u << 14, /* MENU/UP/DOWN/LEFT/RIGHT/ENTER */
};

#define PILOT_UI_CAPS_SYMBOL   "pilot_ui_get_capabilities_v1"
#define PILOT_UI_MODEL_SYMBOL  "pilot_ui_get_model_v1"

typedef uint32_t (*PilotUiCapsFn)(void);
typedef const char *(*PilotUiModelFn)(void);

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

/* Returns 0 when pilot_menu_ui.so is not loaded (every capability absent). */
static inline uint32_t pilot_ui_capabilities(void)
{
    union { void *object; PilotUiCapsFn function; } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_CAPS_SYMBOL);
    if (!resolved.object)
        return 0u;
    return resolved.function();
}

static inline int pilot_ui_has_capability(uint32_t cap)
{
    return (pilot_ui_capabilities() & cap) == cap;
}

/* Model tag of the loaded provider: "a6700" / "a7c2" / "" when absent. */
static inline const char *pilot_ui_model(void)
{
    union { void *object; PilotUiModelFn function; } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_MODEL_SYMBOL);
    if (!resolved.object)
        return "";
    return resolved.function();
}

#ifdef __cplusplus
}
#endif

#endif /* PILOT_UI_CAPABILITIES_H */
