/*
 * Pilot Menu UI -- A7C II (ILCE-7CM2 2.01) backend, re-ported 2026-12-01
 * following Himpq-Pilot/modules/menu_ui/pilot_menu_ui.c.
 *
 * WHY THIS FILE EXISTS
 * --------------------
 * The previous A7C II backend (now pilot_menu_ui_a7c2_legacy.c +
 * a7c2_native/) abandoned Himpq's architecture.  It built a private
 * menu_api semantic tree and installed inline prologue hooks; after ~20
 * iterations it could show a Pilot row but never a detail page.  This file
 * returns to Himpq's model:
 *
 *   interception + correction, all pointer-level, no inline code patching:
 *     1. preflight every GOT / pointer slot against verified bytes (zero
 *        writes until all checks pass);
 *     2. clone the menu table, page factory table, 12-item layout arrays and
 *        widget name table into module-owned memory;
 *     3. correct the clones (Pilot row / RID bindings) and publish them by
 *        repointing the original GOT slots;
 *     4. hook TextSprite::setString(uint32_t) through its GOT slot to serve
 *        the RID text-override dependency;
 *     5. advertise the resulting dependency capabilities at runtime, so
 *        dependent modules can discover what is actually backed by a hook.
 *
 * All constants come from offsets_a7c2.h and are replayed byte-for-byte by
 * verify_a7c2_offsets.py.  Nothing here is inferred from A6700 offsets.
 *
 * BUILD-TIME SCOPE
 * ----------------
 *   PILOT_A7C2_TABLE_CORRECTION  (default off) clone + publish the GOT-
 *        reachable tables (page factory table, both layout arrays, widget
 *        name table).  The MENU table is deliberately NOT published here:
 *        docs/a7c2/A7C2_PROGRESS.md §5 records that it has five hardcoded
 *        adrp/add readers plus one GOT reader, so repointing only the GOT
 *        gives two inconsistent copies and crashed at sub_1B765B0.  The
 *        proven route for the Pilot entry is the a7c2-re runtime cache
 *        (PILOT_A7C2_BACKEND=legacy); the static menu-table clone is kept
 *        only for offline arithmetic tests.
 *   PILOT_A7C2_MENU_TABLE_GOT    (default off) additionally publish the
 *        cloned menu table.  Known-insufficient; for controlled experiments
 *        only, never for a camera build.
 *   PILOT_A7C2_LAYOUT_RID_BIND   (default off) additionally rewrite four
 *        layout item RIDs and seed matching override text.  Only for a
 *        controlled experiment: these native widgets are not proven to be
 *        free text slots.
 *   PILOT_A7C2_EVENT_HOOKS      (default off) chain the member-dispatch /
 *        root-enter GOT slots.  Their exact signatures are not yet pinned.
 *   PILOT_A7C2_RUNTIME_CACHE    (default off) link the a7c2-re validated
 *        "direct entry" backend and inject item 0x601 into the reserved
 *        8th slot of all three runtime menu caches.  This is the route that
 *        actually makes a Pilot row appear in the native menu.
 *
 *        It is MUTUALLY EXCLUSIVE with TABLE_CORRECTION: that build repoints
 *        A7C2_GOT_PAGE_TABLE at a clone while the runtime backend patches
 *        the stock page table entry 0x5204410, which would leave the two
 *        disagreeing.  It also owns TextSprite's GOT slot 0x5BC1FE8, so the
 *        main backend skips phase_hook_text() in this configuration.
 *
 * With only TABLE_CORRECTION the four published tables are byte-identical
 * clones: the build proves the interception path is live on a real body
 * without changing any native UI content.
 *
 * Capability bits are computed from the phases that ACTUALLY installed, not
 * from a compile-time claim.  A service with no backing hook returns
 * PILOT_STATUS_DISABLED rather than silently doing nothing.
 */
#define _GNU_SOURCE
#include "../../patch/pilot.h"
#include "pilot_ui.h"
#include "offsets_a7c2.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#if defined(PILOT_A7C2_RUNTIME_CACHE) && defined(PILOT_A7C2_TABLE_CORRECTION)
#error "RUNTIME_CACHE and TABLE_CORRECTION are mutually exclusive: build separate .so files"
#endif
#if defined(PILOT_A7C2_RUNTIME_CACHE) && defined(PILOT_A7C2_EVENT_HOOKS)
#error "RUNTIME_CACHE owns member dispatch; do not combine with EVENT_HOOKS"
#endif

#ifdef PILOT_A7C2_RUNTIME_CACHE
/* Validated a7c2-re direct-entry backend, linked only for the entry build. */
extern int pilot_runtime_cache_set_modules(char names[][64], size_t count);
extern int pilot_runtime_cache_install(uintptr_t appfw_base,
                                       void (*log_fn)(const char *message));
extern void a7c2_menu_screen(unsigned int screen, unsigned long view,
                             unsigned long tid);
extern void a7c2_menu_set_open_screen_hook(unsigned long hook);
#endif

PILOT_DECLARE_MODULE_MODEL();

/* The capability query returns the runtime bitmap computed by the install
 * phases.  Its definition lives at the end of this file, after the state. */
#define PILOT_UI_CAPABILITY_VALUE g_installed_caps
#define PILOT_UI_CAPABILITY_MODEL "a7c2"

#define PILOT_MENU_TITLE_DEFAULT "Pilot"
#define LOG_PREFIX "PILOT_UI_A7C2 "

/* ------------------------------------------------------------------ */
/* State                                                              */
/* ------------------------------------------------------------------ */

typedef void (*set_rid_fn)(void *sprite, uint32_t rid);
typedef void (*set_cstr_fn)(void *sprite, const char *text);

