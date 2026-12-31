/*
 * SPDX-FileCopyrightText: 2026 Ez-0.7Ev <uz14435@outlook.com>
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 *
 * Host runtime integration test for pilot_creative_look.c (resident-hooks +
 * soft pass-through disable model, plus the MenuUI/SigmaUI force-reset-lock
 * button and zh menu localization).
 *
 * Compiles the real module TU against in-memory simulated CP RAM, mmap-backed AP
 * windows and an in-memory PilotFileApi store, then drives the real install,
 * hot-switch, soft-disable, lockout-recovery and watchdog paths with CP fault
 * injection.
 *
 * Verified invariants:
 *   1. Soft disable NEVER changes any CP code hook window or code cave byte
 *      (only CL_DATA_VA header magic, CL_GFLAGS and CL_MC_FLAGS data words).
 *   2. After soft disable the CP is in native pass-through: header magic=0,
 *      gamma flags[0..5]=0 (when selector installed), MC flags[0..5]=0 (when MC
 *      installed), AP windows byte-equal to stock.
 *   3. Liveness: any hook window still holding our branch target keeps its full
 *      code cave block intact.
 *   4. After any injected install failure (clean reject, ambiguous write+error,
 *      persistent outage), once faults clear the next sync self-heals and
 *      reaches a working install without reboot.
 *   5. The force-reset-module-lock action (MenuUI action or SigmaUI button via
 *      OK/dial/touch) restores stage=2, mc_stage=2, attempts=0 and clears guard
 *      lockout, persisting config.txt/guard.txt; slot selection alone does not
 *      bypass lockout and lockout never wipes the user's slot selections.
 */
#define _GNU_SOURCE
#define CL_RUNTIME_TEST 1
#include "../pilot_creative_look.c"

#include <sys/mman.h>

#define CP_RAM_LO   0x00200000u
#define CP_RAM_HI   0x017B0000u
#define CP_RAM_SIZE ((size_t)(CP_RAM_HI - CP_RAM_LO))

static uint8_t *g_cp_ram;
static uint8_t *g_orig_cp_ram;
static uint8_t *g_ap_map;
static uint8_t  g_orig_ap_guard[AP_W_COUNT][132 + 128];

#define MAX_LOG_RING 64
static char g_log_ring[MAX_LOG_RING][224];
static int  g_log_ring_pos;

#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);              \
            fprintf(stderr, __VA_ARGS__);                                    \
            fprintf(stderr, "\n-- recent module logs --\n");                  \
            int start = (g_log_ring_pos > 10) ? g_log_ring_pos - 10 : 0;      \
            for (int li = start; li < g_log_ring_pos; ++li)                   \
                fprintf(stderr, "  %s\n", g_log_ring[li % MAX_LOG_RING]);     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* dlsym targets for header-only UI wrappers */
__attribute__((visibility("default")))
PilotStatus pilot_ui_set_rid_override_v1(uint32_t rid, const char *text)
{
    (void)rid; (void)text;
    return PILOT_STATUS_OK;
}

static int g_mock_ui_lang = PILOT_UI_LANG_ZH;
__attribute__((visibility("default")))
int pilot_ui_get_language_v1(void)
{
    return g_mock_ui_lang;
}

__attribute__((visibility("default")))
void sigma_ui_request_redraw_v1(const char *page_id)
{
    (void)page_id;
}

__attribute__((visibility("default")))
uint32_t sigma_ui_sdk_version_v1(void)
{
    return PILOT_SIGMA_UI_SDK_VERSION;
}

__attribute__((visibility("default")))
int sigma_ui_register_page_v2(const SigmaUiPageV2 *page)
{
    (void)page;
    return 1;
}

uint64_t cl_test_ap_base(void)
{
    return (uint64_t)(uintptr_t)g_ap_map;
}

/* ---------------- Simulated CP backend & fault injection ---------------- */

static uint64_t g_op_seq;
static uint64_t g_fail_at_op;
static int      g_fail_from_op;
static int      g_ambiguous_patch;
static uint32_t g_block_patch_va;
static uint32_t g_block_patch_len;
static uint64_t g_hook_window_patches;

static uint8_t g_op_is_patch_log[32768];
static int     g_log_ops;

/* Record patch (addr,len) pairs to assert atomic movw/movt pair patching. */
struct patch_op { uint32_t addr; uint32_t len; };
static struct patch_op g_patch_ops[4096];
static int g_patch_op_count;
static int g_log_patch_ops;

static uint8_t *cp_ptr(uint64_t addr, size_t len)
{
    if (addr < CP_RAM_LO || addr + len > CP_RAM_HI || addr + len < addr)
        return NULL;
    return g_cp_ram + (size_t)(addr - CP_RAM_LO);
}

static const uint8_t *cp_view(uint32_t va)
{
    return g_cp_ram + (size_t)(va - CP_RAM_LO);
}

static int should_fail_op(void)
{
    if (g_fail_at_op == 0u || g_op_seq < g_fail_at_op)
        return 0;
    return g_fail_from_op || g_op_seq == g_fail_at_op;
}

static PilotStatus mock_cp_read(uint64_t addr, void *out, size_t len)
{
    ++g_op_seq;
    if (g_log_ops && g_op_seq <= sizeof(g_op_is_patch_log))
        g_op_is_patch_log[g_op_seq - 1u] = 0u;
    uint8_t *p = cp_ptr(addr, len);
    if (!p || !out || !len)
        return PILOT_STATUS_INVALID_ARGUMENT;
    if (should_fail_op())
        return PILOT_STATUS_IO;
    memcpy(out, p, len);
    return PILOT_STATUS_OK;
}

static PilotStatus mock_cp_patch(uint64_t addr, const void *expected,
                                 const void *repl, size_t len)
{
    ++g_op_seq;
    if (g_log_ops && g_op_seq <= sizeof(g_op_is_patch_log))
        g_op_is_patch_log[g_op_seq - 1u] = 1u;
    if (g_log_patch_ops && g_patch_op_count < (int)(sizeof(g_patch_ops)/sizeof(g_patch_ops[0]))) {
        g_patch_ops[g_patch_op_count].addr = (uint32_t)addr;
        g_patch_ops[g_patch_op_count].len = (uint32_t)len;
        ++g_patch_op_count;
    }
    uint8_t *p = cp_ptr(addr, len);
    if (!p || !repl || !len)
        return PILOT_STATUS_INVALID_ARGUMENT;

    int blocked = (g_block_patch_va != 0u &&
                   addr < (uint64_t)g_block_patch_va + g_block_patch_len &&
                   addr + len > g_block_patch_va);
    int failed = blocked || should_fail_op();
    int cas_ok = (!expected || memcmp(p, expected, len) == 0);

    if (failed) {
        if (!blocked && g_ambiguous_patch && cas_ok)
            memcpy(p, repl, len);
        return PILOT_STATUS_IO;
    }
    if (!cas_ok)
        return PILOT_STATUS_CONFLICT;

    for (int i = 0; i < 4; ++i)
        if (addr == k_cp_wins[i].va) {
            ++g_hook_window_patches;
            break;
        }
    memcpy(p, repl, len);
    return PILOT_STATUS_OK;
}

/* ---------------- In-memory PilotFileApi ---------------- */

#define MOCK_MAX_FILES 8
static struct {
    char name[64];
    char text[1024];
    int exists;
} g_mock_files[MOCK_MAX_FILES];
static PilotStatus g_file_read_rc_override = PILOT_STATUS_OK;
static int g_file_write_count;

