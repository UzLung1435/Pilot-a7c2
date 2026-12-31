/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_live_ui.h"
#include "sigma_i18n.h"
#include "sigma_font.h"

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FSYS_OPEN_READ   1
#define FSYS_OPEN_CREATE 0xE

#define MOD_MGR_MAX_ITEMS    32
#define MOD_MGR_VISIBLE_ROWS 6
#define MOD_MGR_ROW_H        52
#define MOD_MGR_VP_H         (MOD_MGR_VISIBLE_ROWS * MOD_MGR_ROW_H)
#define MOD_MGR_BOOT_TSV     "/tmp_wbshd/pilot/boot-modules.tsv"

#define COL_CARD_BG     0xFF111111u
#define COL_CARD_BORDER 0xFF222222u
#define COL_ROW_SEL     0xFF112233u
#define COL_ROW_HOVER   0xFF1A3550u
#define COL_ACCENT_RGB  0x2288CCu
#define COL_GOOD_RGB    0x22AA66u
#define COL_WARN_RGB    0xDDAA22u
#define COL_BAD_RGB     0xCC3333u
#define COL_TEXT_HI     0xEEF4F8u
#define COL_TEXT_MID    0xBBCCD4u
#define COL_TEXT_SUB    0x8899AAu
#define COL_TEXT_DIM    0x556677u

typedef int (*FsysOpenFn)(const char *path, void **handle_out, int flags);
typedef int (*FsysReadFn)(void *handle, void *buf, size_t len);
typedef int (*FsysWriteFn)(void *handle, const void *buf, size_t len);
typedef int (*FsysFlushFn)(void *handle);
typedef int (*FsysCloseFn)(void *handle);

typedef struct {
    char     name[65];
    char     ver[32];
    int      enabled;
    int      has_timing;
    int      src_internal;  /* 1 = loaded from /usr/lib/pilot this boot */
    int      can_internal;  /* 1 = module declares internal=1 */
    int      pref_internal; /* 1 = allowed in /usr/lib/pilot, 0 = excluded in pilot.conf */
    uint32_t stage_ms;
    uint32_t dlopen_ms;
    uint32_t init_ms;
    uint32_t total_ms;
} ModMgrItem;

typedef struct {
    const PilotApi *api;
    pthread_mutex_t lock;
    ModMgrItem      items[MOD_MGR_MAX_ITEMS];
    int             count;
    int             selected;       /* -1 until key/dial/tap selects a row */
    int             pressed_idx;    /* -1 when no list row is pressed/hovered */
    int             scroll_px;
    /* Detail overlay (quick-menu picker style) */
    int             modal_open;
    int             modal_item_idx; /* index into items[] */
    int             modal_row;      /* 0 = enabled toggle, 1 = internal/external */
    int             modal_pressed;  /* -1 or 0/1 */
    /* Boot summary */
    int             has_summary;
    uint32_t        mount_ms;
    uint32_t        stage_ms;
    uint32_t        load_ms;
    uint32_t        total_ms;
    /* Conf preservation */
    int             internal_all_off;
    char            other_conf_lines[1024];
    int             dirty;
    int             modified;
    char            status_msg[96];
    uint32_t        status_col;
} ModMgrState;

static ModMgrState g_mgr = {
    .lock           = PTHREAD_MUTEX_INITIALIZER,
    .selected       = -1,
    .pressed_idx    = -1,
    .modal_item_idx = -1,
    .modal_pressed  = -1,
    .status_col     = COL_TEXT_SUB,
};

/* ---------- Fsys file helpers ---------- */

static int resolve_sd_path(const char *rel, char *out, size_t cap)
{
    char dir[128] = "";
    if (g_mgr.api && g_mgr.api->get_module_dir &&
        g_mgr.api->get_module_dir("pilot_sigma_ui", dir, sizeof(dir)) == PILOT_STATUS_OK &&
        isalpha((unsigned char)dir[0]) && dir[1] == ':') {
        snprintf(out, cap, "%c:/%s", dir[0], rel);
        return 1;
    }
    return 0;
}

