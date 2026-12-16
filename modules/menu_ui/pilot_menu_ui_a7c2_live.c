/*
 * Pilot Live Menu UI -- A7C II (ILCE-7CM2, firmware 2.01)
 * =======================================================
 *
 * This backend replaces the native-menu-table route for the A7 C II with a
 * self-drawn Live View overlay:
 *
 *   - Hold the physical MENU key for LIVE_LONGPRESS_MS while on the Live View
 *     screen (0x343)  ->  open the Pilot Live Menu.
 *   - Press MENU once while the menu is open  ->  close it.
 *   - The raw MENU / navigation events are swallowed by the key_status
 *     vtable hook while the menu owns them.  A short MENU press is replayed
 *     into the stock key_status handler after release, so the camera's own
 *     menu still opens exactly as before when you just tap MENU.
 *
 * Layout
 *   left column : "PILOT" (first item, overview page) and every module in
 *                 /pilot/modules.json, followed in manifest order.
 *   right column: the settings page of the highlighted module:
 *                   row 0 : ENABLED  ON/OFF   (writes the manifest)
 *                   row 1..: options registered by the module through
 *                            pilot_ui_register_options_v1 /
 *                            pilot_ui_register_menu_v1
 *                 SUBMENU options push a nested page (up to LIVE_MAX_DEPTH
 *                 levels); LEFT / DELETE pop one level.
 *
 * Module API
 *   The public contract is the same PilotUiOption / PilotUiMenuSpec API that
 *   Himpq-Pilot's menu_ui exports for the A6700.  Modules do not draw
 *   anything; they only register a static descriptor array and get
 *   on_change() callbacks.  Localized text and nested submenus are resolved
 *   by this provider at render time (see pilot_ui.h).
 *
 * Hardware notes (A7C II 2.01, FL23 / stock appFw, all verified against
 * Pilot/ap-plan-final/appFw.before.so):
 *   - key_status::on_key_event is 0x1794F30 (also vtable 0x58DBC68 slot 10).
 *     App::main calls it with a direct BL, so the function entry itself is
 *     inline-hooked (16-byte absolute jump + trampoline for the first four
 *     non-PC-relative instructions); everything not ours is forwarded.
 *   - presenter_controller_manager::open_screen is the vtable slot at
 *     0x5B0C498 (same chain hook pilot_canvas uses), used only to track the
 *     current screen and auto-close when we leave Live View.
 *   - touch: WidgetSystem::postMousePress/Move/Release GOT slots are chained
 *     (also wrappers installed later, e.g. pilot_canvas, are re-chained) so
 *     taps on the left list / right rows select, toggle and enter submenus.
 *   - rendering reuses the proven a7c2_host mechanism: our own
 *     WidgetSystem::createLayer + ux::wgtsys::Widget, then a RECT Sprite
 *     (Widget::initSprite) drawn from a worker thread.
 *   - text uses the camera's own MultiLineTextSprite with the default menu
 *     font ids (the same pair a6700 canvas_text uses) -> native typeface.
 *     Text runs containing CJK use a 1-bit fallback rasterised at 16px from
 *     the firmware's MYingHeiC-GB18030 Chinese font (live_zh_font.h), since
 *     the active Latin font set has no Chinese glyphs.
 *   - UI language: English / 中文 via the LANGUAGE row on the PILOT page,
 *     persisted in the module's config.txt (lang=en / lang=zh).
 *
 * Authoritative sources for the offsets are listed in offsets_a7c2.h and
 * a7c2_reverse_notes.md; this file adds no unverified appFw byte patch.
 */
#define _GNU_SOURCE
#include "../../patch/pilot.h"
#include "pilot_ui.h"
#include "offsets_a7c2.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* 1-bit glyph fallback (ASCII + the Chinese menu strings) rasterised from
 * the a7c2 firmware's MYingHeiC-GB18030 font.  Native TextSprite is used for
 * ASCII; text runs that contain CJK fall back to these glyphs because the
 * active Latin font set lacks Chinese. */
typedef struct {
    uint32_t cp;
    uint8_t adv;
    uint32_t rows[18];
} LiveZhGlyph;
#include "live_zh_font.h"

PILOT_DECLARE_MODULE_MODEL();

#define PILOT_UI_CAPABILITY_VALUE g_live_caps
#define PILOT_UI_CAPABILITY_MODEL "a7c2"

#define LOG_PREFIX "PILOT_LIVE_A7C2 "

/* ---- limits -------------------------------------------------------------- */

#define LIVE_MAX_MODULES       64u
#define LIVE_NAME_MAX          64u
#define LIVE_DESC_MAX          160u
#define LIVE_MAX_DEPTH         4
#define LIVE_MANIFEST_MAX      4096u
#define LIVE_MANIFEST_WRITE_MAX 4000u

#define LIVE_LEFT_VISIBLE      12
#define LIVE_RIGHT_VISIBLE     10
#define LIVE_POPUP_VISIBLE     8
#define LIVE_CHOICE_MAX        56
#define LIVE_FONT_LEVEL_COUNT  3

 /* ---- hardware offsets (A7C II 2.01) ----------------------------------- */

#define A7C2_LIVE_VT_KEY_STATUS        0x058DBC68ull
#define A7C2_LIVE_VT_KEY_EVENT_SLOT    10u
#define A7C2_LIVE_KEY_ON_EVENT_OFF     0x01794F30ull
#define A7C2_LIVE_VT_OPEN_SCREEN_OFF   0x05B0C498ull
#define A7C2_LIVE_MAIN_SCREEN          0x343u
#define A7C2_LIVE_BSS_FIRST_LAYER      0x5F66BF0ull

/* UIBIZ key codes (a7c2-re manual 12, section 3).  These are the values that
 * arrive at key_status::on_key_event, NOT the raw InfraInput codes. */
#define LIVE_KEY_MENU      0x13u
#define LIVE_KEY_UP        0x02u
#define LIVE_KEY_LEFT      0x04u
#define LIVE_KEY_DOWN      0x06u
#define LIVE_KEY_ENTER     0x14u
#define LIVE_KEY_RIGHT     0x16u
#define LIVE_KEY_DELETE    0x23u
/* dial / wheel routes: status carries the increment */
#define LIVE_KEY_REAR_L    0x2EAu
#define LIVE_KEY_REAR_R    0x2EFu
#define LIVE_KEY_FRONT     0x2F5u
#define LIVE_KEY_WHEEL     0x2F6u
#define LIVE_KEY_SHUTTER_HALF 0x1Du /* UIBIZ_KEY_TACT_LOCK (raw 0x1f1) */

/* Hold time for opening the menu with MENU on Live View. */
#ifndef LIVE_LONGPRESS_MS
#define LIVE_LONGPRESS_MS 600u
#endif
#ifndef LIVE_POLL_MS
#define LIVE_POLL_MS 20u
#endif

/* ---- logging ------------------------------------------------------------- */

static const PilotApi *g_api;

static void live_log(const char *msg)
{
    int fd;
    char line[448];
    int n;

    if (!msg || !msg[0])
        return;
    if (g_api && g_api->log && g_api->log->print)
        (void)g_api->log->print(msg);

    /* Critical/low-frequency diagnostics (init, hook state, open/close,
     * enable toggle) are mirrored to the kernel log so they are visible in
     * the console even when the SD card log cannot be read.  This is never
     * called from the per-frame render path. */
    n = snprintf(line, sizeof(line), "<6>pilot_live: %s\n", msg);
    if (n <= 0)
        return;
    fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t ignored = write(fd, line, (size_t)n < sizeof(line) ? (size_t)n
                                                                    : sizeof(line) - 1u);
        (void)ignored;
        close(fd);
    }
}

static void live_logf(const char *fmt, ...)
{
    char line[384];
    va_list ap;

    va_start(ap, fmt);
    (void)vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    live_log(line);
}

static uint64_t live_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- shared state -------------------------------------------------------- */

#if defined(PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP)
static pthread_mutex_t g_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

/* Manifest / module table (mirrors /pilot/modules.json in order). */
static char g_mod_names[LIVE_MAX_MODULES][LIVE_NAME_MAX];
static int g_mod_enabled[LIVE_MAX_MODULES];
static size_t g_mod_count;
static int g_manifest_valid;
static int g_manifest_loaded;
static char g_manifest_buf[LIVE_MANIFEST_MAX];
static char g_drive_letter = 'A';

typedef struct {
    int used;
    char module[LIVE_NAME_MAX];
    PilotUiOption *options;
    size_t count;
    const PilotUiMenuSpec *spec;
} LiveOptReg;

static LiveOptReg g_regs[LIVE_MAX_MODULES];
static size_t g_reg_count;

typedef struct {
    int used;
    char module[LIVE_NAME_MAX];
    char desc[LIVE_DESC_MAX];
} LiveDescReg;

static LiveDescReg g_descs[LIVE_MAX_MODULES];

static int g_menu_lang = PILOT_UI_LANG_EN;
static int g_font_level; /* 0 = normal, 1 = large, 2 = XL */
static const uint8_t k_font_sizes[LIVE_FONT_LEVEL_COUNT] = { 11, 14, 17 };
static uint32_t g_font_rid[LIVE_FONT_LEVEL_COUNT];
static unsigned char g_font_rp[LIVE_FONT_LEVEL_COUNT][64]
    __attribute__((aligned(16)));
static int g_font_gen = 1;
static int g_scale_dirty;

/* Menu chrome strings for the two supported languages (0 = en, 1 = zh). */
typedef struct {
    const char *brand;
    const char *title;
    const char *tagline;
    const char *version;
    const char *hold_open;
    const char *press_close;
    const char *hint_updown;
    const char *hint_right;
    const char *hint_left;
    const char *footer;
    const char *enabled;
    const char *on;
    const char *off;
    const char *module_settings;
    const char *submenu_suffix;
    const char *language;
    const char *lang_en_name;
    const char *lang_zh_name;
    const char *font_size;
    const char *font_levels[LIVE_FONT_LEVEL_COUNT];
    const char *popup_hint;
} LiveStrings;

static const LiveStrings k_live_strings[2] = {
    {
        "PILOT",
        "PILOT  LIVE MENU",
        "LIVE MENU / A7C II",
        "VERSION",
        "HOLD MENU TO OPEN",
        "PRESS MENU TO CLOSE",
        "UP/DOWN: MODULES",
        "RIGHT/ENTER: SETTINGS",
        "LEFT: BACK",
        "UP/DN: MOVE   ENTER: OK   LEFT: BACK   MENU: CLOSE",
        "ENABLED",
        "ON",
        "OFF",
        "MODULE SETTINGS",
        "SUBMENU",
        "LANGUAGE",
        "ENGLISH",
        "\xE4\xB8\xAD\xE6\x96\x87",
        "FONT SIZE",
        { "NORMAL", "LARGE", "XL" },
        "UP/DN: SELECT   ENTER: OK   LEFT: CANCEL",
    },
    {
        "PILOT",
        "PILOT 实时菜单",
        "实时取景菜单 / A7C II",
        "版本",
        "长按 MENU 打开",
        "按一下 MENU 关闭",
        "上/下：选择模块",
        "右/确认：进入设置",
        "左：返回",
        "上/下 移动   确认 选择   左 返回   MENU 关闭",
        "启用",
        "开",
        "关",
        "模块设置",
        "子菜单",
        "语言",
        "ENGLISH",
        "中文",
        "字体大小",
        { "标准", "大", "特大" },
        "上/下: 选择   确认: 确定   左: 取消",
    },
};

static const LiveStrings *live_str(void)
{
    return &k_live_strings[g_menu_lang == PILOT_UI_LANG_ZH ? 1 : 0];
}

/*
 * Language choice is persisted in the module's own config.txt (PilotFileApi
 * is module-directory relative): "lang=en\n" or "lang=zh\n".  It is read at
 * module init and written immediately when the LANGUAGE row is toggled.
 */
static void live_load_config(void)
{
    char buf[128];

    if (!g_api || !g_api->file || !g_api->file->read)
        return;
    memset(buf, 0, sizeof(buf));
    if (g_api->file->read(g_api->file, "config.txt", buf, sizeof(buf) - 1u) !=
        PILOT_STATUS_OK)
        return;
    if (strstr(buf, "lang=zh"))
        g_menu_lang = PILOT_UI_LANG_ZH;
    else if (strstr(buf, "lang=en"))
        g_menu_lang = PILOT_UI_LANG_EN;
    {
        char *fp = strstr(buf, "font=");

        if (fp) {
            int lv = atoi(fp + 5);

            if (lv >= 0 && lv < LIVE_FONT_LEVEL_COUNT)
                g_font_level = lv;
        }
    }
}

static void live_save_config(void)
{
    char data[64];

    snprintf(data, sizeof(data), "lang=%s\nfont=%d\n",
             (g_menu_lang == PILOT_UI_LANG_ZH) ? "zh" : "en", g_font_level);

    if (g_api && g_api->file && g_api->file->write_bytes)
        (void)g_api->file->write_bytes(g_api->file, "config.txt", data,
                                      strlen(data));
}

static void live_toggle_language_locked(void)
{
    g_menu_lang = (g_menu_lang == PILOT_UI_LANG_ZH) ? PILOT_UI_LANG_EN
                                                    : PILOT_UI_LANG_ZH;
    live_save_config();
    live_logf(LOG_PREFIX "language -> %s",
              g_menu_lang == PILOT_UI_LANG_ZH ? "zh" : "en");
}

static void live_set_font_level_locked(int level)
{
    if (level < 0 || level >= LIVE_FONT_LEVEL_COUNT ||
        level == g_font_level)
        return;
    g_font_level = level;
    ++g_font_gen;
    g_scale_dirty = 1;
    live_save_config();
    live_logf(LOG_PREFIX "font size -> %d (%u)", g_font_level,
              (unsigned)k_font_sizes[g_font_level]);
}

static uint32_t g_live_caps;
static int g_installed;
static uintptr_t g_appfw_base;

/* UI state (protected by g_lock). */
typedef struct {
    int open;
    int focus;          /* 0 = left column, 1 = right settings column */
    int left_cursor;    /* 0 = PILOT, 1..g_mod_count = module index+1   */
    int right_cursor;   /* row in the current settings level            */
    int depth;          /* 0 = module root, >0 = inside a SUBMENU       */
    size_t path[LIVE_MAX_DEPTH];
    int saved_cursor[LIVE_MAX_DEPTH];
    int popup;          /* 1 = ENUM choice popup is shown               */
    int popup_cursor;   /* highlighted choice inside the popup          */
    int popup_font;     /* 1 = popup is the FONT SIZE picker            */
} LiveUiState;

static LiveUiState g_ui;

/* Physical MENU press tracking for the long-press gesture. */
static int g_menu_pending;
static uint64_t g_menu_press_ms;
static uint32_t g_menu_press_event[8];
static uint32_t g_menu_press_key = LIVE_KEY_MENU;

/* Screen tracking, updated by the open_screen hook (UI thread). */
static uint32_t g_last_screen;
static int g_screen_w = 640;
static int g_screen_h = 480;

/* Test seam: when set, manifest writes are routed to this callback instead
 * of the pilot file API / Fsys.  Host tests install a recorder here. */
static int (*g_live_test_write_hook)(const char *path, const char *data,
                                     size_t len);

/* ======================================================================== */
/* Manifest                                                                  */
/* ======================================================================== */

static int live_name_valid(const char *name, size_t len)
{
    if (len < 4u || len >= LIVE_NAME_MAX)
        return 0;
    if (strcmp(name + len - 3u, ".so") != 0 || name[0] == '.')
        return 0;
    if (strstr(name, ".."))
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return 0;
    }
    return 1;
}

static const char *live_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        ++p;
    return p;
}

/* Parses a JSON string into out (bounded).  Only printable ASCII names are
 * expected here; other escapes are rejected. Returns end quote + 1 or NULL. */
static const char *live_parse_string(const char *p, char *out, size_t cap)
{
    size_t n = 0;

    if (*p != '"')
        return NULL;
    ++p;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p;

        if (c < 0x20u || c == '\\')
            return NULL;
        if (n + 1u >= cap)
            return NULL;
        out[n++] = (char)c;
        ++p;
    }
    if (*p != '"')
        return NULL;
    out[n] = '\0';
    return p + 1;
}

static const char *live_parse_bool(const char *p, int *out)
{
    if (strncmp(p, "true", 4) == 0) {
        *out = 1;
        return p + 4;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = 0;
        return p + 5;
    }
    return NULL;
}