static int mock_find_file(const char *name)
{
    for (int i = 0; i < MOCK_MAX_FILES; ++i)
        if (g_mock_files[i].exists && strcmp(g_mock_files[i].name, name) == 0)
            return i;
    return -1;
}

static PilotStatus mock_file_read(const PilotFileApi *file, const char *file_name,
                                  char *buffer, size_t capacity)
{
    (void)file;
    if (g_file_read_rc_override != PILOT_STATUS_OK)
        return g_file_read_rc_override;
    int idx = mock_find_file(file_name);
    if (idx < 0)
        return PILOT_STATUS_NOT_FOUND;
    size_t n = strlen(g_mock_files[idx].text);
    if (!buffer || capacity < n + 1u)
        return PILOT_STATUS_RANGE;
    memcpy(buffer, g_mock_files[idx].text, n + 1u);
    return PILOT_STATUS_OK;
}

static PilotStatus mock_file_write(const PilotFileApi *file, const char *file_name,
                                   const char *text)
{
    (void)file;
    if (!file_name || !text)
        return PILOT_STATUS_INVALID_ARGUMENT;
    int idx = mock_find_file(file_name);
    if (idx < 0) {
        for (int i = 0; i < MOCK_MAX_FILES; ++i)
            if (!g_mock_files[i].exists) { idx = i; break; }
    }
    if (idx < 0)
        return PILOT_STATUS_RANGE;
    snprintf(g_mock_files[idx].name, sizeof(g_mock_files[idx].name), "%s", file_name);
    if (strlen(text) >= sizeof(g_mock_files[idx].text))
        return PILOT_STATUS_RANGE;
    strcpy(g_mock_files[idx].text, text);
    g_mock_files[idx].exists = 1;
    ++g_file_write_count;
    return PILOT_STATUS_OK;
}

static PilotStatus mock_log_print(const char *message)
{
    if (message)
        snprintf(g_log_ring[g_log_ring_pos % MAX_LOG_RING],
                 sizeof(g_log_ring[0]), "%s", message);
    ++g_log_ring_pos;
    if (getenv("CL_TEST_VERBOSE"))
        fprintf(stderr, "[mod] %s\n", message ? message : "");
    return PILOT_STATUS_OK;
}

/* ---------------- Fixtures & resets ---------------- */