static int fsys_read_sd(const char *rel_with_slash, const char *fsys_path,
                        char *buf, size_t cap, size_t *len_out)
{
    if (len_out) *len_out = 0;
    if (g_mgr.api && g_mgr.api->file && g_mgr.api->file->read_bytes && rel_with_slash) {
        size_t n = 0;
        if (g_mgr.api->file->read_bytes(g_mgr.api->file, rel_with_slash,
                                        buf, cap - 1u, &n) == PILOT_STATUS_OK) {
            buf[n] = '\0';
            if (len_out) *len_out = n;
            return 1;
        }
    }

    union { void *p; FsysOpenFn f; } s_open  = { dlsym(RTLD_DEFAULT, "Fsys_Open") };
    union { void *p; FsysReadFn f; } s_read  = { dlsym(RTLD_DEFAULT, "Fsys_Read") };
    union { void *p; FsysCloseFn f; } s_close = { dlsym(RTLD_DEFAULT, "Fsys_Close") };
    if (!s_open.f || !s_read.f || !s_close.f || !fsys_path || !fsys_path[0])
        return 0;

    void *h = NULL;
    if (s_open.f(fsys_path, &h, FSYS_OPEN_READ) != 0 || !h)
        return 0;

    size_t total = 0;
    while (total + 1u < cap) {
        int r = s_read.f(h, buf + total, cap - 1u - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    (void)s_close.f(h);
    buf[total] = '\0';
    if (len_out) *len_out = total;
    return total > 0;
}

static int fsys_write_sd(const char *fsys_path, const char *data, size_t len)
{
    union { void *p; FsysOpenFn f; } s_open   = { dlsym(RTLD_DEFAULT, "Fsys_Open") };
    union { void *p; FsysWriteFn f; } s_write = { dlsym(RTLD_DEFAULT, "Fsys_Write") };
    union { void *p; FsysFlushFn f; } s_flush = { dlsym(RTLD_DEFAULT, "Fsys_Flush") };
    union { void *p; FsysCloseFn f; } s_close = { dlsym(RTLD_DEFAULT, "Fsys_Close") };
    if (!s_open.f || !s_write.f || !s_flush.f || !s_close.f || !fsys_path || !fsys_path[0])
        return 0;

    void *h = NULL;
    if (s_open.f(fsys_path, &h, FSYS_OPEN_CREATE) != 0 || !h)
        return 0;

    size_t written = 0;
    int ok = 1;
    while (written < len) {
        int w = s_write.f(h, data + written, len - written);
        if (w <= 0) { ok = 0; break; }
        written += (size_t)w;
    }
    if (ok && s_flush.f(h) != 0) ok = 0;
    if (s_close.f(h) != 0) ok = 0;
    return ok;
}

/* ---------- modules.json parsing ---------- */

typedef struct {
    const char *p;
    const char *end;
} JsonCur;

static void jskip(JsonCur *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n'))
        ++j->p;
}

static int jexpect(JsonCur *j, char c)
{
    jskip(j);
    if (j->p >= j->end || *j->p != c) return 0;
    ++j->p;
    return 1;
}

static int jstr(JsonCur *j, char *out, size_t cap)
{
    if (!jexpect(j, '"')) return 0;
    size_t n = 0;
    while (j->p < j->end && *j->p != '"') {
        unsigned char ch = (unsigned char)*j->p++;
        if (ch < 0x20 || ch == '\\' || n + 1u >= cap) return 0;
        out[n++] = (char)ch;
    }
    if (j->p >= j->end || *j->p++ != '"') return 0;
    out[n] = '\0';
    return 1;
}

static int jbool(JsonCur *j, int *out)
{
    jskip(j);
    if (j->end - j->p >= 4 && memcmp(j->p, "true", 4) == 0) { j->p += 4; *out = 1; return 1; }
    if (j->end - j->p >= 5 && memcmp(j->p, "false", 5) == 0) { j->p += 5; *out = 0; return 1; }
    return 0;
}

static int jskip_val(JsonCur *j)
{
    jskip(j);
    if (j->p >= j->end) return 0;
    if (*j->p == '"') { char tmp[128]; return jstr(j, tmp, sizeof(tmp)); }
    int b = 0;
    if (jbool(j, &b)) return 1;
    if (j->end - j->p >= 4 && memcmp(j->p, "null", 4) == 0) { j->p += 4; return 1; }
    while (j->p < j->end && *j->p != ',' && *j->p != '}' && *j->p != ']') ++j->p;
    return 1;
}

static void add_item_locked(const char *name, int enabled)
{
    if (!name || !name[0] || g_mgr.count >= MOD_MGR_MAX_ITEMS) return;
    for (int i = 0; i < g_mgr.count; ++i)
        if (strcmp(g_mgr.items[i].name, name) == 0) return;
    ModMgrItem *it = &g_mgr.items[g_mgr.count++];
    memset(it, 0, sizeof(*it));
    snprintf(it->name, sizeof(it->name), "%s", name);
    it->enabled = enabled ? 1 : 0;
    it->pref_internal = 1;
}

static void parse_manifest_locked(const char *buf, size_t len)
{
    JsonCur j = { buf, buf + len };
    char key[32];
    if (!jexpect(&j, '{') || !jstr(&j, key, sizeof(key)) ||
        strcmp(key, "modules") != 0 || !jexpect(&j, ':'))
        return;

    jskip(&j);
    if (j.p >= j.end) return;

    if (*j.p == '[') {
        ++j.p;
        jskip(&j);
        while (j.p < j.end && *j.p != ']') {
            char name[65] = "";
            int enabled = 1;
            if (*j.p == '"') {
                if (!jstr(&j, name, sizeof(name))) break;
            } else if (*j.p == '{') {
                ++j.p;
                jskip(&j);
                while (j.p < j.end && *j.p != '}') {
                    char fk[32];
                    if (!jstr(&j, fk, sizeof(fk)) || !jexpect(&j, ':')) break;
                    if (strcmp(fk, "name") == 0) {
                        if (!jstr(&j, name, sizeof(name))) break;
                    } else if (strcmp(fk, "enabled") == 0) {
                        if (!jbool(&j, &enabled)) break;
                    } else {
                        if (!jskip_val(&j)) break;
                    }
                    jskip(&j);
                    if (j.p < j.end && *j.p == ',') { ++j.p; jskip(&j); }
                }
                if (!jexpect(&j, '}')) break;
            } else {
                break;
            }
            if (name[0]) add_item_locked(name, enabled);
            jskip(&j);
            if (j.p < j.end && *j.p == ',') { ++j.p; jskip(&j); }
        }
    } else if (*j.p == '{') {
        ++j.p;
        jskip(&j);
        while (j.p < j.end && *j.p != '}') {
            char name[65] = "";
            int enabled = 0;
            if (!jstr(&j, name, sizeof(name)) || !jexpect(&j, ':') || !jbool(&j, &enabled))
                break;
            add_item_locked(name, enabled);
            jskip(&j);
            if (j.p < j.end && *j.p == ',') { ++j.p; jskip(&j); }
        }
    }
}

/* ---------- pilot.conf (no_internal) & boot-modules.tsv ---------- */

static int name_in_csv(const char *csv, const char *name)
{
    if (!csv || !csv[0] || !name || !name[0]) return 0;
    size_t nlen = strlen(name);
    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '[' || *p == ']' || *p == '"')
            ++p;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ',' && *p != ']' && *p != '"' && *p != ' ' && *p != '\t')
            ++p;
        if ((size_t)(p - st) == nlen && memcmp(st, name, nlen) == 0)
            return 1;
    }
    return 0;
}

