/*
 * SPDX-FileCopyrightText: 2026 Ez-0.7Ev <uz14435@outlook.com>
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 *
 * Pilot Creative Look — A7C II (ILCE-7CM2, FW 2.01) six-slot custom look loader.
 *
 * Uses the camera's existing six custom Creative Look slots (Custom 1..6,
 * native values 0x7F8..0x7FD / CP selectors 0xF9..0xFE).  No extra slots and no
 * firmware image modifications: every patch below is runtime-only and is
 * restored byte-for-byte when slots return to Default or the module unloads.
 *
 * Filter source directory on the SD card:
 *   /pilot/data/creativelook/a7look/   (Fsys: <drive>:/pilot/data/creativelook/a7look/)
 * Filter library URL:
 *   https://hearts-ace.github.io/sony-a7r5-custom-firmware/#c2
 *
 * Controlled from MenuUI registry (6 enum rows + rescan) and a SigmaUI Live UI
 * page.  There is intentionally no separate "Enable" switch: a slot with a
 * selected .a7look file loads that look; a slot left at Default behaves stock.
 *
 * This release applies the portable 5x9x9 int7 3D correction grid
 * (table_base64, 1215 B) for each loaded .a7look.  Optional native Photo /
 * Edit-native stage extensions (curve/matrix/chroma rewrites and RAW ID / DCP
 * matching) are intentionally not written to the live CP.
 *
 * Color transport references: jackZhou-a7c2-tools src/looks/looktool/
 *   runtime-v1.json, six.py, sixbuild.py, native.py, device_layout.py.
 * PolyForm Noncommercial 1.0.0 attribution is recorded in Pilot NOTICE.md.
 */
#define _GNU_SOURCE

#include "pilot_compat.h"
#include "pilot_mod_util.h"
#include "pilot_sdk.h"
#include "cp_targets/cp_target_a7c2_fw201.h"
#include "pilot_ui.h"
#include "pilot_sigma_ui.h"
#include "cl_core.h"
#include "creative_look_tables.h"
#include "localization.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#if !defined(PILOT_MODEL_A7C2)
#error "creative_look only targets PILOT_MODEL_A7C2 (ILCE-7CM2 2.01 layout)"
#endif

PILOT_MODULE_META("creative_look", "0.4.14", "sdk=1;ui=menu_ui,sigma_ui")

#define CL_MODULE_SO        "pilot_creative_look.so"
#define CL_MODULE_ID        "pilot_creative_look"
#define CL_SLOTS_FILE       "slots.txt"
#define CL_CONFIG_FILE      "config.txt"
#define CL_GUARD_FILE       "guard.txt"
#define CL_SD_SUBDIR        "/pilot/data/creativelook/a7look"
#define CL_MAX_FILES        128u
#define CL_MAX_A7LOOK_SIZE  (512u * 1024u)
#define CL_TAIL_READ        (64u * 1024u)
#define CL_PAGE_ID              "creative_look"
#define CL_MENU_OPT_COUNT       8
#define CL_OPT_RESCAN_IDX       6
#define CL_OPT_FORCE_UNLOCK_IDX 7

#define FSYS_OPEN_READ      1
#define FSYS_FIND_SIZE      3112u
#define FSYS_ATTR_DIR       0x10u

typedef int (*cl_fsys_open_fn)(const char *, void **, int);
typedef int (*cl_fsys_read_fn)(void *, void *, size_t);
typedef int (*cl_fsys_close_fn)(void *);
typedef int (*cl_fsys_find_first_fn)(const char *, uint32_t, void *);
typedef int (*cl_fsys_find_next_fn)(void *);
typedef int (*cl_fsys_seek_fn)(void *, int64_t, int, int64_t *);

static struct {
    cl_fsys_open_fn open;
    cl_fsys_read_fn read;
    cl_fsys_close_fn close;
    cl_fsys_find_first_fn find_first;
    cl_fsys_find_next_fn find_next;
    cl_fsys_seek_fn seek;
    int ready;
} g_fsys;

static const PilotApi  *g_api;
static PilotSdk         g_sdk_storage;
static const PilotSdk  *g_sdk;
static pthread_mutex_t  g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t  g_apply_lock = PTHREAD_MUTEX_INITIALIZER;
static int              g_started;

typedef struct {
    char file_name[CL_FILE_NAME_CAP];
    char filter_name[CL_FILTER_NAME_CAP];
} ClFileEntry;

static ClFileEntry g_files[CL_MAX_FILES];
static uint8_t     g_file_tables[CL_MAX_FILES][CL_TABLE_BYTES];
static uint32_t    g_file_gamma[CL_MAX_FILES][128];
static uint8_t     g_file_has_gamma[CL_MAX_FILES];
static int16_t     g_file_mc_coeff[CL_MAX_FILES][96];
static int32_t     g_file_mc_cc[CL_MAX_FILES][8];
static uint8_t     g_file_has_mc[CL_MAX_FILES];
static size_t      g_file_count;
static char        g_sel_names[CL_SLOTS][CL_FILE_NAME_CAP];
static int         g_sel[CL_SLOTS];          /* 0 = default, k = g_files[k-1] */
static const char *g_choice_ptrs[CL_MAX_FILES + 1u];
static PilotUiOption g_cl_options[CL_MENU_OPT_COUNT];
static char        g_sd_drive[4] = "E:";

static int         g_pending = 1;
static uint64_t    g_dirty_ms = 0u;
static int         g_cp_status;
static int         g_installed;
static int         g_ap_owned;
static int         g_cp_code_owned;
static uint32_t    g_applied_mask;
static char        g_status_note[96] = "idle";
static unsigned    g_epoch = 1u;
static int         g_sigma_registered;
static unsigned    g_sigma_attempts;
static int         g_stage = 2;
static int         g_guard_lockout = 0;
static int         g_guard_attempts = 0;
static uint64_t    g_boot_ms = 0u;
static int         g_log_v2 = 0;
static int         g_log_sb_rc = -1;

static void cl_log(const char *fmt, ...)
{
    char msg[224];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    pm_emit_log(g_api, msg);
    /* Independent durable step trace: module file appends flush every write,
     * so trace.log still shows the exact last reached statement even if the
     * core's module-log buffering/timeout behaviour differs. */
    char line[240];
    int n = snprintf(line, sizeof(line), "%s\n", msg);
    if (n > 0 && (size_t)n < sizeof(line)) {
        const PilotFileApi *file = pm_file_api(g_api);
        if (PM_FILE_HAS(file, append_bytes))
            (void)file->append_bytes(file, "trace.log", line, (size_t)n);
        else if (PM_FILE_HAS(file, append))
            (void)file->append(file, "trace.log", line);
    }
}

static uint64_t cl_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* --------------------------------------------------------------------------
 * Fsys access to the SD card
 * -------------------------------------------------------------------------- */