static PilotCpMemApi g_cp_mem_api;
static PilotFileApi  g_file_api;
static PilotLogApi   g_log_api;
static PilotApi      g_test_api;

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32le_cp(uint32_t va)
{
    const uint8_t *p = cp_view(va);
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void emit_movw_movt(uint8_t out[4], int movt, int reg, uint16_t imm16)
{
    uint16_t i = (uint16_t)((imm16 >> 11) & 1u);
    uint16_t imm4 = (uint16_t)((imm16 >> 12) & 0xFu);
    uint16_t imm3 = (uint16_t)((imm16 >> 8) & 7u);
    uint16_t imm8 = (uint16_t)(imm16 & 0xFFu);
    uint16_t hw1 = (uint16_t)((movt ? 0xF2C0u : 0xF240u) | (i << 10) | imm4);
    uint16_t hw2 = (uint16_t)((imm3 << 12) | ((uint16_t)reg << 8) | imm8);
    put_u16le(out, hw1);
    put_u16le(out + 2, hw2);
}

static void init_fixtures(void)
{
    g_cp_ram = (uint8_t *)malloc(CP_RAM_SIZE);
    g_orig_cp_ram = (uint8_t *)malloc(CP_RAM_SIZE);
    CHECK(g_cp_ram && g_orig_cp_ram, "cp alloc");

    size_t top_off = 0u;
    for (int i = 0; i < AP_W_COUNT; ++i)
        if (k_ap_win[i].off + k_ap_win[i].len > top_off)
            top_off = k_ap_win[i].off + k_ap_win[i].len;
    size_t ap_map_size = ((top_off + 8192u) & ~(size_t)4095u) + 4096u;
    g_ap_map = (uint8_t *)mmap(NULL, ap_map_size, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(g_ap_map != MAP_FAILED, "ap mmap failed");

    memset(g_cp_ram, 0, CP_RAM_SIZE);

    /* Model the user's FL23 CP profile (0x42B172/0x42B298 = bl 0x240832 pre-image),
     * which is what preflight's before_fl23_dev path is built for. */
    for (int i = 0; i < 4; ++i) {
        const uint8_t *pre = k_cp_wins[i].before_fl23_dev
                           ? k_cp_wins[i].before_fl23_dev : k_cp_wins[i].before_stock;
        memcpy(g_cp_ram + (size_t)(k_cp_wins[i].va - CP_RAM_LO), pre, k_cp_wins[i].len);
    }

    for (int i = 0; i < 13; ++i) {
        uint32_t va = k_cl_gt_patch_meta[i][0];
        uint32_t boff = k_cl_gt_patch_meta[i][1];
        uint16_t len = (uint16_t)k_cl_gt_patch_meta[i][2];
        uint8_t *dst = g_cp_ram + (size_t)(va - CP_RAM_LO);
        if (len == 4u) {
            const uint8_t *pb = k_cl_gt_patch_blob + boff;
            uint16_t hw2 = (uint16_t)(pb[2] | ((uint16_t)pb[3] << 8));
            int reg = (hw2 >> 8) & 0xFu;
            uint16_t hw1 = (uint16_t)(pb[0] | ((uint16_t)pb[1] << 8));
            int is_movt = ((hw1 & 0xFBF0u) == 0xF2C0u);
            emit_movw_movt(dst, is_movt, reg, is_movt ? 0x00E0u : 0x2580u);
        } else {
            dst[0] = 0x3Eu; dst[1] = 0x28u;
        }
    }

    uint8_t *orig_tbl = g_cp_ram + (size_t)(0x1209480u - CP_RAM_LO);
    for (int r = 0; r < 50; ++r)
        for (int c = 0; c < 7; ++c)
            put_u32le(orig_tbl + (r * 7 + c) * 4, 0x1181000u);
    put_u32le(orig_tbl + 0u, 0x1180000u);
    put_u32le(orig_tbl + 24u, 0x1181000u);
    put_u32le(orig_tbl + (10 * 28 + 24), 0x1182000u);
    const uint32_t tvas[3] = { 0x1180000u, 0x1181000u, 0x1182000u };
    for (int t = 0; t < 3; ++t) {
        uint8_t *tpl = g_cp_ram + (size_t)(tvas[t] - CP_RAM_LO);
        for (int k = 0; k < 576; ++k)
            tpl[k] = (uint8_t)(0x20u + ((k + t * 7) % 64u));
        put_u32le(tpl + 128u * 4u, 0x4000u);
        put_u32le(tpl + 0x220u, 0x4000u);
    }

    g_cp_ram[(size_t)(0x17960B0u + 0x196u - CP_RAM_LO)] = 3u;
    g_cp_ram[(size_t)(0x1793BB0u + 0x1200u - CP_RAM_LO)] = 5u;
    uint8_t *mat_raw = g_cp_ram + (size_t)(0x17960B0u + 0x1e0u + 3u * 768u - CP_RAM_LO);
    for (int k = 0; k < 288; ++k)
        put_u16le(mat_raw + k * 2, (uint16_t)((k % 13) - 6));
    uint8_t *chr_raw = g_cp_ram + (size_t)(0x1793BB0u + 0x1250u + 5u * 64u - CP_RAM_LO);
    for (int j = 0; j < 8; ++j) {
        put_u16le(chr_raw + j * 2, (uint16_t)(20 + j));
        put_u16le(chr_raw + (8 + j) * 2, (uint16_t)(10 + j));
        put_u16le(chr_raw + (16 + j) * 2, (uint16_t)(12 + j));
    }

    for (int i = 0; i < 3; ++i) {
        uint32_t va; size_t len; const uint8_t *before, *after;
        mc_win_info(i, &va, &len, &before, &after);
        (void)after;
        memcpy(g_cp_ram + (size_t)(va - CP_RAM_LO), before, len);
    }
    memcpy(g_cp_ram + (size_t)(CL_REFRESH_CALL_VA - CP_RAM_LO),
           k_cl_refresh_call_before4, 4u);

    /* User's FL23 CP at 0x240832: 8 nops, movw r1,#0x99f8, movt r1,#0x120, bx lr */
    {
        uint8_t tramp[24];
        memset(tramp, 0, sizeof(tramp));
        for (int i = 0; i < 7; ++i) { tramp[i * 2] = 0x00; tramp[i * 2 + 1] = 0xBF; }
        emit_movw_movt(tramp + 14, 0, 1, 0x99F8u);
        emit_movw_movt(tramp + 18, 1, 1, 0x0120u);
        tramp[22] = 0x70; tramp[23] = 0x47;
        memcpy(g_cp_ram + (size_t)(0x240832u - CP_RAM_LO), tramp, sizeof(tramp));
    }

    /* CP flash UIPC v4 patch: receiver b.w at 0x4B3B0A + handler head at 0xC63EA4. */
    memcpy(g_cp_ram + (size_t)(0x004B3B0Au - CP_RAM_LO), k_cp_uipc_branch_sig, 4u);
    memcpy(g_cp_ram + (size_t)(0x00C63EA4u - CP_RAM_LO), k_cp_uipc_handler_sig, 16u);

    memcpy(g_orig_cp_ram, g_cp_ram, CP_RAM_SIZE);

    memcpy(g_ap_map + k_ap_win[0].off, k_cl_ap_conv_stock, 132u);
    memcpy(g_ap_map + k_ap_win[1].off, k_cl_ap_title_stock, 4u);
    memcpy(g_ap_map + k_ap_win[2].off, k_cl_ap_map_stock, 12u);
    for (int i = 0; i < 6; ++i)
        put_u32le(g_ap_map + k_ap_win[3 + i].off, 0x0200A302u + (uint32_t)i);
    for (int i = 0; i < AP_W_COUNT; ++i)
        memcpy(g_orig_ap_guard[i], g_ap_map + k_ap_win[i].off - 64u,
               k_ap_win[i].len + 128u);

    g_cp_mem_api = (PilotCpMemApi){
        .struct_size = sizeof(PilotCpMemApi),
        .read = mock_cp_read,
        .patch = mock_cp_patch,
    };
    g_file_api = (PilotFileApi){
        .struct_size = sizeof(PilotFileApi),
        .read = mock_file_read,
        .write = mock_file_write,
    };
    g_log_api = (PilotLogApi){ .print = mock_log_print };
    memset(&g_test_api, 0, sizeof(g_test_api));
    g_test_api.abi_version = PILOT_ABI_VERSION;
    g_test_api.struct_size = sizeof(g_test_api);
    g_test_api.file = &g_file_api;
    g_test_api.log = &g_log_api;
    g_test_api.cp_mem = &g_cp_mem_api;
}

static void clear_faults(void)
{
    g_fail_at_op = 0u;
    g_fail_from_op = 0;
    g_ambiguous_patch = 0;
    g_block_patch_va = 0u;
    g_block_patch_len = 0u;
    g_file_read_rc_override = PILOT_STATUS_OK;
}

static void reset_state_and_memory(int stage, int mc_stage)
{
    clear_faults();
    memcpy(g_cp_ram, g_orig_cp_ram, CP_RAM_SIZE);
    for (int i = 0; i < AP_W_COUNT; ++i)
        memcpy(g_ap_map + k_ap_win[i].off - 64u, g_orig_ap_guard[i],
               k_ap_win[i].len + 128u);

    g_sdk = pilot_sdk_bind_cp(&g_sdk_storage, &g_test_api, &kPilotCpTarget_a7c2_fw201);
    g_api = &g_test_api;

    g_pending = 0;
    g_dirty_ms = 0u;
    g_cp_status = 0;
    g_installed = 0;
    g_ap_owned = 0;
    g_cp_code_owned = 0;
    g_applied_mask = 0u;
    g_win_orig_saved = 0;
    g_gamma_ovr_installed = 0;
    g_gt_orig_saved = 0;
    g_mc_installed = 0;
    g_mc_orig_saved = 0;
    g_refresh_installed = 0;
    g_refresh_token = 0x10000u;
    g_stage = stage;
    g_mc_stage = mc_stage;
    g_table_grid = 1;
    g_guard_lockout = 0;
    g_guard_attempts = 0;
    g_uipc_check_done = 0;
    g_uipc_ok = 0;
    g_uipc_old = 0;
    g_wd_last_ms = 0u;
    g_wd_lost_first_ms = 0u;
    g_wd_lost_hits = 0;
    g_wd_next_try_ms = 0u;
    g_wd_last_gt0 = 0u;
    g_epoch = 1u;
    g_started = 0;
    g_cl_page_focus = 0;
    g_cl_list_mode = 0;
    g_mock_ui_lang = PILOT_UI_LANG_ZH;

    memset(g_win_orig, 0, sizeof(g_win_orig));
    memset(g_gt_orig, 0, sizeof(g_gt_orig));
    memset(g_mc_orig, 0, sizeof(g_mc_orig));
    memset(g_ap_orig, 0, sizeof(g_ap_orig));
    memset(g_mock_files, 0, sizeof(g_mock_files));
    memset(g_sel_names, 0, sizeof(g_sel_names));
    memset(g_cl_options, 0, sizeof(g_cl_options));

    memset(g_log_ring, 0, sizeof(g_log_ring));
    g_log_ring_pos = 0;

    g_file_count = 3u;
    for (int f = 0; f < 3; ++f) {
        snprintf(g_files[f].file_name, CL_FILE_NAME_CAP, "look%d.a7look", f + 1);
        snprintf(g_files[f].filter_name, CL_FILTER_NAME_CAP, "Test Look %d", f + 1);
        for (size_t k = 0; k < CL_TABLE_BYTES; ++k)
            g_file_tables[f][k] = (uint8_t)((k * (size_t)(f + 3) + (size_t)f * 17u + (k >> 4)) & 0xFFu);
        for (int j = 0; j < 128; ++j)
            g_file_gamma[f][j] = 100u + (uint32_t)j * 8u + (uint32_t)f * 16u;
        g_file_has_gamma[f] = (f < 2) ? 1u : 0u;
        for (int k = 0; k < 96; ++k)
            g_file_mc_coeff[f][k] = (int16_t)((k % 5) - 2 + f);
        const int32_t ccvals[8] = { 80, 80, 80, 80, 132, 120, 124, 128 };
        for (int c = 0; c < 8; ++c)
            g_file_mc_cc[f][c] = ccvals[c] + f * 4;
        g_file_has_mc[f] = (f < 2) ? 1u : 0u;
    }
}

static struct cl_snap make_snap(const int s[CL_SLOTS])
{
    struct cl_snap snap;
    for (int i = 0; i < CL_SLOTS; ++i) {
        snap.sel[i] = s[i];
        g_sel[i] = s[i];
    }
    return snap;
}

/* ---------------- Assertions for resident-hooks model ---------------- */

static void assert_cave_liveness_invariants(const char *ctx)
{
    uint8_t buf[CL_MC_CODE_SPAN];

    memcpy(buf, cp_view(k_cp_wins[W_23D4B8].va), 48u);
    if (memcmp(buf, k_cp_wins[W_23D4B8].after_new, 48u) == 0)
        CHECK(memcmp(cp_view(CL_HELPER_VA), k_cl_helper_block, CL_HELPER_BLOCK) == 0,
              "%s: main hook live while helper damaged", ctx);

    memcpy(buf, cp_view(k_cp_wins[W_23D8C8].va), 4u);
    if (memcmp(buf, k_cp_wins[W_23D8C8].after_new, 4u) == 0)
        CHECK(memcmp(cp_view(CL_CHECKER_VA), k_cl_checker_block, CL_CHECKER_BLOCK) == 0,
              "%s: bridge live while checker damaged", ctx);

    if (memcmp(cp_view(k_cp_wins[W_42B172].va), k_cl_win_42b172_new, 8u) == 0 ||
        memcmp(cp_view(k_cp_wins[W_42B298].va), k_cl_win_42b298_new, 8u) == 0)
        CHECK(memcmp(cp_view(CL_GSEL_VA), k_cl_gamma_selector_block, CL_GSEL_BLOCK) == 0,
              "%s: gamma call site live while selector cave damaged", ctx);

    int att[3] = { 1, 2, 0 };
    for (int k = 0; k < 3; ++k) {
        uint32_t va; size_t len; const uint8_t *before, *after;
        mc_win_info(att[k], &va, &len, &before, &after);
        (void)before;
        uint8_t cur[8] = { 0 };
        memcpy(cur, cp_view(va), len);
        if (memcmp(cur, after, len) == 0)
            CHECK(memcmp(cp_view(CL_MC_CODE_VA), k_cl_mc_code_block, CL_MC_CODE_SPAN) == 0,
                  "%s: MC window live while MC code cave damaged", ctx);
    }

    if (memcmp(cp_view(CL_REFRESH_CALL_VA), k_cl_refresh_call_new4, 4u) == 0)
        CHECK(memcmp(cp_view(CL_REFRESH_STUB_VA), k_cl_refresh_stub_block, 64u) == 0,
              "%s: refresh call live while stub damaged", ctx);
}

static void assert_ap_stock(const char *ctx)
{
    for (int i = 0; i < AP_W_COUNT; ++i)
        CHECK(memcmp(g_ap_map + k_ap_win[i].off - 64u, g_orig_ap_guard[i],
                     k_ap_win[i].len + 128u) == 0, "%s: AP window %d not stock", ctx, i);
}

static void assert_soft_pass_through(const char *ctx)
{
    const uint8_t *m = cp_view(CL_DATA_VA);
    CHECK(m[0] == 0u && m[1] == 0u && m[2] == 0u && m[3] == 0u,
          "%s: header magic not cleared (%02x%02x)", ctx, m[0], m[1]);
    if (g_gamma_ovr_installed) {
        const uint8_t *gf = cp_view(CL_GFLAGS_VA);
        for (int i = 0; i < 6; ++i)
            CHECK(gf[i] == 0u, "%s: gamma flag %d still 1", ctx, i);
        CHECK(gf[8] == 'G' && gf[9] == 'C', "%s: GCUR marker lost", ctx);
    }
    if (g_mc_installed) {
        const uint8_t *mf = cp_view(CL_MC_FLAGS_VA);
        for (int i = 0; i < 6; ++i)
            CHECK(mf[i] == 0u, "%s: MC flag %d still 1", ctx, i);
        CHECK(mf[8] == 'M' && mf[9] == 'C', "%s: MCUR marker lost", ctx);
    }
    CHECK(g_installed == 0 && g_ap_owned == 0 && g_applied_mask == 0u,
          "%s: g_installed/ap_owned/mask not cleared", ctx);
    assert_ap_stock(ctx);
    assert_cave_liveness_invariants(ctx);
}

/* Assert NO byte outside the 3 small data-flag areas changed across a disable. */
static void assert_only_flag_data_changed(const uint8_t *before_cp, const char *ctx)
{
    for (size_t i = 0; i < CP_RAM_SIZE; ++i) {
        uint32_t va = CP_RAM_LO + (uint32_t)i;
        int in_allowed =
            (va >= CL_DATA_VA && va < CL_DATA_VA + 4u) ||
            (g_gamma_ovr_installed && va >= CL_GFLAGS_VA && va < CL_GFLAGS_VA + 16u) ||
            (g_mc_installed && va >= CL_MC_FLAGS_VA && va < CL_MC_FLAGS_VA + 16u);
        if (!in_allowed) {
            CHECK(g_cp_ram[i] == before_cp[i],
                  "%s: CP byte outside soft-flag regions changed at VA 0x%X (%02x -> %02x) - code/hook touched!",
                  ctx, (unsigned)va, before_cp[i], g_cp_ram[i]);
        }
    }
}

static int default_sel_nonzero[CL_SLOTS] = { 1, 2, 1, 2, 3, 1 };

/* ---------------- Tests ---------------- */

static void test_soft_disable_keeps_code_resident(void)
{
    reset_state_and_memory(2, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    g_patch_op_count = 0;
    g_log_patch_ops = 1;
    cl_do_sync(snap);
    g_log_patch_ops = 0;
    CHECK(g_installed == 1 && g_cp_status == 1, "stage2 install failed (%s)", g_status_note);

    /* Each movw/movt pair must be written in ONE patch call covering both
     * windows (no separate movt-only patch, no torn pointer between calls). */
    for (int i = 0; i < 5; ++i) {
        uint32_t va_w = k_cl_gt_patch_meta[i][0];
        uint32_t va_t = k_cl_gt_patch_meta[i + 5][0];
        int pair_ops = 0, movt_only_ops = 0;
        for (int op = 0; op < g_patch_op_count; ++op) {
            uint32_t a = g_patch_ops[op].addr, l = g_patch_ops[op].len;
            if (a == va_w && a + l >= va_t + 4u)
                ++pair_ops;
            if (a == va_t)
                ++movt_only_ops;
        }
        CHECK(pair_ops == 1, "movw/movt pair %d: expected 1 combined patch call, got %d (addr 0x%X)",
              i, pair_ops, va_w);
        CHECK(movt_only_ops == 0, "pair %d: movt patched in a separate call -> torn pointer window", i);
    }
    for (int i = 0; i < 13; ++i) {
        uint32_t va = k_cl_gt_patch_meta[i][0];
        uint32_t boff = k_cl_gt_patch_meta[i][1];
        size_t len = (size_t)k_cl_gt_patch_meta[i][2];
        CHECK(memcmp(cp_view(va), k_cl_gt_patch_blob + boff, len) == 0,
              "gamma gt window %d final bytes mismatch", i);
    }
    CHECK(g_mc_installed == 1 && g_gamma_ovr_installed == 1, "sub-layers not installed");

    uint8_t *before = (uint8_t *)malloc(CP_RAM_SIZE);
    CHECK(before != NULL, "alloc");
    memcpy(before, g_cp_ram, CP_RAM_SIZE);

    /* All Default -> soft pass-through, NO hook/cave bytes touched */
    int zeros[CL_SLOTS] = { 0 };
    snap = make_snap(zeros);
    cl_do_sync(snap);
    assert_soft_pass_through("all-default soft disable");
    assert_only_flag_data_changed(before, "all-default soft disable");
    CHECK(g_cp_code_owned == 1, "g_cp_code_owned should stay resident");
    CHECK(memcmp(cp_view(k_cp_wins[W_23D4B8].va), k_cl_win_23d4b8_new48, 48u) == 0,
          "main hook was detached on soft disable!");

    /* Re-select filters -> re-activates with ZERO hook window rewrites */
    snap = make_snap(default_sel_nonzero);
    g_hook_window_patches = 0u;
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_applied_mask == 0x3Fu, "re-activation after soft disable failed");
    CHECK(g_hook_window_patches == 0u, "re-activation rewrote %llu hook windows",
          (unsigned long long)g_hook_window_patches);
    CHECK(get_u32le_cp(CL_DATA_VA) == CL_SIX_MAGIC, "header magic not republished");

    /* Switch stage 2 -> 0 via soft pass-through (code stays resident) */
    memcpy(before, g_cp_ram, CP_RAM_SIZE);
    g_stage = 0;
    snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    assert_soft_pass_through("stage=0 soft disable");
    assert_only_flag_data_changed(before, "stage=0 soft disable");
    CHECK(g_cp_code_owned == 1, "stage=0 should leave code resident");

    /* Stage=0 -> Stage=2 re-activation */
    g_stage = 2;
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_cp_status == 1, "stage 0->2 re-activation failed");

    /* mc_stage 2 -> 1 keeps MC hooks installed but flags=0 pass-through */
    g_mc_stage = 1;
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_mc_installed == 1, "mc_stage=1 pass-through test failed");
    for (int i = 0; i < 6; ++i)
        CHECK(cp_view(CL_MC_FLAGS_VA)[i] == 0u, "mc_stage=1 flags not zero");
    /* mc_stage=0 while MC resident -> also pass-through via flags=0 */
    g_mc_stage = 0;
    cl_do_sync(snap);
    CHECK(g_installed == 1, "mc_stage=0 install state should remain active for grids/gamma");
    for (int i = 0; i < 6; ++i)
        CHECK(cp_view(CL_MC_FLAGS_VA)[i] == 0u, "mc_stage=0 flags not zero");

    free(before);
    printf("ok - soft disable keeps all CP hooks/caves resident, 0 code rewrites on re-enable\n");
}