static void load_pilot_conf_locked(void)
{
    g_mgr.internal_all_off = 0;
    g_mgr.other_conf_lines[0] = '\0';

    char conf_path[96] = "";
    int has_path = resolve_sd_path("pilot/pilot.conf", conf_path, sizeof(conf_path));
    char buf[2048];
    size_t len = 0;
    if (!fsys_read_sd("/pilot/pilot.conf", has_path ? conf_path : NULL, buf, sizeof(buf), &len))
        return;

    char exclude_csv[512] = "";
    size_t opos = 0;
    const char *p = buf;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        size_t tlen = llen;
        while (tlen > 0 && (p[tlen - 1u] == '\r' || p[tlen - 1u] == ' ' || p[tlen - 1u] == '\t'))
            --tlen;

        if (tlen >= 12 && memcmp(p, "no_internal=", 12) == 0) {
            size_t vlen = tlen - 12u;
            if (vlen >= sizeof(exclude_csv)) vlen = sizeof(exclude_csv) - 1u;
            memcpy(exclude_csv, p + 12, vlen);
            exclude_csv[vlen] = '\0';
            if (strcmp(exclude_csv, "false") == 0) {
                g_mgr.internal_all_off = 1;
                exclude_csv[0] = '\0';
            }
        } else if (tlen > 0 && opos + tlen + 2u < sizeof(g_mgr.other_conf_lines)) {
            memcpy(g_mgr.other_conf_lines + opos, p, tlen);
            opos += tlen;
            g_mgr.other_conf_lines[opos++] = '\n';
            g_mgr.other_conf_lines[opos] = '\0';
        }
        p = nl ? nl + 1 : NULL;
    }

    for (int i = 0; i < g_mgr.count; ++i) {
        if (g_mgr.internal_all_off || name_in_csv(exclude_csv, g_mgr.items[i].name))
            g_mgr.items[i].pref_internal = 0;
        else
            g_mgr.items[i].pref_internal = 1;
    }
}

static int save_pilot_conf_locked(void)
{
    char conf_path[96] = "";
    if (!resolve_sd_path("pilot/pilot.conf", conf_path, sizeof(conf_path)))
        return 0;

    char out[2048];
    size_t pos = 0;
    if (g_mgr.other_conf_lines[0]) {
        int n = snprintf(out, sizeof(out), "%s", g_mgr.other_conf_lines);
        if (n > 0 && (size_t)n < sizeof(out)) pos = (size_t)n;
    }

    int any_excluded = 0;
    for (int i = 0; i < g_mgr.count; ++i) {
        if (g_mgr.items[i].can_internal && !g_mgr.items[i].pref_internal) {
            any_excluded = 1;
            break;
        }
    }
    if (any_excluded) {
        int n = snprintf(out + pos, sizeof(out) - pos, "no_internal=");
        if (n <= 0 || pos + (size_t)n >= sizeof(out)) return 0;
        pos += (size_t)n;
        int first = 1;
        for (int i = 0; i < g_mgr.count; ++i) {
            if (g_mgr.items[i].can_internal && !g_mgr.items[i].pref_internal) {
                n = snprintf(out + pos, sizeof(out) - pos, "%s%s",
                             first ? "" : ",", g_mgr.items[i].name);
                if (n <= 0 || pos + (size_t)n >= sizeof(out)) return 0;
                pos += (size_t)n;
                first = 0;
            }
        }
        if (pos + 2u >= sizeof(out)) return 0;
        out[pos++] = '\n';
        out[pos] = '\0';
    }
    return fsys_write_sd(conf_path, out, pos);
}

static void load_boot_tsv_locked(void)
{
    FILE *fp = fopen(MOD_MGR_BOOT_TSV, "r");
    if (!fp) return;

    char line[320];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "# summary ", 10) == 0) {
            unsigned long long m = 0, s = 0, l = 0, t = 0;
            if (sscanf(line + 10, "mount_ms=%llu stage_ms=%llu load_ms=%llu total_ms=%llu",
                       &m, &s, &l, &t) == 4) {
                g_mgr.has_summary = 1;
                g_mgr.mount_ms = (uint32_t)m;
                g_mgr.stage_ms = (uint32_t)s;
                g_mgr.load_ms  = (uint32_t)l;
                g_mgr.total_ms = (uint32_t)t;
            }
            continue;
        }
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\0')
            continue;
        char name[65] = "", src[16] = "", ver[32] = "";
        unsigned st = 0, dl = 0, in = 0, tot = 0, cap_int = 0;
        int fields = sscanf(line, "%64[^\t\r\n]\t%u\t%u\t%u\t%u\t%15[^\t\r\n]\t%u\t%31[^\t\r\n]",
                            name, &st, &dl, &in, &tot, src, &cap_int, ver);
        if (fields >= 5) {
            int found = -1;
            for (int i = 0; i < g_mgr.count; ++i) {
                if (strcmp(g_mgr.items[i].name, name) == 0) { found = i; break; }
            }
            if (found < 0 && g_mgr.count < MOD_MGR_MAX_ITEMS) {
                found = g_mgr.count;
                add_item_locked(name, 1);
            }
            if (found >= 0) {
                ModMgrItem *it = &g_mgr.items[found];
                it->has_timing = 1;
                it->stage_ms   = st;
                it->dlopen_ms  = dl;
                it->init_ms    = in;
                it->total_ms   = tot;
                if (fields >= 6) it->src_internal = (strcmp(src, "int") == 0);
                if (fields >= 7) it->can_internal = (cap_int != 0u);
                if (fields >= 8) snprintf(it->ver, sizeof(it->ver), "%s", ver);
            }
        }
    }
    fclose(fp);
}

static void reload_state(void)
{
    char path[96] = "";
    char buf[8192];
    size_t len = 0;
    int has_path = resolve_sd_path("pilot/modules.json", path, sizeof(path));
    int ok = fsys_read_sd("/pilot/modules.json", has_path ? path : NULL, buf, sizeof(buf), &len);

    pthread_mutex_lock(&g_mgr.lock);
    g_mgr.count = 0;
    g_mgr.has_summary = 0;
    if (ok && len > 0)
        parse_manifest_locked(buf, len);
    load_boot_tsv_locked();
    load_pilot_conf_locked();
    if (g_mgr.selected >= g_mgr.count)
        g_mgr.selected = g_mgr.count > 0 ? g_mgr.count - 1 : -1;
    g_mgr.pressed_idx = -1;
    g_mgr.modal_open = 0;
    g_mgr.modal_pressed = -1;
    int max_px = g_mgr.count * MOD_MGR_ROW_H - MOD_MGR_VP_H;
    if (max_px < 0) max_px = 0;
    if (g_mgr.scroll_px < 0) g_mgr.scroll_px = 0;
    if (g_mgr.scroll_px > max_px) g_mgr.scroll_px = max_px;
    if (!g_mgr.modified) {
        g_mgr.status_msg[0] = '\0';
        g_mgr.status_col = COL_TEXT_SUB;
    }
    g_mgr.dirty = 1;
    pthread_mutex_unlock(&g_mgr.lock);
}