typedef struct {
    uint32_t rid;
    char text[A7C2_PILOT_TEXT_MAX + 1u];
    int used;
} RidOverride;

typedef struct {
    char module[64];
    const PilotUiOption *options;
    size_t count;
} ModOptReg;

typedef struct {
    char module[64];
    char desc[256];
    int used;
} ModDescReg;

typedef struct {
    const char *name;
    uintptr_t slot;      /* GOT / pointer slot VA (relative to appFw base)  */
    uintptr_t expected;  /* static value, or 0 for "runtime-resolved"       */
    int runtime_value;   /* 1 = value is resolved at runtime, only check !=0 */
} Point;

static const PilotApi *g_api;
static uintptr_t g_appfw_base;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_installed;
static uint32_t g_installed_caps;
static uint32_t g_phase_mask;
static int g_menu_lang;                 /* 0 = EN, 1 = ZH */
static char g_drive_letter = 'A';

static RidOverride g_rid_overrides[A7C2_PILOT_RID_COUNT];
static ModOptReg g_opt_registry[A7C2_PILOT_MODULES_MAX];
static size_t g_opt_registry_count;
static ModDescReg g_desc_registry[A7C2_PILOT_MODULES_MAX];
static size_t g_desc_registry_count;
static char g_mod_names[A7C2_PILOT_MODULES_MAX][64];
static size_t g_mod_count;

static set_rid_fn g_orig_set_rid;
static set_cstr_fn g_orig_set_cstr;

/* Cloned tables.  Sizes are compile-time constants so no VLA / malloc is
 * needed on the UI thread. */
static uint8_t g_menu_table[A7C2_MENU_TABLE_SIZE] __attribute__((aligned(16)));
static uint8_t g_page_table[A7C2_PAGE_STOCK_COUNT * A7C2_PAGE_ENTRY_SIZE]
    __attribute__((aligned(16)));
static uint8_t g_layout_a[A7C2_LAYOUT_ITEM_COUNT * A7C2_LAYOUT_ITEM_SIZE]
    __attribute__((aligned(16)));
static uint8_t g_layout_b[A7C2_LAYOUT_ITEM_COUNT * A7C2_LAYOUT_ITEM_SIZE]
    __attribute__((aligned(16)));
static uint8_t g_name_table[0x140] __attribute__((aligned(16)));

/* Published slots, recorded for rollback in reverse order. */
typedef struct {
    uintptr_t slot;
    uintptr_t original;
    uintptr_t replacement;
} Publication;
static Publication g_publications[8];
static size_t g_publication_count;

/* ------------------------------------------------------------------ */
/* Logging / memory primitives                                        */
/* ------------------------------------------------------------------ */

static void ui_log(const char *msg)
{
    if (g_api && g_api->log && g_api->log->print)
        (void)g_api->log->print(msg);
}

static void ui_logf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ui_log(buf);
}

static int find_appfw_cb(struct dl_phdr_info *info, size_t size, void *opaque)
{
    (void)size;
    uintptr_t *out = opaque;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "appFw.so"))
        return 0;
    *out = (uintptr_t)info->dlpi_addr;
    return 1;
}

/* PilotApi.memory_read has a 4096-byte per-call ceiling. */
static PilotStatus read_appfw(uintptr_t off, void *out, size_t len)
{
    if (!g_api || !g_api->memory_read || !out || !len)
        return PILOT_STATUS_INVALID_ARGUMENT;
    size_t done = 0;
    while (done < len) {
        size_t chunk = len - done;
        if (chunk > 4096u)
            chunk = 4096u;
        PilotStatus st = g_api->memory_read(g_appfw_base + off + done,
                                            (uint8_t *)out + done, chunk);
        if (st != PILOT_STATUS_OK)
            return st;
        done += chunk;
    }
    return PILOT_STATUS_OK;
}

static PilotStatus read_slot(uintptr_t slot, uintptr_t *out)
{
    return read_appfw(slot, out, sizeof(*out));
}

static PilotStatus patch_slot(uintptr_t slot, uintptr_t expected,
                              uintptr_t replacement)
{
    return g_api->memory_patch(g_appfw_base + slot, &expected, &replacement,
                               sizeof(uintptr_t));
}

static void publish(uintptr_t slot, uintptr_t original, uintptr_t replacement)
{
    if (g_publication_count >=
        sizeof(g_publications) / sizeof(g_publications[0]))
        return;
    Publication *p = &g_publications[g_publication_count++];
    p->slot = slot;
    p->original = original;
    p->replacement = replacement;
}

static void rollback_publications(void)
{
    while (g_publication_count) {
        const Publication *p = &g_publications[--g_publication_count];
        uintptr_t current = 0;
        if (read_slot(p->slot, &current) == PILOT_STATUS_OK &&
            current == p->replacement)
            (void)patch_slot(p->slot, p->replacement, p->original);
    }
}

/* ------------------------------------------------------------------ */
/* Manifest parsing (Pilot uses modules.json, same as upstream)         */
/* ------------------------------------------------------------------ */