static void test_stage1_behavior_fresh_vs_resident(void)
{
    /* Fresh boot at stage=1: never touches W_42B172/W_42B298 or selector cave. */
    reset_state_and_memory(1, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    CHECK(g_installed == 1, "fresh stage1 install failed");
    CHECK(memcmp(cp_view(k_cp_wins[W_42B172].va), k_cp_wins[W_42B172].before_fl23_dev, 8u) == 0,
          "fresh stage1 patched 0x42B172");
    CHECK(g_gamma_ovr_installed == 0 && !g_mc_installed, "stage1 installed gamma/MC");
    assert_cave_liveness_invariants("fresh stage1");

    /* Switch stage=1 -> stage=2 on camera, then back to stage=1 (resident hooks). */
    g_stage = 2;
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_gamma_ovr_installed == 1, "stage 1->2 failed");
    g_stage = 1;
    cl_do_sync(snap);
    CHECK(g_installed == 1, "stage 2->1 soft grid-only failed");
    CHECK(g_ap_owned == 0, "stage1 should not keep AP patches");
    assert_ap_stock("stage2->1 AP stock");
    for (int i = 0; i < 6; ++i) {
        CHECK(cp_view(CL_GFLAGS_VA)[i] == 0u, "stage1 gamma flags not 0");
        CHECK(cp_view(CL_MC_FLAGS_VA)[i] == 0u, "stage1 MC flags not 0");
    }
    CHECK(memcmp(cp_view(CL_DATA_VA), k_cl_gamma_selector_block, 0) == 0, "noop");
    CHECK(get_u32le_cp(CL_DATA_VA) == CL_SIX_MAGIC, "stage1 grid header not active");
    assert_cave_liveness_invariants("stage2->1 resident");
    printf("ok - stage1 fresh leaves gamma sites stock; stage2->1 hot switch pass-through via flags\n");
}