static int save_manifest_locked(void)
{
    char path[96] = "";
    if (!resolve_sd_path("pilot/modules.json", path, sizeof(path)))
        return 0;

    char out[8192];
    size_t pos = 0;
    int n = snprintf(out, sizeof(out), "{\n  \"modules\": {\n");
    if (n <= 0 || (size_t)n >= sizeof(out)) return 0;
    pos = (size_t)n;

    for (int i = 0; i < g_mgr.count; ++i) {
        n = snprintf(out + pos, sizeof(out) - pos,
                     "    \"%s\": %s%s\n",
                     g_mgr.items[i].name,
                     g_mgr.items[i].enabled ? "true" : "false",
                     (i + 1 < g_mgr.count) ? "," : "");
        if (n <= 0 || pos + (size_t)n >= sizeof(out)) return 0;
        pos += (size_t)n;
    }
    n = snprintf(out + pos, sizeof(out) - pos, "  }\n}\n");
    if (n <= 0 || pos + (size_t)n >= sizeof(out)) return 0;
    pos += (size_t)n;

    return fsys_write_sd(path, out, pos);
}

static void toggle_enabled_locked(int idx)
{
    if (idx < 0 || idx >= g_mgr.count) return;
    if (strcmp(g_mgr.items[idx].name, "pilot_sigma_ui.so") == 0 && g_mgr.items[idx].enabled) {
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 sigma_tr("Cannot disable SigmaUI itself", "不可在此关闭 SigmaUI 自身",
                          "SigmaUI kann nicht deaktiviert werden"));
        g_mgr.status_col = COL_WARN_RGB;
        g_mgr.dirty = 1;
        return;
    }
    g_mgr.items[idx].enabled = !g_mgr.items[idx].enabled;
    if (save_manifest_locked()) {
        g_mgr.modified = 1;
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 sigma_tr("Saved · Reboot to apply", "已保存 · 重启生效",
                          "Gespeichert · Neustart erforderlich"));
        g_mgr.status_col = COL_GOOD_RGB;
    } else {
        g_mgr.items[idx].enabled = !g_mgr.items[idx].enabled;
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 sigma_tr("Failed to write modules.json", "写入 modules.json 失败",
                          "Fehler beim Schreiben von modules.json"));
        g_mgr.status_col = COL_BAD_RGB;
    }
    g_mgr.dirty = 1;
}

static void toggle_storage_locked(int idx)
{
    if (idx < 0 || idx >= g_mgr.count) return;
    ModMgrItem *it = &g_mgr.items[idx];
    if (!it->can_internal) {
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 sigma_tr("Module does not declare internal=1", "该模块不支持机内保存 (未声明 internal=1)",
                          "Modul unterstützt kein internal=1"));
        g_mgr.status_col = COL_WARN_RGB;
        g_mgr.dirty = 1;
        return;
    }
    it->pref_internal = !it->pref_internal;
    if (save_pilot_conf_locked()) {
        g_mgr.modified = 1;
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 it->pref_internal
                     ? sigma_tr("Set to Internal · Reboot to sync", "已设为机内保存 · 重启后同步",
                                "Intern gesetzt · Neustart zum Sync")
                     : sigma_tr("Set to External SD · Reboot to apply", "已设为外置 SD · 重启生效",
                                "Externe SD · Neustart erforderlich"));
        g_mgr.status_col = COL_GOOD_RGB;
    } else {
        it->pref_internal = !it->pref_internal;
        snprintf(g_mgr.status_msg, sizeof(g_mgr.status_msg), "%s",
                 sigma_tr("Failed to write pilot.conf", "写入 pilot.conf 失败",
                          "Fehler beim Schreiben von pilot.conf"));
        g_mgr.status_col = COL_BAD_RGB;
    }
    g_mgr.dirty = 1;
}

/* ---------- Geometry & Scroll ---------- */

static int max_scroll_px_locked(void)
{
    int m = g_mgr.count * MOD_MGR_ROW_H - MOD_MGR_VP_H;
    return m > 0 ? m : 0;
}

static void adjust_scroll_for_selected_locked(void)
{
    if (g_mgr.selected < 0 || g_mgr.count <= 0) return;
    int top = g_mgr.selected * MOD_MGR_ROW_H;
    int bot = top + MOD_MGR_ROW_H;
    if (top < g_mgr.scroll_px) g_mgr.scroll_px = top;
    else if (bot > g_mgr.scroll_px + MOD_MGR_VP_H) g_mgr.scroll_px = bot - MOD_MGR_VP_H;
    int max_px = max_scroll_px_locked();
    if (g_mgr.scroll_px < 0) g_mgr.scroll_px = 0;
    if (g_mgr.scroll_px > max_px) g_mgr.scroll_px = max_px;
}

static int hit_list_row_locked(int x, int y)
{
    int list_y = SIGMA_CONTENT_Y + 8 + 38 + 8;
    if (x < SIGMA_CONTENT_X + 12 || x >= 640 - 12 ||
        y < list_y || y >= list_y + MOD_MGR_VP_H)
        return -1;
    int idx = (y - list_y + g_mgr.scroll_px) / MOD_MGR_ROW_H;
    return (idx >= 0 && idx < g_mgr.count) ? idx : -1;
}

/* Overlay card geometry (compact quick-menu picker style: no redundant info strip) */
enum {
    MODAL_W      = 320,
    MODAL_X      = 640 - MODAL_W - 14,
    MODAL_Y      = SIGMA_CONTENT_Y + 40,
    MODAL_HDR_H  = 46,
    MODAL_ROW_H  = 56,
    MODAL_ROWS_Y = MODAL_Y + MODAL_HDR_H
};

static int modal_row_count_locked(const ModMgrItem *it)
{
    return (it && it->can_internal) ? 3 : 2;
}