/* Append one parsed entry while keeping duplicates out (first wins). */
static int live_manifest_push(const char *name, size_t len, int enabled,
                              char names[][LIVE_NAME_MAX], int *ens,
                              size_t *count)
{
    char tmp[LIVE_NAME_MAX];

    if (!live_name_valid(name, len))
        return 0;
    memcpy(tmp, name, len);
    tmp[len] = '\0';
    for (size_t i = 0; i < *count; ++i)
        if (strcmp(names[i], tmp) == 0)
            return 0;
    if (*count >= LIVE_MAX_MODULES)
        return 0;
    memcpy(names[*count], tmp, len + 1u);
    ens[*count] = enabled ? 1 : 0;
    ++*count;
    return 1;
}

/* Parse {"modules":[...]} or {"modules":{...}} (plus bare [...]). */
static int live_parse_manifest(const char *json)
{
    static char names[LIVE_MAX_MODULES][LIVE_NAME_MAX];
    static int ens[LIVE_MAX_MODULES];
    size_t count = 0;
    const char *p = json;

    if (!p)
        return 0;
    if ((unsigned char)p[0] == 0xEFu && (unsigned char)p[1] == 0xBBu &&
        (unsigned char)p[2] == 0xBFu)
        p += 3;
    p = live_skip_ws(p);
    if (*p == '{') {
        ++p;
        p = live_skip_ws(p);
        if (strncmp(p, "\"modules\"", 9) != 0)
            return 0;
        p = live_skip_ws(p + 9);
        if (*p != ':')
            return 0;
        p = live_skip_ws(p + 1);
    }
    if (*p == '[') {
        ++p;
        p = live_skip_ws(p);
        while (*p && *p != ']') {
            char name[LIVE_NAME_MAX];
            int enabled = 1;

            if (*p == '"') {
                p = live_parse_string(p, name, sizeof(name));
                if (!p)
                    return 0;
            } else if (*p == '{') {
                int have_name = 0;

                ++p;
                p = live_skip_ws(p);
                while (*p && *p != '}') {
                    char k[24];

                    p = live_parse_string(p, k, sizeof(k));
                    if (!p)
                        return 0;
                    p = live_skip_ws(p);
                    if (*p != ':')
                        return 0;
                    p = live_skip_ws(p + 1);
                    if (strcmp(k, "name") == 0) {
                        if (have_name)
                            return 0;
                        p = live_parse_string(p, name, sizeof(name));
                        if (!p)
                            return 0;
                        have_name = 1;
                    } else if (strcmp(k, "enabled") == 0) {
                        p = live_parse_bool(p, &enabled);
                        if (!p)
                            return 0;
                    } else {
                        return 0;
                    }
                    p = live_skip_ws(p);
                    if (*p == ',') {
                        p = live_skip_ws(p + 1);
                        continue;
                    }
                    break;
                }
                if (!have_name || *p != '}')
                    return 0;
                ++p;
            } else {
                return 0;
            }
            if (!live_manifest_push(name, strlen(name), enabled, names, ens,
                                    &count))
                return 0;
            p = live_skip_ws(p);
            if (*p == ',') {
                p = live_skip_ws(p + 1);
                continue;
            }
            break;
        }
        if (*p != ']')
            return 0;
        ++p;
    } else if (*p == '{') {
        ++p;
        p = live_skip_ws(p);
        while (*p && *p != '}') {
            char name[LIVE_NAME_MAX];
            int enabled = 0;

            p = live_parse_string(p, name, sizeof(name));
            if (!p)
                return 0;
            p = live_skip_ws(p);
            if (*p != ':')
                return 0;
            p = live_skip_ws(p + 1);
            p = live_parse_bool(p, &enabled);
            if (!p)
                return 0;
            if (!live_manifest_push(name, strlen(name), enabled, names, ens,
                                    &count))
                return 0;
            p = live_skip_ws(p);
            if (*p == ',') {
                p = live_skip_ws(p + 1);
                continue;
            }
            break;
        }
        if (*p != '}')
            return 0;
        ++p;
    } else {
        return 0;
    }
    p = live_skip_ws(p);
    if (*p == '}')
        p = live_skip_ws(p + 1);
    if (*p != '\0')
        return 0;

    memset(g_mod_names, 0, sizeof(g_mod_names));
    for (size_t i = 0; i < count; ++i) {
        memcpy(g_mod_names[i], names[i], strlen(names[i]) + 1u);
        g_mod_enabled[i] = ens[i];
    }
    g_mod_count = count;
    g_manifest_valid = 1;
    return 1;
}

static void live_format_manifest(char *out, size_t cap, int *ok)
{
    size_t pos = 0;
    int n;

    *ok = 0;
    if (!out || cap < 64u)
        return;
    /*
     * Kept identical to Himpq-Pilot's menu_ui format_modules_json(): always
     * the pretty object map, regardless of how many entries are enabled.
     * The framework loader (patched to upstream's enabled-aware semantics)
     * is what makes enabled=false take effect.
     */
    n = snprintf(out, cap, "{\n  \"modules\": {\n");
    if (n <= 0 || (size_t)n >= cap)
        return;
    pos = (size_t)n;
    for (size_t i = 0; i < g_mod_count; ++i) {
        n = snprintf(out + pos, cap - pos, "    \"%s\": %s%s\n",
                     g_mod_names[i], g_mod_enabled[i] ? "true" : "false",
                     (i + 1u < g_mod_count) ? "," : "");
        if (n <= 0 || (size_t)n >= cap - pos)
            return;
        pos += (size_t)n;
    }
    n = snprintf(out + pos, cap - pos, "  }\n}\n");
    if (n <= 0 || (size_t)n >= cap - pos)
        return;
    *ok = 1;
}