static void test_foreign_conflicts_rejected_no_writes(void)
{
    reset_state_and_memory(2, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    g_cp_ram[(size_t)(CL_HELPER_VA + 300u - CP_RAM_LO)] = 0xAAu;
    cl_do_sync(snap);
    CHECK(g_installed == 0 && g_cp_code_owned == 0, "foreign code cave not rejected");
    assert_ap_stock("foreign cave conflict");
    assert_cave_liveness_invariants("foreign cave conflict");
    printf("ok - foreign cave conflict rejected without touching anything\n");
}

static void run_install_fault_sweep(int mode)
{
    /* mode 0 = clean reject single op, 1 = ambiguous write+error on patch op,
     *      2 = persistent CP outage from op k until faults cleared. */
    reset_state_and_memory(2, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    g_op_seq = 0u;
    g_log_ops = 1;
    memset(g_op_is_patch_log, 0, sizeof(g_op_is_patch_log));
    cl_do_sync(snap);
    g_log_ops = 0;
    CHECK(g_installed == 1, "profiling install failed");
    uint64_t total_ops = g_op_seq;

    int ran = 0;
    for (uint64_t k = 1u; k <= total_ops; ++k) {
        int is_patch = g_op_is_patch_log[k - 1u];
        if (mode == 1 && !is_patch)
            continue;
        if (mode == 2 && (k % 2u) != 0u)
            continue;

        reset_state_and_memory(2, 2);
        g_op_seq = 0u;
        g_fail_at_op = k;
        g_ambiguous_patch = (mode == 1);
        g_fail_from_op = (mode == 2);
        cl_do_sync(snap);

        /* Must never execute damaged cave code even right after failure. */
        assert_cave_liveness_invariants("mid-failure liveness");
        clear_faults();

        /* Soft disable must now converge to pass-through. */
        CHECK(cl_soft_disable_runtime((uint64_t)(uintptr_t)g_ap_map) == 1,
              "soft disable failed after clearing fault k=%llu mode=%d",
              (unsigned long long)k, mode);
        assert_soft_pass_through("post-fault soft pass-through");

        /* Next sync must self-heal to a working install WITHOUT reboot! */
        snap = make_snap(default_sel_nonzero);
        cl_do_sync(snap);
        CHECK(g_installed == 1 && g_cp_status == 1,
              "self-heal sync failed after injected fault k=%llu mode=%d (note=%s)",
              (unsigned long long)k, mode, g_status_note);
        assert_cave_liveness_invariants("self-healed install");
        ++ran;
    }
    printf("ok - install fault sweep mode=%d: %d cases -> pass-through safe, next sync self-heals\n",
           mode, ran);
}

static void test_fault_sweeps(void)
{
    run_install_fault_sweep(0);
    run_install_fault_sweep(1);
    run_install_fault_sweep(2);
}

static void test_persistent_hook_patch_fault_cannot_break_disable(void)
{
    reset_state_and_memory(2, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    CHECK(g_installed == 1, "baseline install failed");

    /* Block ALL writes to main hook window AND 0x42B172 permanently. */
    g_block_patch_va = k_cp_wins[W_23D4B8].va;
    g_block_patch_len = 8u; /* overlaps 0x42B172 too? windows are far apart; block main window */
    int clean = cl_soft_disable_runtime((uint64_t)(uintptr_t)g_ap_map);
    CHECK(clean == 1, "soft disable failed when main hook window writes blocked!");
    assert_soft_pass_through("hook write blocked soft disable");
    CHECK(g_cp_code_owned == 1, "code still resident expected");

    /* Unblock main, block gamma call site -> still fine */
    clear_faults();
    g_block_patch_va = k_cp_wins[W_42B172].va;
    g_block_patch_len = 8u;
    CHECK(cl_soft_disable_runtime((uint64_t)(uintptr_t)g_ap_map) == 1,
          "soft disable failed when gamma hook writes blocked!");
    assert_soft_pass_through("gamma hook write blocked soft disable");
    clear_faults();
    printf("ok - even un-revertible hook windows never break disable (no hook rewrites done)\n");
}

static void test_guard_lockout_and_ui_recovery_menu_and_sigma(void)
{
    reset_state_and_memory(2, 2);
    /* config default written on NOT_FOUND; guard with attempts=1 -> lockout */
    strcpy(g_mock_files[0].name, "placeholder");
    g_mock_files[0].exists = 0;
    cl_load_config_and_guard();
    CHECK(mock_find_file(CL_CONFIG_FILE) >= 0, "default config.txt not created");
    CHECK(!g_guard_lockout, "unexpected lockout without guard");

    int gi = 1;
    g_mock_files[gi].exists = 1;
    strcpy(g_mock_files[gi].name, CL_GUARD_FILE);
    strcpy(g_mock_files[gi].text, "attempts=1\n");
    g_guard_lockout = 0;
    cl_load_config_and_guard();
    CHECK(g_guard_lockout == 1, "guard attempts=1 did not lock out");

    /* Selections preserved; sync while locked out makes ZERO CP writes on fresh boot. */
    struct cl_snap snap = make_snap(default_sel_nonzero);
    g_op_seq = 0u;
    cl_do_sync(snap);
    CHECK(g_installed == 0 && g_cp_code_owned == 0, "lockout installed code");
    CHECK(memcmp(g_cp_ram, g_orig_cp_ram, CP_RAM_SIZE) == 0,
          "lockout modified fresh CP RAM (must be zero writes)");
    for (int i = 0; i < CL_SLOTS; ++i)
        CHECK(g_sel[i] == default_sel_nonzero[i], "lockout wiped slot selection %d", i);

    /* Slot selection alone must NOT silently bypass the guard lockout. */
    cl_option_changed(0, default_sel_nonzero[0]);
    CHECK(g_guard_lockout == 1 && g_guard_attempts == 1,
          "slot change cleared guard lockout without force refresh");

    /* 1) Recover via MenuUI "Force reset module lock" action */
    g_stage = 0;
    g_mc_stage = 1;
    g_cl_options[CL_OPT_FORCE_UNLOCK_IDX].value = 0;
    cl_force_unlock_action(&g_cl_options[CL_OPT_FORCE_UNLOCK_IDX], NULL);
    CHECK(!g_guard_lockout && g_guard_attempts == 0 && g_pending == 1,
          "MenuUI force reset did not clear guard lockout");
    CHECK(g_stage == 2 && g_mc_stage == 2, "force reset did not restore stage=2 mc_stage=2");
    int ci = mock_find_file(CL_CONFIG_FILE);
    CHECK(ci >= 0 && strstr(g_mock_files[ci].text, "stage=2") != NULL &&
          strstr(g_mock_files[ci].text, "mc_stage=2") != NULL,
          "config.txt not persisted with usable stage/mc_stage");
    int gi_now = mock_find_file(CL_GUARD_FILE);
    CHECK(gi_now >= 0 && strstr(g_mock_files[gi_now].text, "attempts=0") != NULL,
          "guard.txt attempts=0 not persisted");

    /* Apply now with restored usable defaults */
    snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_mc_installed == 1, "install failed after force reset");

    /* Trigger lockout + degraded stage/mc_stage again -> soft pass-through, selections preserved */
    g_guard_lockout = 1;
    g_stage = 0;
    g_mc_stage = 1;
    cl_do_sync(snap);
    assert_soft_pass_through("second lockout pass-through");
    for (int i = 0; i < CL_SLOTS; ++i)
        CHECK(g_sel[i] == default_sel_nonzero[i], "lockout wiped selection after soft disable");

    /* 2) Recover DIRECTLY from SigmaUI page Force Reset button via OK key */
    k_cl_live_page.on_enter(NULL);
    g_cl_page_focus = CL_ROW_FORCE_RESET;
    SigmaUiEvent ev = { .struct_size = sizeof(SigmaUiEvent), .action = SIGMA_UI_ACT_OK, .delta = 0 };
    CHECK(k_cl_live_page.on_event(&ev, NULL) == 1, "SigmaUI OK not consumed");
    CHECK(g_stage == 2 && g_mc_stage == 2 && !g_guard_lockout && g_guard_attempts == 0 && g_pending == 1,
          "SigmaUI OK on force-reset row did not restore usable defaults & unlock");
    CHECK(strstr(g_mock_files[mock_find_file(CL_CONFIG_FILE)].text, "stage=2") != NULL &&
          strstr(g_mock_files[mock_find_file(CL_CONFIG_FILE)].text, "mc_stage=2") != NULL,
          "SigmaUI force reset not persisted to config.txt");
    CHECK(strstr(g_mock_files[mock_find_file(CL_GUARD_FILE)].text, "attempts=0") != NULL,
          "SigmaUI force reset not persisted to guard.txt");

    /* Touch on the button row also triggers the same reset */
    g_stage = 1; g_mc_stage = 0; g_guard_lockout = 1; g_guard_attempts = 3;
    memset(&ev, 0, sizeof(ev));
    ev.struct_size = sizeof(SigmaUiEvent);
    ev.action = SIGMA_UI_ACT_TOUCH_UP;
    ev.x = CL_PAGE_X + 50;
    ev.y = CL_MAIN_TOP + CL_ROW_FORCE_RESET * CL_MAIN_ROW_H + 8;
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_stage == 2 && g_mc_stage == 2 && !g_guard_lockout && g_guard_attempts == 0,
          "SigmaUI touch on force-reset row did not reset lock");

    /* Dial value on focused button row also triggers reset */
    g_stage = 0; g_mc_stage = 1; g_guard_lockout = 1; g_guard_attempts = 2;
    g_cl_page_focus = CL_ROW_FORCE_RESET;
    ev.action = SIGMA_UI_ACT_DIAL_VAL; ev.delta = 1;
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_stage == 2 && g_mc_stage == 2 && !g_guard_lockout && g_guard_attempts == 0,
          "SigmaUI DIAL_VAL on force-reset row did not reset lock");

    /* Slot touch opens file picker; BACK exits picker then page */
    g_cl_page_focus = 0;
    memset(&ev, 0, sizeof(ev));
    ev.struct_size = sizeof(SigmaUiEvent);
    ev.action = SIGMA_UI_ACT_TOUCH_UP;
    ev.x = CL_PAGE_X + 50;
    ev.y = CL_MAIN_TOP + 1 * CL_MAIN_ROW_H + 8; /* slot 2 row */
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_cl_list_mode == 1 && g_cl_list_slot == 1, "slot touch did not open picker");
    ev.action = SIGMA_UI_ACT_BACK;
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_cl_list_mode == 0, "BACK did not close picker");
    CHECK(k_cl_live_page.on_event(&ev, NULL) == 0, "BACK on main page should return 0");

    /* Navigation wraps over 6 slots + 1 button row and never edits stage/mc via focus */
    k_cl_live_page.on_enter(NULL);
    g_cl_page_focus = 0;
    ev.action = SIGMA_UI_ACT_UP; ev.delta = 0;
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_cl_page_focus == CL_ROW_FORCE_RESET, "UP wrap did not land on force-reset row");
    ev.action = SIGMA_UI_ACT_DOWN;
    k_cl_live_page.on_event(&ev, NULL);
    CHECK(g_cl_page_focus == 0, "DOWN wrap did not return to slot 1");

    /* Language table uses MenuUI language codes (en/zh, not zh-CN) and carries
     * Chinese labels for every menu item including the force reset action. */
    CHECK(strcmp(k_cl_langs[0].language, "en") == 0 && strcmp(k_cl_langs[1].language, "zh") == 0,
          "menu lang codes must match MenuUI (en/zh)");
    CHECK(k_cl_langs[1].items == k_cl_texts_zh && k_cl_texts_zh[7].label &&
          strcmp(k_cl_texts_zh[7].label, "强制刷新模块锁") == 0,
          "zh menu table missing 强制刷新模块锁 label");
    CHECK(strcmp(k_cl_texts_zh[0].label, "自定义槽 1") == 0 &&
          strcmp(k_cl_texts_zh[5].label, "自定义槽 6") == 0 &&
          strcmp(k_cl_texts_zh[6].label, "重新扫描滤镜目录") == 0,
          "zh menu slot/rescan labels not localized");

    /* Restart persistence check: simulate module reload reading config.txt */
    g_stage = 2; g_mc_stage = 2;
    cl_load_config_and_guard();
    ci = mock_find_file(CL_CONFIG_FILE);
    CHECK(strstr(g_mock_files[ci].text, "stage=2") && strstr(g_mock_files[ci].text, "mc_stage=2"),
          "reloaded stage/mc_stage inconsistent with config.txt");

    printf("ok - force reset clears stage/mc_stage/attempts + lockout via MenuUI & SigmaUI; zh menu labels present\n");
}