static int modal_card_h(int rows)
{
    return MODAL_HDR_H + rows * MODAL_ROW_H + 4;
}

static int hit_modal_row_locked(int x, int y)
{
    if (g_mgr.modal_item_idx < 0 || g_mgr.modal_item_idx >= g_mgr.count) return -1;
    int rows = modal_row_count_locked(&g_mgr.items[g_mgr.modal_item_idx]);
    if (x < MODAL_X + 2 || x >= MODAL_X + MODAL_W - 2) return -1;
    if (y < MODAL_ROWS_Y || y >= MODAL_ROWS_Y + rows * MODAL_ROW_H) return -1;
    return (y - MODAL_ROWS_Y) / MODAL_ROW_H;
}

static int point_in_modal_locked(int x, int y)
{
    if (g_mgr.modal_item_idx < 0 || g_mgr.modal_item_idx >= g_mgr.count) return 0;
    int h = modal_card_h(modal_row_count_locked(&g_mgr.items[g_mgr.modal_item_idx]));
    return x >= MODAL_X && x < MODAL_X + MODAL_W &&
           y >= MODAL_Y && y < MODAL_Y + h;
}

/* ---------- Lifecycle & Render ---------- */

static void mod_mgr_on_enter(void *user) { (void)user; reload_state(); }
static void mod_mgr_on_leave(void *user) { (void)user; }

static int mod_mgr_needs_redraw(void *user)
{
    (void)user;
    pthread_mutex_lock(&g_mgr.lock);
    int d = g_mgr.dirty;
    pthread_mutex_unlock(&g_mgr.lock);
    return d;
}

static void display_short_name(const char *full, char *out, size_t cap)
{
    const char *s = full;
    if (strncmp(s, "pilot_", 6) == 0) s += 6;
    size_t len = strlen(s);
    if (len > 3 && strcmp(s + len - 3, ".so") == 0) len -= 3;
    if (len >= cap) len = cap - 1u;
    memcpy(out, s, len);
    out[len] = '\0';
}

static void draw_modal_overlay(uint32_t *fb, int fw, int fh, const ModMgrState *snap)
{
    if (!snap->modal_open || snap->modal_item_idx < 0 || snap->modal_item_idx >= snap->count)
        return;
    const ModMgrItem *it = &snap->items[snap->modal_item_idx];
    int rows = it->can_internal ? 3 : 2;
    int card_h = modal_card_h(rows);

    /* Keep parent list visible underneath; draw crisp picker-style overlay card */
    sigma_argb_fill_rect(fb, fw, fh, MODAL_X, MODAL_Y, MODAL_W, card_h, 0xF50B0E12u);
    sigma_argb_stroke_rect(fb, fw, fh, MODAL_X, MODAL_Y, MODAL_W, card_h, 2, 0xFF000000u | COL_ACCENT_RGB);
    sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 2, MODAL_Y + MODAL_HDR_H - 1, MODAL_W - 4, 1, 0xFF222A32u);

    /* Header: "< short_name   vX.Y.Z" (tap header closes overlay) */
    sigma_argb_draw_chevron_left(fb, fw, fh, MODAL_X + 14, MODAL_Y + MODAL_HDR_H / 2, COL_ACCENT_RGB);
    char sname[48];
    display_short_name(it->name, sname, sizeof(sname));
    sigma_argb_draw_text_aa(fb, fw, fh, MODAL_X + 30, MODAL_Y + 31,
                            sname, &g_sigma_font_24, 0, 0xFFFFFFu);
    if (it->ver[0]) {
        char vstr[40];
        snprintf(vstr, sizeof(vstr), "v%s", it->ver);
        int vw = sigma_text_width_aa(vstr, &g_sigma_font_18, 0);
        sigma_argb_draw_text_aa(fb, fw, fh, MODAL_X + MODAL_W - 14 - vw, MODAL_Y + 30,
                                vstr, &g_sigma_font_18, 0, COL_TEXT_SUB);
    }

    /* Current radio selection: 0 = Off, 1 = External SD, 2 = Internal */
    int cur_sel = !it->enabled ? 0 : ((it->can_internal && it->pref_internal) ? 2 : 1);

    for (int r = 0; r < rows; ++r) {
        int ry = MODAL_ROWS_Y + r * MODAL_ROW_H;
        int hov = (snap->modal_pressed == r);
        int foc = (snap->modal_row == r);
        int is_cur = (r == cur_sel);

        if (hov) {
            sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 2, ry, MODAL_W - 4, MODAL_ROW_H, COL_ROW_HOVER);
            sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 2, ry + 4, 4, MODAL_ROW_H - 8, 0xFF44AAFFu);
        } else if (foc) {
            sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 2, ry, MODAL_W - 4, MODAL_ROW_H, COL_ROW_SEL);
            sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 2, ry + 4, 4, MODAL_ROW_H - 8, 0xFF000000u | COL_ACCENT_RGB);
        } else if (r + 1 < rows) {
            sigma_argb_fill_rect(fb, fw, fh, MODAL_X + 14, ry + MODAL_ROW_H - 1, MODAL_W - 28, 1, 0xFF1F262Eu);
        }

        const char *label = (r == 0) ? sigma_tr("Disabled (Off)", "关闭模块", "Deaktiviert (Aus)")
                          : (r == 1) ? sigma_tr("External SD", "外置 SD", "Externe SD")
                                     : sigma_tr("Internal", "机内保存", "Intern");
        uint32_t tcol = (hov || foc) ? 0xFFFFFFu : (is_cur ? COL_GOOD_RGB : COL_TEXT_MID);
        sigma_argb_draw_text_aa(fb, fw, fh, MODAL_X + 18, ry + 36,
                                label, &g_sigma_font_24, 0, tcol);

        if (is_cur) {
            int cy = ry + MODAL_ROW_H / 2;
            sigma_argb_draw_disc_aa(fb, fw, fh, (MODAL_X + MODAL_W - 24) * 2, cy * 2, 10, COL_GOOD_RGB);
        }
    }
}