static int read_pilot_file(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap < 2u)
        return 0;
    if (g_api && g_api->file && g_api->file->read &&
        g_api->file->read(g_api->file, path, buf, cap) == PILOT_STATUS_OK)
        return buf[0] != '\0';

    typedef int (*fsys_open_fn)(const char *, void **, int);
    typedef int (*fsys_read_fn)(void *, void *, size_t);
    typedef int (*fsys_close_fn)(void *);
    fsys_open_fn f_open = (fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    fsys_read_fn f_read = (fsys_read_fn)dlsym(RTLD_DEFAULT, "Fsys_Read");
    fsys_close_fn f_close = (fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    if (!f_open || !f_read || !f_close)
        return 0;
    void *h = NULL;
    if (f_open(path, &h, 1) != 0 || !h)
        return 0;
    size_t total = 0;
    while (total + 1u < cap) {
        int n = f_read(h, buf + total, cap - 1u - total);
        if (n <= 0)
            break;
        total += (size_t)n;
    }
    (void)f_close(h);
    buf[total] = '\0';
    return total > 0u;
}

static void ensure_drive_letter(void)
{
    char dir[128];
    char stem[64];
    Dl_info info;
    const char *name = "pilot_menu_ui";

    /* Resolve this DSO's own stem (e.g. MNUI.so -> MNUI) so the framework
     * reuses the module directory it already created.  Passing a hardcoded
     * "menu_ui" created a second, unused A:/pilot/modules/menu_ui directory
     * on every boot (visible in the 2026-12-01 camera log). */
    if (dladdr(&PILOT_MODULE_MODEL_FN[0], &info) && info.dli_fname) {
        const char *base = strrchr(info.dli_fname, '/');
        base = base ? base + 1 : info.dli_fname;
        size_t n = 0;
        while (base[n] && base[n] != '.' && n + 1u < sizeof(stem)) {
            stem[n] = base[n];
            ++n;
        }
        stem[n] = '\0';
        if (n)
            name = stem;
    }
    if (g_api && g_api->get_module_dir &&
        g_api->get_module_dir(name, dir, sizeof(dir)) == PILOT_STATUS_OK &&
        ((dir[0] >= 'A' && dir[0] <= 'Z') ||
         (dir[0] >= 'a' && dir[0] <= 'z')))
        g_drive_letter = dir[0];
}

static void add_module_name(const char *start, size_t len)
{
    if (!len || g_mod_count >= A7C2_PILOT_MODULES_MAX)
        return;
    if (len >= sizeof(g_mod_names[0]))
        len = sizeof(g_mod_names[0]) - 1u;
    memcpy(g_mod_names[g_mod_count], start, len);
    g_mod_names[g_mod_count][len] = '\0';
    ++g_mod_count;
}

/* Accept {"modules":["a.so","b.so"]} and ["a.so","b.so"]. */
static void parse_manifest(const char *json)
{
    const char *p = json;
    if (!p)
        return;
    const char *key = strstr(p, "\"modules\"");
    if (key) {
        p = strchr(key, '[');
        if (!p)
            return;
    } else {
        p = strchr(p, '[');
        if (!p)
            return;
    }
    ++p;
    while (*p && *p != ']') {
        while (*p && *p != '"' && *p != ']')
            ++p;
        if (*p != '"')
            break;
        const char *start = ++p;
        while (*p && *p != '"')
            ++p;
        add_module_name(start, (size_t)(p - start));
        if (*p == '"')
            ++p;
    }
}

static void load_manifest(void)
{
    char path[64];
    char buf[2048];
    ensure_drive_letter();
    (void)snprintf(path, sizeof(path), "%c:/pilot/modules.json",
                   g_drive_letter);
    if (!read_pilot_file(path, buf, sizeof(buf))) {
        /* Legacy name from the short-lived modules.txt port. */
        (void)snprintf(path, sizeof(path), "%c:/pilot/modules.txt",
                       g_drive_letter);
        if (!read_pilot_file(path, buf, sizeof(buf))) {
            add_module_name("pilot_menu_ui.so", sizeof("pilot_menu_ui.so") - 1u);
            ui_log(LOG_PREFIX "manifest unavailable, using single fallback row");
            return;
        }
    }
    parse_manifest(buf);
    if (g_mod_count == 0u)
        add_module_name("pilot_menu_ui.so", sizeof("pilot_menu_ui.so") - 1u);
    ui_logf(LOG_PREFIX "manifest: %zu module(s)", g_mod_count);
}

/* ------------------------------------------------------------------ */
/* Himpq-style declarative root page                                  */
/* ------------------------------------------------------------------ */

static PilotUiComponent g_root_components[A7C2_PILOT_MODULES_MAX];
static PilotUiPage g_root_page = {
    .kind = PILOT_UI_PAGE_LIST,
    .title = PILOT_MENU_TITLE_DEFAULT,
    .content = NULL,
    .summary = NULL,
    .components = g_root_components,
    .component_count = 0,
    .on_select = NULL,
    .build_dynamic = NULL,
    .user_data = NULL,
};

/* ------------------------------------------------------------------ */
/* Phase 1: preflight (zero writes)                                    */
/* ------------------------------------------------------------------ */

static const Point k_points[] = {
    { "page table GOT",  A7C2_GOT_PAGE_TABLE,      A7C2_PAGE_TABLE_OFF,      0 },
    { "menu table GOT",  A7C2_GOT_MENU_TABLE,      A7C2_MENU_TABLE_OFF,      0 },
    { "layout A GOT",    A7C2_GOT_LAYOUT_A,        A7C2_LAYOUT_A_OFF,        0 },
    { "layout B GOT",    A7C2_GOT_LAYOUT_B,        A7C2_LAYOUT_B_OFF,        0 },
    { "name table GOT",  A7C2_GOT_NAME_TABLE,      A7C2_NAME_TABLE_OFF,      0 },
    { "member dispatch", A7C2_GOT_MEMBER_DISPATCH, A7C2_MEMBER_DISPATCH_OFF, 0 },
    { "root enter",      A7C2_GOT_ROOT_ENTER,      A7C2_ROOT_ENTER_OFF,      0 },
    { "open screen",     A7C2_GOT_OPEN_SCREEN,     A7C2_OPEN_SCREEN_OFF,     0 },
    { "alias",           A7C2_GOT_ALIAS,           A7C2_ALIAS_OFF,           0 },
    { "normal",          A7C2_GOT_NORMAL,          A7C2_NORMAL_OFF,          0 },
    { "reverse",         A7C2_GOT_REVERSE,         A7C2_REVERSE_OFF,         0 },
    { "builder",         A7C2_GOT_BUILDER,         A7C2_BUILDER_OFF,         0 },
    { "primary factory", A7C2_SLOT_PRIMARY_FACTORY,A7C2_PRIMARY_FACTORY_OFF, 0 },
    { "list P factory",  A7C2_SLOT_LIST_P_FACTORY, A7C2_LIST_P_FACTORY_OFF,  0 },
    { "list C factory",  A7C2_SLOT_LIST_C_FACTORY, A7C2_LIST_C_FACTORY_OFF,  0 },
    { "setString(uint)", A7C2_GOT_SET_STRING_RID,  0,                        1 },
    { "setString(cstr)", A7C2_GOT_SET_STRING_CSTR, 0,                        1 },
};

/* Verify the two 12-item layout arrays: each item has the 0xB81 / 0x250E
 * marker pair at a fixed 0x34 stride.  This is the check that overturns the
 * old "A7C II has no layout arrays" conclusion. */
static int check_layout_signature(const uint8_t *buf, const char *label)
{
    for (uint32_t i = 0; i < A7C2_LAYOUT_ITEM_COUNT; ++i) {
        const uint8_t *item = buf + (size_t)i * A7C2_LAYOUT_ITEM_SIZE;
        uint32_t mark1 = 0, mark2 = 0;
        memcpy(&mark1, item + A7C2_LAYOUT_MARK1_OFF, sizeof(mark1));
        memcpy(&mark2, item + A7C2_LAYOUT_MARK2_OFF, sizeof(mark2));
        if (mark1 != A7C2_LAYOUT_MARK1 || mark2 != A7C2_LAYOUT_MARK2) {
            ui_logf(LOG_PREFIX "preflight: %s item %u marker mismatch "
                    "(%08x/%08x)", label, i, mark1, mark2);
            return 0;
        }
    }
    return 1;
}

static int phase_preflight(void)
{
    for (size_t i = 0; i < sizeof(k_points) / sizeof(k_points[0]); ++i) {
        const Point *p = &k_points[i];
        uintptr_t value = 0;
        if (read_slot(p->slot, &value) != PILOT_STATUS_OK) {
            ui_logf(LOG_PREFIX "preflight: %s unreadable", p->name);
            return 0;
        }
        if (p->runtime_value) {
            if (!value) {
                ui_logf(LOG_PREFIX "preflight: %s unresolved", p->name);
                return 0;
            }
            continue;
        }
        uintptr_t expected = g_appfw_base + p->expected;
        if (value != expected) {
            ui_logf(LOG_PREFIX "preflight: %s = %p expected %p",
                    p->name, (void *)value, (void *)expected);
            return 0;
        }
    }

    if (read_appfw(A7C2_LAYOUT_A_OFF, g_layout_a, sizeof(g_layout_a)) !=
            PILOT_STATUS_OK ||
        read_appfw(A7C2_LAYOUT_B_OFF, g_layout_b, sizeof(g_layout_b)) !=
            PILOT_STATUS_OK ||
        read_appfw(A7C2_NAME_TABLE_OFF, g_name_table, sizeof(g_name_table)) !=
            PILOT_STATUS_OK) {
        ui_log(LOG_PREFIX "preflight: layout/name table read failed");
        return 0;
    }
    if (!check_layout_signature(g_layout_a, "layout A") ||
        !check_layout_signature(g_layout_b, "layout B"))
        return 0;

    /* menu table: cat0 has exactly one group and slot 1 is all zero. */
    uint32_t cat_count = 0, group_count = 0;
    if (read_appfw(A7C2_MENU_TABLE_OFF, &cat_count, sizeof(cat_count)) !=
            PILOT_STATUS_OK ||
        read_appfw(A7C2_MENU_TABLE_OFF + A7C2_MENU_CAT_BASE_OFF +
                   A7C2_MENU_CAT_COUNT_OFF, &group_count,
                   sizeof(group_count)) != PILOT_STATUS_OK) {
        ui_log(LOG_PREFIX "preflight: menu header unreadable");
        return 0;
    }
    if (cat_count != 8u || group_count != 1u) {
        ui_logf(LOG_PREFIX "preflight: menu cat=%u groups=%u",
                cat_count, group_count);
        return 0;
    }
    uint8_t slot[A7C2_MENU_GROUP_SIZE];
    if (read_appfw(A7C2_MENU_TABLE_OFF + A7C2_MENU_PILOT_SLOT_OFF, slot,
                   sizeof(slot)) != PILOT_STATUS_OK) {
        ui_log(LOG_PREFIX "preflight: pilot slot unreadable");
        return 0;
    }
    for (size_t i = 0; i < sizeof(slot); ++i) {
        if (slot[i]) {
            ui_log(LOG_PREFIX "preflight: pilot slot not empty");
            return 0;
        }
    }

    /* page table: 0x2CB carries its own sid at +0x20. */
    uint32_t sid = 0;
    if (read_appfw(A7C2_SLOT_LIST_P_FACTORY + A7C2_PAGE_SID_OFF, &sid,
                   sizeof(sid)) != PILOT_STATUS_OK ||
        sid != A7C2_SCREEN_ITEM_LIST) {
        ui_logf(LOG_PREFIX "preflight: 0x2CB page sid=%08x", sid);
        return 0;
    }

    /* view_string::draw prologue (single text path on A7C II). */
    static const uint8_t k_vs_prologue[16] = {
        0xfd, 0x7b, 0xad, 0xa9, 0xfd, 0x03, 0x00, 0x91,
        0x01, 0x10, 0x48, 0x39, 0xf3, 0x53, 0x01, 0xa9
    };
    uint8_t prologue[16];
    if (read_appfw(A7C2_VIEW_STRING_DRAW_OFF, prologue, sizeof(prologue)) !=
            PILOT_STATUS_OK ||
        memcmp(prologue, k_vs_prologue, sizeof(prologue)) != 0) {
        ui_log(LOG_PREFIX "preflight: view_string::draw prologue mismatch");
        return 0;
    }

    g_phase_mask |= 1u << 0;
    ui_log(LOG_PREFIX "preflight: all points verified");
    return 1;
}

/* ------------------------------------------------------------------ */
/* Phase 2: clone + correct the four tables                           */
/* ------------------------------------------------------------------ */

static int phase_clone_tables(void)
{
    if (read_appfw(A7C2_MENU_TABLE_OFF, g_menu_table, sizeof(g_menu_table)) !=
            PILOT_STATUS_OK ||
        read_appfw(A7C2_PAGE_TABLE_OFF, g_page_table, sizeof(g_page_table)) !=
            PILOT_STATUS_OK) {
        ui_log(LOG_PREFIX "clone: table read failed");
        return 0;
    }

#ifdef PILOT_A7C2_MENU_TABLE_GOT
    /* Inject one group row into the verified-free cat0 slot 1.  Only useful
     * when the clone is actually published (experimental switch above). */
    uint8_t *slot = g_menu_table + A7C2_MENU_PILOT_SLOT_OFF;
    uint32_t group_id = A7C2_MENU_PILOT_GROUP_ID;
    uint32_t label_rid = A7C2_PILOT_RID_MENU_TITLE;
    uint32_t rows = A7C2_MENU_PILOT_ROWS;
    memcpy(slot + A7C2_MENU_GROUP_INDEX_OFF, &group_id, sizeof(group_id));
    memcpy(slot + A7C2_MENU_GROUP_RID_OFF, &label_rid, sizeof(label_rid));
    memcpy(slot + A7C2_MENU_GROUP_ROWS_OFF, &rows, sizeof(rows));
    /* row[0]: {group_id, setting_desc = 0, non_setting_desc = template} */
    uint64_t row_gid = A7C2_MENU_PILOT_GROUP_ID;
    uint64_t template_ptr = g_appfw_base + A7C2_DESC_TEMPLATE_OFF;
    memcpy(slot + A7C2_MENU_GROUP_ENTRY_OFF, &row_gid, sizeof(row_gid));
    memcpy(slot + A7C2_MENU_GROUP_ENTRY_OFF + 16, &template_ptr,
           sizeof(template_ptr));
    uint32_t *group_count = (uint32_t *)(g_menu_table +
        A7C2_MENU_CAT_BASE_OFF + A7C2_MENU_CAT_COUNT_OFF);
    *group_count = 2u;
#endif

#ifdef PILOT_A7C2_LAYOUT_RID_BIND
    /* Himpq's "correction" step: bind Pilot RIDs to four layout items.
     * OFF by default -- there is no evidence that items 6..9 of the 0x2CB
     * presenter are free text slots, and rewriting a native widget's RID
     * without supplying text makes that row render an unresolved resource.
     * When enabled, every rewritten RID is paired with override text so the
     * setString(uint) hook can consume it. */
    for (uint32_t i = 0; i < 4u; ++i) {
        uint32_t rid = A7C2_PILOT_RID_ROW_BASE + i;
        memcpy(g_layout_a + (size_t)(6u + i) * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_RID_OFF, &rid, sizeof(rid));
        memcpy(g_layout_b + (size_t)(6u + i) * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_RID_OFF, &rid, sizeof(rid));

        g_rid_overrides[i].rid = rid;
        g_rid_overrides[i].used = 1;
        const char *label = (i < g_mod_count && g_mod_names[i][0])
                          ? g_mod_names[i] : "Pilot";
        size_t len = strlen(label);
        if (len >= sizeof(g_rid_overrides[i].text))
            len = sizeof(g_rid_overrides[i].text) - 1u;
        memcpy(g_rid_overrides[i].text, label, len);
        g_rid_overrides[i].text[len] = '\0';
    }
    g_phase_mask |= 1u << 2;
    ui_log(LOG_PREFIX "clone: 4 layout RIDs bound with override text");
#endif

    g_phase_mask |= 1u << 1;
    ui_log(LOG_PREFIX "clone: menu/page/layout/name tables copied");
    return 1;
}

/* ------------------------------------------------------------------ */
/* Phase 3: publish clones by repointing the GOT slots                 */
/* ------------------------------------------------------------------ */

static int phase_publish(void)
{
#ifdef PILOT_A7C2_TABLE_CORRECTION
    /* Only GOT-reachable tables are published.  The menu table has five
     * hardcoded adrp/add readers (0x1B5A278 / 0x1B5ACC8 / 0x1B5B054 /
     * 0x1B5B15C / 0x1B5FC38) and just one GOT reader; publishing a clone by
     * GOT alone leaves two inconsistent copies, which the pre-2026-12 qemu
     * run showed crashing in sub_1B765B0. */
    struct { const char *name; uintptr_t slot; uintptr_t value; } pub[] = {
        { "page table", A7C2_GOT_PAGE_TABLE, (uintptr_t)g_page_table },
        { "layout A",   A7C2_GOT_LAYOUT_A,   (uintptr_t)g_layout_a },
        { "layout B",   A7C2_GOT_LAYOUT_B,   (uintptr_t)g_layout_b },
        { "name table", A7C2_GOT_NAME_TABLE, (uintptr_t)g_name_table },
#ifdef PILOT_A7C2_MENU_TABLE_GOT
        { "menu table", A7C2_GOT_MENU_TABLE, (uintptr_t)g_menu_table },
#endif
    };
    for (size_t i = 0; i < sizeof(pub) / sizeof(pub[0]); ++i) {
        uintptr_t original = 0;
        if (read_slot(pub[i].slot, &original) != PILOT_STATUS_OK) {
            ui_logf(LOG_PREFIX "publish: %s slot unreadable", pub[i].name);
            rollback_publications();
            return 0;
        }
        PilotStatus st = patch_slot(pub[i].slot, original, pub[i].value);
        if (st != PILOT_STATUS_OK) {
            ui_logf(LOG_PREFIX "publish: %s failed st=%d", pub[i].name, st);
            rollback_publications();
            return 0;
        }
        publish(pub[i].slot, original, pub[i].value);
    }
    /* Only LAYOUT_BIND is proven here.  DETAIL_PAGE / MODULE_LIST used to be
     * set in this branch too, but publishing cloned layout tables does not
     * make a page visible: there is no Pilot menu entry (menu table not
     * published) and no presenter/factory hook.  Advertising those bits was
     * a lie against our own capability contract (2026-12-01 camera log). */
    g_installed_caps |= PILOT_UI_CAP_LAYOUT_BIND;
#ifdef PILOT_A7C2_MENU_TABLE_GOT
    g_installed_caps |= PILOT_UI_CAP_MENU_ENTRY;
    ui_log(LOG_PREFIX "publish: WARNING menu-table GOT published with 5 "
           "hardcoded readers still on the stock table");
#else
    ui_log(LOG_PREFIX "publish: menu table NOT published (5 hardcoded "
           "readers; use the runtime-cache route instead)");
#endif
    ui_log(LOG_PREFIX "publish: GOT-reachable cloned tables installed");
#else
    ui_log(LOG_PREFIX "publish: table correction disabled (preflight only)");
#endif
    g_phase_mask |= 1u << 3;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Phase 4: TextSprite::setString(uint32_t) GOT hook                  */
/* ------------------------------------------------------------------ */

static const char *rid_override_lookup(uint32_t rid)
{
    for (size_t i = 0; i < A7C2_PILOT_RID_COUNT; ++i) {
        if (g_rid_overrides[i].used && g_rid_overrides[i].rid == rid)
            return g_rid_overrides[i].text;
    }
    return NULL;
}

static void pilot_set_string_rid_hook(void *sprite, uint32_t rid)
{
    const char *text = rid_override_lookup(rid);
    if (text && g_orig_set_cstr) {
        g_orig_set_cstr(sprite, text);
        return;
    }
    if (g_orig_set_rid)
        g_orig_set_rid(sprite, rid);
}

/* Unused in the RUNTIME_CACHE build: that backend owns this GOT slot. */
static int __attribute__((unused)) phase_hook_text(void)
{
    union { void *object; set_rid_fn fn; } rid;
    union { void *object; set_cstr_fn fn; } cstr;
    rid.object = dlsym(RTLD_DEFAULT, "_ZN2ux6gfxeng10TextSprite9setStringEj");
    cstr.object = dlsym(RTLD_DEFAULT, "_ZN2ux6gfxeng10TextSprite9setStringEPKc");
    if (!rid.object || !cstr.object) {
        ui_log(LOG_PREFIX "text: TextSprite symbols not found");
        return 0;
    }
    g_orig_set_rid = rid.fn;
    g_orig_set_cstr = cstr.fn;

    uintptr_t original = 0;
    if (read_slot(A7C2_GOT_SET_STRING_RID, &original) != PILOT_STATUS_OK ||
        !original) {
        ui_log(LOG_PREFIX "text: setString GOT unresolved");
        return 0;
    }
    PilotStatus st = patch_slot(A7C2_GOT_SET_STRING_RID, original,
                                (uintptr_t)pilot_set_string_rid_hook);
    if (st != PILOT_STATUS_OK) {
        ui_logf(LOG_PREFIX "text: GOT patch failed st=%d", st);
        return 0;
    }
    publish(A7C2_GOT_SET_STRING_RID, original,
            (uintptr_t)pilot_set_string_rid_hook);
    g_installed_caps |= PILOT_UI_CAP_RID_OVERRIDE;
    g_phase_mask |= 1u << 4;
    ui_log(LOG_PREFIX "text: setString(uint) GOT hook installed");
    return 1;
}

/* ------------------------------------------------------------------ */
/* Phase 5: event hooks (opt-in; signatures not yet pinned)            */
/* ------------------------------------------------------------------ */

#ifdef PILOT_A7C2_EVENT_HOOKS
typedef uint32_t (*member_dispatch_fn)(void *ctrl, void *event);
static member_dispatch_fn g_orig_member_dispatch;

static uint32_t pilot_member_dispatch_hook(void *ctrl, void *event)
{
    return g_orig_member_dispatch ? g_orig_member_dispatch(ctrl, event) : 0u;
}

static int phase_hook_events(void)
{
    uintptr_t original = 0;
    if (read_slot(A7C2_GOT_MEMBER_DISPATCH, &original) != PILOT_STATUS_OK ||
        !original)
        return 0;
    g_orig_member_dispatch = (member_dispatch_fn)original;
    PilotStatus st = patch_slot(A7C2_GOT_MEMBER_DISPATCH, original,
                                (uintptr_t)pilot_member_dispatch_hook);
    if (st != PILOT_STATUS_OK)
        return 0;
    publish(A7C2_GOT_MEMBER_DISPATCH, original,
            (uintptr_t)pilot_member_dispatch_hook);
    g_installed_caps |= PILOT_UI_CAP_NAVIGATION;
    g_phase_mask |= 1u << 5;
    return 1;
}
#else
static int phase_hook_events(void)
{
    ui_log(LOG_PREFIX "events: hooks disabled (ABI pending)");
    return 1;
}
#endif

/* ------------------------------------------------------------------ */
/* Phase 6: runtime cache (a7c2-re validated "direct entry" route)     */
/* ------------------------------------------------------------------ */

#ifdef PILOT_A7C2_RUNTIME_CACHE
typedef void (*open_screen_fn)(void *, void *, void *, void *, char, char);
static open_screen_fn g_orig_open_screen;

/* The runtime backend needs to know which screen is active and which thread
 * owns the UI.  Chain through whatever is already installed (pilot_canvas
 * also hooks this vtable slot) instead of demanding the stock function. */
static void pilot_open_screen_hook(void *self, void *target, void *from,
                                   void *restore, char a5, char a6)
{
    if (target) {
        uint32_t sid = 0;
        memcpy(&sid, target, sizeof(sid));
        a7c2_menu_screen(sid, (unsigned long)(uintptr_t)self,
                         (unsigned long)syscall(SYS_gettid));
    }
    if (g_orig_open_screen)
        g_orig_open_screen(self, target, from, restore, a5, a6);
}

static int install_open_screen_hook(void)
{
    uintptr_t original = 0;
    if (read_slot(A7C2_GOT_OPEN_SCREEN, &original) != PILOT_STATUS_OK ||
        !original || original == (uintptr_t)pilot_open_screen_hook)
        return 0;
    g_orig_open_screen = (open_screen_fn)original;
    PilotStatus st = patch_slot(A7C2_GOT_OPEN_SCREEN, original,
                                (uintptr_t)pilot_open_screen_hook);
    if (st != PILOT_STATUS_OK) {
        g_orig_open_screen = NULL;
        return 0;
    }
    publish(A7C2_GOT_OPEN_SCREEN, original,
            (uintptr_t)pilot_open_screen_hook);
    return 1;
}
#endif

static int phase_runtime_cache(void)
{
#ifdef PILOT_A7C2_RUNTIME_CACHE
    (void)pilot_runtime_cache_set_modules(g_mod_names, g_mod_count);
    if (!install_open_screen_hook()) {
        ui_log(LOG_PREFIX "runtime-cache: open_screen chain failed");
        return 0;
    }
    a7c2_menu_set_open_screen_hook(
        (unsigned long)(uintptr_t)pilot_open_screen_hook);
    int rc = pilot_runtime_cache_install(g_appfw_base, ui_log);
    if (rc != 0) {
        ui_logf(LOG_PREFIX "runtime-cache: install failed rc=%d "
                "(no Pilot entry)", rc);
        rollback_publications();
        g_orig_open_screen = NULL;
        return 0;
    }
    g_installed_caps |= PILOT_UI_CAP_MENU_ENTRY | PILOT_UI_CAP_MODULE_LIST;
    g_phase_mask |= 1u << 6;
    ui_log(LOG_PREFIX "runtime-cache: item 0x601 installed, Pilot entry available");
#else
    ui_log(LOG_PREFIX "runtime-cache: not enabled (use -DPILOT_A7C2_RUNTIME_CACHE)");
#endif
    return 1;
}

/* ------------------------------------------------------------------ */
/* Install orchestration                                              */
/* ------------------------------------------------------------------ */

static PilotStatus install_menu_ui(void)
{
    if (!g_api || !g_api->memory_read || !g_api->memory_patch)
        return PILOT_STATUS_UNSUPPORTED;
    /* A pre-resolved base (host tests / framework injection) is accepted. */
    if (!g_appfw_base &&
        (!dl_iterate_phdr(find_appfw_cb, &g_appfw_base) || !g_appfw_base)) {
        ui_log(LOG_PREFIX "appFw.so not found");
        return PILOT_STATUS_NOT_FOUND;
    }
    ui_logf(LOG_PREFIX "appFw base %p", (void *)g_appfw_base);

    if (!phase_preflight()) {
        ui_log(LOG_PREFIX "install aborted: zero writes performed");
        return PILOT_STATUS_CONFLICT;
    }

    load_manifest();

    /* Himpq registers its own options before publishing, so the declarative
     * root page is complete when the first presenter is constructed. */
    g_root_page.component_count = g_mod_count;
    for (size_t i = 0; i < g_mod_count; ++i) {
        g_root_components[i].kind = PILOT_UI_COMP_TEXT;
        g_root_components[i].label = g_mod_names[i];
        g_root_components[i].value = NULL;
        g_root_components[i].target_page = NULL;
        g_root_components[i].x = 0;
        g_root_components[i].y = 0;
        g_root_components[i].w = 0;
        g_root_components[i].h = 0;
    }

    if (!phase_clone_tables()) {
        rollback_publications();
        return PILOT_STATUS_IO;
    }
#ifdef PILOT_A7C2_RUNTIME_CACHE
    /* a7c2_menu_install() requires 0x5BC1FE8 to still hold the PLT stub
     * (base+0x165CFD0) or libObj's implementation.  Leave it untouched. */
    ui_log(LOG_PREFIX "text: slot reserved for the runtime-cache backend");
#else
    if (!phase_hook_text())
        ui_log(LOG_PREFIX "text hook skipped; RID override unavailable");
#endif
    (void)phase_hook_events();
    (void)phase_runtime_cache();
    if (!phase_publish()) {
        rollback_publications();
        return PILOT_STATUS_IO;
    }

    /* Pure-software services need no firmware hook. */
    g_installed_caps |= PILOT_UI_CAP_OPTIONS | PILOT_UI_CAP_MODULE_DESC |
                        PILOT_UI_CAP_LANGUAGE;
    ui_logf(LOG_PREFIX "ready caps=0x%08x phases=0x%02x",
            g_installed_caps, g_phase_mask);
    return PILOT_STATUS_OK;
}

/* ------------------------------------------------------------------ */
/* Dependency services (dlsym-resolved by other modules)               */
/* ------------------------------------------------------------------ */

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_options_v1(const char *module_name,
                                         PilotUiOption *options,
                                         size_t option_count)
{
    if (!module_name || !module_name[0] || (!options && option_count))
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    PilotStatus st = PILOT_STATUS_OK;
    size_t slot = g_opt_registry_count;
    for (size_t i = 0; i < g_opt_registry_count; ++i) {
        if (strcmp(g_opt_registry[i].module, module_name) == 0) {
            slot = i;
            break;
        }
    }
    if (slot >= A7C2_PILOT_MODULES_MAX) {
        st = PILOT_STATUS_RANGE;
    } else {
        (void)snprintf(g_opt_registry[slot].module,
                       sizeof(g_opt_registry[slot].module), "%s", module_name);
        g_opt_registry[slot].options = options;
        g_opt_registry[slot].count = option_count;
        if (slot == g_opt_registry_count)
            ++g_opt_registry_count;
    }
    pthread_mutex_unlock(&g_lock);
    if (st == PILOT_STATUS_OK)
        ui_logf(LOG_PREFIX "options registered: %s (%zu)", module_name,
                option_count);
    return st;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_rid_override_v1(uint32_t rid, const char *text)
{
    if (!rid)
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    PilotStatus st = PILOT_STATUS_OK;
    RidOverride *free_slot = NULL;
    RidOverride *hit = NULL;
    for (size_t i = 0; i < A7C2_PILOT_RID_COUNT; ++i) {
        if (g_rid_overrides[i].used && g_rid_overrides[i].rid == rid) {
            hit = &g_rid_overrides[i];
            break;
        }
        if (!g_rid_overrides[i].used && !free_slot)
            free_slot = &g_rid_overrides[i];
    }
    if (!text || !text[0]) {
        if (hit)
            hit->used = 0;
    } else if (hit || free_slot) {
        RidOverride *dst = hit ? hit : free_slot;
        dst->rid = rid;
        dst->used = 1;
        (void)snprintf(dst->text, sizeof(dst->text), "%s", text);
    } else {
        st = PILOT_STATUS_RANGE;
    }
    pthread_mutex_unlock(&g_lock);
    if (!(g_installed_caps & PILOT_UI_CAP_RID_OVERRIDE))
        return PILOT_STATUS_DISABLED;
    return st;
}

__attribute__((visibility("default")))
int pilot_ui_get_language_v1(void)
{
    return g_menu_lang;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_module_desc_v1(const char *module_name,
                                        const char *desc)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    PilotStatus st = PILOT_STATUS_OK;
    ModDescReg *hit = NULL, *free_slot = NULL;
    for (size_t i = 0; i < A7C2_PILOT_MODULES_MAX; ++i) {
        if (g_desc_registry[i].used &&
            strcmp(g_desc_registry[i].module, module_name) == 0) {
            hit = &g_desc_registry[i];
            break;
        }
        if (!g_desc_registry[i].used && !free_slot)
            free_slot = &g_desc_registry[i];
    }
    if (!desc || !desc[0]) {
        if (hit)
            hit->used = 0;
    } else if (hit || free_slot) {
        ModDescReg *dst = hit ? hit : free_slot;
        (void)snprintf(dst->module, sizeof(dst->module), "%s", module_name);
        (void)snprintf(dst->desc, sizeof(dst->desc), "%s", desc);
        dst->used = 1;
        if (dst == free_slot)
            ++g_desc_registry_count;
    } else {
        st = PILOT_STATUS_RANGE;
    }
    pthread_mutex_unlock(&g_lock);
    return st;
}

/* The following four services need a Live View widget or the 0x260 native
 * busy dialog.  A7C II equivalents are not verified; export them but fail
 * honestly instead of pretending. */
__attribute__((visibility("default")))
PilotStatus pilot_ui_text_show_v1(const char *text, uint32_t duration_ms)
{
    (void)text;
    (void)duration_ms;
    return PILOT_STATUS_DISABLED;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_text_clear_v1(void)
{
    return PILOT_STATUS_DISABLED;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_show_busy_v1(const char *text)
{
    (void)text;
    return PILOT_STATUS_DISABLED;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_hide_busy_v1(void)
{
    return PILOT_STATUS_DISABLED;
}

__attribute__((visibility("default")))
void pilot_ui_lv_force_refresh_v1(int is_evf)
{
    (void)is_evf;
}

/* Debug helper exported by the A6700 backend; kept for symbol parity. */
__attribute__((visibility("default")))
void pilot_lv_show_toast(const char *msg, uint32_t duration_ms)
{
    (void)msg;
    (void)duration_ms;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version < PILOT_ABI_VERSION ||
        api->struct_size < sizeof(PilotApi) || !api->version_string)
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    if (g_installed) {
        pthread_mutex_unlock(&g_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    PilotStatus st = install_menu_ui();
    if (st == PILOT_STATUS_OK)
        g_installed = 1;
    pthread_mutex_unlock(&g_lock);
    return st;
}

/* Provider-side capability query: see the macro definitions at file top. */
#include "pilot_ui_capabilities_provider.inc"