/* ---- Render probe helpers (mock SigmaUiDrawOps) ---- */
static char g_drawn_texts[64][256];
static int g_drawn_ys[64];
static int g_drawn_count;

static void mock_fill_rect(const SigmaUiDrawCtx *ctx, int x, int y, int w, int h, uint32_t argb)
{
    (void)ctx; (void)x; (void)y; (void)w; (void)h; (void)argb;
}
static void mock_draw_rect(const SigmaUiDrawCtx *ctx, int x, int y, int w, int h, int t, uint32_t argb)
{
    (void)ctx; (void)x; (void)y; (void)w; (void)h; (void)t; (void)argb;
}
static void mock_draw_text(const SigmaUiDrawCtx *ctx, int x, int y, const char *text, int fs, uint32_t rgb)
{
    (void)ctx; (void)x; (void)fs; (void)rgb;
    CHECK(g_drawn_count < 64, "too many draw_text calls");
    CHECK(y >= 0 && y < 480, "text drawn outside 480p screen at y=%d", y);
    snprintf(g_drawn_texts[g_drawn_count], sizeof(g_drawn_texts[0]), "%s", text ? text : "");
    g_drawn_ys[g_drawn_count] = y;
    ++g_drawn_count;
}

void cl_test_render_probe(void)
{
    static uint32_t fb[640 * 480];
    SigmaUiDrawCtx ctx = { .fb = fb, .fb_w = 640, .fb_h = 480, .x = 0, .y = 0, .w = 640, .h = 480 };
    SigmaUiDrawOps ops = {
        .struct_size = sizeof(SigmaUiDrawOps),
        .fill_rect = mock_fill_rect,
        .draw_rect = mock_draw_rect,
        .draw_text = mock_draw_text,
    };
    for (int mode = 0; mode < 2; ++mode) {
        g_cl_list_mode = mode;
        g_cl_page_focus = CL_ROW_FORCE_RESET;
        g_drawn_count = 0;
        k_cl_live_page.on_render(&ctx, &ops, NULL);
        if (mode == 0) {
            int found_reset = 0, found_old_stage = 0, found_old_mc = 0;
            for (int i = 0; i < g_drawn_count; ++i) {
                if (strstr(g_drawn_texts[i], "强制刷新模块锁")) found_reset = 1;
                if (strstr(g_drawn_texts[i], "Stage 阶段") ||
                    strstr(g_drawn_texts[i], "stage 0 ")) found_old_stage = 1;
                if (strstr(g_drawn_texts[i], "MC 阶段") ||
                    strstr(g_drawn_texts[i], "mc_stage 0 ")) found_old_mc = 1;
            }
            CHECK(found_reset, "SigmaUI main page did not render 强制刷新模块锁 button");
            CHECK(!found_old_stage && !found_old_mc,
                  "SigmaUI still renders removed Stage/mc_stage controls");
        }
    }
    g_cl_list_mode = 0;
    printf("ok - SigmaUI render draws force-reset lock button within 640x480 bounds\n");
}