static void mod_mgr_on_render(const SigmaUiDrawCtx *ctx, const SigmaUiDrawOps *draw, void *user)
{
    (void)draw;
    (void)user;
    if (!ctx || !ctx->fb) return;

    ModMgrState snap;
    pthread_mutex_lock(&g_mgr.lock);
    g_mgr.dirty = 0;
    snap = g_mgr;
    pthread_mutex_unlock(&g_mgr.lock);

    uint32_t *fb = ctx->fb;
    int fw = ctx->fb_w;
    int fh = ctx->fb_h;
    int ix = ctx->x + 12;
    int iw = ctx->w - 24;

    /* Row 0: Boot timing summary bar */
    int hdr_y = ctx->y + 8;
    int hdr_h = 38;
    sigma_argb_fill_rect(fb, fw, fh, ix, hdr_y, iw, hdr_h, COL_CARD_BG);
    sigma_argb_stroke_rect(fb, fw, fh, ix, hdr_y, iw, hdr_h, 1, COL_CARD_BORDER);

    int enabled_cnt = 0;
    for (int i = 0; i < snap.count; ++i)
        if (snap.items[i].enabled) ++enabled_cnt;

    char sum[96];
    if (snap.has_summary) {
        snprintf(sum, sizeof(sum),
                 sigma_tr("Boot %.2fs · Mount %.2fs · Load %.2fs",
                          "开机 %.2fs · 挂卡 %.2fs · 加载 %.2fs",
                          "Start %.2fs · Mount %.2fs · Laden %.2fs"),
                 snap.total_ms / 1000.0, snap.mount_ms / 1000.0, snap.load_ms / 1000.0);
    } else {
        snprintf(sum, sizeof(sum), "%s",
                 sigma_tr("Boot timing unavailable", "暂无本次开机耗时数据",
                          "Startzeiten nicht verfügbar"));
    }
    sigma_argb_draw_text_aa(fb, fw, fh, ix + 10, hdr_y + 25,
                            sum, &g_sigma_font_18, 0, COL_TEXT_HI);

    char cnt_str[24];
    snprintf(cnt_str, sizeof(cnt_str), "%d/%d ON", enabled_cnt, snap.count);
    int cw = sigma_text_width_aa(cnt_str, &g_sigma_font_18, 0);
    sigma_argb_draw_text_aa(fb, fw, fh, ix + iw - 10 - cw, hdr_y + 25,
                            cnt_str, &g_sigma_font_18, 0, COL_ACCENT_RGB);

    /* Module list area (52px tall rows, pixel-smooth clipped scroll) */
    int list_y = hdr_y + hdr_h + 8;
    int row_h  = MOD_MGR_ROW_H;
    int vp_h   = MOD_MGR_VP_H;
    int clip0  = list_y;
    int clip1  = list_y + vp_h;
    int tot_h  = snap.count * row_h;
    int list_w = iw - (tot_h > vp_h ? 8 : 0);

    if (snap.count == 0) {
        sigma_argb_draw_text_aa(fb, fw, fh, ix + 12, list_y + 44,
                                sigma_tr("No modules found in modules.json",
                                         "未在 modules.json 中找到模块",
                                         "Keine Module in modules.json gefunden"),
                                &g_sigma_font_18, 0, COL_TEXT_SUB);
    } else {
        for (int i = 0; i < snap.count; ++i) {
            int ry = list_y + i * row_h - snap.scroll_px;
            if (ry + row_h <= clip0 || ry >= clip1)
                continue;

            const ModMgrItem *it = &snap.items[i];
            int hov = (!snap.modal_open && i == snap.pressed_idx);
            int sel = (i == snap.selected);

            if (hov) {
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry, list_w, row_h - 1,
                                          clip0, clip1, COL_ROW_HOVER);
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry, list_w, 1,
                                          clip0, clip1, 0xFF3388CCu);
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry + row_h - 2, list_w, 1,
                                          clip0, clip1, 0xFF3388CCu);
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry + 3, 4, row_h - 7,
                                          clip0, clip1, 0xFF44AAFFu);
            } else if (sel) {
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry, list_w, row_h - 2,
                                          clip0, clip1, COL_ROW_SEL);
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry + 4, 4, row_h - 10,
                                          clip0, clip1, 0xFF000000u | COL_ACCENT_RGB);
            } else {
                sigma_argb_fill_rect_clip(fb, fw, fh, ix, ry, list_w, row_h - 2,
                                          clip0, clip1, 0xFF0D0D0Du);
                sigma_argb_fill_rect_clip(fb, fw, fh, ix + 8, ry + row_h - 2, list_w - 16, 1,
                                          clip0, clip1, 0xFF1A1A1Au);
            }

            /* Module short name (24px font) */
            char short_name[48];
            display_short_name(it->name, short_name, sizeof(short_name));
            uint32_t name_col = it->enabled ? ((hov || sel) ? 0xFFFFFFu : COL_TEXT_HI) : COL_TEXT_DIM;
            sigma_argb_draw_text_aa_clip(fb, fw, fh, ix + 14, ry + 33,
                                         short_name, &g_sigma_font_24, 0,
                                         clip0, clip1, name_col);

            /* Right chevron */
            sigma_argb_draw_chevron_right_clip(fb, fw, fh, ix + list_w - 12, ry + row_h / 2,
                                               clip0, clip1, (hov || sel) ? COL_ACCENT_RGB : COL_TEXT_SUB);

            /* ON/OFF status badge */
            int pill_w = 50, pill_h = 26;
            int pill_x = ix + list_w - pill_w - 24;
            int pill_y = ry + (row_h - 2 - pill_h) / 2;
            uint32_t pill_bg = it->enabled ? (hov ? 0x267A4Eu : 0x1D5C3Bu)
                                           : (hov ? 0x38404Au : 0x262A30u);
            uint32_t pill_fg = it->enabled ? 0xFFFFFFu : COL_TEXT_SUB;
            const char *plbl = it->enabled ? "ON" : "OFF";
            sigma_argb_fill_rect_clip(fb, fw, fh, pill_x, pill_y, pill_w, pill_h,
                                      clip0, clip1, 0xFF000000u | pill_bg);
            int pw = sigma_text_width_aa(plbl, &g_sigma_font_18, 0);
            sigma_argb_draw_text_aa_clip(fb, fw, fh, pill_x + (pill_w - pw) / 2, pill_y + 19,
                                         plbl, &g_sigma_font_18, 0, clip0, clip1, pill_fg);

            /* Boot timing + optional INT tag */
            char tstr[32];
            uint32_t tcol = COL_TEXT_DIM;
            if (it->has_timing) {
                uint32_t ms = it->total_ms + it->stage_ms;
                if (it->src_internal)
                    snprintf(tstr, sizeof(tstr), "INT %ums", (unsigned)ms);
                else
                    snprintf(tstr, sizeof(tstr), "%ums", (unsigned)ms);
                if (ms >= 150u)      tcol = COL_BAD_RGB;
                else if (ms >= 50u)  tcol = COL_WARN_RGB;
                else if (it->src_internal) tcol = COL_GOOD_RGB;
                else                 tcol = COL_TEXT_MID;
            } else {
                snprintf(tstr, sizeof(tstr), "--");
            }
            int tw = sigma_text_width_aa(tstr, &g_sigma_font_18, 0);
            sigma_argb_draw_text_aa_clip(fb, fw, fh, pill_x - 10 - tw, ry + 32,
                                         tstr, &g_sigma_font_18, 0, clip0, clip1, tcol);
        }

        /* Smooth proportional scrollbar */
        if (tot_h > vp_h) {
            int track_h = vp_h - 4;
            int thumb_h = track_h * vp_h / tot_h;
            if (thumb_h < 24) thumb_h = 24;
            int max_px = tot_h - vp_h;
            int thumb_y = list_y + (max_px > 0 ? snap.scroll_px * (track_h - thumb_h) / max_px : 0);
            sigma_argb_fill_rect(fb, fw, fh, ix + iw - 4, list_y, 3, track_h, 0xFF1F2429u);
            sigma_argb_fill_rect(fb, fw, fh, ix + iw - 4, thumb_y, 3, thumb_h, 0xFF556677u);
        }
    }

    /* Footer */
    int foot_y = ctx->y + ctx->h - 14;
    const char *fmsg = snap.status_msg[0]
        ? snap.status_msg
        : sigma_tr("Tap / OK: options   Drag / Dial: scroll   Left: back",
                   "点击 / OK 展开详情   滑动 / 拨轮滚动   左键返回",
                   "Tippen / OK: Optionen   Ziehen / Rad: Scrollen   Links: Zurück");
    sigma_argb_draw_text_aa(fb, fw, fh, ix + 4, foot_y,
                            fmsg, &g_sigma_font_18, 0,
                            snap.status_msg[0] ? snap.status_col : COL_TEXT_SUB);

    /* Overlay modal card when open */
    if (snap.modal_open)
        draw_modal_overlay(fb, fw, fh, &snap);
}

