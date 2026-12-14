/*
 * Bridge between the re-ported Himpq-style Menu UI backend and the
 * a7c2-re "direct entry" runtime backend (a7c2_native/).
 *
 * WHY THIS EXISTS
 * ---------------
 * The static menu table cannot be repointed by GOT alone (five hardcoded
 * adrp/add readers), so the Pilot row has to be added through the three
 * runtime menu caches instead.  a7c2_201_menu.c implements exactly that and
 * was validated end-to-end in a7c2-re's run-bjiu597c:
 *   entry 0x601, 7 custom rows, one ENTER opens a native page, one MENU
 *   returns, the original seven rows are preserved, and the native
 *   TextSprite consumes our text 10 times.
 *
 * Pilot's a7c2_native/ is that backend plus the runtime fixes this
 * environment needs (near-base trampoline allocation, executable-page
 * retention, libObj setString offsets).  Rather than re-implementing ~1000
 * lines of catalog / factory / cache logic, this bridge feeds it the Pilot
 * module manifest and exposes a single install entry.
 *
 * LINKED ONLY WHEN PILOT_A7C2_RUNTIME_CACHE IS DEFINED.  In that build the
 * main backend deliberately does NOT hook 0x5BC1FE8 (TextSprite::setString),
 * because a7c2_menu_install() requires that slot to still hold either the PLT
 * stub (base+0x165CFD0) or libObj's implementation.
 */
#define _GNU_SOURCE
#include "a7c2_native/a7c2_201_menu.h"
#include "pilot_ui.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BRIDGE_MODULES_MAX 16u
#define BRIDGE_NAME_MAX    64u

/* menu_example_* contract supplied by pilot_native_model.c. */
extern void pilot_native_menu_refresh_modules(void);
extern void pilot_native_menu_set_value(uint32_t value);
extern void pilot_native_model_set_trace(void (*trace)(const char *,
                                                       const char *));

static char g_bridge_names[BRIDGE_MODULES_MAX][BRIDGE_NAME_MAX];
static size_t g_bridge_count;
static void (*g_bridge_log)(const char *message);

int pilot_runtime_cache_set_modules(char names[][BRIDGE_NAME_MAX],
                                    size_t count)
{
    if (count > BRIDGE_MODULES_MAX)
        count = BRIDGE_MODULES_MAX;
    g_bridge_count = count;
    for (size_t i = 0; i < count; ++i) {
        size_t n = strnlen(names[i], BRIDGE_NAME_MAX - 1u);
        memcpy(g_bridge_names[i], names[i], n);
        g_bridge_names[i][n] = '\0';
    }
    return (int)count;
}

/* ---- Accessors required by pilot_native_model.c -------------------- */

size_t pilot_a7c2_module_count(void)
{
    return g_bridge_count;
}

const char *pilot_a7c2_module_name(size_t index)
{
    return index < g_bridge_count ? g_bridge_names[index] : NULL;
}

int pilot_a7c2_module_disabled(size_t index)
{
    (void)index;
    return 0; /* enable/disable markers belong to the legacy backend */
}

int pilot_a7c2_module_set_disabled(size_t index, int disabled)
{
    (void)index;
    (void)disabled;
    return -1; /* unsupported in this build; the semantic model keeps its value */
}

size_t pilot_a7c2_option_registry_count(void)
{
    return 0; /* option pages are not part of the "make Pilot appear" slice */
}

const char *pilot_a7c2_option_registry_module(size_t index)
{
    (void)index;
    return NULL;
}

PilotUiOption *pilot_a7c2_option_registry_options(size_t index)
{
    (void)index;
    return NULL;
}

size_t pilot_a7c2_option_registry_option_count(size_t index)
{
    (void)index;
    return 0;
}

/* ---- Trace plumbing ------------------------------------------------ */

static void bridge_trace(const char *kind, const char *text)
{
    char line[256];
    const char *k = kind ? kind : "";
    const char *t = text ? text : "";
    size_t n = strlen(k);
    if (n >= sizeof(line))
        n = sizeof(line) - 1u;
    memcpy(line, k, n);
    size_t m = strlen(t);
    if (m > sizeof(line) - 1u - n)
        m = sizeof(line) - 1u - n;
    memcpy(line + n, t, m);
    line[n + m] = '\0';
    if (g_bridge_log)
        g_bridge_log(line);
}

/* ---- Install -------------------------------------------------------- */

int pilot_runtime_cache_install(uintptr_t appfw_base,
                                void (*log_fn)(const char *message))
{
    g_bridge_log = log_fn;
    pilot_native_menu_refresh_modules();
    pilot_native_menu_set_value((uint32_t)g_bridge_count);
    pilot_native_model_set_trace(bridge_trace);
    return a7c2_menu_install((unsigned long)appfw_base, bridge_trace);
}