static void test_transient_read_and_warm_restart(void)
{
    reset_state_and_memory(2, 2);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    CHECK(g_installed == 1, "baseline install failed");

    uint8_t *snap_cp = (uint8_t *)malloc(CP_RAM_SIZE);
    memcpy(snap_cp, g_cp_ram, CP_RAM_SIZE);

    /* Transient read failure on sync hook check: defer with zero writes */
    g_op_seq = 0u;
    g_fail_at_op = 1u;
    cl_do_sync(snap);
    clear_faults();
    CHECK(memcmp(g_cp_ram, snap_cp, CP_RAM_SIZE) == 0 && g_cp_code_owned == 1,
          "transient read error during hook check modified state");

    /* Watchdog read failure does not count as CP RAM loss */
    g_wd_lost_hits = 2;
    g_wd_last_ms = 0u;
    g_op_seq = 0u;
    g_fail_at_op = 1u;
    cl_watchdog_tick();
    clear_faults();
    CHECK(g_wd_lost_hits == 0, "watchdog counted read failure as CP loss");

    /* Real CP warm restart via cl_do_sync itself (no watchdog needed) */
    memcpy(g_cp_ram, g_orig_cp_ram, CP_RAM_SIZE); /* flash reload: hooks & caves gone */
    cl_do_sync(snap);
    CHECK(g_installed == 1 && g_cp_code_owned == 1, "cl_do_sync did not recover after CP RAM reload");
    CHECK(memcmp(cp_view(k_cp_wins[W_23D4B8].va), k_cl_win_23d4b8_new48, 48u) == 0,
          "main hook missing after warm-reload recovery");

    /* Watchdog-triggered warm restart recovery */
    memcpy(g_cp_ram, g_orig_cp_ram, CP_RAM_SIZE);
    g_wd_last_ms = 0u;
    g_wd_next_try_ms = 0u;
    g_wd_lost_hits = 3;
    g_wd_lost_first_ms = cl_now_ms() - 7000u;
    g_wd_last_gt0 = get_u32le_cp(0x1209480u);
    cl_watchdog_tick();
    CHECK(g_installed == 1 && g_cp_status == 1, "watchdog warm-restart recovery failed");
    free(snap_cp);
    printf("ok - transient reads defer safely; CP RAM reload recovers via sync and watchdog\n");
}