static void open_modal_locked(int idx)
{
    if (idx < 0 || idx >= g_mgr.count) return;
    const ModMgrItem *it = &g_mgr.items[idx];
    g_mgr.selected = idx;
    g_mgr.modal_open = 1;
    g_mgr.modal_item_idx = idx;
    g_mgr.modal_row = !it->enabled ? 0 : ((it->can_internal && it->pref_internal) ? 2 : 1);
    g_mgr.modal_pressed = -1;
    g_mgr.pressed_idx = -1;
    g_mgr.dirty = 1;
}

static void activate_modal_row_locked(int row)
{
    int idx = g_mgr.modal_item_idx;
    if (idx < 0 || idx >= g_mgr.count) return;
    ModMgrItem *it = &g_mgr.items[idx];

    if (row == 0) {
        if (it->enabled) toggle_enabled_locked(idx);
    } else if (row == 1) {
        if (!it->enabled) toggle_enabled_locked(idx);
        if (it->can_internal && it->pref_internal) toggle_storage_locked(idx);
    } else if (row == 2 && it->can_internal) {
        if (!it->enabled) toggle_enabled_locked(idx);
        if (!it->pref_internal) toggle_storage_locked(idx);
    }
    /* Close overlay immediately on confirm, matching quick-menu picker */
    g_mgr.modal_open = 0;
    g_mgr.modal_pressed = -1;
    g_mgr.dirty = 1;
}