static void cl_init_fsys(void)
{
    if (g_fsys.ready)
        return;
    g_fsys.open = (cl_fsys_open_fn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    g_fsys.read = (cl_fsys_read_fn)dlsym(RTLD_DEFAULT, "Fsys_Read");
    g_fsys.close = (cl_fsys_close_fn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    g_fsys.find_first = (cl_fsys_find_first_fn)dlsym(RTLD_DEFAULT, "Fsys_FindFirst");
    g_fsys.find_next = (cl_fsys_find_next_fn)dlsym(RTLD_DEFAULT, "Fsys_FindNext");
    g_fsys.seek = (cl_fsys_seek_fn)dlsym(RTLD_DEFAULT, "Fsys_Seek");

    char dir[128] = "";
    if (g_api && g_api->get_module_dir &&
        g_api->get_module_dir(CL_MODULE_ID, dir, sizeof(dir)) == PILOT_STATUS_OK &&
        isalpha((unsigned char)dir[0]) && dir[1] == ':') {
        g_sd_drive[0] = dir[0];
        g_sd_drive[1] = ':';
        g_sd_drive[2] = 0;
    }
    g_fsys.ready = (g_fsys.open && g_fsys.read && g_fsys.close);
}

static void cl_a7look_dir(char *out, size_t cap)
{
    snprintf(out, cap, "%s%s", g_sd_drive, CL_SD_SUBDIR);
}

static int cl_fsys_read_file(const char *path, uint8_t *buf, size_t cap, size_t *out_len)
{
    void *handle = NULL;
    size_t got = 0u;
    if (!g_fsys.ready || g_fsys.open(path, &handle, FSYS_OPEN_READ) != 0 || !handle)
        return 0;
    while (got < cap) {
        size_t chunk = cap - got;
        if (chunk > 8192u)
            chunk = 8192u;
        int r = g_fsys.read(handle, buf + got, chunk);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    g_fsys.close(handle);
    if (out_len)
        *out_len = got;
    return 1;
}


/* Read the last `cap` bytes of a file (Fsys_Seek whence: 0=SET, 2=END). */
static int cl_fsys_read_tail(const char *path, uint8_t *buf, size_t cap, size_t *out_len)
{
    void *handle = NULL;
    int64_t size = 0, pos = 0;
    if (!g_fsys.ready || !g_fsys.seek ||
        g_fsys.open(path, &handle, FSYS_OPEN_READ) != 0 || !handle)
        return 0;
    int ok = 0;
    if (g_fsys.seek(handle, 0, 2, &size) == 0 && size > 0) {
        int64_t start = (size > (int64_t)cap) ? (size - (int64_t)cap) : 0;
        if (g_fsys.seek(handle, start, 0, &pos) == 0 && pos == start) {
            size_t got = 0u;
            while (got < cap) {
                size_t chunk = cap - got;
                if (chunk > 8192u)
                    chunk = 8192u;
                int r = g_fsys.read(handle, buf + got, chunk);
                if (r <= 0)
                    break;
                got += (size_t)r;
            }
            if (out_len)
                *out_len = got;
            ok = got > 0u;
        }
    }
    g_fsys.close(handle);
    return ok;
}

static void cl_rebuild_choice_ptrs(void)
{
    const ClStrings *ui = cl_str_for_lang(pilot_ui_get_language());
    g_choice_ptrs[0] = ui->default_choice;
    for (size_t i = 0; i < g_file_count; ++i)
        g_choice_ptrs[i + 1u] = g_files[i].file_name;
    for (int i = 0; i < CL_SLOTS; ++i) {
        g_cl_options[i].choices = g_choice_ptrs;
        g_cl_options[i].choice_count = g_file_count + 1u;
    }
}

static int cl_find_file_index(const char *file_name)
{
    if (!file_name || !file_name[0])
        return -1;
    for (size_t i = 0; i < g_file_count; ++i)
        if (strcmp(g_files[i].file_name, file_name) == 0)
            return (int)i;
    return -1;
}

/* Scan SD folder, parse and validate each .a7look, keep only good files.
 * Preserves slot selections by file name (missing files fall back to default). */
static void cl_scan_files(int log_summary)
{
    cl_init_fsys();
    g_file_count = 0u;

    char dir[256], pat[300];
    cl_a7look_dir(dir, sizeof(dir));
    snprintf(pat, sizeof(pat), "%s/*.a7look", dir);

    size_t found_on_disk = 0u, rejected = 0u;
    if (g_fsys.find_first && g_fsys.find_next) {
        uint8_t *fi = (uint8_t *)calloc(1u, FSYS_FIND_SIZE);
        if (fi && g_fsys.find_first(pat, 0x37u, fi) == 0) {
            do {
                const char *name = NULL;
                memcpy(&name, fi + 0u, sizeof(name));
                uint8_t attr = fi[38];
                if (!name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
                    continue;
                if (attr & FSYS_ATTR_DIR)
                    continue;
                if (!cl_valid_a7look_filename(name)) {
                    ++rejected;
                    continue;
                }
                if (g_file_count >= CL_MAX_FILES) {
                    ++rejected;
                    continue;
                }
                char full[420], err[128] = {0};
                snprintf(full, sizeof(full), "%s/%s", dir, name);
                uint8_t *buf = (uint8_t *)malloc(CL_MAX_A7LOOK_SIZE + 1u);
                size_t blen = 0u;
                int ok = 0;
                if (buf) {
                    if (cl_fsys_read_file(full, buf, CL_MAX_A7LOOK_SIZE, &blen) && blen > 0u) {
                        uint8_t table[CL_TABLE_BYTES];
                        char fname[CL_FILTER_NAME_CAP];
                        if (cl_parse_a7look(buf, blen, fname, sizeof(fname), table, err, sizeof(err))) {
                            snprintf(g_files[g_file_count].file_name,
                                     sizeof(g_files[g_file_count].file_name), "%s", name);
                            snprintf(g_files[g_file_count].filter_name,
                                     sizeof(g_files[g_file_count].filter_name), "%s", fname);
                            memcpy(g_file_tables[g_file_count], table, CL_TABLE_BYTES);
                            int has_g = cl_parse_gamma_y(buf, blen, g_file_gamma[g_file_count]);
                            int has_m = cl_parse_native_mat_cc(buf, blen,
                                                               g_file_mc_coeff[g_file_count],
                                                               g_file_mc_cc[g_file_count]);
                            /* edit_native can live beyond the head window in huge files
                             * (e.g. 24 MB icon payload); re-parse from the file tail. */
                            if ((!has_g || !has_m) && g_fsys.seek) {
                                uint8_t *tail = (uint8_t *)malloc(CL_TAIL_READ + 1u);
                                size_t tlen = 0u;
                                if (tail && cl_fsys_read_tail(full, tail, CL_TAIL_READ, &tlen) && tlen > 0u) {
                                    if (!has_g || !has_m) {
                                        int tr = cl_parse_edit_native_tail(tail, tlen,
                                                                           g_file_gamma[g_file_count],
                                                                           g_file_mc_coeff[g_file_count],
                                                                           g_file_mc_cc[g_file_count]);
                                        if (!has_g && (tr & 1u))
                                            has_g = 1;
                                        if (!has_m && (tr & 2u))
                                            has_m = 1;
                                    }
                                }
                                free(tail);
                            }
                            if (cl_a7look_is_v2(buf, blen) && !(has_g && has_m)) {
                                /* A /2 residual grid without its native parameters would
                                 * render mixed stock/custom colors: reject the file. */
                                snprintf(err, sizeof(err), "v2 missing usable edit_native");
                            } else {
                                g_file_has_gamma[g_file_count] = (uint8_t)has_g;
                                g_file_has_mc[g_file_count] = (uint8_t)has_m;
                                ++g_file_count;
                                ++found_on_disk;
                                ok = 1;
                            }
                        }
                    } else {
                        snprintf(err, sizeof(err), "read failed or oversized");
                    }
                    free(buf);
                }
                if (!ok) {
                    ++rejected;
                    cl_log("CL_SKIP file=%s reason=%s", name, err[0] ? err : "oom");
                }
            } while (g_fsys.find_next(fi) == 0);
        }
        free(fi);
    }

    /* Sort entries by file_name (insertion sort, bounded small N). */
    for (size_t i = 1u; i < g_file_count; ++i) {
        ClFileEntry key = g_files[i];
        uint8_t tkey[CL_TABLE_BYTES];
        uint32_t gkey[128];
        uint8_t hgkey = g_file_has_gamma[i];
        int16_t mkey[96];
        int32_t ckey[8];
        uint8_t hmkey = g_file_has_mc[i];
        memcpy(mkey, g_file_mc_coeff[i], sizeof(mkey));
        memcpy(ckey, g_file_mc_cc[i], sizeof(ckey));
        memcpy(tkey, g_file_tables[i], CL_TABLE_BYTES);
        memcpy(gkey, g_file_gamma[i], sizeof(gkey));
        size_t j = i;
        while (j > 0u && strcmp(g_files[j - 1u].file_name, key.file_name) > 0) {
            g_files[j] = g_files[j - 1u];
            memcpy(g_file_tables[j], g_file_tables[j - 1u], CL_TABLE_BYTES);
            memcpy(g_file_gamma[j], g_file_gamma[j - 1u], sizeof(gkey));
            g_file_has_gamma[j] = g_file_has_gamma[j - 1u];
            memcpy(g_file_mc_coeff[j], g_file_mc_coeff[j - 1u], sizeof(mkey));
            memcpy(g_file_mc_cc[j], g_file_mc_cc[j - 1u], sizeof(ckey));
            g_file_has_mc[j] = g_file_has_mc[j - 1u];
            --j;
        }
        g_files[j] = key;
        memcpy(g_file_tables[j], tkey, CL_TABLE_BYTES);
        memcpy(g_file_gamma[j], gkey, sizeof(gkey));
        g_file_has_gamma[j] = hgkey;
        memcpy(g_file_mc_coeff[j], mkey, sizeof(mkey));
        memcpy(g_file_mc_cc[j], ckey, sizeof(ckey));
        g_file_has_mc[j] = hmkey;
    }

    cl_rebuild_choice_ptrs();
    for (int s = 0; s < CL_SLOTS; ++s) {
        int idx = cl_find_file_index(g_sel_names[s]);
        if (idx < 0 && g_sel_names[s][0]) {
            cl_log("CL_SLOT_FILE_MISSING slot=%d file=%s -> default", s + 1, g_sel_names[s]);
            g_sel_names[s][0] = '\0';
        }
        g_sel[s] = idx < 0 ? 0 : idx + 1;
    }
    if (log_summary)
        cl_log("CL_SCAN dir=%s valid=%zu rejected=%zu", dir, g_file_count, rejected);
}

/* --------------------------------------------------------------------------
 * Persistence (module directory slots.txt; six lines of file names)
 * -------------------------------------------------------------------------- */

static void cl_load_slots_file(void)
{
    char buf[CL_SLOTS * CL_FILE_NAME_CAP + 64u];
    const PilotFileApi *file = pm_file_api(g_api);
    memset(buf, 0, sizeof(buf));
    if (PM_FILE_HAS(file, read))
        (void)file->read(file, CL_SLOTS_FILE, buf, sizeof(buf) - 1u);
    char parsed[CL_SLOTS][CL_FILE_NAME_CAP];
    cl_parse_slots(buf, parsed);
    for (int i = 0; i < CL_SLOTS; ++i) {
        if (cl_valid_a7look_filename(parsed[i]))
            memcpy(g_sel_names[i], parsed[i], CL_FILE_NAME_CAP);
        else
            g_sel_names[i][0] = '\0';
    }
}

static void cl_save_slots_file(void)
{
    char text[CL_SLOTS * CL_FILE_NAME_CAP + 64u];
    char names[CL_SLOTS][CL_FILE_NAME_CAP];
    memcpy(names, g_sel_names, sizeof(names));
    if (!cl_serialize_slots(names, text, sizeof(text)))
        return;
    const PilotFileApi *file = pm_file_api(g_api);
    if (PM_FILE_HAS(file, write))
        (void)file->write(file, CL_SLOTS_FILE, text);
}

/* --------------------------------------------------------------------------
 * Crash-safe CP/AP runtime engine (v0.1.2, static 6-grid read-only injection).
 *
 * Root causes fixed from earlier real-machine failures:
 *  - v0.1.0 wrote tables to 0x110000 (BOOT bootstrap prefix, active/reclaimed).
 *  - v0.1.1 hook executed `strb` to code page 0xC2FB00 -> normal CPU access to a
 *    read-only code mapping caused instant Data Abort (LED 3,5 flash, no reboot).
 *  - v0.1.1 also relied on reading back a CP `strb` byte via PCIDMA (D-cache blind).
 *
 * v0.1.2 invariants:
 *  - CP hook code (at 0xC2FA80) ONLY performs `ldr`/`ldrb` loads and the exact 3
 *    original `[r5, ...]` stores.  Zero writes to any absolute memory address.
 *  - Static data (6 enable flags + 6x1215B grids) lives at 0xCFA800 (verified clean
 *    8000B rodata zero cave, UIPC-writable, CPU-readable, zero pointer refs).
 *  - Flags are set to 0 before writing/updating grids, and to target values LAST,
 *    so CP never consumes a half-written grid.  No background polling needed.
 *  - All CP reads/writes use api->cp_mem (Pilot global lock + UIPC cache maintenance).
 * -------------------------------------------------------------------------- */

static uint8_t g_win_orig[4][48];
static int     g_win_orig_saved = 0;
static int     g_gamma_ovr_installed = 0;
static uint8_t g_gt_orig[64];
static int     g_gt_orig_saved = 0;

enum { AP_W_COUNT = 9 };
static const struct {
    uint32_t off;
    uint32_t len;
    int      is_exec;
} k_ap_win[AP_W_COUNT] = {
    { CL_AP_CONV_OFF,        132u, 1 },
    { CL_AP_TITLE_OFF,         4u, 1 },
    { CL_AP_MAP_OFF,          12u, 0 },
    { CL_AP_LABEL_VA_OFF(0),   4u, 0 },
    { CL_AP_LABEL_VA_OFF(1),   4u, 0 },
    { CL_AP_LABEL_VA_OFF(2),   4u, 0 },
    { CL_AP_LABEL_VA_OFF(3),   4u, 0 },
    { CL_AP_LABEL_VA_OFF(4),   4u, 0 },
    { CL_AP_LABEL_VA_OFF(5),   4u, 0 },
};
static uint8_t g_ap_orig[AP_W_COUNT][132];

static int cl_query_prot(uint64_t va, int *prot_out)
{
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f)
        return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long lo = 0ul, hi = 0ul;
        char perms[8] = "";
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3)
            continue;
        if (va >= (uint64_t)lo && va < (uint64_t)hi) {
            int p = 0;
            if (perms[0] == 'r') p |= PROT_READ;
            if (perms[1] == 'w') p |= PROT_WRITE;
            if (perms[2] == 'x') p |= PROT_EXEC;
            *prot_out = p;
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static int cl_ap_write_window(uint64_t va, const uint8_t *expected,
                              const uint8_t *replacement, size_t len, int is_exec)
{
    const uint8_t *cur = (const uint8_t *)(uintptr_t)va;
    if (expected && memcmp(cur, expected, len) != 0)
        return 0;
    if (memcmp(cur, replacement, len) == 0)
        return 1;
    int prot0 = is_exec ? (PROT_READ | PROT_EXEC) : PROT_READ;
    if (!cl_query_prot(va, &prot0))
        prot0 = is_exec ? (PROT_READ | PROT_EXEC) : (PROT_READ | PROT_WRITE);
    int prot_all = prot0;
    if ((va >> 12) != ((va + len - 1u) >> 12)) {
        int pn = prot_all;
        if (cl_query_prot(va + len - 1u, &pn))
            prot_all |= pn;
    }
    int wr = prot_all | PROT_WRITE | (is_exec ? PROT_EXEC : 0);
    uint64_t p0 = va & ~(PM_PAGE_SIZE - 1ULL);
    uint64_t p1 = (va + len + PM_PAGE_SIZE - 1ULL) & ~(PM_PAGE_SIZE - 1ULL);
    size_t plen = (size_t)(p1 - p0);
    if (mprotect((void *)(uintptr_t)p0, plen, wr) != 0)
        return 0;
    memcpy((void *)(uintptr_t)va, replacement, len);
    if (is_exec)
        __builtin___clear_cache((char *)(uintptr_t)va, (char *)(uintptr_t)(va + len));
    (void)mprotect((void *)(uintptr_t)p0, plen, prot0);
    return memcmp((const void *)(uintptr_t)va, replacement, len) == 0;
}

static int cl_ap_write_idx(uint64_t base, int idx, const uint8_t *replacement)
{
    uint8_t cur[132];
    memcpy(cur, (const void *)(uintptr_t)(base + k_ap_win[idx].off), k_ap_win[idx].len);
    return cl_ap_write_window(base + k_ap_win[idx].off, cur, replacement,
                              k_ap_win[idx].len, k_ap_win[idx].is_exec);
}

#ifdef CL_RUNTIME_TEST
/* Host test harness supplies the mapped image base without /proc/self/maps. */
uint64_t cl_test_ap_base(void);
#endif
static uint64_t cl_find_ap_base(void)
{
#ifdef CL_RUNTIME_TEST
    return cl_test_ap_base();
#else
    return pm_find_so_base("appFw.so");
#endif
}

static const PilotCpMemService *cl_cpmem(void)
{
    return g_sdk ? g_sdk->cpmem : NULL;
}

static const PilotCpMemApi *cl_cp_api(void)
{
    const PilotCpMemService *svc = cl_cpmem();
    return (svc && svc->api) ? svc->api->cp_mem : NULL;
}

static int cl_cp_read_chunk(uint32_t va, uint8_t *buf, size_t len)
{
    const PilotCpMemApi *cp = cl_cp_api();
    size_t off = 0u;
    if (!buf && len != 0u)
        return 0;
    while (off < len) {
        size_t n = len - off;
        if (n > 256u)
            n = 256u;
        if (!PM_CP_HAS(cp, read) ||
            cp->read((uint64_t)va + off, buf + off, n) != PILOT_STATUS_OK) {
            memset(buf, 0xEE, len);
            cl_log("CL_READ_ERR va=0x%X off=%u len=%u", (unsigned)va,
                   (unsigned)off, (unsigned)len);
            return 0;
        }
        off += n;
    }
    return 1;
}

/* --------------------------------------------------------------------------
 * CP-side UIPC v4 handler presence / protocol compatibility check
 *
 * cp_mem->patch() reaches the CP only through the persistent CP flash patch:
 * a 4-byte b.w at 0x004B3B0A (receiver hook) and the handler blob at
 * 0x00C63EA4.  The current core (>= 2026-12-17 5ebbb4f) polls the status ACK
 * at 0xC64230 and probes SELF_END 0xC64250; the handler flashed before that
 * (884 B build, head 30787e28 04d008b1 00f0a2b9 00f09ab9) still ACKs at
 * 0xC64220.  With such an outdated handler the core's v4 probe never sees its
 * ACK, falls back to a v3 20-byte frame, and that old handler's v3 apply path
 * returns early on the trailing bytes WITHOUT restoring DACR/IRQs -> CP hangs
 * immediately on the first cp_mem->patch().  Verify the handler build head
 * read-only via PCIDMA and refuse to call cp->patch() unless it is the
 * protocol-compatible build.
 * -------------------------------------------------------------------------- */
#define CL_CP_UIPC_HOOK_VA    0x004B3B0Au
#define CL_CP_UIPC_HANDLER_VA 0x00C63EA4u
static const uint8_t k_cp_uipc_branch_sig[4] = { 0xB0, 0xF3, 0xCB, 0xB1 };
static const uint8_t k_cp_uipc_head_sig[8] = { 0x30, 0x78, 0x7E, 0x28,
                                               0x04, 0xD0, 0x08, 0xB1 };
/* 900-byte handler built with the new protocol (STATUS_VA 0xC64230). */
static const uint8_t k_cp_uipc_handler_sig[16] = {
    0x30, 0x78, 0x7E, 0x28, 0x04, 0xD0, 0x08, 0xB1,
    0x00, 0xF0, 0xAA, 0xB9, 0x00, 0xF0, 0xA2, 0xB9
};
/* 884-byte pre-2026-12-17 handler (STATUS_VA 0xC64220; v3 early-return bug). */
static const uint8_t k_cp_uipc_old_sig[16] = {
    0x30, 0x78, 0x7E, 0x28, 0x04, 0xD0, 0x08, 0xB1,
    0x00, 0xF0, 0xA2, 0xB9, 0x00, 0xF0, 0x9A, 0xB9
};
static int g_uipc_check_done = 0;
static int g_uipc_ok = 0;
static int g_uipc_old = 0;

static int cl_cp_uipc_verify(void)
{
    if (g_uipc_check_done)
        return g_uipc_ok;
    uint8_t h[16], b[4];
    if (!cl_cp_read_chunk(CL_CP_UIPC_HANDLER_VA, h, sizeof(h)) ||
        !cl_cp_read_chunk(CL_CP_UIPC_HOOK_VA, b, sizeof(b))) {
        /* Do not cache a transient read failure. */
        cl_log("CL_UIPC_CHK read failed handler_va=0x%X hook_va=0x%X",
               (unsigned)CL_CP_UIPC_HANDLER_VA, (unsigned)CL_CP_UIPC_HOOK_VA);
        return 0;
    }
    int shape_ok = (memcmp(h, k_cp_uipc_head_sig, sizeof(k_cp_uipc_head_sig)) == 0 &&
                    memcmp(b, k_cp_uipc_branch_sig, sizeof(b)) == 0);
    int is_old = shape_ok && memcmp(h, k_cp_uipc_old_sig, sizeof(h)) == 0;
    int is_new = shape_ok && memcmp(h, k_cp_uipc_handler_sig, sizeof(h)) == 0;
    g_uipc_check_done = 1;
    g_uipc_old = is_old ? 1 : 0;
    g_uipc_ok = (shape_ok && !is_old) ? 1 : 0;
    if (!shape_ok) {
        cl_log("CL_UIPC_MISSING handler=%02x%02x%02x%02x branch=%02x%02x%02x%02x "
               "(CP UIPC v4 patch not loaded; refusing CP writes — re-flash CP UIPC v4)",
               h[0], h[1], h[2], h[3], b[0], b[1], b[2], b[3]);
    } else if (is_old) {
        cl_log("CL_UIPC_OLD handler=%02x%02x%02x%02x branch=%02x%02x%02x%02x "
               "(CP flash handler outdated vs pilot core; refusing CP writes — re-flash CP UIPC v4)",
               h[0], h[1], h[2], h[3], b[0], b[1], b[2], b[3]);
    } else {
        cl_log("CL_UIPC_OK handler=%02x%02x%02x%02x branch=%02x%02x%02x%02x%s",
               h[0], h[1], h[2], h[3], b[0], b[1], b[2], b[3],
               is_new ? "" : " (unrecognized handler variant)");
    }
    return g_uipc_ok;
}

static int cl_cp_patch(uint32_t va, const uint8_t *expected, const uint8_t *repl, size_t len)
{
    const PilotCpMemApi *cp = cl_cp_api();
    if (!PM_CP_HAS(cp, patch))
        return 0;
    /* Never send a 0x7E UIPC message unless the CP-side handler is confirmed. */
    if (!cl_cp_uipc_verify())
        return 0;
    return cp->patch((uint64_t)va, expected, repl, len) == PILOT_STATUS_OK;
}

static int cl_cp_verify_bytes(uint32_t va, const uint8_t *want, size_t len)
{
    size_t off = 0u;
    uint8_t cur[256];
    while (off < len) {
        size_t n = (len - off < sizeof(cur)) ? (len - off) : sizeof(cur);
        if (!cl_cp_read_chunk(va + (uint32_t)off, cur, n) ||
            memcmp(cur, want + off, n) != 0)
            return 0;
        off += n;
    }
    return 1;
}

/* Idempotent confirmed write: skip when bytes already match (never rewrites live
 * code unnecessarily); on CAS status failure re-read to handle landed writes. */
static int cl_cp_patch_confirm(uint32_t va, const uint8_t *repl, size_t len)
{
    if (cl_cp_verify_bytes(va, repl, len))
        return 1;
    if (cl_cp_patch(va, NULL, repl, len))
        return 1;
    return cl_cp_verify_bytes(va, repl, len);
}

/* Step-traced first write of a dormant code cave block (helper / checker):
 * never executed at this point, so splitting into small UIPC payloads is safe
 * and gives per-write markers in trace.log. */
#define CL_CODE_WR_CHUNK 32u
static int cl_cp_write_block_traced(uint32_t va, const char *tag,
                                    const uint8_t *blk, size_t len)
{
    cl_log("CL_P %s probe va=0x%X len=%u", tag, (unsigned)va, (unsigned)len);
    if (cl_cp_verify_bytes(va, blk, len)) {
        cl_log("CL_P %s already_ok", tag);
        return 1;
    }
    size_t off = 0u;
    while (off < len) {
        size_t n = (len - off < CL_CODE_WR_CHUNK) ? (len - off) : CL_CODE_WR_CHUNK;
        cl_log("CL_P %s wr off=%u n=%u", tag, (unsigned)off, (unsigned)n);
        if (!cl_cp_patch(va + (uint32_t)off, NULL, blk + off, n)) {
            cl_log("CL_P %s wr_err off=%u", tag, (unsigned)off);
            return 0;
        }
        off += n;
    }
    cl_log("CL_P %s verify", tag);
    if (!cl_cp_verify_bytes(va, blk, len)) {
        cl_log("CL_P %s verify_err", tag);
        return 0;
    }
    cl_log("CL_P %s done", tag);
    return 1;
}

static int cl_bytes_all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (p[i])
            return 0;
    return 1;
}

/* True when every non-zero byte already equals our expected block byte:
 * matches all-zero caves, complete blocks, and partial cave writes from our own
 * interrupted attempt (unwritten remainder still zero), but never foreign code. */
static int cl_bytes_subset_of_block(const uint8_t *cur, const uint8_t *want, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (cur[i] != 0u && cur[i] != want[i])
            return 0;
    return 1;
}

static void cl_set_rid_labels(const char names[CL_SLOTS][CL_FILTER_NAME_CAP], uint32_t mask)
{
    for (int i = 0; i < CL_SLOTS; ++i) {
        uint32_t rid = CL_LABEL_RID_FIRST + (uint32_t)i;
        if (mask & (1u << i))
            (void)pilot_ui_set_rid_override(rid, names[i]);
        else
            (void)pilot_ui_set_rid_override(rid, NULL);
    }
}

static void cl_clear_rid_overrides(void)
{
    for (int i = 0; i < CL_SLOTS; ++i)
        (void)pilot_ui_set_rid_override(CL_LABEL_RID_FIRST + (uint32_t)i, NULL);
}

/* Preflight: returns 1 and fills backup buffers only if every target byte is a
 * known stock image or our own already-installed bytes. */
static const uint8_t k_fl23_dev_42b172_pre[8] = { 0x15u, 0xF6u, 0x5Eu, 0xFBu, 0x00u, 0xBFu, 0x00u, 0xBFu };
static const uint8_t k_fl23_dev_42b298_pre[8] = { 0x15u, 0xF6u, 0xCBu, 0xFAu, 0x00u, 0xBFu, 0x00u, 0xBFu };

enum { W_23D4B8 = 0, W_42B172 = 1, W_42B298 = 2, W_23D8C8 = 3 };
static const struct {
    uint32_t        va;
    size_t          len;
    const uint8_t  *before_stock;
    const uint8_t  *before_fl23_dev;
    const uint8_t  *after_new;
} k_cp_wins[4] = {
    { 0x23D4B8u, 48u, k_cl_win_23d4b8_stock48, NULL,                      k_cl_win_23d4b8_new48 },
    { 0x42B172u,  8u, k_cl_win_42b172_before,  k_fl23_dev_42b172_pre,     k_cl_win_42b172_new  },
    { 0x42B298u,  8u, k_cl_win_42b298_before,  k_fl23_dev_42b298_pre,     k_cl_win_42b298_new  },
    { 0x23D8C8u,  4u, k_cl_win_23d8c8_before,  NULL,                      k_cl_win_23d8c8_new  },
};

static int cl_preflight(void)
{
    const PilotCpMemApi *cp = cl_cp_api();
    if (!PM_CP_HAS(cp, read))
        return 0;
    if (!cl_cp_uipc_verify()) {
        cl_log("CL_CONFLICT CP UIPC v4 handler not present; no CP writes attempted");
        return 0;
    }

    /* 1) Code cave span (416B from CL_HELPER_VA): zero or our exact two blocks. */
    uint8_t code_cur[CL_CODE_SPAN];
    uint8_t code_want[CL_CODE_SPAN];
    memcpy(code_want, k_cl_helper_block, CL_HELPER_BLOCK);
    memcpy(code_want + CL_HELPER_BLOCK, k_cl_checker_block, CL_CHECKER_BLOCK);
    if (!cl_cp_read_chunk(CL_HELPER_VA, code_cur, sizeof(code_cur)))
        return 0;
    if (memcmp(code_cur, code_want, CL_CODE_SPAN) != 0 &&
        !cl_bytes_all_zero(code_cur, CL_CODE_SPAN) &&
        !cl_bytes_subset_of_block(code_cur, code_want, CL_CODE_SPAN)) {
        cl_log("CL_CONFLICT code cave 0x%X non-zero/foreign", (unsigned)CL_HELPER_VA);
        return 0;
    }

    /* 2) Data cave 7322B: zero (fresh) or valid SIX header written by us. */
    uint8_t hdr[CL_HEADER_SIZE];
    if (!cl_cp_read_chunk(CL_DATA_VA, hdr, sizeof(hdr)))
        return 0;
    int hdr_ours = 0;
    uint32_t magic = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                     ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    uint32_t ver = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                   ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    if (magic == CL_SIX_MAGIC && ver == CL_SIX_VERSION)
        hdr_ours = 1;
    if (!hdr_ours) {
        uint8_t blk[512];
        for (uint32_t off = 0u; off < CL_DATA_SPAN; off += sizeof(blk)) {
            size_t n = (CL_DATA_SPAN - off < sizeof(blk)) ? (CL_DATA_SPAN - off) : sizeof(blk);
            if (!cl_cp_read_chunk(CL_DATA_VA + off, blk, n))
                return 0;
            if (!cl_bytes_all_zero(blk, n)) {
                cl_log("CL_CONFLICT data cave 0x%X non-zero at +0x%X",
                       (unsigned)CL_DATA_VA, (unsigned)off);
                return 0;
            }
        }
    }

    /* 3) Four CP hook windows must be known pre-images or our own bytes; save originals. */
    for (int i = 0; i < 4; ++i) {
        uint8_t cur[48];
        if (!cl_cp_read_chunk(k_cp_wins[i].va, cur, k_cp_wins[i].len))
            return 0;
        int is_ours = (memcmp(cur, k_cp_wins[i].after_new, k_cp_wins[i].len) == 0);
        int ok = (memcmp(cur, k_cp_wins[i].before_stock, k_cp_wins[i].len) == 0) ||
                 is_ours ||
                 (k_cp_wins[i].before_fl23_dev &&
                  memcmp(cur, k_cp_wins[i].before_fl23_dev, k_cp_wins[i].len) == 0);
        if (!ok) {
            cl_log("CL_CONFLICT win%d va=0x%X bytes=%02x%02x%02x%02x not known pre-image",
                   i, (unsigned)k_cp_wins[i].va, cur[0], cur[1], cur[2], cur[3]);
            return 0;
        }
        /* If an unclean prior AP run left our hook in CP RAM, never record the
         * hook bytes themselves as the "original" to restore. */
        if (is_ours)
            memcpy(g_win_orig[i], k_cp_wins[i].before_stock, k_cp_wins[i].len);
        else
            memcpy(g_win_orig[i], cur, k_cp_wins[i].len);
    }
    g_win_orig_saved = 1;
    {
        int code_kind = (memcmp(code_cur, code_want, CL_CODE_SPAN) == 0) ? 2
                      : (cl_bytes_all_zero(code_cur, CL_CODE_SPAN) ? 0 : 1);
        int win_ours = 0;
        for (int i = 0; i < 4; ++i) {
            uint8_t cur[48];
            if (cl_cp_read_chunk(k_cp_wins[i].va, cur, k_cp_wins[i].len) &&
                memcmp(cur, k_cp_wins[i].after_new, k_cp_wins[i].len) == 0)
                win_ours |= (1 << i);
        }
        cl_log("CL_PF state code=%s hdr=%s win_ours=0x%X uipc=%s",
               code_kind == 2 ? "ours" : (code_kind == 1 ? "partial" : "zero"),
               hdr_ours ? "ours" : "zero", (unsigned)win_ours,
               g_uipc_ok ? "ok" : (g_uipc_old ? "OLD" : "MISSING"));
    }
    return 1;
}

static void cl_put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t cl_get_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int cl_build_curve_record(uint8_t out[576], const uint8_t *tpl, const uint32_t gamma_y[128])
{
    /* Based on jackZhou photoformat.replace_gamma_values + photofull.authored:
     * RAW edit gamma ordinates are 2x CP internal photo curve ordinates -> v/2. */
    memcpy(out, tpl, 576);
    uint32_t tpl_last = cl_get_u32_le(tpl + 128u * 4u);
    uint32_t last = gamma_y[127] >> 1;
    uint32_t endpoint = (tpl_last > last) ? tpl_last : last;
    for (int j = 0; j < 128; ++j)
        cl_put_u32_le(out + (uint32_t)j * 4u, gamma_y[j] >> 1);
    cl_put_u32_le(out + 128u * 4u, endpoint);
    cl_put_u32_le(out + 0x220u, endpoint);
    return 1;
}

/* Returns 1 only when gamma hooks/data are fully reverted and caves cleared.
 * On partial failure leaves g_gamma_ovr_installed=1 so cleanup can be retried,
 * with selector flags disabled so any still-attached call site is pass-through. */
/* Soft-disable gamma override: flags=0 with 'GCUR' marker kept. Selector code,
 * 13 table windows and CP hook windows stay untouched in RAM; gsel with flags=0
 * maps custom selectors to native ST row 0 and native selectors via 0x240832. */
static int cl_gamma_flags_off(void)
{
    if (!g_gamma_ovr_installed)
        return 1;
    uint8_t fl_off[16] = { 0 };
    fl_off[8] = 'G'; fl_off[9] = 'C'; fl_off[10] = 'U'; fl_off[11] = 'R';
    return cl_cp_patch_confirm(CL_GFLAGS_VA, fl_off, sizeof(fl_off));
}

/* k_cl_gamma_selector_block tail-branches to 0x240832 for pass-through/fallback.
 * Only the FL23 CP profile turns 0x240832 into a NOP trampoline that sets r1 to
 * the native mode table and returns (bx lr). Pure stock CP has unrelated code at
 * 0x240832, so refuse to attach gsel there (keeps resident flags=0 safe too). */
static int cl_gamma_trampoline_supported(void)
{
    uint8_t t[32];
    if (!cl_cp_read_chunk(0x240832u, t, sizeof(t)))
        return 0;
    if (t[0] != 0x00u || t[1] != 0xBFu) /* nop (0xBF00 little-endian) */
        return 0;
    for (size_t i = 16u; i + 1u < sizeof(t); i += 2u)
        if (t[i] == 0x70u && t[i + 1u] == 0x47u) /* bx lr */
            return 1;
    return 0;
}

/* Patch one movw/movt immediate pair (span <= 16 B) in a SINGLE cp_mem->patch
 * call. Previously all movw windows were patched first and movt windows later
 * via separate UIPC round-trips; between them the live gamma base pointer was
 * torn (old high16 0x0120 | new low16 0x1E80 = 0x01201E80), so any CP gamma
 * lookup during that window dereferenced garbage and crashed the camera. */
static int cl_patch_gt_ptr_pair(int movw_idx, int movt_idx)
{
    uint32_t va_w = k_cl_gt_patch_meta[movw_idx][0];
    uint32_t boff_w = k_cl_gt_patch_meta[movw_idx][1];
    size_t len_w = (size_t)k_cl_gt_patch_meta[movw_idx][2];
    uint32_t va_t = k_cl_gt_patch_meta[movt_idx][0];
    uint32_t boff_t = k_cl_gt_patch_meta[movt_idx][1];
    size_t len_t = (size_t)k_cl_gt_patch_meta[movt_idx][2];
    if (len_w != 4u || len_t != 4u || va_t <= va_w || (va_t - va_w) + 4u > 16u)
        return 0;
    size_t span = (size_t)(va_t - va_w) + 4u;
    uint8_t cur[16], want[16];
    if (!cl_cp_read_chunk(va_w, cur, span))
        return 0;
    memcpy(want, cur, span);
    memcpy(want, k_cl_gt_patch_blob + boff_w, 4u);
    memcpy(want + (va_t - va_w), k_cl_gt_patch_blob + boff_t, 4u);
    if (memcmp(cur, want, span) != 0) {
        if (!cl_cp_patch(va_w, cur, want, span) &&
            !cl_cp_verify_bytes(va_w, want, span))
            return 0;
    }
    return cl_cp_verify_bytes(va_w, want, span);
}

static int cl_install_gamma_override(uint32_t mask)
{
    if (!PM_CP_HAS(cl_cp_api(), patch) || !PM_CP_HAS(cl_cp_api(), read))
        return 0;
    cl_log("CL_P gamma_enter mask=0x%X installed=%d", (unsigned)mask, g_gamma_ovr_installed);
    if (!g_gamma_ovr_installed && !cl_gamma_trampoline_supported()) {
        cl_log("CL_GAMMA_SKIP 0x240832 is not FL23 NOP trampoline; selector not attached");
        return 0;
    }

    if (!g_gamma_ovr_installed) {
        /* Fresh preflight: code cave 64B zero or ours; 13 windows valid opcodes; data cave zero or ours. */
        uint8_t cbuf[CL_GSEL_BLOCK];
        if (!cl_cp_read_chunk(CL_GSEL_VA, cbuf, CL_GSEL_BLOCK))
            return 0;
        if (memcmp(cbuf, k_cl_gamma_selector_block, CL_GSEL_BLOCK) != 0 &&
            !cl_bytes_subset_of_block(cbuf, k_cl_gamma_selector_block, CL_GSEL_BLOCK)) {
            cl_log("CL_GAMMA_ERR code cave 0x%X occupied", (unsigned)CL_GSEL_VA);
            return 0;
        }
        uint32_t goff = 0u;
        for (int i = 0; i < 13; ++i) {
            uint32_t va = k_cl_gt_patch_meta[i][0];
            size_t len = (size_t)k_cl_gt_patch_meta[i][2];
            uint8_t cur[8];
            if (!cl_cp_read_chunk(va, cur, len))
                return 0;
            int ok;
            if (len == 4u) {
                uint32_t h1 = (uint32_t)cur[0] | ((uint32_t)cur[1] << 8);
                ok = ((h1 & 0xFBF0u) == 0xF240u) || ((h1 & 0xFBF0u) == 0xF2C0u);
            } else {
                ok = (cur[1] == 0x28u);
            }
            if (!ok) {
                cl_log("CL_GAMMA_ERR window va=0x%X bytes %02x%02x not expected insn",
                       (unsigned)va, cur[0], cur[1]);
                return 0;
            }
            /* Save originals only once (preserves true stock across multi-slot updates). */
            if (!g_gt_orig_saved)
                memcpy(g_gt_orig + goff, cur, len);
            goff += (uint32_t)len;
        }
        g_gt_orig_saved = 1;

        uint8_t flchk[16];
        if (!cl_cp_read_chunk(CL_GFLAGS_VA, flchk, 16u))
            return 0;
        int ours_marker = (flchk[8] == 'G' && flchk[9] == 'C' && flchk[10] == 'U' && flchk[11] == 'R');
        if (!ours_marker) {
            uint32_t total = (CL_CURVES_VA + 6u * 3u * 576u) - CL_GT_NEW_VA;
            uint8_t zbuf[512];
            for (uint32_t off = 0u; off < total; off += sizeof(zbuf)) {
                size_t n = (total - off < sizeof(zbuf)) ? (total - off) : sizeof(zbuf);
                if (!cl_cp_read_chunk(CL_GT_NEW_VA + off, zbuf, n))
                    return 0;
                if (!cl_bytes_all_zero(zbuf, n)) {
                    cl_log("CL_GAMMA_ERR data cave non-zero at +0x%X", (unsigned)off);
                    return 0;
                }
            }
        }
    }

    /* Read original 50-row gamma pointer table from live RAM. */
    uint8_t orig_tbl[50u * 28u];
    if (!cl_cp_read_chunk(0x1209480u, orig_tbl, sizeof(orig_tbl)))
        return 0;
    uint32_t fallback = cl_get_u32_le(orig_tbl + 24u);
    uint32_t tA = cl_get_u32_le(orig_tbl + 0u) ?: fallback;
    uint32_t tB = cl_get_u32_le(orig_tbl + 24u) ?: fallback;
    uint32_t tC = cl_get_u32_le(orig_tbl + (10u * 28u + 24u)) ?: fallback;
    if (tA < 0x100000u || tB < 0x100000u || tC < 0x100000u ||
        tA > 0x1200000u || tB > 0x1200000u || tC > 0x1200000u) {
        cl_log("CL_GAMMA_ERR implausible template pointers %X %X %X", (unsigned)tA, (unsigned)tB, (unsigned)tC);
        return 0;
    }
    uint8_t tplA[576], tplB[576], tplC[576];
    if (!cl_cp_read_chunk(tA, tplA, 576u) ||
        !cl_cp_read_chunk(tB, tplB, 576u))
        return 0;
    if (tC == tB)
        memcpy(tplC, tplB, 576u);
    else if (!cl_cp_read_chunk(tC, tplC, 576u))
        return 0;

    /* Step 1: publish flags=0 (keep marker 'GCUR' so cave is recognized as ours). */
    uint8_t fl_off[16], fl_on[16];
    memset(fl_off, 0, sizeof(fl_off));
    fl_off[8] = 'G'; fl_off[9] = 'C'; fl_off[10] = 'U'; fl_off[11] = 'R';
    memcpy(fl_on, fl_off, 16u);
    for (int i = 0; i < CL_SLOTS; ++i)
        fl_on[i] = (mask & (1u << i)) ? 1u : 0u;
    if (!cl_cp_patch_confirm(CL_GFLAGS_VA, fl_off, sizeof(fl_off))) {
        cl_log("CL_GAMMA_ERR could not write flags=0");
        goto fail;
    }

    /* Step 2: gamma selector code (64B block). Verified write; skipped when equal. */
    cl_log("CL_P gamma_selector va=0x%X", (unsigned)CL_GSEL_VA);
    uint8_t cw[CL_GSEL_BLOCK];
    memset(cw, 0, sizeof(cw));
    memcpy(cw, k_cl_gamma_selector_block, sizeof(k_cl_gamma_selector_block));
    if (!cl_cp_patch_confirm(CL_GSEL_VA, cw, sizeof(cw))) {
        cl_log("CL_GAMMA_ERR selector code write failed");
        goto fail;
    }
    /* Selector code is complete & verified from here; keep resident and track it. */
    g_gamma_ovr_installed = 1;

    /* Step 3: write 3 curve records per slot and build custom 62-row table. */
    uint8_t gt[CL_GT_SIZE];
    memcpy(gt, orig_tbl, sizeof(orig_tbl)); /* rows 0..49 exact copy */
    uint32_t gpos[14];
    for (int col = 0; col < 7; ++col)
        gpos[col] = cl_get_u32_le(orig_tbl + col * 4u) ?: fallback;
    for (int col = 0; col < 7; ++col)
        gpos[7 + col] = cl_get_u32_le(orig_tbl + (10u * 28u + col * 4u)) ?: fallback;

    for (int i = 0; i < CL_SLOTS; ++i) {
        int fi = -1;
        pthread_mutex_lock(&g_lock);
        int sel = g_sel[i];
        pthread_mutex_unlock(&g_lock);
        if (sel > 0 && (size_t)sel <= g_file_count && g_file_has_gamma[sel - 1])
            fi = sel - 1;
        /* Only enable flags for slots that actually have gamma_y data and are in mask. */
        if (fi < 0)
            fl_on[i] = 0u;

        uint32_t base_va = CL_CURVES_VA + (uint32_t)i * 3u * 576u;
        const uint8_t *tpls[3] = { tplA, tplB, tplC };
        for (int t = 0; t < 3; ++t) {
            uint8_t rec[576];
            if (fi >= 0)
                cl_build_curve_record(rec, tpls[t], g_file_gamma[fi]);
            else
                memcpy(rec, tpls[t], 576u);
            uint32_t rva = base_va + (uint32_t)t * 576u;
            uint8_t rcur[576];
            if (!cl_cp_read_chunk(rva, rcur, sizeof(rcur)))
                goto fail;
            if (memcmp(rcur, rec, sizeof(rec)) != 0 &&
                !cl_cp_patch(rva, rcur, rec, sizeof(rec))) {
                cl_log("CL_GAMMA_ERR curve write failed slot=%d t=%d", i + 1, t);
                goto fail;
            }
        }
        /* Fill two pointer rows (row 50+2i from row0 domain, row 51+2i from row10 domain). */
        for (int dom = 0; dom < 2; ++dom) {
            uint32_t row_id = (uint32_t)(50 + 2 * i + dom);
            uint8_t *rowp = gt + row_id * 28u;
            for (int col = 0; col < 7; ++col) {
                uint32_t op = gpos[dom * 7 + col];
                uint32_t dst;
                if (op == tA) dst = base_va + 0u;
                else if (op == tC) dst = base_va + 2u * 576u;
                else dst = base_va + 1u * 576u; /* tB and any other template fallback */
                cl_put_u32_le(rowp + col * 4u, dst);
            }
        }
    }

    /* Write custom gamma table (1736B) in 256B chunks. */
    for (uint32_t off = 0u; off < CL_GT_SIZE; off += 256u) {
        size_t n = (CL_GT_SIZE - off < 256u) ? (CL_GT_SIZE - off) : 256u;
        uint8_t cur[256];
        if (!cl_cp_read_chunk(CL_GT_NEW_VA + off, cur, n))
            goto fail;
        if (memcmp(cur, gt + off, n) != 0 && !cl_cp_patch(CL_GT_NEW_VA + off, cur, gt + off, n)) {
            cl_log("CL_GAMMA_ERR gamma table write failed");
            goto fail;
        }
    }

    /* Write MODE_VA 48B (6 pairs of row IDs). */
    uint8_t modebuf[48];
    for (int i = 0; i < 6; ++i) {
        cl_put_u32_le(modebuf + i * 8u, (uint32_t)(50 + 2 * i));
        cl_put_u32_le(modebuf + i * 8u + 4u, (uint32_t)(51 + 2 * i));
    }
    if (!cl_cp_patch_confirm(CL_MODE_VA, modebuf, sizeof(modebuf))) {
        cl_log("CL_GAMMA_ERR mode table write failed");
        goto fail;
    }

    /* Patch the 13 table-base and bound windows BEFORE enabling flags.
     * movw+movt pairs are written atomically per pair in one patch call so the
     * live gamma base pointer is never torn across UIPC round-trips. */
    for (int i = 0; i < 5; ++i) {
        cl_log("CL_P gamma_pair i=%d va=0x%X", i, (unsigned)k_cl_gt_patch_meta[i][0]);
        if (!cl_patch_gt_ptr_pair(i, i + 5)) {
            cl_log("CL_GAMMA_ERR patch ptr pair %d failed", i);
            goto fail;
        }
    }
    for (int i = 10; i < 13; ++i) {
        uint32_t va = k_cl_gt_patch_meta[i][0];
        uint32_t boff = k_cl_gt_patch_meta[i][1];
        size_t len = (size_t)k_cl_gt_patch_meta[i][2];
        if (!cl_cp_patch_confirm(va, k_cl_gt_patch_blob + boff, len)) {
            cl_log("CL_GAMMA_ERR patch bound window %d failed va=0x%X", i, (unsigned)va);
            goto fail;
        }
    }

    /* Publish active flags LAST. */
    cl_log("CL_P gamma_flags va=0x%X", (unsigned)CL_GFLAGS_VA);
    if (!cl_cp_patch_confirm(CL_GFLAGS_VA, fl_on, sizeof(fl_on))) {
        cl_log("CL_GAMMA_ERR active flags publish failed");
        goto fail;
    }
    cl_log("CL_GAMMA_OVR_OK mask=0x%02X table=0x%X curves=0x%X", (unsigned)mask,
           (unsigned)CL_GT_NEW_VA, (unsigned)CL_CURVES_VA);
    return 1;

fail:
    /* Keep code resident; flags=0 makes selector pass through natively. */
    if (g_gamma_ovr_installed)
        (void)cl_gamma_flags_off();
    return 0;
}


/* --------------------------------------------------------------------------
 * v0.4.0 native Matrix + Chroma (CC1) override via native builders
 * Layout in RAM:
 *   CL_MC_FLAGS_VA : 16B flags (bytes 0..5, 'MCUR' marker at +8)
 *   CL_MC_SLOTS_VA : 6 slots * 912B (432 int16 matrix deltas + 24 int16 chroma deltas)
 *   CL_MC_DIAG_VA  : 64B CP wrapper diagnostic counters (cleaned by wrappers)
 * CP wrappers only ADD deltas to native builder outputs and never write static
 * config memory. Updates clear flags first, write slot deltas, publish flags last.
 * -------------------------------------------------------------------------- */

static int     g_mc_installed = 0;
static int     g_refresh_installed = 0;
static uint32_t g_refresh_token = 0x10000u;
static int     g_mc_stage = 2;
static int     g_table_grid = 1;
static uint8_t g_mc_orig[3][8];
static int     g_mc_orig_saved = 0;

static void cl_put_i16_le(uint8_t *p, int32_t v)
{
    uint16_t u = (uint16_t)(int16_t)v;
    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)(u >> 8);
}

static int16_t cl_get_i16_le(const uint8_t *p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void mc_win_info(int idx, uint32_t *va, size_t *len,
                        const uint8_t **before, const uint8_t **after)
{
    if (idx == 0) {
        *va = CL_MC_MAT_WIN_VA; *len = 4u;
        *before = k_cl_mc_mat_before4; *after = k_cl_mc_mat_new4;
    } else if (idx == 1) {
        *va = CL_MC_PRIM_WIN_VA; *len = 4u;
        *before = k_cl_mc_prim_before4; *after = k_cl_mc_prim_new4;
    } else {
        *va = CL_MC_SEC_WIN_VA; *len = 4u;
        *before = k_cl_mc_sec_before4; *after = k_cl_mc_sec_new4;
    }
}

static int cl_mc_patch_bytes(uint32_t va, const uint8_t *data, size_t len)
{
    uint8_t cur[256];
    for (size_t off = 0u; off < len; off += sizeof(cur)) {
        size_t n = (len - off < sizeof(cur)) ? (len - off) : sizeof(cur);
        if (!cl_cp_read_chunk(va + (uint32_t)off, cur, n))
            return 0;
        if (memcmp(cur, data + off, n) != 0) {
            if (!cl_cp_patch(va + (uint32_t)off, cur, data + off, n))
                return 0;
        }
    }
    return 1;
}

/* Once installed, refresh hook/stub stay resident in RAM until reboot; no
 * runtime detach or code-cave wipe is performed. */
static int cl_install_refresh_trigger_once(void)
{
    if (g_refresh_installed) {
        uint8_t cc4[4];
        if (!cl_cp_read_chunk(CL_REFRESH_CALL_VA, cc4, sizeof(cc4)))
            return 0;
        if (memcmp(cc4, k_cl_refresh_call_new4, 4u) == 0)
            return 1;
        /* Call site reverted (e.g. CP warm reload): re-run idempotent install. */
        g_refresh_installed = 0;
    }
    if (!PM_CP_HAS(cl_cp_api(), patch) || !PM_CP_HAS(cl_cp_api(), read))
        return 0;
    uint8_t cb[64];
    if (!cl_cp_read_chunk(CL_REFRESH_STUB_VA, cb, sizeof(cb)))
        return 0;
    if (memcmp(cb, k_cl_refresh_stub_block, sizeof(cb)) != 0 && !cl_bytes_all_zero(cb, sizeof(cb))) {
        cl_log("CL_REFRESH_ERR stub cave occupied");
        return 0;
    }
    uint8_t callcur[4];
    if (!cl_cp_read_chunk(CL_REFRESH_CALL_VA, callcur, sizeof(callcur)))
        return 0;
    if (memcmp(callcur, k_cl_refresh_call_before4, 4u) != 0 &&
        memcmp(callcur, k_cl_refresh_call_new4, 4u) != 0) {
        cl_log("CL_REFRESH_ERR call site pre-image mismatch");
        return 0;
    }
    cl_log("CL_P refresh_stub va=0x%X", (unsigned)CL_REFRESH_STUB_VA);
    if (!cl_cp_patch_confirm(CL_REFRESH_STUB_VA, k_cl_refresh_stub_block, sizeof(cb))) {
        cl_log("CL_REFRESH_ERR stub code write failed");
        return 0;
    }
    /* Call site patched LAST and only after stub code is verified in RAM. */
    cl_log("CL_P refresh_call va=0x%X", (unsigned)CL_REFRESH_CALL_VA);
    if (!cl_cp_patch_confirm(CL_REFRESH_CALL_VA, k_cl_refresh_call_new4, 4u)) {
        cl_log("CL_REFRESH_ERR call patch failed (stub left unreferenced)");
        return 0;
    }
    g_refresh_installed = 1;
    cl_log("CL_STEP refresh_trigger_ok stub=0x%X call=0x%X",
           (unsigned)CL_REFRESH_STUB_VA, (unsigned)CL_REFRESH_CALL_VA);
    return 1;
}

static void cl_queue_lut_refresh(void)
{
    if (!g_refresh_installed)
        return;
    g_refresh_token++;
    if (g_refresh_token == 0u || g_refresh_token < 0x10000u)
        g_refresh_token = 0x10001u;
    uint8_t t[4] = { (uint8_t)g_refresh_token, (uint8_t)(g_refresh_token >> 8),
                     (uint8_t)(g_refresh_token >> 16), (uint8_t)(g_refresh_token >> 24) };
    uint8_t cur[4];
    if (!cl_cp_read_chunk(CL_REFRESH_TOKEN_VA, cur, 4u)) {
        cl_log("CL_REFRESH_WARN token read failed");
        return;
    }
    if (memcmp(cur, t, 4u) != 0 && !cl_cp_patch(CL_REFRESH_TOKEN_VA, cur, t, 4u))
        cl_log("CL_REFRESH_WARN token write failed");
}

/* Pass-through via MC flags=0 ('MCUR' marker kept); hooks and code cave stay resident. */
static int cl_mc_flags_off(void)
{
    if (!g_mc_installed)
        return 1;
    uint8_t fl_off[16] = { 0 };
    fl_off[8] = 'M'; fl_off[9] = 'C'; fl_off[10] = 'U'; fl_off[11] = 'R';
    return cl_mc_patch_bytes(CL_MC_FLAGS_VA, fl_off, sizeof(fl_off));
}

static int cl_mc_compute_slot_block(const int16_t coeff[96], const int32_t cc[8],
                                    const int16_t base_mat[288], const int16_t base_chr[24],
                                    uint8_t blk[CL_MC_SLOT_BYTES])
{
    memset(blk, 0, CL_MC_SLOT_BYTES);
    /* Matrix: 16 selectors x 3 planes x 9 int16 (plane-major per selector, 54B per selector). */
    /* Full 16-selector matrix delta: selector r1 at 0x750366 loops 0..15 (0x7507B4..0x7507B8). */
    for (int s = 0; s < 16; ++s) {
        for (int p = 0; p < 3; ++p) {
            int32_t d[6];
            for (int k = 0; k < 6; ++k)
                d[k] = (int32_t)coeff[s * 6 + k] - (int32_t)base_mat[p * 96 + s * 6 + k];
            int32_t e[9] = {
                d[0] + d[1], -d[0], -d[1],
                -d[2], d[2] + d[3], -d[3],
                -d[4], -d[5], d[4] + d[5]
            };
            for (int j = 0; j < 9; ++j) {
                if (e[j] < -32768 || e[j] > 32767)
                    return 0;
                cl_put_i16_le(blk + (s * 54 + p * 18 + j * 2), e[j]);
            }
        }
    }
    /* Chroma: target 8 values from CC1 per authored(); delta vs expanded baseline planes. */
    int32_t ch[8] = { cc[1], cc[2], cc[3], cc[0], cc[5] >> 1, cc[6] >> 1, cc[7] >> 1, cc[4] >> 1 };
    for (int j = 4; j < 8; ++j)
        if (ch[j] < 0 || ch[j] > 1023)
            return 0;
    for (int p = 0; p < 3; ++p) {
        for (int j = 0; j < 8; ++j) {
            int32_t v = ch[j] - (int32_t)base_chr[p * 8 + j];
            if (v < -32768 || v > 32767)
                return 0;
            cl_put_i16_le(blk + CL_MC_CHR_OFF + (p * 8 + j) * 2, v);
        }
    }
    return 1;
}

static int cl_install_matrix_chroma(uint32_t mask, const int sel[CL_SLOTS], int mc_stage)
{
    if (!PM_CP_HAS(cl_cp_api(), patch) || !PM_CP_HAS(cl_cp_api(), read))
        return 0;

    uint8_t fl_off[16] = { 0 };
    fl_off[8] = 'M'; fl_off[9] = 'C'; fl_off[10] = 'U'; fl_off[11] = 'R';

    if (!g_mc_installed) {
        /* Fresh preflight: code cave, 3 hook windows, data caves. */
        uint8_t cc[CL_MC_CODE_SPAN];
        if (!cl_cp_read_chunk(CL_MC_CODE_VA, cc, sizeof(cc)))
            return 0;
        if (memcmp(cc, k_cl_mc_code_block, sizeof(cc)) != 0 &&
            !cl_bytes_subset_of_block(cc, k_cl_mc_code_block, sizeof(cc))) {
            cl_log("CL_MC_SKIP code cave occupied");
            return 0;
        }
        for (int i = 0; i < 3; ++i) {
            uint32_t va; size_t len; const uint8_t *before, *after;
            mc_win_info(i, &va, &len, &before, &after);
            uint8_t cur[8];
            if (!cl_cp_read_chunk(va, cur, len))
                return 0;
            if (memcmp(cur, before, len) != 0 && memcmp(cur, after, len) != 0) {
                cl_log("CL_MC_SKIP win %d va=0x%X pre-image mismatch (%02x%02x%02x%02x)",
                       i, (unsigned)va, cur[0], cur[1], cur[2], cur[3]);
                return 0;
            }
            if (memcmp(cur, before, len) == 0 || !g_mc_orig_saved)
                memcpy(g_mc_orig[i], before, len);
        }
        g_mc_orig_saved = 1;
        /* Data flags/slot cave must be zero or marked ours. */
        uint8_t fchk[16];
        if (!cl_cp_read_chunk(CL_MC_FLAGS_VA, fchk, sizeof(fchk)))
            return 0;
        int marked = (fchk[8] == 'M' && fchk[9] == 'C' && fchk[10] == 'U' && fchk[11] == 'R');
        if (!marked) {
            uint8_t zb[256];
            for (uint32_t off = 0u; off < CL_SLOTS * CL_MC_SLOT_BYTES; off += sizeof(zb)) {
                size_t n = (CL_SLOTS * CL_MC_SLOT_BYTES - off < sizeof(zb))
                           ? (CL_SLOTS * CL_MC_SLOT_BYTES - off) : sizeof(zb);
                if (!cl_cp_read_chunk(CL_MC_SLOTS_VA + off, zb, n))
                    return 0;
                if (!cl_bytes_all_zero(zb, n)) {
                    cl_log("CL_MC_SKIP slots data cave non-zero at +0x%X", (unsigned)off);
                    return 0;
                }
            }
            if (!cl_bytes_all_zero(fchk, sizeof(fchk))) {
                cl_log("CL_MC_SKIP flags cave non-zero");
                return 0;
            }
        }

        if (!cl_mc_patch_bytes(CL_MC_FLAGS_VA, fl_off, sizeof(fl_off))) {
            cl_log("CL_MC_ERR initial flags write failed");
            goto fail;
        }
        uint8_t zero_blk[CL_MC_SLOT_BYTES];
        memset(zero_blk, 0, sizeof(zero_blk));
        for (int i = 0; i < CL_SLOTS; ++i) {
            if (!cl_mc_patch_bytes(CL_MC_SLOTS_VA + (uint32_t)i * CL_MC_SLOT_BYTES,
                                   zero_blk, sizeof(zero_blk))) {
                cl_log("CL_MC_ERR initial slot data write failed");
                goto fail;
            }
        }
    }

    /* Idempotent code ensure (writes 0 bytes when cave already matches our code;
     * re-writes missing blocks after an interrupted attempt or CP flash reload). */
    cl_log("CL_P mc_code va=0x%X", (unsigned)CL_MC_CODE_VA);
    if (!cl_mc_patch_bytes(CL_MC_CODE_VA, k_cl_mc_code_block, CL_MC_CODE_SPAN)) {
        cl_log("CL_MC_ERR code block write failed");
        goto fail;
    }

    /* Read live native baseline slots for color_parameter = 0. */
    uint8_t b1[4];
    if (!cl_cp_read_chunk(0x17960B0u + 0x196u, b1, 1u))
        goto fail;
    uint32_t ms = b1[0];
    if (!cl_cp_read_chunk(0x1793BB0u + 0x1200u, b1, 1u))
        goto fail;
    uint32_t cs = b1[0];
    if (ms >= 32u || cs > 39u) {
        cl_log("CL_MC_WARN baseline slots out of range ms=%u cs=%u", (unsigned)ms, (unsigned)cs);
        goto fail;
    }
    uint8_t mat_raw[576], chr_raw[64];
    if (!cl_cp_read_chunk(0x17960B0u + 0x1e0u + ms * 768u, mat_raw, sizeof(mat_raw)) ||
        !cl_cp_read_chunk(0x1793BB0u + 0x1250u + cs * 64u, chr_raw, sizeof(chr_raw)))
        goto fail;
    int16_t base_mat[288], base_chr[24], hbase[8];
    for (int k = 0; k < 288; ++k)
        base_mat[k] = cl_get_i16_le(mat_raw + k * 2);
    for (int j = 0; j < 8; ++j) {
        hbase[j] = cl_get_i16_le(chr_raw + j * 2);
        base_chr[j] = hbase[j];
        base_chr[8 + j] = (int16_t)(hbase[j] + cl_get_i16_le(chr_raw + (8 + j) * 2));
        base_chr[16 + j] = (int16_t)(hbase[j] + cl_get_i16_le(chr_raw + (16 + j) * 2));
    }

    /* 1) Publish flags=0 so CP stops applying deltas before data changes. */
    uint8_t fl_on[16];
    memcpy(fl_on, fl_off, 16u);
    if (!cl_mc_patch_bytes(CL_MC_FLAGS_VA, fl_off, sizeof(fl_off))) {
        cl_log("CL_MC_ERR pre-update flags clear failed");
        goto fail;
    }

    /* 2) Build and write per-slot delta blocks. */
    uint32_t mc_mask = 0u;
    for (int i = 0; i < CL_SLOTS; ++i) {
        int fi = -1;
        if (mask & (1u << i)) {
            int s = sel[i];
            if (s > 0 && (size_t)s <= g_file_count && g_file_has_mc[s - 1])
                fi = s - 1;
        }
        uint8_t blk[CL_MC_SLOT_BYTES];
        int ok_block = 0;
        if (fi >= 0)
            ok_block = cl_mc_compute_slot_block(g_file_mc_coeff[fi], g_file_mc_cc[fi],
                                                base_mat, base_chr, blk);
        if (!ok_block)
            memset(blk, 0, sizeof(blk));
        else {
            fl_on[i] = 1u;
            mc_mask |= (1u << i);
        }
        uint32_t va = CL_MC_SLOTS_VA + (uint32_t)i * CL_MC_SLOT_BYTES;
        if (!cl_mc_patch_bytes(va, blk, sizeof(blk))) {
            cl_log("CL_MC_ERR slot delta write failed slot=%d", i + 1);
            goto fail;
        }
    }

    if (mc_stage == 1) {
        memset(fl_on, 0, 6u); /* pure pass-through hooks test: flags stay 0 */
        fl_on[8] = 'M'; fl_on[9] = 'C'; fl_on[10] = 'U'; fl_on[11] = 'R';
        mc_mask = 0u;
    }
    /* Ensure all 3 hook windows point to MC code (0 patches when already attached;
     * re-attaches after CP flash reload). Attach primary, secondary, matrix last. */
    int att[3] = { 1, 2, 0 };
    for (int k = 0; k < 3; ++k) {
        int idx = att[k];
        uint32_t va; size_t len; const uint8_t *before, *after;
        mc_win_info(idx, &va, &len, &before, &after);
        cl_log("CL_P mc_hook idx=%d va=0x%X", idx, (unsigned)va);
        if (!cl_cp_patch_confirm(va, after, len)) {
            cl_log("CL_MC_ERR hook window ensure failed idx=%d (flags stay 0)", idx);
            goto fail;
        }
    }
    g_mc_installed = 1;
    cl_log("CL_MC_STEP slots_written mask=0x%X next_flags=0x%X hooks=ok", (unsigned)mask, (unsigned)mc_mask);
    /* 3) Publish enable flags last. */
    if (!cl_mc_patch_bytes(CL_MC_FLAGS_VA, fl_on, sizeof(fl_on))) {
        cl_log("CL_MC_ERR flags publish failed");
        goto fail;
    }
    cl_log("CL_MC_OK table_mask=0x%02X mc_mask=0x%02X ms=%u cs=%u",
           (unsigned)mask, (unsigned)mc_mask, (unsigned)ms, (unsigned)cs);
    return 1;

fail:
    /* Never detach hooks or zero caves: flags=0 makes all wrappers pass-through. */
    (void)cl_mc_patch_bytes(CL_MC_FLAGS_VA, fl_off, sizeof(fl_off));
    return 0;
}

static int cl_restore_ap(uint64_t ap_base)
{
    if (!g_ap_owned)
        return 1;
    if (!ap_base)
        return 0;
    int ok = 1;
    for (int i = AP_W_COUNT - 1; i >= 0; --i) {
        if (!cl_ap_write_idx(ap_base, i, g_ap_orig[i]))
            ok = 0;
    }
    if (ok) {
        g_ap_owned = 0;
        cl_log("CL_AP_RESTORE done");
    } else {
        cl_log("CL_AP_RESTORE_WARN partial failure; g_ap_owned kept for retry");
    }
    return ok;
}

static int cl_header_magic_off(void)
{
    static const uint8_t z4[4] = { 0, 0, 0, 0 };
    if (!g_cp_code_owned)
        return 1;
    /* With SIX magic=0 checker returns pass and helper runs native path. */
    return cl_cp_patch_confirm(CL_DATA_VA, z4, sizeof(z4));
}

/* Replaces destructive uninstall at runtime: CP hook windows and code caves
 * stay installed in RAM until reboot (or card-pull on next boot). Disabling is
 * pure data-plane pass-through: header magic=0, gamma flags=0, MC flags=0 and
 * AP windows restored to g_ap_orig. Never fails on an un-revertible hook window
 * because it never rewrites hook windows at all. */
static int cl_soft_disable_runtime(uint64_t ap_base)
{
    int ok_h = cl_header_magic_off();
    int ok_g = cl_gamma_flags_off();
    int ok_mc = cl_mc_flags_off();
    int ok_ap = cl_restore_ap(ap_base);
    cl_clear_rid_overrides();
    g_installed = 0;
    g_applied_mask = 0u;
    cl_log("CL_SOFT_DISABLE ok=%d magic=%d g=%d mc=%d ap=%d (CP hooks stay resident)",
           (ok_h && ok_g && ok_mc && ok_ap) ? 1 : 0, ok_h, ok_g, ok_mc, ok_ap);
    return ok_h && ok_g && ok_mc && ok_ap;
}

/* Called ONLY when CP RAM was actually reloaded from flash (warm restart):
 * CP hooks/caves are already flash stock, so no CP writes are needed at all;
 * restore AP and reset our in-memory ownership flags for a clean fresh install. */
static void cl_reset_after_cp_reload(uint64_t ap_base)
{
    (void)cl_restore_ap(ap_base);
    g_cp_code_owned = 0;
    g_win_orig_saved = 0;
    g_gamma_ovr_installed = 0;
    g_gt_orig_saved = 0;
    g_mc_installed = 0;
    g_mc_orig_saved = 0;
    g_refresh_installed = 0;
    g_installed = 0;
    g_applied_mask = 0u;
    cl_clear_rid_overrides();
    cl_log("CL_CP_RELOAD_RESET sw flags cleared; CP RAM already flash stock");
}

typedef struct {
    int stage;
    int mc_stage;
    int table_grid;
} ClRuntimeConfig;
static const PilotConfigInt k_cl_config_fields[] = {
    PILOT_CONFIG_INT(ClRuntimeConfig, stage, 2, 0, 2),
    PILOT_CONFIG_INT(ClRuntimeConfig, mc_stage, 2, 0, 2),
    PILOT_CONFIG_INT(ClRuntimeConfig, table_grid, 1, 0, 1),
};
static const PilotConfigSchema k_cl_config_schema =
    PILOT_CONFIG_SCHEMA(ClRuntimeConfig, k_cl_config_fields, PILOT_CONFIG_TEXT_CAPACITY);

typedef struct { int attempts; } ClGuardConfig;
static const PilotConfigInt k_cl_guard_fields[] = {
    PILOT_CONFIG_INT(ClGuardConfig, attempts, 0, 0, 99),
};
static const PilotConfigSchema k_cl_guard_schema =
    PILOT_CONFIG_SCHEMA(ClGuardConfig, k_cl_guard_fields, PILOT_CONFIG_TEXT_CAPACITY);

static void cl_load_config_and_guard(void)
{
    static const char k_default_cfg[] =
        "stage=2\nmc_stage=2\n# stage: 0=pass-through 1=grid-only 2=full; mc_stage: 0=off 1=pass-through 2=full\n";
    ClRuntimeConfig cfg = { 2, 2, 1 };
    PilotStatus rc = (g_sdk && g_sdk->config)
        ? g_sdk->config->load(g_sdk->config, CL_CONFIG_FILE, &cfg, &k_cl_config_schema)
        : PILOT_STATUS_UNSUPPORTED;
    if (rc == PILOT_STATUS_NOT_FOUND) {
        /* Create defaults only when the file is genuinely absent. */
        (void)pm_config_write(g_api, CL_CONFIG_FILE, k_default_cfg, sizeof(k_default_cfg));
    } else if (rc != PILOT_STATUS_OK) {
        cl_log("CL_CONFIG read rc=%d; using built-in defaults (existing file not overwritten)",
               (int)rc);
    }
    g_stage = cfg.stage;
    g_mc_stage = cfg.mc_stage;
    g_table_grid = cfg.table_grid;
    cl_log("CL_CONFIG stage=%d mc_stage=%d table_grid=%d", g_stage, g_mc_stage, g_table_grid);

    ClGuardConfig guard = { 0 };
    PilotStatus grc = (g_sdk && g_sdk->config)
        ? g_sdk->config->load(g_sdk->config, CL_GUARD_FILE, &guard, &k_cl_guard_schema)
        : PILOT_STATUS_UNSUPPORTED;
    if (grc == PILOT_STATUS_OK || grc == PILOT_STATUS_NOT_FOUND ||
        grc == PILOT_STATUS_UNSUPPORTED) {
        g_guard_attempts = guard.attempts;
    } else {
        /* Corrupt (truncated/unterminated) or unreadable guard state: fail safe
         * and do not auto-patch CP on this boot rather than assuming attempts=0. */
        g_guard_attempts = 1;
        cl_log("CL_GUARD read rc=%d -> fail-safe lockout", (int)grc);
    }

    /* Circuit breaker: if last patched run did not survive 45 s, never auto-apply
     * on this boot.  User explicitly changing a slot in the menu clears it. */
    if (g_guard_attempts >= 1) {
        g_guard_lockout = 1;
        cl_log("CL_GUARD_LOCKOUT attempts=%d: previous patched run restarted <45s; safe stock this boot",
               g_guard_attempts);
    }
}

static void cl_write_guard_attempts(int n)
{
    ClGuardConfig guard = { n };
    if (g_sdk && g_sdk->config)
        (void)g_sdk->config->save(g_sdk->config, CL_GUARD_FILE, &guard, &k_cl_guard_schema);
}

static void cl_save_runtime_config(void)
{
    char text[192];
    int n = snprintf(text, sizeof(text),
                     "stage=%d\nmc_stage=%d\ntable_grid=%d\n"
                     "# stage: 0=pass-through 1=grid-only 2=full; mc_stage: 0=off 1=pass-through 2=full\n",
                     g_stage, g_mc_stage, g_table_grid);
    if (n > 0 && (size_t)n < sizeof(text))
        (void)pm_config_write(g_api, CL_CONFIG_FILE, text, (size_t)n + 1u);
}

struct cl_snap {
    int sel[CL_SLOTS];
};


static void cl_set_cp_status(int st, const char *note)
{
    pthread_mutex_lock(&g_lock);
    g_cp_status = st;
    if (note)
        snprintf(g_status_note, sizeof(g_status_note), "%s", note);
    pthread_mutex_unlock(&g_lock);
}

static void cl_soft_fail_sync(uint64_t ap_base, const char *note, int st)
{
    int clean = cl_soft_disable_runtime(ap_base);
    cl_set_cp_status(clean ? st : PILOT_STATUS_IO, clean ? note : "pass-through write error");
}

static void cl_do_sync(struct cl_snap snap)
{
    pthread_mutex_lock(&g_apply_lock);

    uint32_t mask = 0u;
    for (int i = 0; i < CL_SLOTS; ++i)
        if (snap.sel[i] > 0)
            mask |= (1u << i);

    cl_log("CL_SYNC_BEGIN mask=0x%02X stage=%d mc_stage=%d lockout=%d",
           (unsigned)mask, g_stage, g_mc_stage, g_guard_lockout);

    uint64_t ap_base = cl_find_ap_base();
    if (!ap_base) {
        cl_log("CL_ERR appFw.so base not found");
        cl_set_cp_status(PILOT_STATUS_NOT_FOUND, "appFw.so not found");
        pthread_mutex_unlock(&g_apply_lock);
        return;
    }

    /* Guard lockout ("safe mode") or stage=0 or all-default: soft pass-through.
     * When nothing has been installed this boot this touches zero CP/AP bytes. */
    if (g_guard_lockout || g_stage == 0 || mask == 0u) {
        int clean = cl_soft_disable_runtime(ap_base);
        const char *msg = clean
            ? (g_guard_lockout ? "guard lockout (pass-through; edit stage to clear)"
               : (g_stage == 0 ? "stage=0 pass-through" : "all default (pass-through)"))
            : "pass-through partial (will retry on next sync)";
        cl_set_cp_status(clean ? 0 : PILOT_STATUS_IO, msg);
        pthread_mutex_unlock(&g_apply_lock);
        return;
    }

    if (!PM_CP_HAS(cl_cp_api(), patch) || !PM_CP_HAS(cl_cp_api(), read)) {
        cl_log("CL_ERR cp_mem service missing");
        cl_set_cp_status(PILOT_STATUS_UNSUPPORTED, "cp_mem service missing");
        pthread_mutex_unlock(&g_apply_lock);
        return;
    }

    /* Check whether resident main hook + helper code are intact in RAM. */
    int resident_ok = 0;
    if (g_cp_code_owned) {
        uint8_t mh[4], hh[16];
        if (!cl_cp_read_chunk(k_cp_wins[W_23D4B8].va, mh, sizeof(mh)) ||
            !cl_cp_read_chunk(CL_HELPER_VA, hh, sizeof(hh))) {
            cl_log("CL_SYNC_DEFER CP read failed during hook check; keeping current state");
            cl_set_cp_status(PILOT_STATUS_IO, "CP read error (deferred)");
            pthread_mutex_unlock(&g_apply_lock);
            return;
        }
        resident_ok = (memcmp(mh, k_cp_wins[W_23D4B8].after_new, sizeof(mh)) == 0 &&
                       memcmp(hh, k_cl_helper_block, sizeof(hh)) == 0);
    }

    if (!resident_ok) {
        int brand_new = !g_cp_code_owned;
        if (brand_new) {
                /* First-ever touch: strict pre-image & all-zero cave verification. */
            if (!cl_preflight()) {
                int uipc_ok = cl_cp_uipc_verify();
                cl_log("CL_ABORT CP preflight failed; nothing written (uipc=%d)", uipc_ok);
                cl_set_cp_status(PILOT_STATUS_CONFLICT,
                                 uipc_ok ? "CP preflight conflict"
                                         : (g_uipc_old
                                            ? "CP UIPC handler outdated (re-flash CP)"
                                            : "CP UIPC v4 missing (re-flash CP)"));
                pthread_mutex_unlock(&g_apply_lock);
                return;
            }
            uint8_t ap_conv[132];
            memcpy(ap_conv, (const void *)(uintptr_t)(ap_base + CL_AP_CONV_OFF), sizeof(ap_conv));
            if (memcmp(ap_conv, k_cl_ap_conv_stock, 132u) != 0 &&
                memcmp(ap_conv, k_cl_ap_conv_fl23_stock, 132u) != 0) {
                cl_log("CL_ABORT AP converter pre-image mismatch (%02x %02x %02x %02x)",
                       ap_conv[0], ap_conv[1], ap_conv[2], ap_conv[3]);
                cl_set_cp_status(PILOT_STATUS_CONFLICT, "AP pre-image mismatch");
                pthread_mutex_unlock(&g_apply_lock);
                return;
            }
            cl_log("CL_PREFLIGHT_OK saving originals");
            for (int i = 0; i < AP_W_COUNT; ++i)
                memcpy(g_ap_orig[i], (const void *)(uintptr_t)(ap_base + k_ap_win[i].off), k_ap_win[i].len);

            g_guard_attempts = (g_guard_attempts < 99) ? g_guard_attempts + 1 : g_guard_attempts;
            cl_write_guard_attempts(g_guard_attempts);
            cl_log("CL_GUARD attempt=%d recorded before write", g_guard_attempts);

            /* Mark CP code ownership before first write; stays resident thereafter. */
            g_cp_code_owned = 1;
            if (!cl_cp_write_block_traced(CL_HELPER_VA, "helper",
                                          k_cl_helper_block, CL_HELPER_BLOCK)) {
                cl_log("CL_ERR helper code write failed");
                goto fail_install;
            }
            if (!cl_cp_write_block_traced(CL_CHECKER_VA, "checker",
                                          k_cl_checker_block, CL_CHECKER_BLOCK)) {
                cl_log("CL_ERR checker code write failed");
                goto fail_install;
            }
                cl_log("CL_STEP engine_code_ok helper=0x%X checker=0x%X",
                       (unsigned)CL_HELPER_VA, (unsigned)CL_CHECKER_VA);
        } else {
            /* Caves already owned by us (interrupted install or CP RAM reload).
             * Never touch a cave code block that is currently reached by a live
             * hook of ours; otherwise re-ensure helper/checker idempotently. */
            (void)cl_header_magic_off();
            uint8_t br[4];
            if (!cl_cp_read_chunk(k_cp_wins[W_23D8C8].va, br, sizeof(br)))
                goto fail_install;
            if (memcmp(br, k_cp_wins[W_23D8C8].after_new, 4u) == 0 &&
                !cl_cp_verify_bytes(CL_CHECKER_VA, k_cl_checker_block, CL_CHECKER_BLOCK)) {
                cl_log("CL_ERR bridge live while checker cave not ours; refusing write");
                goto fail_install;
            }
            /* Helper is not entered via main hook here (resident_ok==0 implies main
             * hook missing or helper missing; verify main hook itself not after_new). */
            uint8_t mh4[4];
            if (!cl_cp_read_chunk(k_cp_wins[W_23D4B8].va, mh4, 4u))
                goto fail_install;
            if (memcmp(mh4, k_cp_wins[W_23D4B8].after_new, 4u) == 0 &&
                !cl_cp_verify_bytes(CL_HELPER_VA, k_cl_helper_block, CL_HELPER_BLOCK)) {
                cl_log("CL_ERR main hook live while helper cave incomplete; refusing");
                goto fail_install;
            }
            if (!cl_cp_write_block_traced(CL_HELPER_VA, "helper_re",
                                          k_cl_helper_block, CL_HELPER_BLOCK) ||
                !cl_cp_write_block_traced(CL_CHECKER_VA, "checker_re",
                                          k_cl_checker_block, CL_CHECKER_BLOCK)) {
                cl_log("CL_ERR helper/checker re-ensure failed");
                goto fail_install;
            }
            cl_log("CL_STEP code_caves_reensured (self-heal)");
        }
    }

    /* Build 32B six-header + 6x1215B grids. Clear header magic FIRST so CP runs
     * native grid throughout grid replacement; publish header LAST. */
    uint8_t hdr[CL_HEADER_SIZE];
    memset(hdr, 0, sizeof(hdr));
    uint32_t magic = CL_SIX_MAGIC, ver = CL_SIX_VERSION;
    hdr[0] = (uint8_t)magic; hdr[1] = (uint8_t)(magic >> 8); hdr[2] = (uint8_t)(magic >> 16); hdr[3] = (uint8_t)(magic >> 24);
    hdr[4] = (uint8_t)ver; hdr[5] = (uint8_t)(ver >> 8); hdr[6] = (uint8_t)(ver >> 16); hdr[7] = (uint8_t)(ver >> 24);
    if (!cl_header_magic_off()) {
        cl_log("CL_ERR could not clear header magic before grid update");
        goto fail_install;
    }

    for (int i = 0; i < CL_SLOTS; ++i) {
        uint8_t grid[CL_TABLE_BYTES];
        if (g_table_grid == 0) {
            memset(grid, 0, sizeof(grid)); /* neutral 1215B grid */
        } else if (mask & (1u << i)) {
            int fi = snap.sel[i] - 1;
            if (fi >= 0 && (size_t)fi < g_file_count)
                memcpy(grid, g_file_tables[fi], CL_TABLE_BYTES);
            else
                memset(grid, 0, sizeof(grid));
        } else {
            memset(grid, 0, sizeof(grid));
        }
        uint32_t fnv = cl_fnv1a32(grid, CL_TABLE_BYTES);
        hdr[8 + i * 4] = (uint8_t)fnv;
        hdr[9 + i * 4] = (uint8_t)(fnv >> 8);
        hdr[10 + i * 4] = (uint8_t)(fnv >> 16);
        hdr[11 + i * 4] = (uint8_t)(fnv >> 24);

        uint32_t gva = CL_TABLE_VA + (uint32_t)i * CL_TABLE_BYTES;
        cl_log("CL_P grid slot=%d va=0x%X", i + 1, (unsigned)gva);
        if (!cl_cp_patch_confirm(gva, grid, CL_TABLE_BYTES)) {
            cl_log("CL_ERR grid write failed slot=%d", i + 1);
            goto fail_install;
        }
    }
    cl_log("CL_P hdr_publish va=0x%X", (unsigned)CL_DATA_VA);
    if (!cl_cp_patch_confirm(CL_DATA_VA, hdr, CL_HEADER_SIZE)) {
        cl_log("CL_ERR six-header publish failed");
        goto fail_install;
    }
    cl_log("CL_STEP six_tables_ready mask=0x%02X", (unsigned)mask);

    if (g_stage < 2) {
        /* stage=1: static grid only; native gamma, native MC, no AP patch. */
        (void)cl_gamma_flags_off();
        (void)cl_mc_flags_off();
        (void)cl_restore_ap(ap_base);
        cl_clear_rid_overrides();
        int order1[2] = { W_23D8C8, W_23D4B8 };
        for (int k = 0; k < 2; ++k) {
            int idx = order1[k];
            if (!cl_cp_patch_confirm(k_cp_wins[idx].va, k_cp_wins[idx].after_new,
                                     k_cp_wins[idx].len)) {
                cl_log("CL_ERR stage1 main hook attach failed va=0x%X", (unsigned)k_cp_wins[idx].va);
                goto fail_install;
            }
        }
        g_installed = 1;
        g_applied_mask = mask;
        cl_set_cp_status(1, "active (stage=1 grid-only)");
        cl_queue_lut_refresh();
        cl_log("CL_APPLIED stage=1 mask=0x%02X (native gamma/mc)", (unsigned)mask);
        pthread_mutex_unlock(&g_apply_lock);
        return;
    }

    /* stage>=2: gamma selector & tables first; gamma call sites 0x42B172/0x42B298
     * are only attached once selector code is verified in RAM. */
    if (!cl_install_gamma_override(mask)) {
        cl_log("CL_ERR gamma override update failed; soft-disabling to native");
        goto fail_install;
    }
    if (g_mc_stage > 0) {
        if (!cl_install_matrix_chroma(mask, snap.sel, g_mc_stage)) {
            cl_log("CL_ERR matrix/chroma update failed; soft-disabling to native");
            goto fail_install;
        }
    } else {
        /* mc_stage=0: MC hooks stay resident if already installed, flags forced 0. */
        (void)cl_mc_flags_off();
    }

    int order[4] = { W_42B172, W_42B298, W_23D8C8, W_23D4B8 };
    for (int k = 0; k < 4; ++k) {
        int idx = order[k];
        cl_log("CL_P hook idx=%d va=0x%X len=%u", idx,
               (unsigned)k_cp_wins[idx].va, (unsigned)k_cp_wins[idx].len);
        if (!cl_cp_patch_confirm(k_cp_wins[idx].va, k_cp_wins[idx].after_new,
                                 k_cp_wins[idx].len)) {
            cl_log("CL_ERR hook window attach failed va=0x%X", (unsigned)k_cp_wins[idx].va);
            goto fail_install;
        }
    }
    cl_log("CL_STEP runtime_hooks_ok (resident)");
    if (!cl_install_refresh_trigger_once())
        cl_log("CL_WARN refresh trigger unavailable; using FNV-based updates");

    /* AP windows live in Linux process RAM (mprotect + memcpy, no CP multi-core
     * fetch race); restore/apply is cheap and always exact from g_ap_orig. */
    {
        char names[CL_SLOTS][CL_FILTER_NAME_CAP];
        for (int i = 0; i < CL_SLOTS; ++i) {
            names[i][0] = '\0';
            if (snap.sel[i] > 0 && (size_t)snap.sel[i] <= g_file_count)
                snprintf(names[i], CL_FILTER_NAME_CAP, "%s", g_files[snap.sel[i] - 1].filter_name);
        }
        g_ap_owned = 1;
        cl_log("CL_P ap_conv mask=0x%02X", (unsigned)mask);
        if (!cl_ap_write_idx(ap_base, 0, k_cl_ap_conv_templates[mask]) ||
            !cl_ap_write_idx(ap_base, 1, k_cl_ap_title_patch) ||
            !cl_ap_write_idx(ap_base, 2, k_cl_ap_map_patch)) {
            cl_log("CL_ERR AP converter/title/map write failed");
            goto fail_install;
        }
        for (int i = 0; i < CL_SLOTS; ++i) {
            uint32_t v;
            if (mask & (1u << i)) {
                v = CL_LABEL_RID_FIRST + (uint32_t)i;
            } else {
                const uint8_t *o = g_ap_orig[3 + i];
                v = (uint32_t)o[0] | ((uint32_t)o[1] << 8) | ((uint32_t)o[2] << 16) | ((uint32_t)o[3] << 24);
            }
            uint8_t lbl[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
            cl_log("CL_P ap_label iface=0x%X slot=%d", (unsigned)i, (unsigned)k_ap_win[i].off);
            if (!cl_ap_write_idx(ap_base, 3 + i, lbl)) {
                cl_log("CL_ERR AP label write failed slot=%d", i + 1);
                goto fail_install;
            }
        }
        cl_set_rid_labels(names, mask);
    }

    g_installed = 1;
    g_applied_mask = mask;
    cl_set_cp_status(1, "active");
    cl_queue_lut_refresh();
    cl_log("CL_APPLIED stage=%d mc_stage=%d mask=0x%02X mc_installed=%d", g_stage, g_mc_stage,
           (unsigned)mask, g_mc_installed);
    pthread_mutex_unlock(&g_apply_lock);
    return;

fail_install:
    cl_soft_fail_sync(ap_base, "update failed (pass-through active)", PILOT_STATUS_IO);
    pthread_mutex_unlock(&g_apply_lock);
}

/* --------------------------------------------------------------------------
 * MenuUI options and callbacks
 * -------------------------------------------------------------------------- */

static void cl_schedule_apply_locked(void)
{
    g_pending = 1;
    g_dirty_ms = cl_now_ms();
    ++g_epoch;
}

/* "Force reset module lock" button: restore usable defaults (stage=2,
 * mc_stage=2), clear guard attempts/lockout, persist config.txt + guard.txt
 * and schedule an apply so the saved slot selections take effect again. */
static void cl_force_refresh_lock(void)
{
    pthread_mutex_lock(&g_lock);
    int prev_stage = g_stage;
    int prev_mc = g_mc_stage;
    int prev_attempts = g_guard_attempts;
    int prev_lockout = g_guard_lockout;
    g_stage = 2;
    g_mc_stage = 2;
    g_guard_attempts = 0;
    g_guard_lockout = 0;
    cl_save_runtime_config();
    cl_write_guard_attempts(0);
    cl_schedule_apply_locked();
    pthread_mutex_unlock(&g_lock);
    cl_log("CL_FORCE_REFRESH lock cleared: stage %d->2 mc_stage %d->2 attempts %d->0 lockout %d->0",
           prev_stage, prev_mc, prev_attempts, prev_lockout);
    sigma_ui_request_redraw(CL_PAGE_ID);
}

static void cl_option_changed(int slot, int value)
{
    pthread_mutex_lock(&g_lock);
    if (slot < 0 || slot >= CL_SLOTS || value < 0 || (size_t)value > g_file_count) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_sel[slot] = value;
    g_cl_options[slot].value = value;
    if (value == 0)
        g_sel_names[slot][0] = '\0';
    else
        snprintf(g_sel_names[slot], CL_FILE_NAME_CAP, "%s", g_files[value - 1].file_name);
    cl_schedule_apply_locked();
    pthread_mutex_unlock(&g_lock);

    cl_save_slots_file();
    sigma_ui_request_redraw(CL_PAGE_ID);
}

static void cl_on_change(PilotUiOption *opt, void *user)
{
    int slot = (int)(intptr_t)user;
    if (opt)
        cl_option_changed(slot, opt->value);
}

static void cl_force_unlock_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    cl_force_refresh_lock();
}

static void cl_rescan_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    pthread_mutex_lock(&g_lock);
    cl_scan_files(1);
    /* Keep user's slot selections even when locked out so a later force
     * refresh immediately restores them. */
    for (int i = 0; i < CL_SLOTS; ++i)
        g_cl_options[i].value = g_sel[i];
    ++g_epoch;
    pthread_mutex_unlock(&g_lock);
    cl_save_slots_file();
    sigma_ui_request_redraw(CL_PAGE_ID);
}

static void cl_set_slot_choice(int slot, int option_value)
{
    cl_option_changed(slot, option_value);
}

static int cl_slot_selected_value(int slot)
{
    if (slot < 0 || slot >= CL_SLOTS)
        return 0;
    pthread_mutex_lock(&g_lock);
    int v = g_sel[slot];
    if (v < 0 || (size_t)v > g_file_count)
        v = 0;
    pthread_mutex_unlock(&g_lock);
    return v;
}

#include "pilot_creative_look_sigma.inc"

/* MenuUI option texts.  The language key must be the camera language code
 * emitted by MenuUI ("zh", "de", "en"), not a locale tag like "zh-CN":
 * the registry matches codes with strcmp and would otherwise fall back to en. */
static const PilotUiOptionText k_cl_texts_en[CL_MENU_OPT_COUNT] = {
    { .label = "Custom 1", .choices = NULL, .action_text = NULL },
    { .label = "Custom 2", .choices = NULL, .action_text = NULL },
    { .label = "Custom 3", .choices = NULL, .action_text = NULL },
    { .label = "Custom 4", .choices = NULL, .action_text = NULL },
    { .label = "Custom 5", .choices = NULL, .action_text = NULL },
    { .label = "Custom 6", .choices = NULL, .action_text = NULL },
    { .label = "Rescan .a7look folder", .choices = NULL, .action_text = "Rescan" },
    { .label = "Force reset module lock", .choices = NULL, .action_text = "Reset" },
};
static const PilotUiOptionText k_cl_texts_zh[CL_MENU_OPT_COUNT] = {
    { .label = "自定义槽 1", .choices = NULL, .action_text = NULL },
    { .label = "自定义槽 2", .choices = NULL, .action_text = NULL },
    { .label = "自定义槽 3", .choices = NULL, .action_text = NULL },
    { .label = "自定义槽 4", .choices = NULL, .action_text = NULL },
    { .label = "自定义槽 5", .choices = NULL, .action_text = NULL },
    { .label = "自定义槽 6", .choices = NULL, .action_text = NULL },
    { .label = "重新扫描滤镜目录", .choices = NULL, .action_text = "扫描" },
    { .label = "强制刷新模块锁", .choices = NULL, .action_text = "重置" },
};
static const PilotUiLangTexts k_cl_langs[2] = {
    { .language = "en", .items = k_cl_texts_en, .item_count = CL_MENU_OPT_COUNT },
    { .language = "zh", .items = k_cl_texts_zh, .item_count = CL_MENU_OPT_COUNT },
};

static void cl_on_lang_change(const char *lang_code, int lang_id, void *user)
{
    (void)lang_code;
    (void)lang_id;
    (void)user;
    pthread_mutex_lock(&g_lock);
    cl_rebuild_choice_ptrs();
    ++g_epoch;
    pthread_mutex_unlock(&g_lock);
    (void)pilot_ui_set_module_desc(CL_MODULE_SO,
        cl_str_for_lang(pilot_ui_get_language())->dir_not_found);
    sigma_ui_request_redraw(CL_PAGE_ID);
}


/* CP-only warm restart watchdog: on Sony A7C II warm restart the CP image
 * processor reloads its RAM from flash while AP Linux and Pilot keep running.
 * Detect vanished CP patches, wait until CP native tables are re-initialized and
 * stable, then cleanly reset AP/ownership state and perform a fresh install. */
static uint64_t g_wd_last_ms = 0;
static uint64_t g_wd_lost_first_ms = 0;
static int      g_wd_lost_hits = 0;
static uint64_t g_wd_next_try_ms = 0;
static uint32_t g_wd_last_gt0 = 0;

static void cl_watchdog_tick(void)
{
    uint64_t now = cl_now_ms();
    if (now - g_wd_last_ms < 2000u)
        return;
    g_wd_last_ms = now;
    if (g_stage != 2 || g_guard_lockout || now < g_wd_next_try_ms)
        return;
    const PilotCpMemApi *cp = cl_cp_api();
    if (!PM_CP_HAS(cp, read))
        return;

    uint8_t mh[4] = { 0 }, hh[16] = { 0 }, gtr[16] = { 0 };
    int owned = 0, reads_ok = 1;
    if (pthread_mutex_trylock(&g_apply_lock) != 0)
        return;
    owned = g_cp_code_owned;
    if (owned) {
        reads_ok = cl_cp_read_chunk(k_cp_wins[W_23D4B8].va, mh, sizeof(mh)) &&
                   cl_cp_read_chunk(CL_HELPER_VA, hh, sizeof(hh)) &&
                   cl_cp_read_chunk(0x1209480u, gtr, sizeof(gtr));
    }
    pthread_mutex_unlock(&g_apply_lock);

    if (!owned || !reads_ok) {
        if (owned && !reads_ok)
            cl_log("CL_WD_READ_ERR CP read failed; not counting as CP RAM reset");
        g_wd_lost_hits = 0;
        g_wd_lost_first_ms = 0u;
        return;
    }

    int present = (memcmp(mh, k_cp_wins[W_23D4B8].after_new, 4u) == 0 &&
                   memcmp(hh, k_cl_helper_block, 16u) == 0);
    if (present) {
        g_wd_lost_hits = 0;
        g_wd_lost_first_ms = 0u;
        return;
    }

    if (g_wd_lost_hits == 0) {
        g_wd_lost_first_ms = now;
        cl_log("CL_WD_CP_LOST main=%02x%02x%02x%02x helper0=%02x (CP RAM reset detected)",
               mh[0], mh[1], mh[2], mh[3], hh[0]);
    }
    g_wd_lost_hits++;

    uint32_t gt0 = cl_get_u32_le(gtr);
    int gt_stable = (gt0 != 0u && gt0 == g_wd_last_gt0);
    g_wd_last_gt0 = gt0;
    if (g_wd_lost_hits < 3 || (now - g_wd_lost_first_ms) < 6000u || !gt_stable)
        return;

    /* Cooldown first so a failing recovery cannot spin. */
    g_wd_next_try_ms = now + 20000u;
    g_wd_lost_hits = 0;
    g_wd_lost_first_ms = 0u;

    uint64_t ap_base = cl_find_ap_base();
    cl_log("CL_WD_CP_RECOVER CP RAM reloaded (gt0=0x%X); reset sw flags and re-apply",
           (unsigned)gt0);

    pthread_mutex_lock(&g_apply_lock);
    cl_reset_after_cp_reload(ap_base);
    pthread_mutex_unlock(&g_apply_lock);

    struct cl_snap rsnap;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < CL_SLOTS; ++i)
        rsnap.sel[i] = g_sel[i];
    g_pending = 0;
    pthread_mutex_unlock(&g_lock);

    cl_log("CL_WD_CP_RECOVER fresh install begin");
    cl_do_sync(rsnap);
    cl_log("CL_WD_CP_RECOVER finished installed=%d", g_installed);
}

static void *cl_worker(void *arg)
{
    (void)arg;
    pm_sleep_ms(2500u);
    for (;;) {
        int do_sync = 0;
        struct cl_snap snap;
        pthread_mutex_lock(&g_lock);
        uint64_t now = cl_now_ms();
        if (g_pending && (g_dirty_ms == 0u || now - g_dirty_ms >= 450u)) {
            g_pending = 0;
            for (int i = 0; i < CL_SLOTS; ++i)
                snap.sel[i] = g_sel[i];
            do_sync = 1;
        }
        int sigma_try = !g_sigma_registered && g_sigma_attempts < 150u;
        if (sigma_try)
            ++g_sigma_attempts;
        pthread_mutex_unlock(&g_lock);

        if (sigma_try) {
            if (sigma_ui_sdk_version() == PILOT_SIGMA_UI_SDK_VERSION &&
                sigma_ui_register_page(&k_cl_live_page)) {
                pthread_mutex_lock(&g_lock);
                g_sigma_registered = 1;
                ++g_epoch;
                pthread_mutex_unlock(&g_lock);
                cl_log("CL_SIGMA_PAGE registered");
            }
        }
        if (do_sync)
            cl_do_sync(snap);
        cl_watchdog_tick();
        if (!g_guard_lockout && g_guard_attempts > 0 &&
            (cl_now_ms() - g_boot_ms) > 45000u) {
            g_guard_attempts = 0;
            cl_write_guard_attempts(0);
            cl_log("CL_GUARD cleared after 45s stable runtime");
        }
        pm_sleep_ms(100u);
    }
    return NULL;
}

__attribute__((visibility("default")))
PILOT_DECLARE_MODULE_MODEL();

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!pm_api_compatible(api, sizeof(PilotApi)))
        return PILOT_STATUS_UNSUPPORTED;
    if (strcmp(kPilotCpTarget_a7c2_fw201.model, PILOT_MODEL_NAME) != 0)
        return PILOT_STATUS_UNSUPPORTED;

    pthread_mutex_lock(&g_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    /* Write module.log immediately: buffered logging loses up to a second of
     * lines on crash, hiding the exact last step.  Use the ABI helper so an old
     * core without PILOT_FEATURE_LOG_V2 cannot be called out of bounds. */
    g_log_v2 = PM_HAS_LOG_V2(api) ? 1 : 0;
    g_log_sb_rc = (int)pm_mlog_set_buffered(api, 0);
    g_sdk = pilot_sdk_bind_cp(&g_sdk_storage, api, &kPilotCpTarget_a7c2_fw201);
    g_started = 1;
    pthread_mutex_unlock(&g_lock);

    /* Initialize the six MenuUI/SigmaUI slot options (no separate enable switch). */
    const ClStrings *ui0 = cl_str_for_lang(pilot_ui_get_language());
    cl_rebuild_choice_ptrs();
    for (int i = 0; i < CL_SLOTS; ++i) {
        g_cl_options[i].label = ui0->slot_labels[i];
        g_cl_options[i].kind = PILOT_UI_OPT_ENUM;
        g_cl_options[i].choices = g_choice_ptrs;
        g_cl_options[i].choice_count = g_file_count + 1u;
        g_cl_options[i].value = 0;
        g_cl_options[i].user = (void *)(uintptr_t)i;
        g_cl_options[i].on_change = cl_on_change;
    }
    g_cl_options[CL_OPT_RESCAN_IDX].label = ui0->rescan_label;
    g_cl_options[CL_OPT_RESCAN_IDX].kind = PILOT_UI_OPT_ACTION;
    g_cl_options[CL_OPT_RESCAN_IDX].action_text = ui0->rescan_action;
    g_cl_options[CL_OPT_RESCAN_IDX].on_change = cl_rescan_action;

    g_cl_options[CL_OPT_FORCE_UNLOCK_IDX].label = ui0->force_reset_label;
    g_cl_options[CL_OPT_FORCE_UNLOCK_IDX].kind = PILOT_UI_OPT_ACTION;
    g_cl_options[CL_OPT_FORCE_UNLOCK_IDX].action_text = ui0->force_reset_action;
    g_cl_options[CL_OPT_FORCE_UNLOCK_IDX].on_change = cl_force_unlock_action;

    g_boot_ms = cl_now_ms();
    cl_init_fsys();
    cl_load_slots_file();
    cl_load_config_and_guard();
    pthread_mutex_lock(&g_lock);
    cl_scan_files(0);
    /* Keep saved slot selections visible in UI even when guard lockout or
     * stage=0 holds output at pass-through; the force reset button clears it. */
    for (int i = 0; i < CL_SLOTS; ++i)
        g_cl_options[i].value = g_sel[i];
    pthread_mutex_unlock(&g_lock);

    const PilotUiMenuSpec menu_spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = g_cl_options,
        .option_count = CL_MENU_OPT_COUNT,
        .langs = k_cl_langs,
        .lang_count = 2u,
        .on_lang_change = cl_on_lang_change,
        .lang_user = NULL,
    };
    PilotStatus ust = pilot_ui_register_menu(CL_MODULE_SO, &menu_spec);
    (void)pilot_ui_set_module_desc(CL_MODULE_SO, cl_str_for_lang(pilot_ui_get_language())->dir_not_found);

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    /* The CP patch call chain needs ~24 KB (module sync frame + core cp_mem
     * 2x8 KB bounce arrays), so never rely on an unknown default thread stack. */
    (void)pthread_attr_setstacksize(&attr, 384u * 1024u);
    int rc = pthread_create(&tid, &attr, cl_worker, NULL);
    if (rc != 0) {
        pthread_attr_destroy(&attr);
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        rc = pthread_create(&tid, &attr, cl_worker, NULL);
    }
    pthread_attr_destroy(&attr);
    if (rc != 0)
        return PILOT_STATUS_SYSTEM;

    int uipc_ok = cl_cp_api() ? cl_cp_uipc_verify() : 0;
    cl_log("CL_INIT model=%s target=%s fw=%s files=%zu menu=%d cp_mem=%d uipc=%d stage=%d guard=%d logv2=%d sb=%d (empty slot = stock)",
           PILOT_MODEL_ID, kPilotCpTarget_a7c2_fw201.target_id,
           kPilotCpTarget_a7c2_fw201.firmware, g_file_count, (int)ust,
           cl_cp_api() ? 1 : 0, uipc_ok, g_stage, g_guard_lockout, g_log_v2, g_log_sb_rc);
    return PILOT_STATUS_OK;
}