static int live_fsys_write(const char *path, const char *data, size_t len)
{
    typedef int (*fsys_open_fn)(const char *, void **, int);
    typedef int (*fsys_write_fn)(void *, const void *, size_t);
    typedef int (*fsys_flush_fn)(void *);
    typedef int (*fsys_close_fn)(void *);
    fsys_open_fn f_open = (fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    fsys_write_fn f_write = (fsys_write_fn)dlsym(RTLD_DEFAULT, "Fsys_Write");
    fsys_flush_fn f_flush = (fsys_flush_fn)dlsym(RTLD_DEFAULT, "Fsys_Flush");
    fsys_close_fn f_close = (fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    void *h = NULL;
    size_t done = 0;
    int ok = 1;

    if (!f_open || !f_write || !f_flush || !f_close)
        return 0;
    if (f_open(path, &h, 0xE) != 0 || !h)
        return 0;
    while (done < len) {
        int n = f_write(h, data + done, len - done);

        if (n <= 0 || (size_t)n > len - done) {
            ok = 0;
            break;
        }
        done += (size_t)n;
    }
    if (ok && f_flush(h) != 0)
        ok = 0;
    if (f_close(h) != 0)
        ok = 0;
    return ok;
}

static int live_write_manifest(void)
{
    char path[64];
    size_t len;
    int ok = 0;

    if (!g_manifest_valid) {
        live_log(LOG_PREFIX "manifest invalid; writeback blocked");
        return 0;
    }
    g_manifest_buf[0] = '\0';
    live_format_manifest(g_manifest_buf, LIVE_MANIFEST_WRITE_MAX, &ok);
    if (!ok)
        return 0;
    len = strlen(g_manifest_buf);
    snprintf(path, sizeof(path), "%c:/pilot/modules.json", g_drive_letter);
    if (g_live_test_write_hook)
        return g_live_test_write_hook(path, g_manifest_buf, len);
    return live_fsys_write(path, g_manifest_buf, len);
}

static void live_ensure_drive_letter(void)
{
    char dir[128];
    Dl_info info;

    if (g_api && g_api->get_module_dir) {
        const char *name = "pilot_menu_ui";
        if (dladdr((const void *)&PILOT_MODULE_MODEL_FN[0], &info) &&
            info.dli_fname) {
            static char stem[48];
            const char *base = strrchr(info.dli_fname, '/');
            size_t n = 0;

            base = base ? base + 1 : info.dli_fname;
            while (base[n] && base[n] != '.' && n + 1u < sizeof(stem)) {
                stem[n] = base[n];
                ++n;
            }
            stem[n] = '\0';
            if (n)
                name = stem;
        }
        if (g_api->get_module_dir(name, dir, sizeof(dir)) == PILOT_STATUS_OK &&
            ((dir[0] >= 'A' && dir[0] <= 'Z') ||
             (dir[0] >= 'a' && dir[0] <= 'z')))
            g_drive_letter = dir[0];
    }
}

/*
 * Reads a /pilot path.  NOTE: PilotFileApi.read is module-file relative (it
 * resolves names inside the calling module's own directory), so the root
 * manifest must go through the exported Fsys_* entry points, exactly like
 * pilot_menu_ui_a7c2.c's read_pilot_file() fallback does.
 */
static int live_read_manifest_file(const char *path, char *buf, size_t cap)
{
    typedef int (*fsys_open_fn)(const char *, void **, int);
    typedef int (*fsys_read_fn)(void *, void *, size_t);
    typedef int (*fsys_close_fn)(void *);
    fsys_open_fn f_open;
    fsys_read_fn f_read;
    fsys_close_fn f_close;
    void *h = NULL;
    size_t total = 0;

    if (g_api && g_api->file && g_api->file->read &&
        g_api->file->read(g_api->file, path, buf, cap) == PILOT_STATUS_OK &&
        buf[0])
        return 1;
    f_open = (fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    f_read = (fsys_read_fn)dlsym(RTLD_DEFAULT, "Fsys_Read");
    f_close = (fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    if (!f_open || !f_read || !f_close)
        return 0;
    if (f_open(path, &h, 1) != 0 || !h)
        return 0;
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

static void live_load_manifest(void)
{
    char path[64];
    char buf[LIVE_MANIFEST_MAX];

    if (g_manifest_loaded)
        return;
    g_manifest_loaded = 1;
    live_ensure_drive_letter();
    snprintf(path, sizeof(path), "%c:/pilot/modules.json", g_drive_letter);
    memset(buf, 0, sizeof(buf));
    if (!live_read_manifest_file(path, buf, sizeof(buf) - 1u)) {
        /* Legacy card written by the short-lived modules.txt port. */
        snprintf(path, sizeof(path), "%c:/pilot/modules.txt", g_drive_letter);
        memset(buf, 0, sizeof(buf));
        if (!live_read_manifest_file(path, buf, sizeof(buf) - 1u)) {
            live_log(LOG_PREFIX "manifest unavailable; module list is empty");
            return;
        }
    }
    if (!live_parse_manifest(buf)) {
        live_log(LOG_PREFIX "manifest rejected; module list is empty");
        return;
    }
    live_logf(LOG_PREFIX "manifest: %zu module(s)", g_mod_count);
}

/* ======================================================================== */
/* Option registry / localization                                           */
/* ======================================================================== */

static LiveOptReg *live_find_reg(const char *module)
{
    for (size_t i = 0; i < g_reg_count; ++i)
        if (g_regs[i].used && strcmp(g_regs[i].module, module) == 0)
            return &g_regs[i];
    return NULL;
}

static LiveOptReg *live_ensure_reg(const char *module)
{
    LiveOptReg *reg = live_find_reg(module);

    if (reg)
        return reg;
    if (g_reg_count >= LIVE_MAX_MODULES)
        return NULL;
    reg = &g_regs[g_reg_count++];
    memset(reg, 0, sizeof(*reg));
    reg->used = 1;
    (void)snprintf(reg->module, sizeof(reg->module), "%s", module);
    return reg;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_options_v1(const char *module_name,
                                         PilotUiOption *options,
                                         size_t option_count)
{
    if (!module_name || !module_name[0] || (!options && option_count))
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    LiveOptReg *reg = live_ensure_reg(module_name);
    PilotStatus st = PILOT_STATUS_OK;

    if (!reg) {
        st = PILOT_STATUS_RANGE;
    } else {
        reg->options = options;
        reg->count = option_count;
    }
    pthread_mutex_unlock(&g_lock);
    if (st == PILOT_STATUS_OK)
        live_logf(LOG_PREFIX "options registered: %s (%zu)", module_name,
                  option_count);
    return st;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_menu_v1(const char *module_name,
                                      const PilotUiMenuSpec *spec)
{
    if (!module_name || !module_name[0] || !spec ||
        spec->struct_size < sizeof(PilotUiMenuSpec) ||
        (!spec->options && spec->option_count) ||
        (!spec->langs && spec->lang_count))
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_lock);
    LiveOptReg *reg = live_ensure_reg(module_name);
    PilotStatus st = PILOT_STATUS_OK;

    if (!reg) {
        st = PILOT_STATUS_RANGE;
    } else {
        reg->options = spec->options;
        reg->count = spec->option_count;
        reg->spec = spec;
    }
    pthread_mutex_unlock(&g_lock);
    if (st == PILOT_STATUS_OK)
        live_logf(LOG_PREFIX "localized menu registered: %s (%zu)",
                  module_name, spec->option_count);
    return st;
}

static LiveDescReg *live_find_desc(const char *module)
{
    for (size_t i = 0; i < LIVE_MAX_MODULES; ++i)
        if (g_descs[i].used && strcmp(g_descs[i].module, module) == 0)
            return &g_descs[i];
    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_module_desc_v1(const char *module_name,
                                        const char *desc)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    LiveDescReg *hit = live_find_desc(module_name);
    PilotStatus st = PILOT_STATUS_OK;

    if (!desc || !desc[0]) {
        if (hit)
            hit->used = 0;
    } else if (hit) {
        (void)snprintf(hit->desc, sizeof(hit->desc), "%s", desc);
    } else {
        LiveDescReg *free_slot = NULL;

        for (size_t i = 0; i < LIVE_MAX_MODULES; ++i) {
            if (!g_descs[i].used) {
                free_slot = &g_descs[i];
                break;
            }
        }
        if (!free_slot) {
            st = PILOT_STATUS_RANGE;
        } else {
            free_slot->used = 1;
            (void)snprintf(free_slot->module, sizeof(free_slot->module), "%s",
                           module_name);
            (void)snprintf(free_slot->desc, sizeof(free_slot->desc), "%s",
                           desc);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return st;
}

__attribute__((visibility("default")))
int pilot_ui_get_language_v1(void)
{
    return g_menu_lang;
}

__attribute__((visibility("default")))
const char *pilot_ui_get_language_code_v1(void)
{
    return (g_menu_lang == PILOT_UI_LANG_ZH) ? "zh" : "en";
}

typedef struct {
    const char *label;
    const char *const *choices;
    const char *action_text;
} LiveText;

static const PilotUiOptionText *live_lang_item(const PilotUiLangTexts *lt,
                                               int depth,
                                               const size_t *path,
                                               size_t idx)
{
    const PilotUiOptionText *items;
    size_t count;

    if (!lt || !lt->items)
        return NULL;
    items = lt->items;
    count = lt->item_count;
    for (int d = 0; d < depth; ++d) {
        size_t k = path ? path[d] : 0u;

        if (k >= count || !items[k].sub_texts)
            return NULL;
        count = items[k].sub_text_count;
        items = items[k].sub_texts;
    }
    return (idx < count) ? &items[idx] : NULL;
}

static LiveText live_resolve_text(const LiveOptReg *reg, int depth,
                                 const size_t *path, size_t idx,
                                 const PilotUiOption *opt)
{
    LiveText out;

    out.label = opt ? opt->label : NULL;
    out.choices = (opt && opt->kind == PILOT_UI_OPT_ENUM) ? opt->choices
                                                          : NULL;
    out.action_text = opt ? opt->action_text : NULL;
    if (!opt || !reg || !reg->spec || !reg->spec->langs ||
        reg->spec->lang_count == 0u)
        return out;

    {
        const char *code = (g_menu_lang == PILOT_UI_LANG_ZH) ? "zh" : "en";
        const PilotUiLangTexts *picked = NULL;
        const PilotUiLangTexts *en = NULL;

        for (size_t i = 0; i < reg->spec->lang_count; ++i) {
            const PilotUiLangTexts *lt = &reg->spec->langs[i];

            if (!lt->language)
                continue;
            if (strcmp(lt->language, code) == 0) {
                picked = lt;
                break;
            }
            if (!en && strcmp(lt->language, "en") == 0)
                en = lt;
        }
        if (!picked)
            picked = en ? en : &reg->spec->langs[0];
        const PilotUiOptionText *t = live_lang_item(picked, depth, path, idx);
        const PilotUiOptionText *t_en =
            (en && en != picked) ? live_lang_item(en, depth, path, idx) : NULL;

        if (t && t->label)
            out.label = t->label;
        else if (t_en && t_en->label)
            out.label = t_en->label;
        if (opt->kind == PILOT_UI_OPT_ENUM) {
            if (t && t->choices)
                out.choices = t->choices;
            else if (t_en && t_en->choices)
                out.choices = t_en->choices;
        }
        if (t && t->action_text)
            out.action_text = t->action_text;
        else if (t_en && t_en->action_text)
            out.action_text = t_en->action_text;
    }
    return out;
}

/*
 * Walk g_ui.path[0..depth-1] and return the option array at that level
 * (depth == 0 is the module's top-level array).  Used by the view builder
 * and by the activation code.  NULL means the path is stale (the module
 * changed its option array) or the module never registered options.
 */
static PilotUiOption *live_options_at(int depth, size_t *count_out)
{
    const LiveOptReg *reg;
    PilotUiOption *opts;
    size_t count;

    if (count_out)
        *count_out = 0u;
    if (g_ui.left_cursor <= 0 || g_ui.left_cursor > (int)g_mod_count)
        return NULL;
    reg = live_find_reg(g_mod_names[g_ui.left_cursor - 1]);
    if (!reg || !reg->options)
        return NULL;
    opts = reg->options;
    count = reg->count;
    for (int d = 0; d < depth; ++d) {
        size_t k = g_ui.path[d];
        size_t sub;
        PilotUiOption *subopts;

        if (k >= count || opts[k].kind != PILOT_UI_OPT_SUBMENU)
            return NULL;
        sub = opts[k].sub_count;
        subopts = opts[k].sub_options;
        if (!subopts || sub == 0u)
            return NULL;
        opts = subopts;
        count = sub;
    }
    if (count_out)
        *count_out = count;
    return opts;
}

/*
 * The ENUM option the choice popup currently refers to (g_ui.right_cursor
 * points at it in the current level).  Returns NULL when the popup state
 * does not match an ENUM option anymore (e.g. a stale path after the module
 * replaced its option array).  Caller holds g_lock.
 */
static PilotUiOption *live_popup_option_locked(LiveOptReg **reg_out,
                                              size_t *idx_out,
                                              LiveText *text_out)
{
    size_t mod;
    size_t idx;
    size_t count = 0;
    LiveOptReg *reg;
    PilotUiOption *opts;
    PilotUiOption *opt;

    if (!g_ui.popup || g_ui.popup_font || g_ui.left_cursor <= 0)
        return NULL;
    mod = (size_t)(g_ui.left_cursor - 1);
    if (mod >= g_mod_count)
        return NULL;
    reg = live_find_reg(g_mod_names[mod]);
    if (!reg)
        return NULL;
    if (g_ui.depth == 0) {
        if (g_ui.right_cursor <= 0)
            return NULL;
        idx = (size_t)(g_ui.right_cursor - 1);
    } else {
        idx = (size_t)g_ui.right_cursor;
    }
    opts = live_options_at(g_ui.depth, &count);
    if (!opts || idx >= count)
        return NULL;
    opt = &opts[idx];
    if (opt->kind != PILOT_UI_OPT_ENUM || opt->choice_count == 0u)
        return NULL;
    if (reg_out)
        *reg_out = reg;
    if (idx_out)
        *idx_out = idx;
    if (text_out)
        *text_out = live_resolve_text(reg, g_ui.depth, g_ui.path, idx, opt);
    return opt;
}

/* First choice index visible in the popup window (same in view & touch). */
static int live_popup_window_top(int total, int cursor)
{
    int top = cursor - (LIVE_POPUP_VISIBLE - 1);

    if (top < 0)
        top = 0;
    if (top > total - LIVE_POPUP_VISIBLE)
        top = total - LIVE_POPUP_VISIBLE;
    if (top < 0)
        top = 0;
    return top;
}

static void live_popup_close_locked(void)
{
    g_ui.popup = 0;
    g_ui.popup_cursor = 0;
    g_ui.popup_font = 0;
}

/* ======================================================================== */
/* View model                                                               */
/* ======================================================================== */

typedef struct {
    char label[48];
    char value[40];
    unsigned char is_submenu;
    unsigned char is_enable_row;
} LiveRow;

typedef struct {
    int open;
    int focus;
    int left_cursor;
    int left_top;
    int left_total;
    char left[LIVE_LEFT_VISIBLE][LIVE_NAME_MAX];

    int right_is_pilot;
    int right_depth;
    int right_cursor; /* -1 when nothing is selected */
    int right_top;
    int right_total;
    char right_title[LIVE_NAME_MAX];
    char right_desc[LIVE_DESC_MAX];
    LiveRow rows[LIVE_RIGHT_VISIBLE];

    /* ENUM choice popup (drawn instead of the menu while open) */
    int popup;
    int popup_cursor;
    int popup_top;
    int popup_total;
    int popup_current;
    char popup_title[48];
    char popup_rows[LIVE_POPUP_VISIBLE][LIVE_CHOICE_MAX];
} LiveView;

/*
 * Copy UI text into a bounded buffer.  UTF-8 sequences are preserved (the
 * native TextSprite renders Chinese with the camera font fallback); control
 * bytes are dropped, malformed bytes become '?', and the result never ends
 * in the middle of a sequence.  max_chars counts code points.
 */
static void live_clean_text(char *dst, size_t cap, const char *src,
                            size_t max_chars)
{
    size_t n = 0;
    size_t bytes = 0;
    size_t chars = 0;

    if (!cap)
        return;
    if (!src)
        src = "";
    while (src[bytes] && n + 1u < cap && chars < max_chars) {
        unsigned char c = (unsigned char)src[bytes];
        size_t len = 1;
        size_t k;
        int valid = 1;

        if (c < 0x20u) {
            ++bytes;
            continue;
        }
        if (c >= 0xF0u)
            len = 4;
        else if (c >= 0xE0u)
            len = 3;
        else if (c >= 0xC0u)
            len = 2;
        for (k = 1; k < len; ++k) {
            if (((unsigned char)src[bytes + k] & 0xC0u) != 0x80u) {
                valid = 0;
                break;
            }
        }
        if (!valid) {
            if (n + 2u > cap)
                break;
            dst[n++] = '?';
            ++bytes;
        } else {
            if (n + len + 1u > cap)
                break;
            memcpy(dst + n, src + bytes, len);
            n += len;
            bytes += len;
        }
        ++chars;
    }
    dst[n] = '\0';
}

/* Display form of a manifest file name: "MNUI.so" -> "MNUI".  The left list
 * and the right title show this short module name; the manifest itself of
 * course keeps the full .so file name. */
static void live_module_display_name(const char *file, char *out, size_t cap)
{
    size_t n;

    if (!out || cap == 0u)
        return;
    out[0] = '\0';
    if (!file)
        return;
    n = strlen(file);
    if (n > 3u && file[n - 3u] == '.' &&
        (file[n - 2u] == 's' || file[n - 2u] == 'S') &&
        (file[n - 1u] == 'o' || file[n - 1u] == 'O'))
        n -= 3u;
    live_clean_text(out, cap, file, n);
}

/* Format the right-hand value column for an option. */
static void live_format_option_value(const LiveOptReg *reg, int depth,
                                     const size_t *path, size_t idx,
                                     const PilotUiOption *opt, char *out,
                                     size_t cap)
{
    LiveText t = live_resolve_text(reg, depth, path, idx, opt);

    if (!opt) {
        out[0] = '\0';
        return;
    }
    switch (opt->kind) {
    case PILOT_UI_OPT_BOOL:
        (void)snprintf(out, cap, "%s",
                       opt->value ? live_str()->on : live_str()->off);
        break;
    case PILOT_UI_OPT_ENUM: {
        const char *v = "?";

        if (t.choices && opt->choice_count > 0u && opt->value >= 0 &&
            (size_t)opt->value < opt->choice_count && t.choices[opt->value])
            v = t.choices[opt->value];
        (void)snprintf(out, cap, "%s", v);
        break;
    }
    case PILOT_UI_OPT_ACTION:
        (void)snprintf(out, cap, "%s",
                       (t.action_text && t.action_text[0]) ? t.action_text
                                                           : "RUN");
        break;
    case PILOT_UI_OPT_SUBMENU:
        (void)snprintf(out, cap, "%s",
                       (t.action_text && t.action_text[0]) ? t.action_text
                                                           : ">");
        break;
    default:
        (void)snprintf(out, cap, "?");
        break;
    }
}

/* Build the right-hand option rows for the current module & level. */
static int live_fill_option_rows(const LiveOptReg *reg, int *total_out,
                                 LiveRow *rows, int first, int max_rows)
{
    size_t count = 0;
    PilotUiOption *opts = reg ? live_options_at(g_ui.depth, &count) : NULL;
    int total = (int)count;
    int out_n = 0;

    if (!reg || !opts) {
        *total_out = 0;
        return 0;
    }
    for (int i = first; i < total && out_n < max_rows; ++i) {
        PilotUiOption *opt = &opts[i];
        LiveText t = live_resolve_text(reg, g_ui.depth, g_ui.path,
                                       (size_t)i, opt);

        live_clean_text(rows[out_n].label, sizeof(rows[out_n].label),
                      t.label ? t.label : "(option)",
                      sizeof(rows[out_n].label) - 1u);
        live_format_option_value(reg, g_ui.depth, g_ui.path, (size_t)i, opt,
                                 rows[out_n].value, sizeof(rows[out_n].value));
        live_clean_text(rows[out_n].value, sizeof(rows[out_n].value),
                      rows[out_n].value, sizeof(rows[out_n].value) - 1u);
        rows[out_n].is_submenu = (opt->kind == PILOT_UI_OPT_SUBMENU);
        rows[out_n].is_enable_row = 0;
        ++out_n;
    }
    *total_out = total;
    return out_n;
}

static int live_right_row_total(void)
{
    LiveOptReg *reg;
    size_t count = 0;
    PilotUiOption *opts;

    if (g_ui.left_cursor == 0)
        return 2; /* LANGUAGE + FONT SIZE rows on the PILOT overview page */
    if (g_ui.left_cursor < 0 || g_ui.left_cursor > (int)g_mod_count)
        return 0;
    reg = live_find_reg(g_mod_names[g_ui.left_cursor - 1]);
    if (g_ui.depth == 0)
        return 1 + (reg ? (int)reg->count : 0);
    opts = live_options_at(g_ui.depth, &count);
    return opts ? (int)count : 0;
}

/* Fill the popup part of the view from g_ui (ENUM options only). */
static void live_popup_fill_view(LiveView *v)
{
    LiveOptReg *reg = NULL;
    size_t idx = 0;
    LiveText t;
    PilotUiOption *opt;
    int total;
    int cur;
    int top;

    if (!g_ui.popup)
        return;
    if (g_ui.popup_font) {
        int total_lv = LIVE_FONT_LEVEL_COUNT;
        int cur_lv = g_ui.popup_cursor;
        int top_lv;

        if (cur_lv < 0)
            cur_lv = 0;
        if (cur_lv >= total_lv)
            cur_lv = total_lv - 1;
        top_lv = live_popup_window_top(total_lv, cur_lv);
        v->popup = 1;
        v->popup_total = total_lv;
        v->popup_cursor = cur_lv;
        v->popup_current = g_font_level;
        v->popup_top = top_lv;
        live_clean_text(v->popup_title, sizeof(v->popup_title),
                        live_str()->font_size,
                        sizeof(v->popup_title) - 1u);
        for (int i = 0; i < LIVE_POPUP_VISIBLE && top_lv + i < total_lv; ++i)
            live_clean_text(v->popup_rows[i], sizeof(v->popup_rows[i]),
                            live_str()->font_levels[top_lv + i],
                            sizeof(v->popup_rows[i]) - 1u);
        return;
    }
    memset(&t, 0, sizeof(t));
    opt = live_popup_option_locked(&reg, &idx, &t);
    if (!opt)
        return;
    total = (int)opt->choice_count;
    cur = g_ui.popup_cursor;
    if (cur < 0)
        cur = 0;
    if (cur >= total)
        cur = total - 1;
    top = live_popup_window_top(total, cur);
    v->popup = 1;
    v->popup_total = total;
    v->popup_cursor = cur;
    v->popup_current = opt->value;
    if (v->popup_current < 0)
        v->popup_current = -1;
    v->popup_top = top;
    live_clean_text(v->popup_title, sizeof(v->popup_title),
                    t.label ? t.label : "(option)",
                    sizeof(v->popup_title) - 1u);
    for (int i = 0; i < LIVE_POPUP_VISIBLE && top + i < total; ++i) {
        const char *choice = (t.choices && t.choices[top + i])
                                 ? t.choices[top + i]
                                 : "?";

        live_clean_text(v->popup_rows[i], sizeof(v->popup_rows[i]), choice,
                        sizeof(v->popup_rows[i]) - 1u);
    }
}

static int live_left_visible_now(void);
static int live_right_visible_now(void);

static void live_build_view(LiveView *v)
{
    int total;
    int top;
    int lvis = live_left_visible_now();
    int rvis = live_right_visible_now();

    memset(v, 0, sizeof(*v));
    v->open = g_ui.open;
    v->focus = g_ui.focus;
    v->left_cursor = g_ui.left_cursor;
    v->left_total = 1 + (int)g_mod_count;
    total = v->left_total;
    top = g_ui.left_cursor - (lvis - 1);
    if (top < 0)
        top = 0;
    if (top > total - lvis)
        top = total - lvis;
    if (top < 0)
        top = 0;
    v->left_top = top;
    for (int i = 0; i < lvis && top + i < total; ++i) {
        int index = top + i;

        if (index == 0) {
            snprintf(v->left[i], sizeof(v->left[i]), "%s", live_str()->brand);
        } else {
            live_module_display_name(g_mod_names[index - 1], v->left[i],
                                     sizeof(v->left[i]));
        }
    }
    if (g_ui.left_cursor <= 0) {
        v->right_is_pilot = 1;
        /* The PILOT overview has two focusable rows: LANGUAGE, FONT SIZE. */
        v->right_total = 2;
        v->right_cursor = (g_ui.focus == 1) ? g_ui.right_cursor : -1;
        snprintf(v->right_title, sizeof(v->right_title), "%s",
                 live_str()->brand);
        snprintf(v->right_desc, sizeof(v->right_desc), "%s",
                 live_str()->tagline);
        live_popup_fill_view(v);
        return;
    }
    {
        size_t mod = (size_t)(g_ui.left_cursor - 1);
        LiveOptReg *reg = live_find_reg(g_mod_names[mod]);
        LiveDescReg *desc = live_find_desc(g_mod_names[mod]);
        int rows_n = 0;

        v->right_depth = g_ui.depth;
        v->right_cursor = g_ui.right_cursor;
        live_module_display_name(g_mod_names[mod], v->right_title,
                                 sizeof(v->right_title));
        live_clean_text(v->right_desc, sizeof(v->right_desc),
                      desc ? desc->desc : "", sizeof(v->right_desc) - 1u);
        if (v->right_depth > 0) {
            /* Title = submenu label; desc = module > ... breadcrumb. */
            PilotUiOption *opts = reg ? reg->options : NULL;
            size_t cnt = reg ? reg->count : 0;
            const PilotUiOption *opt = NULL;
            for (int d = 0; d < v->right_depth && opts; ++d) {
                size_t k = g_ui.path[d];

                if (k >= cnt) {
                    opts = NULL;
                    break;
                }
                opt = &opts[k];
                if (d + 1 < v->right_depth) {
                    cnt = opt->sub_count;
                    opts = opt->sub_options;
                }
            }
            if (opt && reg) {
                LiveText t = live_resolve_text(reg, v->right_depth - 1,
                                               g_ui.path, g_ui.path[v->right_depth - 1],
                                               opt);
                live_clean_text(v->right_title, sizeof(v->right_title),
                              t.label ? t.label : "(submenu)",
                              sizeof(v->right_title) - 1u);
            }
            v->right_desc[0] = '\0';
        }

        /* total rows and window top */
        total = 0;
        if (g_ui.depth == 0)
            total = 1 + (reg ? (int)reg->count : 0);
        else
            total = live_right_row_total();
        v->right_total = total;
        top = g_ui.right_cursor - (rvis - 1);
        if (top < 0)
            top = 0;
        if (top > total - rvis)
            top = total - rvis;
        if (top < 0)
            top = 0;
        v->right_top = top;

        if (g_ui.depth == 0) {
            if (top == 0 && total > 0 && rows_n < rvis) {
                LiveRow *r = &v->rows[rows_n++];

                snprintf(r->label, sizeof(r->label), "%s",
                         live_str()->enabled);
                snprintf(r->value, sizeof(r->value), "%s",
                         g_mod_enabled[mod] ? live_str()->on
                                            : live_str()->off);
                r->is_enable_row = 1;
                r->is_submenu = 0;
            }
            if (reg) {
                int option_first = top > 0 ? top - 1 : 0;
                int room = rvis - rows_n;
                int shown = live_fill_option_rows(reg, &total, &v->rows[rows_n],
                                                  option_first, room);

                rows_n += shown;
            }
        } else if (reg) {
            (void)live_fill_option_rows(reg, &total, v->rows, top,
                                        rvis);
        }
    }
    live_popup_fill_view(v);
}

/* ======================================================================== */
/* UI actions (call with g_lock held)                                        */
/* ======================================================================== */

static int live_key_is_nav(uint32_t key)
{
    switch (key) {
    case LIVE_KEY_UP:
    case LIVE_KEY_DOWN:
    case LIVE_KEY_LEFT:
    case LIVE_KEY_RIGHT:
    case LIVE_KEY_ENTER:
    case LIVE_KEY_DELETE:
        return 1;
    default:
        return 0;
    }
}

static int live_key_is_dial(uint32_t key)
{
    return key == LIVE_KEY_REAR_L || key == LIVE_KEY_REAR_R ||
           key == LIVE_KEY_FRONT || key == LIVE_KEY_WHEEL;
}

static void live_state_open_locked(void)
{
    if (g_ui.open)
        return;
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.open = 1;
    g_ui.focus = 0;
    g_ui.left_cursor = 0;
    g_ui.right_cursor = 0;
    g_ui.depth = 0;
    live_log(LOG_PREFIX "menu open");
}

static void live_state_close_locked(void)
{
    if (!g_ui.open)
        return;
    g_ui.open = 0;
    g_ui.focus = 0;
    g_ui.depth = 0;
    live_popup_close_locked();
    live_log(LOG_PREFIX "menu closed");
}

static void live_reset_right_locked(void)
{
    g_ui.depth = 0;
    g_ui.right_cursor = 0;
    live_popup_close_locked();
    memset(g_ui.path, 0, sizeof(g_ui.path));
    memset(g_ui.saved_cursor, 0, sizeof(g_ui.saved_cursor));
}

/* Recompute a safe cursor after the option/level changed. */
static void live_clamp_right_locked(void)
{
    int total = live_right_row_total();

    if (total <= 0) {
        g_ui.right_cursor = 0;
        return;
    }
    if (g_ui.right_cursor < 0)
        g_ui.right_cursor = 0;
    if (g_ui.right_cursor >= total)
        g_ui.right_cursor = total - 1;
}

static void live_pop_submenu_locked(void)
{
    if (g_ui.depth <= 0)
        return;
    live_popup_close_locked();
    --g_ui.depth;
    g_ui.right_cursor = g_ui.saved_cursor[g_ui.depth];
    g_ui.path[g_ui.depth] = 0;
}

/* Returns 1 if the option change may have changed the visible page. */
static void live_after_option_change_locked(void)
{
    /* Nothing else to do: view is built from live state on every frame. */
}

/* Toggle the manifest enabled flag and persist it.  Caller holds g_lock. */
static int live_toggle_enabled_locked(size_t mod)
{
    int old;

    if (mod >= g_mod_count)
        return 0;
    if (!g_manifest_valid) {
        live_log(LOG_PREFIX "enable toggle blocked: manifest invalid");
        return 0;
    }
    old = g_mod_enabled[mod];
    g_mod_enabled[mod] = !old;
    if (!live_write_manifest()) {
        g_mod_enabled[mod] = old;
        live_log(LOG_PREFIX "manifest write failed; enable toggle reverted");
        return 0;
    }
    live_logf(LOG_PREFIX "module %s enabled=%d (applies on next boot)",
              g_mod_names[mod], g_mod_enabled[mod]);
    return 1;
}

/* Move the focused cursor. delta > 0 = down/next. */
static void live_move_locked(int delta)
{
    if (!g_ui.open || delta == 0)
        return;
    if (g_ui.popup) {
        int total;
        int nc;

        if (g_ui.popup_font) {
            total = LIVE_FONT_LEVEL_COUNT;
        } else {
            PilotUiOption *opt = live_popup_option_locked(NULL, NULL, NULL);

            total = opt ? (int)opt->choice_count : 0;
        }
        if (total <= 0) {
            live_popup_close_locked();
            return;
        }
        nc = g_ui.popup_cursor + delta;
        if (nc < 0)
            nc = 0;
        if (nc >= total)
            nc = total - 1;
        g_ui.popup_cursor = nc;
        return;
    }
    if (g_ui.focus == 0) {
        int total = 1 + (int)g_mod_count;
        int nc = g_ui.left_cursor + delta;

        if (nc < 0)
            nc = 0;
        if (nc >= total)
            nc = total - 1;
        if (nc != g_ui.left_cursor) {
            g_ui.left_cursor = nc;
            live_reset_right_locked();
        }
    } else {
        int total = live_right_row_total();
        int nc;

        if (total <= 0)
            return;
        nc = g_ui.right_cursor + delta;
        if (nc < 0)
            nc = 0;
        if (nc >= total)
            nc = total - 1;
        g_ui.right_cursor = nc;
    }
}

/*
 * Popup confirm: write the highlighted value, then report via on_change.
 * Choosing the value that is already set closes the popup without firing
 * on_change (nothing changed).
 */
static void live_popup_commit_locked(void)
{
    if (g_ui.popup_font) {
        int level = g_ui.popup_cursor;

        live_popup_close_locked();
        live_set_font_level_locked(level);
        return;
    }
    PilotUiOption *opt = live_popup_option_locked(NULL, NULL, NULL);
    int v;

    if (!opt) {
        live_popup_close_locked();
        return;
    }
    v = g_ui.popup_cursor;
    if (v < 0)
        v = 0;
    if ((size_t)v >= opt->choice_count)
        v = (int)opt->choice_count - 1;
    live_popup_close_locked();
    if (v != opt->value) {
        opt->value = v;
        if (opt->on_change)
            opt->on_change(opt, opt->user);
    }
    live_after_option_change_locked();
    live_clamp_right_locked();
}

/* Enter / Right on the focused item. */
static void live_activate_locked(void)
{
    if (!g_ui.open)
        return;
    if (g_ui.popup) {
        live_popup_commit_locked();
        return;
    }
    if (g_ui.focus == 0) {
        if (g_ui.left_cursor >= 0 &&
            g_ui.left_cursor <= (int)g_mod_count) {
            g_ui.focus = 1;
            live_reset_right_locked();
        }
        return;
    }
    if (g_ui.left_cursor == 0) {
        /* PILOT overview page: LANGUAGE and FONT SIZE. */
        if (g_ui.right_cursor == 0)
            live_toggle_language_locked();
        else if (g_ui.right_cursor == 1) {
            /* FONT SIZE opens the same kind of choice window as an ENUM. */
            g_ui.popup = 1;
            g_ui.popup_font = 1;
            g_ui.popup_cursor = g_font_level;
        }
        return;
    }
    if (g_ui.left_cursor < 0)
        return;
    {
        size_t mod = (size_t)(g_ui.left_cursor - 1);
        LiveOptReg *reg = live_find_reg(g_mod_names[mod]);
        size_t idx;
        size_t count = 0;
        PilotUiOption *opts;
        PilotUiOption *opt;

        if (g_ui.depth == 0) {
            if (g_ui.right_cursor == 0) {
                (void)live_toggle_enabled_locked(mod);
                return;
            }
            idx = (size_t)(g_ui.right_cursor - 1);
        } else {
            idx = (size_t)g_ui.right_cursor;
        }
        if (!reg)
            return;
        opts = live_options_at(g_ui.depth, &count);
        if (!opts || idx >= count)
            return;
        opt = &opts[idx];
        if (opt->kind == PILOT_UI_OPT_SUBMENU) {
            if (opt->sub_options && opt->sub_count > 0u &&
                g_ui.depth < LIVE_MAX_DEPTH) {
                g_ui.path[g_ui.depth] = idx;
                g_ui.saved_cursor[g_ui.depth] = g_ui.right_cursor;
                ++g_ui.depth;
                g_ui.right_cursor = 0;
            }
            return;
        }
        if (opt->kind == PILOT_UI_OPT_BOOL) {
            opt->value = opt->value ? 0 : 1;
        } else if (opt->kind == PILOT_UI_OPT_ENUM) {
            if (opt->choice_count > 0u) {
                int v = opt->value;

                if (v < 0 || (size_t)v >= opt->choice_count)
                    v = 0;
                /* Open the choice popup; the value changes only on confirm. */
                g_ui.popup = 1;
                g_ui.popup_font = 0;
                g_ui.popup_cursor = v;
            }
            return;
        } else if (opt->kind == PILOT_UI_OPT_ACTION) {
            opt->value += 1;
        }
        if (opt->on_change)
            opt->on_change(opt, opt->user);
        live_after_option_change_locked();
        live_clamp_right_locked();
    }
}

/* Returns 1 if the key was consumed by the menu.  Caller holds g_lock. */
static int live_handle_key_locked(uint32_t key, uint32_t status)
{
    if (!g_ui.open)
        return 0;
    if (live_key_is_dial(key)) {
        int delta = (int)status;

        if (delta > 0)
            live_move_locked(1);
        else if (delta < 0)
            live_move_locked(-1);
        return 1;
    }
    if (!live_key_is_nav(key) && key != LIVE_KEY_MENU)
        return 0;
    if (key == LIVE_KEY_MENU)
        return 1; /* handled by the MENU press logic in the hook */
    if (status == 0)
        return 1; /* swallow the release of a consumed button */
    switch (key) {
    case LIVE_KEY_UP:
        live_move_locked(-1);
        break;
    case LIVE_KEY_DOWN:
        live_move_locked(1);
        break;
    case LIVE_KEY_LEFT:
    case LIVE_KEY_DELETE:
        if (g_ui.popup) {
            /* Cancel the choice popup without changing the value. */
            live_popup_close_locked();
        } else if (g_ui.focus == 1) {
            if (g_ui.depth > 0)
                live_pop_submenu_locked();
            else
                g_ui.focus = 0;
        }
        break;
    case LIVE_KEY_RIGHT:
    case LIVE_KEY_ENTER:
        live_activate_locked();
        break;
    default:
        break;
    }
    return 1;
}

/* ======================================================================== */
/* HW access: key_status vtable hook                                        */
/* ======================================================================== */

typedef uint8_t (*live_key_event_fn)(void *self, uint32_t key, uint32_t *ev);
static live_key_event_fn g_orig_key_event;

/*
 * App::main calls this right after key_status::on_key_event() with the
 * event, 0 and the on_key_event() return value to run the stock semantic
 * conversion and dispatch.  A deferred short tap has to be replayed through
 * both stages, otherwise the camera menu would never open on a tap.
 */
typedef int64_t (*live_ux_dispatch_fn)(void *ux, void *ev, uint32_t a3,
                                       uint32_t a4);
static live_ux_dispatch_fn g_ux_dispatch;
#define LIVE_APP_TO_UXENGINE_OFF 1768u /* App+1816 - (App+48), see App::main */

static int live_patch_bytes(uintptr_t address, const void *expected,
                            const void *replacement, size_t length)
{
    if (!g_api || !g_api->memory_patch)
        return 0;
    return g_api->memory_patch(address, expected, replacement, length) ==
           PILOT_STATUS_OK;
}

static int live_patch_slot(uintptr_t slot, uintptr_t expected,
                           uintptr_t replacement)
{
    return live_patch_bytes(g_appfw_base + slot, &expected, &replacement,
                            sizeof(uintptr_t));
}

/* Worker-side long-press deadline check.  Caller holds g_lock. */
static void live_poll_locked(void)
{
    if (!g_ui.open && g_menu_pending &&
        (g_last_screen == 0u || g_last_screen == A7C2_LIVE_MAIN_SCREEN)) {
        uint64_t now = live_now_ms();

        if (now >= g_menu_press_ms &&
            (now - g_menu_press_ms) >= (uint64_t)LIVE_LONGPRESS_MS)
            live_state_open_locked();
    }
}

/*
 * key_status::on_key_event hook.
 *
 * The stock function is still used for every key that is not ours.  MENU on
 * Live View is special: we keep the physical press pending because we cannot
 * know yet whether it is a tap (camera menu) or a long press (Pilot Live
 * Menu).  If the key is released before the hold threshold the press and
 * release are replayed into the stock handler, so a tap behaves exactly as
 * before.  Once the long press fires (or while the menu is open) both edges
 * are consumed.
 */
static uint8_t live_key_event_hook(void *self, uint32_t key, uint32_t *ev)
{
    uint32_t status = ev ? ev[2] : 0u;
    uint32_t orig_key = key;
    uint64_t now;
    int forward_press = 0;
    uint32_t saved_press[8];
    uint32_t saved_release[8];
    uint8_t ret = 0;

    /* Accept either code domain: the UIBIZ key after the raw map (0x13 for
     * MENU) or the pre-map raw code (0x1ab).  Norm is only used inside this
     * module; the original key argument is what gets forwarded. */
    switch (key) {
    case 0x1abu: key = LIVE_KEY_MENU; break;
    case 0x3u: key = LIVE_KEY_UP; break;
    case 0x30u: key = LIVE_KEY_DOWN; break;
    case 0x15u: key = LIVE_KEY_LEFT; break;
    case 0x1afu: key = LIVE_KEY_RIGHT; break;
    case 0x1acu: key = LIVE_KEY_ENTER; break;
    case 0x1f8u: key = LIVE_KEY_DELETE; break;
    case 0x1000001cu: key = LIVE_KEY_FRONT; break;
    case 0x10000016u: key = LIVE_KEY_REAR_L; break;
    case 0x1000001du: key = LIVE_KEY_WHEEL; break;
    case 0x10000013u: key = LIVE_KEY_REAR_R; break;
    case 0x1f1u: key = LIVE_KEY_SHUTTER_HALF; break;
    default: break;
    }

    /* Half-press shutter also leaves the menu.  The event is still forwarded
     * below so the camera gets its normal AF half-press. */
    if (g_ui.open && key == LIVE_KEY_SHUTTER_HALF) {
        pthread_mutex_lock(&g_lock);
        live_state_close_locked();
        pthread_mutex_unlock(&g_lock);
        live_log(LOG_PREFIX "menu closed by shutter half-press");
    }

    /*
     * Do NOT log every event while the menu is open.  Touch moves arrive as
     * key 0x30e at a high rate and logging each one (two log sinks: the SD
     * log and /dev/kmsg) made the UI visibly sluggish after a while.  Only
     * MENU edges are worth a line now; state changes log themselves.
     */
    if (key == LIVE_KEY_MENU)
        live_logf(LOG_PREFIX "menu key=%#x status=%u open=%d pending=%d screen=%#x",
                  key, status, g_ui.open, g_menu_pending, g_last_screen);

    if (key != LIVE_KEY_MENU) {
        int consumed;

        pthread_mutex_lock(&g_lock);
        consumed = live_handle_key_locked(key, status);
        pthread_mutex_unlock(&g_lock);
        if (consumed)
            return 1u;
        return g_orig_key_event ? g_orig_key_event(self, orig_key, ev) : 0u;
    }

    now = live_now_ms();
    memset(saved_press, 0, sizeof(saved_press));
    memset(saved_release, 0, sizeof(saved_release));
    pthread_mutex_lock(&g_lock);
    if (g_last_screen != 0u && g_last_screen != A7C2_LIVE_MAIN_SCREEN) {
        /* Not on Live View: leave MENU entirely to the camera. */
        pthread_mutex_unlock(&g_lock);
        return g_orig_key_event ? g_orig_key_event(self, orig_key, ev) : 0u;
    }
    if (g_ui.open) {
        if (status == 1u)
            live_state_close_locked();
        if (status == 0u)
            g_menu_pending = 0;
        /* swallow any MENU edge (press / release / repeat) while open */
        ret = 1u;
    } else if (status == 1u) {
        if (!g_menu_pending) {
            g_menu_pending = 1;
            g_menu_press_ms = now;
            g_menu_press_key = orig_key;
            if (ev)
                memcpy(g_menu_press_event, ev, 32u);
        }
        ret = 1u;
    } else if (status == 0u) {
        if (g_menu_pending) {
            g_menu_pending = 0;
            if (!g_ui.open &&
                (now - g_menu_press_ms) < (uint64_t)LIVE_LONGPRESS_MS) {
                forward_press = 1;
                memcpy(saved_press, g_menu_press_event, 32u);
                if (ev)
                    memcpy(saved_release, ev, 32u);
            }
        }
        ret = 1u;
    } else {
        /* unknown MENU sub-state (e.g. repeat): consume, do nothing */
        ret = 1u;
    }
    if (forward_press) {
        /* delayed short tap: keep the menu key from starting another hold */
        g_menu_pending = 0;
    }
    pthread_mutex_unlock(&g_lock);

    if (ret == 0u)
        return g_orig_key_event ? g_orig_key_event(self, orig_key, ev) : 0u;
    if (forward_press && g_orig_key_event) {
        void *ux = (void *)((uint8_t *)self + LIVE_APP_TO_UXENGINE_OFF);
        uint32_t rp = g_orig_key_event(self, g_menu_press_key, saved_press);
        uint32_t rr;

        if (g_ux_dispatch)
            (void)g_ux_dispatch(ux, saved_press, 0u, rp);
        rr = g_orig_key_event(self, g_menu_press_key, saved_release);
        if (g_ux_dispatch)
            (void)g_ux_dispatch(ux, saved_release, 0u, rr);
    }
    return 1u;
}

static int live_install_key_hook(void)
{
    /*
     * App::main calls 0x1794F30 with a direct BL (the vtable slot 10 still
     * holds that address too), so a vtable-only swap is NOT enough here:
     * the function entry itself is replaced by a 16-byte absolute jump.
     * Its first four instructions (stp/mov/str/mov) are not PC-relative and
     * are copied verbatim into a trampoline that ends with a jump back to
     * entry+16.  memory_patch() takes care of the RX page protection.
     */
    static const uint32_t expected[4] = {
        0xa9b87bfdu, /* stp x29, x30, [sp, #-128]! */
        0x910003fdu, /* mov x29, sp                   */
        0xf9001bf7u, /* str x23, [sp, #48]            */
        0xaa0003f7u, /* mov x23, x0                   */
    };
    uintptr_t entry = g_appfw_base + A7C2_LIVE_KEY_ON_EVENT_OFF;
    uint32_t before[4];
    uint32_t stub[4];
    uint32_t *tramp;
    uintptr_t hook_addr = (uintptr_t)live_key_event_hook;
    uint64_t back;

    if (!g_api || !g_api->memory_read)
        return 0;
    if (g_api->memory_read(entry, before, sizeof(before)) != PILOT_STATUS_OK) {
        live_log(LOG_PREFIX "key read failed; hook skipped");
        return 0;
    }
    if (memcmp(before, expected, sizeof(before)) != 0) {
        live_logf(LOG_PREFIX "key prologue mismatch %08x %08x %08x %08x; hook skipped",
                  before[0], before[1], before[2], before[3]);
        return 0;
    }
    tramp = (uint32_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tramp == MAP_FAILED) {
        live_log(LOG_PREFIX "key trampoline mmap failed");
        return 0;
    }
    memcpy(tramp, before, sizeof(before));
    tramp[4] = 0x58000050u; /* ldr x16, #8  */
    tramp[5] = 0xd61f0200u; /* br  x16      */
    back = (uint64_t)(entry + 16u);
    memcpy(&tramp[6], &back, sizeof(back));
    __builtin___clear_cache((char *)tramp, (char *)tramp + 32);
    if (mprotect(tramp, 4096, PROT_READ | PROT_EXEC) != 0) {
        live_log(LOG_PREFIX "key trampoline mprotect failed");
        munmap(tramp, 4096);
        return 0;
    }

    stub[0] = 0x58000050u;
    stub[1] = 0xd61f0200u;
    memcpy(&stub[2], &hook_addr, sizeof(hook_addr));
    if (!live_patch_bytes(entry, before, stub, sizeof(stub))) {
        live_log(LOG_PREFIX "key entry patch failed");
        munmap(tramp, 4096);
        return 0;
    }
    g_orig_key_event = (live_key_event_fn)tramp;
    g_ux_dispatch = (live_ux_dispatch_fn)(g_appfw_base + 0x01E7A054ull);
    live_logf(LOG_PREFIX "key_status::on_key_event inline-hooked at 0x%llx tramp=%p",
              (unsigned long long)entry, (void *)tramp);
    return 1;
}

/* ---- open_screen chain hook (screen tracking only) ---------------------- */

typedef int64_t (*live_open_screen_fn)(void *self, const int *target,
                                       const int *from, const int *restore,
                                       char a5, char a6);
static live_open_screen_fn g_orig_open_screen;

static int64_t live_open_screen_hook(void *self, const int *target,
                                     const int *from, const int *restore,
                                     char a5, char a6)
{
    if (target) {
        uint32_t sid = 0;
        uint32_t prev;

        memcpy(&sid, target, sizeof(sid));
        pthread_mutex_lock(&g_lock);
        prev = g_last_screen;
        g_last_screen = sid;
        if (sid != A7C2_LIVE_MAIN_SCREEN) {
            g_menu_pending = 0;
            if (g_ui.open)
                live_state_close_locked();
        }
        pthread_mutex_unlock(&g_lock);
        if (prev != sid)
            live_logf(LOG_PREFIX "screen %#x -> %#x", prev, sid);
    }
    if (g_orig_open_screen)
        return g_orig_open_screen(self, target, from, restore, a5, a6);
    return 0;
}

static int live_install_screen_hook(void)
{
    uintptr_t slot = A7C2_LIVE_VT_OPEN_SCREEN_OFF;
    uintptr_t current = 0;

    if (!g_api || !g_api->memory_read)
        return 0;
    if (g_api->memory_read(g_appfw_base + slot, &current, sizeof(current)) !=
        PILOT_STATUS_OK)
        return 0;
    if (current == (uintptr_t)live_open_screen_hook)
        return 1;
    if (!current)
        return 0;
    g_orig_open_screen = (live_open_screen_fn)current;
    if (!live_patch_slot(slot, current, (uintptr_t)live_open_screen_hook)) {
        g_orig_open_screen = NULL;
        live_log(LOG_PREFIX "open_screen slot patch failed");
        return 0;
    }
    live_logf(LOG_PREFIX "open_screen hooked (slot 0x%llx)", (unsigned long long)slot);
    return 1;
}

/* ======================================================================== */
/* Rendering: RECT Sprite + built-in 6x9 font                               */
/* ======================================================================== */

typedef void *(*live_sprite_ctor_fn)(void *);
typedef void (*live_sprite_set_count_fn)(void *, uint16_t);
typedef void (*live_sprite_rect_pos_fn)(void *, uint16_t, const void *);
typedef void (*live_sprite_rect_size_fn)(void *, uint16_t, float, float);
typedef void (*live_sprite_rect_color_fn)(void *, uint16_t, const void *);
typedef void (*live_widget_init_sprite_fn)(void *, void *, uint16_t);
typedef uint32_t (*live_gen_id_fn)(const char *);
typedef void *(*live_wgtsys_fn)(void);
typedef void *(*live_create_layer_fn)(void *, const uint32_t *);
typedef void *(*live_widget_set_layer_id_fn)(void *, const uint32_t *);
typedef void (*live_widget_ctor_fn)(void *);
typedef void (*live_widget_set_size_fn)(void *, float, float);
typedef void (*live_widget_set_local_pos_fn)(void *, const void *);
typedef void (*live_widget_set_local_scale_fn)(void *, const void *);
typedef int (*live_fb_dim_fn)(void *);
typedef void *(*live_gfx_get_instance_fn)(void);
typedef void (*live_ws_notify_fn)(void *);
typedef void *(*live_text_ctor_fn)(void *);
typedef void (*live_text_set_string_fn)(void *, const char *);
typedef void (*live_text_set_font_fn)(void *, const uint32_t *, uint8_t);
typedef void (*live_text_set_font_record_fn)(void *, const void *);
typedef void (*live_text_draw_fn)(void *);
typedef void (*live_text_clip_fn)(void *, float, float);
typedef void (*live_elem_set_pos_fn)(void *, const void *);
typedef void (*live_elem_set_visible_fn)(void *, int);
typedef void (*live_widget_init_node_fn)(void *, void *);

typedef struct {
    live_sprite_ctor_fn sprite_ctor;
    live_sprite_set_count_fn sprite_set_count;
    live_sprite_rect_pos_fn sprite_rect_pos;
    live_sprite_rect_size_fn sprite_rect_size;
    live_sprite_rect_color_fn sprite_rect_color;
    live_widget_init_sprite_fn widget_init_sprite;
    live_gen_id_fn gen_id;
    live_wgtsys_fn wgtsys;
    live_create_layer_fn create_layer;
    live_widget_set_layer_id_fn widget_set_layer_id;
    live_widget_ctor_fn widget_ctor;
    live_widget_set_size_fn widget_set_size;
    live_widget_set_local_pos_fn widget_set_local_pos;
    live_widget_set_local_scale_fn widget_set_local_scale;
    live_gfx_get_instance_fn gfx_get_instance;
    live_fb_dim_fn fb_width;
    live_fb_dim_fn fb_height;
    live_ws_notify_fn ws_notify;
    live_text_ctor_fn text_ctor;
    live_text_set_string_fn text_set_string;
    live_text_set_font_fn text_set_font;
    live_text_set_font_record_fn text_set_font_record;
    live_text_draw_fn text_draw;
    live_text_draw_fn text_freeze;
    live_text_clip_fn text_set_clip_size;
    live_text_clip_fn node_set_clip_pos;
    live_elem_set_pos_fn elem_set_local_pos;
    live_elem_set_visible_fn elem_set_visible;
    live_widget_init_node_fn widget_init_node;
} LiveDrawSyms;

static LiveDrawSyms g_draw;
static int g_draw_ready;

/*
 * Native font creation for adjustable text size.  a7c2's view_string::draw
 * builds its primary font with FontAttributeWriter (default size 11) and
 * ResourceManager::createFont (static: two args: FontAttribute const&,
 * RecordPtr&), then hands the returned RecordPtr::getResID() to
 * TextSprite::setFont together with a few fixed layout ids.  We do the same,
 * but with several sizes.
 */
typedef void (*live_fa_ctor_fn)(void *);
typedef void (*live_fa_set_size_fn)(void *, uint8_t);
typedef int (*live_create_font_fn)(const void *, void *);
typedef void (*live_recordptr_ctor_fn)(void *);
typedef uint32_t (*live_get_resid_fn)(const void *);

static live_fa_ctor_fn g_fa_ctor;
static live_fa_set_size_fn g_fa_set_size;
static live_create_font_fn g_create_font;
static live_recordptr_ctor_fn g_recordptr_ctor;
static live_get_resid_fn g_get_resid;

#define LIVE_RECT_CAP 12000u

typedef struct {
    void *sprite;
    uint16_t n;
    uint16_t cap;
    int broken;
} LiveCanvas;

static LiveCanvas g_canvas;

static void live_canvas_begin(LiveCanvas *c)
{
    c->n = 0;
    if (c->sprite && g_draw.sprite_set_count)
        g_draw.sprite_set_count(c->sprite, 0);
}

static void live_canvas_commit(LiveCanvas *c)
{
    if (c->sprite && g_draw.sprite_set_count)
        g_draw.sprite_set_count(c->sprite, c->n);
}

static void live_canvas_rect(LiveCanvas *c, int x, int y, int w, int h,
                             uint32_t rgba)
{
    float vec[2];
    uint8_t color[4];
    uint16_t idx;

    if (!c->sprite || c->broken || w <= 0 || h <= 0 || x < -2048 || y < -2048)
        return;
    if (c->n >= c->cap) {
        c->broken = 1;
        return;
    }
    vec[0] = (float)x;
    vec[1] = (float)y;
    color[0] = (uint8_t)((rgba >> 16) & 0xFFu);
    color[1] = (uint8_t)((rgba >> 8) & 0xFFu);
    color[2] = (uint8_t)(rgba & 0xFFu);
    color[3] = (uint8_t)((rgba >> 24) & 0xFFu);
    idx = c->n++;
    g_draw.sprite_rect_pos(c->sprite, idx, vec);
    g_draw.sprite_rect_size(c->sprite, idx, (float)w, (float)h);
    g_draw.sprite_rect_color(c->sprite, idx, color);
}

/* ======================================================================== */
/* Native text via the camera's own TextSprite (default menu font chain)     */
/* ======================================================================== */

#define LIVE_TEXT_SLOTS 56
#define LIVE_TEXT_MAX 160
#define LIVE_TEXT_FONT_COUNT 2u

typedef struct {
    int16_t x, y, w, h;
    char text[LIVE_TEXT_MAX];
} LiveTextCmd;

typedef struct {
    void *node;
    int visible;
    int font_gen;
    int16_t x, y, w, h;
    char text[LIVE_TEXT_MAX];
} LiveTextSlot;

static LiveTextCmd g_tcmd[LIVE_TEXT_SLOTS];
static int g_tcmd_count;
static LiveTextSlot g_tslot[LIVE_TEXT_SLOTS];

typedef struct {
    int16_t x, y, w, h;
    char text[LIVE_TEXT_MAX];
} LiveBmpCmd;

static LiveBmpCmd g_bcmd[LIVE_TEXT_SLOTS];
static int g_bcmd_count;

static void live_bitmap_text_add(int x, int y, int w, int h,
                                 const char *clean)
{
    LiveBmpCmd *c;

    if (!clean || !clean[0] || g_bcmd_count >= LIVE_TEXT_SLOTS)
        return;
    if (w < 8) w = 8;
    if (h < 8) h = 8;
    c = &g_bcmd[g_bcmd_count++];
    c->x = (int16_t)x;
    c->y = (int16_t)y;
    c->w = (int16_t)w;
    c->h = (int16_t)h;
    snprintf(c->text, sizeof(c->text), "%s", clean);
}

/* Defined in the host section below. */
static void *live_widget(void);

static int live_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Append one text run to this frame's text list.  x/y/w/h are screen pixels
 * (widget-local coordinates) and w/h is the clip box passed to setClipSize. */
static void live_text_add(int x, int y, int w, int h, const char *text)
{
    LiveTextCmd *c;
    char clean[LIVE_TEXT_MAX];
    size_t n;

    if (!text || !text[0] || g_tcmd_count >= LIVE_TEXT_SLOTS)
        return;
    live_clean_text(clean, sizeof(clean), text, sizeof(clean) - 1u);
    n = strlen(clean);
    if (n == 0u)
        return;
    if (w < 8) w = 8;
    if (h < 8) h = 8;
    c = &g_tcmd[g_tcmd_count++];
    c->x = (int16_t)x;
    c->y = (int16_t)y;
    c->w = (int16_t)w;
    c->h = (int16_t)h;
    memcpy(c->text, clean, n + 1u);
    {
        int has_cjk = 0;

        for (size_t i = 0; i < n; ++i)
            if ((unsigned char)clean[i] >= 0x80u)
                has_cjk = 1;
        if (has_cjk) {
            /* undo the native entry and use the Chinese bitmap fallback */
            --g_tcmd_count;
            live_bitmap_text_add(x, y, w, h, clean);
        }
    }
}

static int live_text_symbols_ok(void)
{
    return g_draw.text_ctor && g_draw.text_set_string &&
           g_draw.text_set_font && g_draw.text_draw &&
           g_draw.text_freeze && g_draw.text_set_clip_size &&
           g_draw.node_set_clip_pos && g_draw.elem_set_local_pos &&
           g_draw.elem_set_visible && g_draw.widget_init_node;
}

static void live_resolve_font_symbols(void)
{
    union { void *p; live_fa_ctor_fn f; } u_fa;
    union { void *p; live_fa_set_size_fn f; } u_size;
    union { void *p; live_create_font_fn f; } u_create;
    union { void *p; live_recordptr_ctor_fn f; } u_rp;
    union { void *p; live_get_resid_fn f; } u_id;

    if (g_create_font)
        return;
    u_fa.p = dlsym(RTLD_DEFAULT, "_ZN5alcor19FontAttributeWriterC2Ev");
    u_size.p = dlsym(RTLD_DEFAULT,
                      "_ZN5alcor19FontAttributeWriter11setFontSizeEh");
    u_create.p = dlsym(RTLD_DEFAULT,
        "_ZN2ux6resmgr15ResourceManager10createFontERKN5alcor13FontAttributeERN5libra9RecordPtrE");
    u_rp.p = dlsym(RTLD_DEFAULT, "_ZN5libra9RecordPtrC1Ev");
    u_id.p = dlsym(RTLD_DEFAULT, "_ZNK5libra9RecordPtr8getResIDEv");
    g_fa_ctor = u_fa.f;
    g_fa_set_size = u_size.f;
    g_create_font = u_create.f;
    g_recordptr_ctor = u_rp.f;
    g_get_resid = u_id.f;
}

/* Build one sized native font; returns its Font resource id (0 on failure). */
static uint32_t live_make_font(uint8_t size, unsigned char *rp)
{
    unsigned char fa[128] __attribute__((aligned(16)));
    int ok;

    if (!g_create_font || !rp)
        return 0;
    memset(fa, 0, sizeof(fa));
    memset(rp, 0, 64);
    g_recordptr_ctor(rp);
    g_fa_ctor(fa);
    g_fa_set_size(fa, size);
    ok = g_create_font(fa, rp);
    if (!ok) {
        live_logf(LOG_PREFIX "createFont size=%u failed", (unsigned)size);
        return 0;
    }
    return g_get_resid(rp);
}

/* Create the three font sizes once (after the UI engine is up). */
static void live_make_sized_fonts(void)
{
    static int tried;

    if (tried)
        return;
    tried = 1;
    live_resolve_font_symbols();
    if (!g_fa_ctor || !g_fa_set_size || !g_create_font || !g_recordptr_ctor ||
        !g_get_resid) {
        live_log(LOG_PREFIX "font creation symbols missing; using fixed font ids");
        return;
    }
    for (int i = 0; i < LIVE_FONT_LEVEL_COUNT; ++i) {
        g_font_rid[i] = live_make_font(k_font_sizes[i], g_font_rp[i]);
        live_logf(LOG_PREFIX "font size=%u -> rid=0x%08x",
                  (unsigned)k_font_sizes[i], (unsigned)g_font_rid[i]);
    }
}

/*
 * Push g_tcmd[] into MultiLineTextSprite nodes that hang off our widget.
 * This is the same mechanism the a6700 canvas_text slot uses: the native
 * TextSprite draws with the camera's own font resources (not a bitmap font),
 * so the text uses the default menu typeface.  Only changed slots are
 * re-shaped, so an idle menu costs no text work at all.
 */
static void live_sync_texts(void)
{
    uint32_t fonts[4];
    uint8_t font_count = 0;
    void *widget = live_widget();
    int i;

    if (!live_text_symbols_ok())
        return;
    if (g_font_rid[g_font_level] != 0u) {
        fonts[font_count++] = g_font_rid[g_font_level];
        /* The sized font comes first; the fixed menu font ids stay as
         * fallback (the a7c2 view_string list also carries several ids). */
        fonts[font_count++] = 0x0207A018u;
        fonts[font_count++] = 0x0207A000u;
    } else {
        fonts[font_count++] = 0x0207A018u;
        fonts[font_count++] = 0x0207A000u;
    }
    for (i = 0; i < g_tcmd_count; ++i) {
        LiveTextSlot *s = &g_tslot[i];
        const LiveTextCmd *c = &g_tcmd[i];
        int changed;

        if (!s->node) {
            s->node = calloc(1, 0x800);
            if (!s->node)
                continue;
            g_draw.text_ctor(s->node);
            g_draw.widget_init_node(widget, s->node);
            s->visible = 0;
            s->text[0] = '\0';
        }
        changed = !s->visible || s->x != c->x || s->y != c->y ||
                  s->w != c->w || s->h != c->h ||
                  s->font_gen != g_font_gen ||
                  strcmp(s->text, c->text) != 0;
        if (!changed)
            continue;
        {
            float pos[2];

            pos[0] = (float)c->x;
            pos[1] = (float)c->y;
            g_draw.elem_set_local_pos(s->node, pos);
            g_draw.node_set_clip_pos(s->node, 0.0f, 0.0f);
            g_draw.text_set_clip_size(s->node, (float)c->w, (float)c->h);
            if (g_font_rid[g_font_level] != 0u &&
                g_draw.text_set_font_record != NULL)
                g_draw.text_set_font_record(s->node,
                                            g_font_rp[g_font_level]);
            else
                g_draw.text_set_font(s->node, fonts, font_count);
            g_draw.text_set_string(s->node, c->text);
            g_draw.text_draw(s->node);
            g_draw.text_freeze(s->node);
            g_draw.elem_set_visible(s->node, 1);
        }
        s->visible = 1;
        s->x = c->x;
        s->y = c->y;
        s->w = c->w;
        s->h = c->h;
        s->font_gen = g_font_gen;
        memcpy(s->text, c->text, strlen(c->text) + 1u);
    }
    for (; i < LIVE_TEXT_SLOTS; ++i) {
        LiveTextSlot *s = &g_tslot[i];

        if (s->node && s->visible) {
            g_draw.elem_set_visible(s->node, 0);
            s->visible = 0;
        }
    }
}

static const LiveZhGlyph *live_find_glyph(uint32_t cp)
{
    size_t lo = 0, hi = LIVE_ZH_GLYPH_COUNT;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2u;

        if (live_zh_glyphs[mid].cp == cp)
            return &live_zh_glyphs[mid];
        if (live_zh_glyphs[mid].cp < cp)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

/* Draw commands that could not use the native font (CJK) with the 1-bit
 * glyph table.  Runs are added as rectangles before the frame is committed. */
static void live_render_bitmap_text(LiveCanvas *c)
{
    for (int k = 0; k < g_bcmd_count; ++k) {
        const LiveBmpCmd *cmd = &g_bcmd[k];
        const unsigned char *p = (const unsigned char *)cmd->text;
        int cx = cmd->x;
        int right = cmd->x + cmd->w;

        while (*p) {
            uint32_t cp;
            int len;
            const LiveZhGlyph *g;

            if (*p < 0x80u) {
                cp = *p;
                len = 1;
            } else if ((*p & 0xE0u) == 0xC0u) {
                cp = (uint32_t)(*p & 0x1Fu);
                len = 2;
            } else if ((*p & 0xF0u) == 0xE0u) {
                cp = (uint32_t)(*p & 0x0Fu);
                len = 3;
            } else {
                cp = (uint32_t)(*p & 0x07u);
                len = 4;
            }
            for (int q = 1; q < len; ++q)
                cp = (cp << 6) | (uint32_t)(p[q] & 0x3Fu);
            p += len;
            g = live_find_glyph(cp);
            if (!g) {
                cx += 8;
                continue;
            }
            if (cx + g->adv > right)
                break;
            for (int y = 0; y < 18; ++y) {
                uint32_t bits = g->rows[y];
                int x = 0;

                while (bits) {
                    if (!(bits & 1u)) {
                        ++x;
                        bits >>= 1;
                        continue;
                    }
                    int run = 0;

                    while ((bits >> run) & 1u)
                        ++run;
                    live_canvas_rect(c, cx + x, cmd->y + y, run, 1,
                                     0xFFFFFFFFu);
                    bits >>= run;
                    x += run;
                }
            }
            cx += g->adv;
        }
    }
}

/* ---- layout (shared by renderer, touch hit-testing) --------------------- */

typedef struct {
    int W, H;
    int px, py, pw, ph, pad;
    int title_y, title_h, rule1_y, content_y, line_h;
    int sub_h, foot_h, foot_y, rule2_y;
    int left_x, left_w, div_x;
    int right_x, right_w;
    int sub_y, sep_y, rows_y;
} LiveLayout;

/* UI scale = font size setting: the whole widget is uniformly scaled. */
static int live_ui_scale_pct(void)
{
    static const int pct[LIVE_FONT_LEVEL_COUNT] = { 100, 120, 140 };

    if (g_font_level < 0 || g_font_level >= LIVE_FONT_LEVEL_COUNT)
        return 100;
    return pct[g_font_level];
}

static int live_logical_w(void)
{
    return g_screen_w * 100 / live_ui_scale_pct();
}

static int live_logical_h(void)
{
    return g_screen_h * 100 / live_ui_scale_pct();
}

static void live_layout(int W, int H, LiveLayout *l)
{
    int wide = (W >= 800 || H >= 600);
    int margin = wide ? 24 : 12;
    int pad = wide ? 18 : 12;
    int line_h = wide ? 38 : 30;
    int title_h = wide ? 36 : 28;
    int sub_h = wide ? 30 : 24;
    int foot_h = wide ? 28 : 22;

    memset(l, 0, sizeof(*l));
    l->W = W;
    l->H = H;
    l->px = margin;
    l->py = margin;
    l->pw = W - margin * 2;
    l->ph = H - margin * 2;
    l->pad = pad;
    l->line_h = line_h;
    l->title_h = title_h;
    l->sub_h = sub_h;
    l->foot_h = foot_h;
    l->title_y = l->py + (wide ? 12 : 8);
    l->rule1_y = l->title_y + title_h + 6;
    l->content_y = l->rule1_y + (wide ? 10 : 8);
    l->foot_y = l->py + l->ph - pad - foot_h;
    l->rule2_y = l->foot_y - 6;
    l->left_x = l->px + pad;
    /* Slightly narrower than the first bitmap version: module names are
     * short and the extra width is better spent on the settings column. */
    l->left_w = live_clampi(l->pw * 26 / 100, 128, 280);
    l->div_x = l->left_x + l->left_w + 6;
    l->right_x = l->div_x + 10;
    l->right_w = l->px + l->pw - pad - l->right_x;
    l->sub_y = l->content_y + title_h;
    l->sep_y = l->sub_y + sub_h;
    l->rows_y = l->sep_y + (wide ? 12 : 8);
}

/* How many rows fit at the current font size (font size changes the heights). */
static int live_left_visible_now(void)
{
    LiveLayout l;
    int v;

    live_layout(live_logical_w(), live_logical_h(), &l);
    v = (l.rule2_y - l.content_y) / l.line_h;
    if (v > LIVE_LEFT_VISIBLE)
        v = LIVE_LEFT_VISIBLE;
    if (v < 1)
        v = 1;
    return v;
}

static int live_right_visible_now(void)
{
    LiveLayout l;
    int v;

    live_layout(live_logical_w(), live_logical_h(), &l);
    v = (l.rule2_y - l.rows_y) / l.line_h;
    if (v > LIVE_RIGHT_VISIBLE)
        v = LIVE_RIGHT_VISIBLE;
    if (v < 1)
        v = 1;
    return v;
}

/* Shared geometry of the ENUM choice popup (render + touch hit-testing). */
typedef struct {
    int x, y, w, h, pad;
    int title_h, rows_y, row_h, hint_y, visible;
} LivePopupLayout;

static void live_popup_layout(const LiveLayout *l, int total,
                              LivePopupLayout *p)
{
    int visible = total < LIVE_POPUP_VISIBLE ? total : LIVE_POPUP_VISIBLE;
    int pad = l->pad + 2;
    int title_h = l->line_h - 2;
    int row_h = l->line_h - 2;
    int gap = 6;
    int hint_h = l->line_h - 8;

    if (visible < 1)
        visible = 1;
    p->visible = visible;
    p->pad = pad;
    p->title_h = title_h;
    p->row_h = row_h;
    p->w = l->W * 58 / 100;
    if (p->w < 320)
        p->w = 320;
    if (p->w > 520)
        p->w = 520;
    p->h = pad + title_h + gap + visible * row_h + gap + hint_h + pad;
    p->x = (l->W - p->w) / 2;
    p->y = (l->H - p->h) / 2;
    p->rows_y = p->y + pad + title_h + gap;
    p->hint_y = p->rows_y + visible * row_h + gap;
}

/* The choice popup replaces the normal menu frame while it is open. */
static void live_render_popup(LiveCanvas *c, const LiveView *v,
                              const LiveLayout *l)
{
    LivePopupLayout p;
    int shown;
    char row[LIVE_CHOICE_MAX + 8];

    live_popup_layout(l, v->popup_total, &p);
    shown = v->popup_total - v->popup_top;
    if (shown > LIVE_POPUP_VISIBLE)
        shown = LIVE_POPUP_VISIBLE;
    live_canvas_rect(c, 0, 0, l->W, l->H, 0xD0080B11u);
    live_canvas_rect(c, p.x, p.y, p.w, p.h, 0xF4121720u);
    live_canvas_rect(c, p.x, p.y, p.w, 2, 0xFFF0A030u);
    live_canvas_rect(c, p.x, p.y + p.h - 2, p.w, 2, 0xFF3A4354u);

    if (v->popup_total > LIVE_POPUP_VISIBLE) {
        char pos[24];

        snprintf(pos, sizeof(pos), "%d/%d", v->popup_top + 1,
                 v->popup_total);
        live_text_add(p.x + p.w - p.pad - 48, p.y + p.pad + 3, 48,
                      p.title_h, pos);
        live_text_add(p.x + p.pad, p.y + p.pad, p.w - p.pad * 2 - 54,
                      p.title_h, v->popup_title);
    } else {
        live_text_add(p.x + p.pad, p.y + p.pad, p.w - p.pad * 2, p.title_h,
                      v->popup_title);
    }
    for (int i = 0; i < shown; ++i) {
        int idx = v->popup_top + i;
        int ry = p.rows_y + i * p.row_h;
        int selected = (idx == v->popup_cursor);
        const char *mark = (idx == v->popup_current) ? "* " : "  ";

        if (selected)
            live_canvas_rect(c, p.x + p.pad - 4, ry - 2,
                             p.w - p.pad * 2 + 8, p.row_h - 2,
                             0xFF2D62B8u);
        snprintf(row, sizeof(row), "%s%s", mark, v->popup_rows[i]);
        live_text_add(p.x + p.pad + 2, ry, p.w - p.pad * 2 - 4, p.row_h, row);
    }
    live_canvas_rect(c, p.x + p.pad, p.hint_y - 6, p.w - p.pad * 2, 1,
                     0xFF384352u);
    live_text_add(p.x + p.pad, p.hint_y, p.w - p.pad * 2, p.title_h,
                  live_str()->popup_hint);
}

static void live_render(const LiveView *v, int W, int H)
{
    LiveCanvas *c = &g_canvas;
    LiveLayout l;
    int i;

    /* The widget is scaled by the font-size setting; lay out in logical px. */
    {
        int pct = live_ui_scale_pct();

        W = W * 100 / pct;
        H = H * 100 / pct;
    }
    live_layout(W, H, &l);
    int value_x = l.right_x + l.right_w * 58 / 100;
    int value_w = l.right_x + l.right_w - value_x;
    if (!c->sprite || c->broken)
        return;
    g_tcmd_count = 0;
    g_bcmd_count = 0;
    live_canvas_begin(c);
    if (v->popup) {
        live_render_popup(c, v, &l);
        live_render_bitmap_text(c);
        live_canvas_commit(c);
        live_sync_texts();
        return;
    }

    /* translucent backdrop + solid card */
    live_canvas_rect(c, 0, 0, W, H, 0xB0000000u);
    live_canvas_rect(c, l.px, l.py, l.pw, l.ph, 0xF4121720u);
    live_canvas_rect(c, l.px, l.py, l.pw, 2, 0xFFF0A030u);
    live_canvas_rect(c, l.px, l.py + l.ph - 2, l.pw, 2, 0xFF3A4354u);

    live_text_add(l.px + l.pad, l.title_y, l.pw - 200, l.title_h + 2,
                  live_str()->title);
    live_text_add(l.px + l.pw - l.pad - 80, l.title_y + 2, 80, l.sub_h,
                  "A7C II");
    live_canvas_rect(c, l.px + l.pad, l.rule1_y, l.pw - l.pad * 2, 1,
                     0xFF384352u);

    /* left column: PILOT + module display names (no .so suffix) */
    for (i = 0; i < LIVE_LEFT_VISIBLE; ++i) {
        int index = v->left_top + i;
        int y = l.content_y + i * l.line_h;
        int selected = (index == v->left_cursor);
        int tx = l.left_x + 4;

        if (y + l.line_h > l.rule2_y)
            break;
        if (v->left[i][0] == '\0')
            continue;
        if (selected) {
            live_canvas_rect(c, l.left_x - 2, y - 2, l.left_w + 2,
                             l.line_h - 3,
                             v->focus == 0 ? 0xFF2D62B8u : 0xFF263345u);
            tx += 16;
        }
        live_text_add(tx, y, l.left_w - (tx - l.left_x) - 2, l.line_h - 4,
                      v->left[i]);
    }
    live_canvas_rect(c, l.div_x, l.content_y, 1, l.rule2_y - l.content_y - 4,
                     0xFF384352u);

    if (v->right_is_pilot) {
        int y = l.rows_y;
        char ver[80];
        const char *vs = (g_api && g_api->version_string) ?
                         g_api->version_string : "?";
        char lang_val[24];

        live_text_add(l.right_x, l.content_y, l.right_w, l.title_h + 2,
                      live_str()->brand);
        live_text_add(l.right_x, l.sub_y, l.right_w, l.sub_h, v->right_desc);
        live_canvas_rect(c, l.right_x, l.sep_y, l.right_w, 1, 0xFF384352u);

        /* LANGUAGE row (row 0 of the PILOT overview page) */
        snprintf(lang_val, sizeof(lang_val), "%s",
                 g_menu_lang == PILOT_UI_LANG_ZH ? live_str()->lang_zh_name
                                                  : live_str()->lang_en_name);
        if (v->right_cursor == 0) {
            live_canvas_rect(c, l.right_x - 4, y - 2, l.right_w + 8,
                             l.line_h - 3,
                             v->focus == 1 ? 0xFF2D62B8u : 0xFF232D3Cu);
        }
        live_text_add(l.right_x, y, value_x - l.right_x - 8, l.line_h - 4,
                      live_str()->language);
        live_text_add(value_x, y, value_w, l.line_h - 4, lang_val);
        y += l.line_h;

        /* FONT SIZE row (row 1): cycles NORMAL -> LARGE -> XL */
        {
            const char *sz = live_str()->font_levels[g_font_level];

            if (v->right_cursor == 1) {
                live_canvas_rect(c, l.right_x - 4, y - 2, l.right_w + 8,
                                 l.line_h - 3,
                                 v->focus == 1 ? 0xFF2D62B8u : 0xFF232D3Cu);
            }
            live_text_add(l.right_x, y, value_x - l.right_x - 8,
                          l.line_h - 4, live_str()->font_size);
            live_text_add(value_x, y, value_w, l.line_h - 4, sz);
            y += l.line_h;
        }

        snprintf(ver, sizeof(ver), "%s %s", live_str()->version, vs);
        {
            const char *info[5];

            info[0] = live_str()->hold_open;
            info[1] = live_str()->press_close;
            info[2] = live_str()->hint_updown;
            info[3] = live_str()->hint_right;
            info[4] = live_str()->hint_left;
            if (y + l.line_h <= l.rule2_y) {
                live_text_add(l.right_x, y, l.right_w, l.line_h - 4, ver);
                y += l.line_h;
            }
            for (int k = 0; k < 5; ++k) {
                if (y + l.line_h > l.rule2_y)
                    break;
                live_text_add(l.right_x, y, l.right_w, l.line_h - 4,
                              info[k]);
                y += l.line_h;
            }
        }
    } else {
        live_text_add(l.right_x, l.content_y, l.right_w, l.title_h + 2,
                      v->right_title);
        if (v->right_desc[0]) {
            live_text_add(l.right_x, l.sub_y, l.right_w, l.sub_h, v->right_desc);
        } else {
            char crumb[LIVE_NAME_MAX + 48];
            char dn[LIVE_NAME_MAX];

            if (v->left_cursor >= 1 && v->left_cursor <= (int)g_mod_count)
                live_module_display_name(g_mod_names[v->left_cursor - 1], dn,
                                         sizeof(dn));
            else
                dn[0] = '\0';
            if (v->right_depth > 0)
                snprintf(crumb, sizeof(crumb), "%s / %s", dn,
                         live_str()->submenu_suffix);
            else
                snprintf(crumb, sizeof(crumb), "%s",
                         live_str()->module_settings);
            live_text_add(l.right_x, l.sub_y, l.right_w, l.sub_h, crumb);
        }
        live_canvas_rect(c, l.right_x, l.sep_y, l.right_w, 1, 0xFF384352u);

        for (i = 0; i < LIVE_RIGHT_VISIBLE; ++i) {
            int index = v->right_top + i;
            int ry = l.rows_y + i * l.line_h;
            int selected = (index == v->right_cursor);
            const LiveRow *row = &v->rows[i];

            if (ry + l.line_h > l.rule2_y)
                break;
            if (index >= v->right_total)
                break;
            if (row->label[0] == '\0' && row->value[0] == '\0')
                continue;
            if (selected) {
                live_canvas_rect(c, l.right_x - 4, ry - 2, l.right_w + 8,
                                 l.line_h - 3,
                                 v->focus == 1 ? 0xFF2D62B8u : 0xFF232D3Cu);
            }
            live_text_add(l.right_x, ry, value_x - l.right_x - 8,
                          l.line_h - 4, row->label);
            if (row->value[0])
                live_text_add(value_x, ry, value_w, l.line_h - 4, row->value);
        }
    }

    live_canvas_rect(c, l.px + l.pad, l.rule2_y, l.pw - l.pad * 2, 1,
                     0xFF384352u);
    live_text_add(l.px + l.pad, l.foot_y, l.pw - l.pad * 2, l.foot_h + 2,
                  live_str()->footer);

    live_render_bitmap_text(c);
    live_canvas_commit(c);
    live_sync_texts();
}

/* ======================================================================== */
/* Touch: tap left item to select, tap right row to toggle / enter           */
/* ======================================================================== */

#define LIVE_GOT_POST_MOUSE_MOVE    0x05BC21F8ull
#define LIVE_GOT_POST_MOUSE_PRESS   0x05BC2AC8ull
#define LIVE_GOT_POST_MOUSE_RELEASE 0x05BC20B8ull

typedef void (*live_mouse_move_fn)(void *self, uint8_t finger, int16_t x,
                                   int16_t y, const void *msec);
typedef void (*live_mouse_btn_fn)(void *self, uint8_t finger, uint8_t btn,
                                  const void *msec);

static live_mouse_move_fn g_orig_mouse_move;
static live_mouse_btn_fn g_orig_mouse_press;
static live_mouse_btn_fn g_orig_mouse_release;
static live_mouse_move_fn g_real_mouse_move;
static live_mouse_btn_fn g_real_mouse_press;
static live_mouse_btn_fn g_real_mouse_release;

static int g_touch_has_pos;
static int g_touch_x;
static int g_touch_y;
static int g_touch_active;
static int g_touch_moved;
static int g_touch_press_x;
static int g_touch_press_y;
static uint64_t g_touch_start_ms;

static int live_left_window_top(void)
{
    int total = 1 + (int)g_mod_count;
    int vis = live_left_visible_now();
    int top = g_ui.left_cursor - (vis - 1);

    if (top < 0)
        top = 0;
    if (top > total - vis)
        top = total - vis;
    if (top < 0)
        top = 0;
    return top;
}

static int live_right_window_top(int total)
{
    int vis = live_right_visible_now();
    int top = g_ui.right_cursor - (vis - 1);

    if (top < 0)
        top = 0;
    if (top > total - vis)
        top = total - vis;
    if (top < 0)
        top = 0;
    return top;
}

/*
 * One tap on the overlay (caller holds g_lock):
 *   - left column item  : select it; for a module also focus its settings;
 *   - right column title: go back one submenu level (or back to the list);
 *   - right column row  : select + activate it (toggle / cycle / run /
 *                         enter submenu -- the same code path as ENTER).
 */
static void live_popup_tap_locked(const LiveLayout *l, int x, int y)
{
    LivePopupLayout p;
    PilotUiOption *opt;
    int total;
    int top;

    if (g_ui.popup_font) {
        total = LIVE_FONT_LEVEL_COUNT;
    } else {
        opt = live_popup_option_locked(NULL, NULL, NULL);
        if (!opt) {
            live_popup_close_locked();
            return;
        }
        total = (int)opt->choice_count;
    }
    live_popup_layout(l, total, &p);
    if (x < p.x || x >= p.x + p.w || y < p.y || y >= p.y + p.h) {
        /* Tap outside the window cancels without changing the value. */
        live_popup_close_locked();
        return;
    }
    if (y >= p.rows_y && y < p.rows_y + p.visible * p.row_h) {
        int i = (y - p.rows_y) / p.row_h;

        top = live_popup_window_top(total, g_ui.popup_cursor);
        if (i >= 0 && top + i < total) {
            g_ui.popup_cursor = top + i;
            live_popup_commit_locked();
        }
    }
}

static void live_touch_tap_locked(int x, int y)
{
    LiveLayout l;

    if (!g_ui.open)
        return;
    {
        int pct = live_ui_scale_pct();

        x = x * 100 / pct;
        y = y * 100 / pct;
    }
    live_layout(live_logical_w(), live_logical_h(), &l);
    if (g_ui.popup) {
        live_popup_tap_locked(&l, x, y);
        return;
    }
    if (y < l.content_y || y >= l.rule2_y)
        return;
    if (x < l.div_x) {
        if (x >= l.left_x - 4 && x <= l.left_x + l.left_w + 2) {
            int i = (y - l.content_y) / l.line_h;
            int idx = live_left_window_top() + i;

            if (idx >= 0 && idx < 1 + (int)g_mod_count) {
                g_ui.left_cursor = idx;
                live_reset_right_locked();
                g_ui.focus = (idx > 0) ? 1 : 0;
                g_ui.right_cursor = 0;
            }
        }
        return;
    }
    if (x >= l.right_x - 4 && x <= l.right_x + l.right_w + 4) {
        if (g_ui.left_cursor <= 0) {
            /* PILOT overview: row 0 LANGUAGE, row 1 FONT SIZE. */
            if (y >= l.rows_y && y < l.rows_y + 2 * l.line_h) {
                int i = (y - l.rows_y) / l.line_h;

                if (i >= 0 && i < 2) {
                    g_ui.focus = 1;
                    g_ui.right_cursor = i;
                    live_activate_locked();
                }
            }
            return;
        }
        if (y < l.rows_y) {
            if (g_ui.depth > 0)
                live_pop_submenu_locked();
            else
                g_ui.focus = 0;
            return;
        }
        if (y >= l.rows_y) {
            int total = live_right_row_total();
            int i = (y - l.rows_y) / l.line_h;
            int idx = live_right_window_top(total) + i;

            if (idx >= 0 && idx < total) {
                g_ui.right_cursor = idx;
                g_ui.focus = 1;
                live_activate_locked();
            }
        }
    }
}

static void live_mouse_move_hook(void *self, uint8_t finger, int16_t x,
                                 int16_t y, const void *msec)
{
    g_touch_has_pos = 1;
    g_touch_x = x;
    g_touch_y = y;
    if (g_touch_active) {
        int dx = g_touch_x - g_touch_press_x;
        int dy = g_touch_y - g_touch_press_y;

        if (dx > 24 || dx < -24 || dy > 24 || dy < -24)
            g_touch_moved = 1;
        return;
    }
    if (g_orig_mouse_move)
        g_orig_mouse_move(self, finger, x, y, msec);
}

static void live_mouse_press_hook(void *self, uint8_t finger, uint8_t btn,
                                  const void *msec)
{
    int open;

    pthread_mutex_lock(&g_lock);
    open = g_ui.open;
    pthread_mutex_unlock(&g_lock);
    if (open) {
        if (!g_touch_active) {
            g_touch_active = 1;
            g_touch_moved = 0;
            g_touch_press_x = g_touch_x;
            g_touch_press_y = g_touch_y;
            g_touch_start_ms = live_now_ms();
        }
        return;
    }
    if (g_orig_mouse_press)
        g_orig_mouse_press(self, finger, btn, msec);
}

static void live_mouse_release_hook(void *self, uint8_t finger, uint8_t btn,
                                    const void *msec)
{
    if (g_touch_active) {
        int tap = !g_touch_moved;

        g_touch_active = 0;
        if (tap) {
            pthread_mutex_lock(&g_lock);
            if (g_ui.open)
                live_touch_tap_locked(g_touch_press_x, g_touch_press_y);
            pthread_mutex_unlock(&g_lock);
        }
        return;
    }
    if (g_orig_mouse_release)
        g_orig_mouse_release(self, finger, btn, msec);
}

static void live_resolve_mouse_symbols(void)
{
    union { void *p; live_mouse_move_fn f; } u_move;
    union { void *p; live_mouse_btn_fn f; } u_press, u_rel;

    if (g_real_mouse_move && g_real_mouse_press && g_real_mouse_release)
        return;
    u_move.p = dlsym(RTLD_DEFAULT,
                     "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimeE");
    u_press.p = dlsym(RTLD_DEFAULT,
                      "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimeE");
    u_rel.p = dlsym(RTLD_DEFAULT,
                    "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimeE");
    g_real_mouse_move = u_move.f;
    g_real_mouse_press = u_press.f;
    g_real_mouse_release = u_rel.f;
}

static int live_got_value(uintptr_t slot, uintptr_t *out)
{
    if (!g_api || !g_api->memory_read)
        return 0;
    return g_api->memory_read(g_appfw_base + slot, out, sizeof(*out)) ==
           PILOT_STATUS_OK;
}

/*
 * Install (or re-assert) one WidgetSystem GOT hook.  If the slot already
 * holds another module's hook (e.g. pilot_canvas), that pointer becomes our
 * orig, so both hooks keep working.  If it holds the stock appFw PLT stub, the
 * real libObj implementation resolved by dlsym is used for chaining.
 */
static int live_wrap_mouse_slot(uintptr_t slot, void *hook, void **orig,
                                void *real)
{
    uintptr_t cur = 0;

    if (!live_got_value(slot, &cur) || cur == 0u)
        return 0;
    if (cur == (uintptr_t)hook) {
        if (*orig == NULL && real)
            *orig = real;
        return 1;
    }
    if (cur >= g_appfw_base && cur < g_appfw_base + 0x051a6cffull)
        *orig = real;
    else
        *orig = (void *)cur;
    if (!live_patch_slot(slot, cur, (uintptr_t)hook))
        return 0;
    return 1;
}

static int live_install_touch_hooks(int verbose)
{
    int a;
    int b;
    int c;

    live_resolve_mouse_symbols();
    if (!g_real_mouse_move || !g_real_mouse_press || !g_real_mouse_release) {
        if (verbose)
            live_log(LOG_PREFIX "touch symbols missing; touch disabled");
        return 0;
    }
    a = live_wrap_mouse_slot(LIVE_GOT_POST_MOUSE_MOVE, (void *)live_mouse_move_hook,
                             (void **)&g_orig_mouse_move,
                             (void *)g_real_mouse_move);
    b = live_wrap_mouse_slot(LIVE_GOT_POST_MOUSE_PRESS, (void *)live_mouse_press_hook,
                             (void **)&g_orig_mouse_press,
                             (void *)g_real_mouse_press);
    c = live_wrap_mouse_slot(LIVE_GOT_POST_MOUSE_RELEASE,
                             (void *)live_mouse_release_hook,
                             (void **)&g_orig_mouse_release,
                             (void *)g_real_mouse_release);
    if (verbose && a && b && c)
        live_log(LOG_PREFIX "touch hooks installed (3/3)");
    else if (verbose)
        live_logf(LOG_PREFIX "touch hook install %d/%d/%d", a, b, c);
    return a && b && c;
}

/* ======================================================================== */
/* Host: layer, widget, worker thread                                       */
/* ======================================================================== */

static int live_find_appfw_cb(struct dl_phdr_info *info, size_t size,
                              void *data)
{
    const char *name = info->dlpi_name ? info->dlpi_name : "";
    const char *slash = strrchr(name, '/');

    (void)size;
    (void)data;
    if (strcmp(slash ? slash + 1 : name, "appFw.so") == 0) {
        g_appfw_base = (uintptr_t)info->dlpi_addr;
        return 1;
    }
    return 0;
}

static uintptr_t live_find_appfw(void)
{
    if (!g_appfw_base)
        (void)dl_iterate_phdr(live_find_appfw_cb, NULL);
    return g_appfw_base;
}

static int live_resolve_draw(void)
{
    if (g_draw_ready)
        return 1;
    memset(&g_draw, 0, sizeof(g_draw));
#define LIVE_DSYM(field, type, name)                                            \
    do {                                                                        \
        union { void *p; type f; } u;                                          \
        u.p = dlsym(RTLD_DEFAULT, (name));                                      \
        g_draw.field = u.f;                                                     \
    } while (0)
    LIVE_DSYM(sprite_ctor, live_sprite_ctor_fn, "_ZN2ux6gfxeng6SpriteC1Ev");
    LIVE_DSYM(sprite_set_count, live_sprite_set_count_fn,
              "_ZN2ux6gfxeng6Sprite13setCurRectNumEt");
    LIVE_DSYM(sprite_rect_pos, live_sprite_rect_pos_fn,
              "_ZN2ux6gfxeng6Sprite10setRectPosEtRKNS_4core7Vector2E");
    LIVE_DSYM(sprite_rect_size, live_sprite_rect_size_fn,
              "_ZN2ux6gfxeng6Sprite11setRectSizeEtff");
    LIVE_DSYM(sprite_rect_color, live_sprite_rect_color_fn,
              "_ZN2ux6gfxeng6Sprite12setRectColorEtRKN6stella6CColorE");
    LIVE_DSYM(widget_init_sprite, live_widget_init_sprite_fn,
              "_ZN2ux6wgtsys6Widget10initSpriteERNS_6gfxeng6SpriteEt");
    LIVE_DSYM(gen_id, live_gen_id_fn,
              "_ZN2ux4core2ID5genIDEPKc");
    LIVE_DSYM(wgtsys, live_wgtsys_fn, "_ZN8UXEngine6wgtsysEv");
    LIVE_DSYM(create_layer, live_create_layer_fn,
              "_ZN2ux6wgtsys12WidgetSystem11createLayerERKNS_4core2IDE");
    LIVE_DSYM(widget_set_layer_id, live_widget_set_layer_id_fn,
              "_ZN2ux6wgtsys6Widget10setLayerIDERKNS_4core2IDE");
    LIVE_DSYM(widget_ctor, live_widget_ctor_fn, "_ZN2ux6wgtsys6WidgetC2Ev");
    LIVE_DSYM(widget_set_size, live_widget_set_size_fn,
              "_ZN2ux6wgtsys6Widget7setSizeEff");
    LIVE_DSYM(widget_set_local_pos, live_widget_set_local_pos_fn,
              "_ZN2ux6wgtsys6Widget11setLocalPosERKNS_4core7Vector2E");
    LIVE_DSYM(widget_set_local_scale, live_widget_set_local_scale_fn,
              "_ZN2ux6wgtsys6Widget13setLocalScaleERKNS_4core7Vector2E");
    LIVE_DSYM(fb_width, live_fb_dim_fn,
              "_ZNK2ux6gfxeng14GraphicsEngine19getFramebufferWidthEv");
    LIVE_DSYM(fb_height, live_fb_dim_fn,
              "_ZNK2ux6gfxeng14GraphicsEngine20getFramebufferHeightEv");
    LIVE_DSYM(gfx_get_instance, live_gfx_get_instance_fn,
              "_ZN2ux6gfxeng14GraphicsEngine15sys_getInstanceEv");
    LIVE_DSYM(ws_notify, live_ws_notify_fn,
              "_ZN2ux6wgtsys12WidgetSystem10notifyDrawEv");
    LIVE_DSYM(text_ctor, live_text_ctor_fn,
              "_ZN2ux6gfxeng19MultiLineTextSpriteC1Ev");
    LIVE_DSYM(text_set_string, live_text_set_string_fn,
              "_ZN2ux6gfxeng10TextSprite9setStringEPKc");
    LIVE_DSYM(text_set_font, live_text_set_font_fn,
              "_ZN2ux6gfxeng10TextSprite7setFontEPjh");
    LIVE_DSYM(text_set_font_record, live_text_set_font_record_fn,
              "_ZN2ux6gfxeng10TextSprite7setFontERKN5libra9RecordPtrE");
    LIVE_DSYM(text_draw, live_text_draw_fn,
              "_ZN2ux6gfxeng10TextSprite8drawTextEv");
    LIVE_DSYM(text_freeze, live_text_draw_fn,
              "_ZN2ux6gfxeng10TextSprite14freezeDrawTextEv");
    LIVE_DSYM(text_set_clip_size, live_text_clip_fn,
              "_ZN2ux6gfxeng10TextSprite11setClipSizeEff");
    LIVE_DSYM(node_set_clip_pos, live_text_clip_fn,
              "_ZN2ux6gfxeng4Node10setClipPosEff");
    LIVE_DSYM(elem_set_local_pos, live_elem_set_pos_fn,
              "_ZN2ux6gfxeng7Element11setLocalPosERKNS_4core7Vector2E");
    LIVE_DSYM(elem_set_visible, live_elem_set_visible_fn,
              "_ZN2ux6gfxeng7Element10setVisibleEb");
    LIVE_DSYM(widget_init_node, live_widget_init_node_fn,
              "_ZN2ux6wgtsys6Widget8initNodeERNS_6gfxeng4NodeE");
#undef LIVE_DSYM
    if (!g_draw.sprite_ctor || !g_draw.sprite_set_count ||
        !g_draw.sprite_rect_pos || !g_draw.sprite_rect_size ||
        !g_draw.sprite_rect_color || !g_draw.widget_init_sprite ||
        !g_draw.gen_id || !g_draw.wgtsys || !g_draw.create_layer ||
        !g_draw.widget_set_layer_id || !g_draw.widget_ctor ||
        !g_draw.widget_set_size || !g_draw.widget_set_local_pos) {
        live_log(LOG_PREFIX "draw symbols missing");
        return 0;
    }
    g_draw_ready = 1;
    return 1;
}

/* Ask Sony's widget/render thread to pick up the changed Sprite.  This is the
 * same thread-safe WidgetSystem::notifyDraw() that pilot_canvas uses. */
static void live_notify_draw(void)
{
    void *ws;

    if (!g_draw.ws_notify || !g_draw.wgtsys)
        return;
    ws = g_draw.wgtsys();
    if (ws)
        g_draw.ws_notify(ws);
}

#define LIVE_WIDGET_SLOTS 2
static unsigned char g_widget_buf[LIVE_WIDGET_SLOTS][16384]
    __attribute__((aligned(16)));
static int g_widget_slot;
static void *g_layer;
static uint32_t g_layer_id;
static int g_layer_gen;

static void live_layer_configure(void *layer, int active)
{
    void **vt;

    if (!layer)
        return;
    vt = *(void ***)layer;
    if (!vt)
        return;
    if (vt[1]) {
        void (*set_active)(void *, int) = (void (*)(void *, int))vt[1];
        set_active(layer, active);
    }
    if (vt[3]) {
        void (*set_clear)(void *, int) = (void (*)(void *, int))vt[3];
        set_clear(layer, active ? 0 : 1);
    }
}

static void *live_widget(void)
{
    return g_widget_buf[g_widget_slot];
}

static void live_resolve_screen_size(int *w_out, int *h_out)
{
    int w = 0;
    int h = 0;

    if (g_draw.gfx_get_instance && g_draw.fb_width && g_draw.fb_height) {
        void *ge = g_draw.gfx_get_instance();
        if (ge) {
            w = g_draw.fb_width(ge);
            h = g_draw.fb_height(ge);
        }
    }
    if (w < 160 || h < 120 || w > 4000 || h > 3000) {
        w = 640;
        h = 480;
    }
    *w_out = w;
    *h_out = h;
}

static int live_create_host(int *w_out, int *h_out)
{
    void *wgtsys;
    char name[24];
    void *widget;
    float pos[2] = { 0.0f, 0.0f };
    int W, H;

    live_log(LOG_PREFIX "host: resolving screen size");
    live_resolve_screen_size(&W, &H);
    live_logf(LOG_PREFIX "host: screen %dx%d", W, H);
    *w_out = W;
    *h_out = H;
    g_screen_w = W;
    g_screen_h = H;
    live_log(LOG_PREFIX "host: calling UXEngine::wgtsys");
    wgtsys = g_draw.wgtsys();
    live_logf(LOG_PREFIX "host: wgtsys=%p", wgtsys);
    if (!wgtsys)
        return 0;
    snprintf(name, sizeof(name), "PILOT_LIVE%d", g_layer_gen++);
    live_log(LOG_PREFIX "host: genID");
    g_layer_id = g_draw.gen_id(name);
    live_logf(LOG_PREFIX "host: id=0x%08x, createLayer",
              (unsigned)g_layer_id);
    g_layer = g_draw.create_layer(wgtsys, &g_layer_id);
    live_logf(LOG_PREFIX "host: layer=%p", g_layer);
    if (!g_layer) {
        live_log(LOG_PREFIX "createLayer returned null");
        return 0;
    }
    live_log(LOG_PREFIX "host: layer configure active");
    live_layer_configure(g_layer, 1);
    live_log(LOG_PREFIX "host: widget ctor");
    g_widget_slot ^= 1;
    widget = live_widget();
    memset(widget, 0, sizeof(g_widget_buf[0]));
    g_draw.widget_ctor(widget);
    live_log(LOG_PREFIX "host: widget setSize");
    g_draw.widget_set_size(widget, (float)live_logical_w(),
                           (float)live_logical_h());
    live_log(LOG_PREFIX "host: widget setLayerID");
    g_draw.widget_set_layer_id(widget, &g_layer_id);
    live_log(LOG_PREFIX "host: widget setLocalPos");
    g_draw.widget_set_local_pos(widget, pos);
    if (g_draw.widget_set_local_scale) {
        float sc[2];
        int pct = live_ui_scale_pct();

        sc[0] = (float)pct / 100.0f;
        sc[1] = sc[0];
        live_logf(LOG_PREFIX "host: widget setLocalScale %.2f", sc[0]);
        g_draw.widget_set_local_scale(widget, sc);
    }
    live_logf(LOG_PREFIX "layer=%p id=0x%08x widget=%p %dx%d", g_layer,
              (unsigned)g_layer_id, widget, W, H);
    return 1;
}

static int live_create_canvas(int W, int H)
{
    LiveCanvas *c = &g_canvas;

    live_log(LOG_PREFIX "canvas: begin");
    memset(c, 0, sizeof(*c));
    c->cap = LIVE_RECT_CAP;
    c->sprite = calloc(1, 0x200);
    live_logf(LOG_PREFIX "canvas: sprite=%p", c->sprite);
    if (!c->sprite)
        return 0;
    live_log(LOG_PREFIX "canvas: sprite ctor");
    g_draw.sprite_ctor(c->sprite);
    live_log(LOG_PREFIX "canvas: widget_init_sprite");
    g_draw.widget_init_sprite(live_widget(), c->sprite, c->cap);
    live_log(LOG_PREFIX "canvas: init_sprite done");
    (void)W;
    (void)H;
    return 1;
}

/* Apply the current font-size setting to the widget (initial + runtime). */
static void live_apply_scale(void)
{
    void *widget = live_widget();
    float sc[2];
    int pct = live_ui_scale_pct();

    if (!widget)
        return;
    if (g_draw.widget_set_size)
        g_draw.widget_set_size(widget, (float)live_logical_w(),
                               (float)live_logical_h());
    sc[0] = (float)pct / 100.0f;
    sc[1] = sc[0];
    if (g_draw.widget_set_local_scale)
        g_draw.widget_set_local_scale(widget, sc);
    live_logf(LOG_PREFIX "ui scale applied %.2f (logical %dx%d)", sc[0],
              live_logical_w(), live_logical_h());
}

/* The worker draws at ~50 Hz, checks the long-press deadline and owns all
 * Sprite calls.  Key hooks only mutate the small locked UI state. */
static void *live_worker(void *arg)
{
    int W = 640;
    int H = 480;
    int polls = 0;

    (void)arg;
    while (!live_find_appfw() && polls++ < 200)
        usleep(100000);
    if (!g_appfw_base) {
        live_log(LOG_PREFIX "appFw base not found; Live Menu unavailable");
        return NULL;
    }
    live_logf(LOG_PREFIX "worker: appfw base=0x%llx, waiting for UI",
              (unsigned long long)g_appfw_base);
    polls = 0;
    {
    uint64_t first = 0;
    while (polls++ < 240) {
        first = *(volatile uint64_t *)(uintptr_t)(
            g_appfw_base + A7C2_LIVE_BSS_FIRST_LAYER);

        if (first != 0u)
            break;
        usleep(250000);
    }
    live_logf(LOG_PREFIX "worker: ui wait done polls=%d layer0=0x%llx",
              polls, (unsigned long long)first);
    if (polls >= 240)
        live_log(LOG_PREFIX "UI never came up; drawing may not work");
    /* Give the UI thread time to finish its own bring-up before touching the
     * WidgetSystem from this thread (real hardware loads optional modules
     * much earlier in boot than the QEMU test harness does). */
    live_log(LOG_PREFIX "worker: UI settle 1.5s");
    usleep(1500000);
    }

    live_log(LOG_PREFIX "worker: load manifest");
    live_load_manifest();
    live_log(LOG_PREFIX "worker: resolve draw symbols");
    if (!live_resolve_draw())
        return NULL;
    live_log(LOG_PREFIX "worker: draw symbols ok, create host");
    (void)live_make_sized_fonts; /* sized-font approach parked; scaling is used */
    if (!live_create_host(&W, &H))
        return NULL;
    live_log(LOG_PREFIX "worker: create canvas");
    if (!live_create_canvas(W, H))
        return NULL;
    live_log(LOG_PREFIX "worker: install hooks");

    {
        int key_ok = live_install_key_hook();
        int screen_ok = live_install_screen_hook();
        int touch_ok = live_install_touch_hooks(1);

        if (key_ok) {
            pthread_mutex_lock(&g_lock);
            g_live_caps = PILOT_UI_CAP_LIVE_MENU | PILOT_UI_CAP_LIVE_NAV |
                          PILOT_UI_CAP_OPTIONS | PILOT_UI_CAP_SUBMENU |
                          PILOT_UI_CAP_LANGUAGE | PILOT_UI_CAP_MODULE_DESC |
                          (g_manifest_valid ? PILOT_UI_CAP_ENABLE_TOGGLE : 0u);
            pthread_mutex_unlock(&g_lock);
        }
        live_logf(LOG_PREFIX "ready key_hook=%d screen_hook=%d touch_hook=%d caps=0x%08x",
                  key_ok, screen_ok, touch_ok, g_live_caps);
        if (!key_ok)
            live_log(LOG_PREFIX "key hook NOT installed; MENU trigger unavailable");
    }

    {
        int layer_active = 0;
        LiveView last_view;
        int last_valid = 0;
        int loop_tick = 0;

        /* Start hidden: an inactive layer neither draws nor receives touch
         * hit-testing, so Live View interaction is untouched while closed. */
        live_layer_configure(g_layer, 0);
        for (;;) {
            LiveView view;
            int open_now;

            pthread_mutex_lock(&g_lock);
            live_poll_locked();
            open_now = g_ui.open;
            if (open_now)
                live_build_view(&view);
            pthread_mutex_unlock(&g_lock);

            if (g_scale_dirty) {
                g_scale_dirty = 0;
                live_apply_scale();
                last_valid = 0;
            }
            if (open_now != layer_active) {
                layer_active = open_now;
                if (open_now) {
                    live_layer_configure(g_layer, 1);
                    last_valid = 0;
                    /* The frame is rendered and notified below in one go;
                     * notifying here first would briefly show stale pixels. */
                } else {
                    /* Hide the layer directly instead of clearing the sprite
                     * while it is still active: the clear + notify sequence
                     * made the Live View flash for a few frames on real
                     * hardware.  Keep one notify so the view refreshes. */
                    live_layer_configure(g_layer, 0);
                    last_valid = 0;
                    live_notify_draw();
                }
            }
            if (open_now) {
                if (!last_valid ||
                    memcmp(&view, &last_view, sizeof(view)) != 0) {
                    live_render(&view, W, H);
                    memcpy(&last_view, &view, sizeof(view));
                    last_valid = 1;
                    live_notify_draw();
                }
            }
            /* pilot_canvas may install its own touch hooks after us; re-chain
             * every ~0.6 s so both hooks stay alive (quiet unless changed). */
            if ((loop_tick++ & 31) == 0)
                (void)live_install_touch_hooks(0);
            usleep(LIVE_POLL_MS * 1000u);
        }
    }
    return NULL;
}

/* ======================================================================== */
/* Other exported dependency services (honest reduced capability set)       */
/* ======================================================================== */

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_rid_override_v1(uint32_t rid, const char *text)
{
    (void)rid;
    (void)text;
    return PILOT_STATUS_DISABLED;
}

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

__attribute__((visibility("default")))
void pilot_lv_show_toast(const char *msg, uint32_t duration_ms)
{
    (void)msg;
    (void)duration_ms;
}

/* ======================================================================== */
/* Module entry point                                                       */
/* ======================================================================== */

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    pthread_t tid;
    pthread_attr_t attr;
    int rc;

    if (!api || api->abi_version < PILOT_ABI_VERSION ||
        api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    if (g_installed) {
        pthread_mutex_unlock(&g_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    live_load_config();
    g_installed = 1;
    g_live_caps = PILOT_UI_CAP_OPTIONS | PILOT_UI_CAP_SUBMENU |
                  PILOT_UI_CAP_LANGUAGE | PILOT_UI_CAP_MODULE_DESC;
    pthread_mutex_unlock(&g_lock);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&tid, &attr, live_worker, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        live_log(LOG_PREFIX "worker pthread_create failed");
        return PILOT_STATUS_SYSTEM;
    }
    live_log(LOG_PREFIX "init: Live Menu backend (A7C II 2.01)");
    return PILOT_STATUS_OK;
}

#include "pilot_ui_capabilities_provider.inc"