static int mod_mgr_on_event(const SigmaUiEvent *ev, void *user)
{
    (void)user;
    if (!ev) return 0;

    pthread_mutex_lock(&g_mgr.lock);
    int handled = 0;

    if (g_mgr.modal_open) {
        int rows = (g_mgr.modal_item_idx >= 0 && g_mgr.modal_item_idx < g_mgr.count)
            ? modal_row_count_locked(&g_mgr.items[g_mgr.modal_item_idx]) : 2;
        switch (ev->action) {
        case SIGMA_UI_ACT_UP:
            g_mgr.modal_pressed = -1;
            g_mgr.modal_row = (g_mgr.modal_row > 0) ? (g_mgr.modal_row - 1) : (rows - 1);
            g_mgr.dirty = 1;
            handled = 1;
            break;
        case SIGMA_UI_ACT_DOWN:
            g_mgr.modal_pressed = -1;
            g_mgr.modal_row = (g_mgr.modal_row + 1 < rows) ? (g_mgr.modal_row + 1) : 0;
            g_mgr.dirty = 1;
            handled = 1;
            break;
        case SIGMA_UI_ACT_DIAL_NAV:
            if (ev->delta != 0) {
                g_mgr.modal_pressed = -1;
                int next = g_mgr.modal_row + (ev->delta > 0 ? 1 : -1);
                if (next < 0) next = rows - 1;
                if (next >= rows) next = 0;
                g_mgr.modal_row = next;
                g_mgr.dirty = 1;
                handled = 1;
            }
            break;
        case SIGMA_UI_ACT_OK:
        case SIGMA_UI_ACT_DIAL_VAL:
            activate_modal_row_locked(g_mgr.modal_row);
            handled = 1;
            break;
        case SIGMA_UI_ACT_LEFT:
        case SIGMA_UI_ACT_BACK:
            g_mgr.modal_open = 0;
            g_mgr.modal_pressed = -1;
            g_mgr.dirty = 1;
            handled = 1;
            break;
        case SIGMA_UI_ACT_TOUCH_DOWN: {
            int r = hit_modal_row_locked(ev->x, ev->y);
            if (r != g_mgr.modal_pressed) {
                g_mgr.modal_pressed = r;
                g_mgr.dirty = 1;
                handled = 1;
            }
            break;
        }
        case SIGMA_UI_ACT_TOUCH_MOVE:
            if (g_mgr.modal_pressed >= 0) {
                g_mgr.modal_pressed = -1;
                g_mgr.dirty = 1;
                handled = 1;
            }
            break;
        case SIGMA_UI_ACT_TOUCH_UP: {
            int had = (g_mgr.modal_pressed >= 0);
            g_mgr.modal_pressed = -1;
            if (ev->delta == 0) {
                if (had) { g_mgr.dirty = 1; handled = 1; }
                break;
            }
            if (!point_in_modal_locked(ev->x, ev->y) || ev->y < MODAL_Y + MODAL_HDR_H) {
                g_mgr.modal_open = 0;
                g_mgr.dirty = 1;
                handled = 1;
            } else {
                int r = hit_modal_row_locked(ev->x, ev->y);
                if (r >= 0) {
                    g_mgr.modal_row = r;
                    activate_modal_row_locked(r);
                    handled = 1;
                } else if (had) {
                    g_mgr.dirty = 1;
                    handled = 1;
                }
            }
            break;
        }
        default:
            break;
        }
        pthread_mutex_unlock(&g_mgr.lock);
        return handled;
    }

    switch (ev->action) {
    case SIGMA_UI_ACT_UP:
        if (g_mgr.count > 0) {
            g_mgr.pressed_idx = -1;
            g_mgr.selected = (g_mgr.selected > 0) ? (g_mgr.selected - 1) : (g_mgr.count - 1);
            adjust_scroll_for_selected_locked();
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    case SIGMA_UI_ACT_DOWN:
        if (g_mgr.count > 0) {
            g_mgr.pressed_idx = -1;
            g_mgr.selected = (g_mgr.selected + 1 < g_mgr.count) ? (g_mgr.selected + 1) : 0;
            adjust_scroll_for_selected_locked();
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    case SIGMA_UI_ACT_DIAL_NAV:
        if (g_mgr.count > 0 && ev->delta != 0) {
            g_mgr.pressed_idx = -1;
            int cur = g_mgr.selected < 0 ? 0 : g_mgr.selected;
            int next = cur + (ev->delta > 0 ? 1 : -1);
            if (next < 0) next = g_mgr.count - 1;
            if (next >= g_mgr.count) next = 0;
            g_mgr.selected = next;
            adjust_scroll_for_selected_locked();
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    case SIGMA_UI_ACT_RIGHT:
        if (g_mgr.count > 0) {
            g_mgr.pressed_idx = -1;
            if (g_mgr.selected < 0) {
                int first_vis = g_mgr.scroll_px / MOD_MGR_ROW_H;
                if (first_vis < 0) first_vis = 0;
                if (first_vis >= g_mgr.count) first_vis = g_mgr.count - 1;
                g_mgr.selected = first_vis;
                adjust_scroll_for_selected_locked();
                g_mgr.dirty = 1;
            } else if (ev->delta >= 0) {
                open_modal_locked(g_mgr.selected);
            }
            handled = 1;
        }
        break;
    case SIGMA_UI_ACT_OK:
    case SIGMA_UI_ACT_DIAL_VAL:
        if (g_mgr.count > 0) {
            open_modal_locked(g_mgr.selected < 0 ? 0 : g_mgr.selected);
            handled = 1;
        }
        break;
    case SIGMA_UI_ACT_TOUCH_DOWN: {
        int idx = hit_list_row_locked(ev->x, ev->y);
        if (idx != g_mgr.pressed_idx) {
            g_mgr.pressed_idx = idx;
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    }
    case SIGMA_UI_ACT_TOUCH_MOVE: {
        int max_px = max_scroll_px_locked();
        int changed = 0;
        if (g_mgr.pressed_idx >= 0) {
            g_mgr.pressed_idx = -1;
            changed = 1;
        }
        if (max_px > 0 && ev->delta != 0) {
            int next = g_mgr.scroll_px - ev->delta;
            if (next < 0) next = 0;
            if (next > max_px) next = max_px;
            if (next != g_mgr.scroll_px) {
                g_mgr.scroll_px = next;
                changed = 1;
            }
        }
        if (changed) {
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    }
    case SIGMA_UI_ACT_TOUCH_UP: {
        int had_hover = (g_mgr.pressed_idx >= 0);
        g_mgr.pressed_idx = -1;
        if (ev->delta == 0) {
            if (had_hover) { g_mgr.dirty = 1; handled = 1; }
            break;
        }
        int idx = hit_list_row_locked(ev->x, ev->y);
        if (idx >= 0) {
            open_modal_locked(idx);
            handled = 1;
        } else if (had_hover) {
            g_mgr.dirty = 1;
            handled = 1;
        }
        break;
    }
    case SIGMA_UI_ACT_LEFT:
    case SIGMA_UI_ACT_BACK:
        g_mgr.pressed_idx = -1;
        g_mgr.selected = -1;
        g_mgr.dirty = 1;
        handled = 0;
        break;
    default:
        break;
    }

    pthread_mutex_unlock(&g_mgr.lock);
    return handled;
}

static const SigmaUiPageV2 k_module_mgr_page = {
    .struct_size  = sizeof(SigmaUiPageV2),
    .id           = "module_mgr",
    .title        = "Modules",
    .subtitle     = "Boot & Toggle",
    .on_enter     = mod_mgr_on_enter,
    .on_leave     = mod_mgr_on_leave,
    .on_render    = mod_mgr_on_render,
    .on_event     = mod_mgr_on_event,
    .needs_redraw = mod_mgr_needs_redraw,
    .user         = NULL,
};

void sigma_live_modules_init(const PilotApi *api)
{
    pthread_mutex_lock(&g_mgr.lock);
    g_mgr.api = api;
    pthread_mutex_unlock(&g_mgr.lock);
    (void)sigma_ui_register_page_v2(&k_module_mgr_page);
}