static void test_config_guard_and_abi_guards(void)
{
    reset_state_and_memory(2, 2);
    cl_load_config_and_guard();
    CHECK(g_stage == 2 && g_mc_stage == 2 && !g_guard_lockout, "default config wrong");
    int wc = g_file_write_count;
    g_file_read_rc_override = PILOT_STATUS_IO;
    cl_load_config_and_guard();
    clear_faults();
    CHECK(g_file_write_count == wc, "config.txt overwritten on read error");

    g_file_read_rc_override = PILOT_STATUS_RANGE;
    cl_load_config_and_guard();
    clear_faults();
    CHECK(g_guard_lockout == 1, "unreadable guard file did not fail-safe lock out");

    /* ABI struct_size truncation */
    reset_state_and_memory(2, 2);
    PilotCpMemApi trunc_cp = g_cp_mem_api;
    trunc_cp.struct_size = (uint32_t)offsetof(PilotCpMemApi, patch);
    PilotCpMemApi *pcp = &trunc_cp;
    CHECK(PM_CP_HAS(pcp, read) && !PM_CP_HAS(pcp, patch), "PM_CP_HAS patch boundary wrong");
    g_test_api.cp_mem = &trunc_cp;
    g_sdk = pilot_sdk_bind_cp(&g_sdk_storage, &g_test_api, &kPilotCpTarget_a7c2_fw201);
    struct cl_snap snap = make_snap(default_sel_nonzero);
    g_op_seq = 0u;
    cl_do_sync(snap);
    CHECK(g_installed == 0 && g_op_seq == 0u, "CP ops issued despite truncated patch member");

    trunc_cp.struct_size = (uint32_t)offsetof(PilotCpMemApi, read);
    uint8_t b[8];
    CHECK(cl_cp_read_chunk(CL_HELPER_VA, b, sizeof(b)) == 0 && g_op_seq == 0u,
          "read invoked outside struct_size");
    g_test_api.cp_mem = &g_cp_mem_api;

    PilotApi bad_api = g_test_api;
    bad_api.struct_size = 16u;
    CHECK(pilot_module_init(&bad_api) == PILOT_STATUS_UNSUPPORTED, "init ABI guard failed");

    printf("ok - config/guard fail-safe semantics and PM_CP_HAS ABI boundaries verified\n");
}


static void test_non_fl23_stock_cp_refuses_selector_hooks(void)
{
    reset_state_and_memory(2, 2);
    /* Put pure stock CP pre-images at W_42B172/W_42B298 and stock 0x240832 code */
    for (int idx = 1; idx <= 2; ++idx)
        memcpy(g_cp_ram + (size_t)(k_cp_wins[idx].va - CP_RAM_LO),
               k_cp_wins[idx].before_stock, k_cp_wins[idx].len);
    g_cp_ram[(size_t)(0x240832u - CP_RAM_LO)] = 0x0Cu; /* movs r0, #0xc on stock */
    g_cp_ram[(size_t)(0x240832u - CP_RAM_LO) + 1] = 0x20u;

    struct cl_snap snap = make_snap(default_sel_nonzero);
    cl_do_sync(snap);
    /* Must never BL into gsel on non-FL23 stock CP */
    CHECK(memcmp(cp_view(k_cp_wins[W_42B172].va), k_cl_win_42b172_new, 8u) != 0,
          "0x42B172 attached to gsel on non-FL23 stock CP!");
    CHECK(!g_gamma_ovr_installed, "gamma override marked installed on non-FL23 CP");
    assert_cave_liveness_invariants("non-FL23 stock CP");
    assert_soft_pass_through("non-FL23 stock CP soft pass-through");
    printf("ok - non-FL23 stock CP refuses gsel hooking and stays safe in pass-through\n");
}

static void test_missing_cp_uipc_handler_refused_safely(void)
{
    reset_state_and_memory(2, 2);
    /* Simulate CP flash without the Pilot UIPC v4 patch (stock dispatcher). */
    memset(g_cp_ram + (size_t)(0x004B3B0Au - CP_RAM_LO), 0, 4u);
    memset(g_cp_ram + (size_t)(0x00C63EA4u - CP_RAM_LO), 0, 8u);
    uint8_t *snap = (uint8_t *)malloc(CP_RAM_SIZE);
    CHECK(snap, "snap alloc");
    memcpy(snap, g_cp_ram, CP_RAM_SIZE);

    struct cl_snap s = make_snap(default_sel_nonzero);
    g_op_seq = 0;
    cl_do_sync(s);
    CHECK(g_installed == 0 && g_cp_code_owned == 0,
          "install proceeded without CP UIPC v4 handler");
    CHECK(g_cp_status == PILOT_STATUS_CONFLICT,
          "status not CONFLICT without UIPC handler (%d)", g_cp_status);
    CHECK(memcmp(g_cp_ram, snap, CP_RAM_SIZE) == 0,
          "CP RAM modified although UIPC handler is missing");
    int saw_missing = 0;
    for (int i = 0; i < g_log_ring_pos && i < MAX_LOG_RING; ++i)
        if (strstr(g_log_ring[i % MAX_LOG_RING], "CL_UIPC_MISSING"))
            saw_missing = 1;
    CHECK(saw_missing, "missing UIPC handler not logged");

    /* Outdated 884-byte handler (old 0xC64220 status protocol): must refuse too,
     * because the current core would fall back to v3 and hang the CP. */
    reset_state_and_memory(2, 2);
    memcpy(g_cp_ram + (size_t)(0x00C63EA4u - CP_RAM_LO), k_cp_uipc_old_sig, 16u);
    memcpy(snap, g_cp_ram, CP_RAM_SIZE);
    g_op_seq = 0;
    cl_do_sync(s);
    CHECK(g_installed == 0 && g_cp_status == PILOT_STATUS_CONFLICT,
          "install proceeded with outdated CP UIPC handler (%d)", g_cp_status);
    CHECK(memcmp(g_cp_ram, snap, CP_RAM_SIZE) == 0,
          "CP RAM modified although UIPC handler is outdated");
    int saw_old = 0;
    for (int i = 0; i < MAX_LOG_RING; ++i)
        if (strstr(g_log_ring[i], "CL_UIPC_OLD"))
            saw_old = 1;
    CHECK(saw_old, "outdated UIPC handler not logged");

    /* Restoring the signatures lets a normal install succeed in the same boot. */
    memcpy(g_cp_ram + (size_t)(0x004B3B0Au - CP_RAM_LO), k_cp_uipc_branch_sig, 4u);
    memcpy(g_cp_ram + (size_t)(0x00C63EA4u - CP_RAM_LO), k_cp_uipc_handler_sig, 16u);
    g_uipc_check_done = 0;
    g_uipc_ok = 0;
    cl_do_sync(s);
    CHECK(g_installed == 1 && g_cp_status == 1,
          "install failed after restoring UIPC signatures (%s)", g_status_note);
    free(snap);
    printf("ok - missing CP UIPC v4 handler refused safely (zero CP writes)\n");
}

int main(void)
{
    init_fixtures();
    test_soft_disable_keeps_code_resident();
    test_stage1_behavior_fresh_vs_resident();
    test_foreign_conflicts_rejected_no_writes();
    test_missing_cp_uipc_handler_refused_safely();
    test_non_fl23_stock_cp_refuses_selector_hooks();
    test_fault_sweeps();
    test_persistent_hook_patch_fault_cannot_break_disable();
    test_guard_lockout_and_ui_recovery_menu_and_sigma();
    cl_test_render_probe();
    test_transient_read_and_warm_restart();
    test_config_guard_and_abi_guards();
    printf("test_creative_look_runtime_host: ALL assertions passed (resident + soft pass-through)\n");
    return 0;
}
