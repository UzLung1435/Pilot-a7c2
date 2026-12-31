#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "pilot_compat.h"
#include "pilot_mod_util.h"
#include "pilot_sdk.h"
#include "ai_wb_backend.h"
#include "ai_wb_backend_impl.h"
#include "localization.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define AI_WB_VER "0.1.0-exp.1"
PILOT_MODULE_META("ai_wb", AI_WB_VER, "ai_wb=0.1.0,experimental=1,cfg=1,i18n=1");

#define MODULE_NAME       "ai_wb"
#define MODULE_UI_NAME    "pilot_ai_wb.so"
#define CFG_FILE_NAME     "config.txt"
#define FALLBACK_SD_DIR   "A:/pilot/modules/" MODULE_NAME "/"
#define MIN_FREE_BYTES    (4ull * 1024ull * 1024ull)
#define DET_FRESH_US      1500000ull
#define POLL_US           2000u
#define TIMEOUT_ITERS     600u
#define CB_TIMEOUT_ITERS  6000u

enum {
    S_WR_CB_RAN = 5,
    S_WR_CB_ST  = 6,
    S_EX_CB_RAN = 8,
    S_EX_CB_ST  = 9,
    S_DONE_SEQ  = 10,
    S_CB_STATUS = 20,
    S_CB_RAN    = 21,
};

typedef int (*FsysOpenFn)(const char *, void **, int);
typedef int (*FsysReadFn)(void *, void *, size_t);
typedef int (*FsysCloseFn)(void *);
#define FSYS_OPEN_READ 1

static pthread_mutex_t g_init_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_alpha_lock = PTHREAD_MUTEX_INITIALIZER;
static const PilotApi *g_api = NULL;
static PilotSdk g_sdk_storage;
static const PilotSdk *g_sdk = NULL;
static int g_started = 0;

static int g_ui_registered = 0;
static uint32_t g_state_va = 0u;
static int g_recovering = 0;
static volatile int32_t  g_opt_enabled   = 0;
static volatile int32_t  g_opt_strength  = 0;
static volatile int32_t  g_opt_max_shift = 1;
static volatile int32_t  g_opt_mode      = AI_WB_MODE_MULTISTAGE;
static volatile uint32_t g_auto_alpha    = 0u;

typedef struct {
    int enabled;
    int strength;
    int max_shift;
    int mode;
} AiWbSettings;

static const PilotConfigInt kAiWbCfgFields[] = {
    PILOT_CONFIG_INT(AiWbSettings, enabled,   0, 0, 1),
    PILOT_CONFIG_INT(AiWbSettings, strength,  0, 0, 4),
    PILOT_CONFIG_INT(AiWbSettings, max_shift, 1, 0, 2),
    PILOT_CONFIG_INT(AiWbSettings, mode,      AI_WB_MODE_MULTISTAGE, 0, AI_WB_MODE_MULTISTAGE),
};
static const PilotConfigSchema kAiWbCfgSchema =
    PILOT_CONFIG_SCHEMA(AiWbSettings, kAiWbCfgFields, 128);

static const uint32_t kAlphaLevels[4] = { 64u, 128u, 192u, 256u };
static const float    kMaxShifts[3]   = { 0.10f, 0.15f, 0.25f };

static PilotUiOption g_ui_opts[4];

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000L);
}

static uint32_t clamp_u32(float v, uint32_t lo, uint32_t hi)
{
    if (v <= (float)lo) return lo;
    if (v >= (float)hi) return hi;
    return (uint32_t)(v + 0.5f);
}

static void load_settings(void)
{
    if (!g_sdk || !g_sdk->config || !g_sdk->config->load)
        return;
    AiWbSettings s = { 0, 0, 1, AI_WB_MODE_MULTISTAGE };
    (void)g_sdk->config->load(g_sdk->config, CFG_FILE_NAME, &s, &kAiWbCfgSchema);
    __atomic_store_n(&g_opt_enabled,   s.enabled ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_opt_strength,  s.strength,        __ATOMIC_RELEASE);
    __atomic_store_n(&g_opt_max_shift, s.max_shift,       __ATOMIC_RELEASE);
    __atomic_store_n(&g_opt_mode,      s.mode,            __ATOMIC_RELEASE);
    g_ui_opts[0].value = s.enabled ? 1 : 0;
    g_ui_opts[1].value = s.strength;
    g_ui_opts[2].value = s.max_shift;
    g_ui_opts[3].value = s.mode;
}

static void save_settings(void)
{
    if (!g_sdk || !g_sdk->config || !g_sdk->config->save)
        return;
    AiWbSettings s;
    s.enabled   = (int)__atomic_load_n(&g_opt_enabled,   __ATOMIC_ACQUIRE);
    s.strength  = (int)__atomic_load_n(&g_opt_strength,  __ATOMIC_ACQUIRE);
    s.max_shift = (int)__atomic_load_n(&g_opt_max_shift, __ATOMIC_ACQUIRE);
    s.mode      = (int)__atomic_load_n(&g_opt_mode,      __ATOMIC_ACQUIRE);
    (void)g_sdk->config->save(g_sdk->config, CFG_FILE_NAME, &s, &kAiWbCfgSchema);
}

static void apply_ui_alpha(const AiWbTargetInfo *tgt)
{
    pthread_mutex_lock(&g_alpha_lock);
    uint32_t sva = g_state_va;
    const PilotApi *api = g_api;
    if (!sva || !tgt || !api || !api->cp_mem || !api->cp_mem->write) {
        pthread_mutex_unlock(&g_alpha_lock);
        return;
    }
    uint32_t alpha = 0u;
    if (!g_recovering && __atomic_load_n(&g_opt_enabled, __ATOMIC_ACQUIRE)) {
        int32_t si = __atomic_load_n(&g_opt_strength, __ATOMIC_ACQUIRE);
        if (si < 0) si = 0;
        if (si > 4) si = 4;
        alpha = (si == 0) ? __atomic_load_n(&g_auto_alpha, __ATOMIC_ACQUIRE)
                          : kAlphaLevels[si - 1];
        if (alpha > 256u) alpha = 256u;
    }
    uint8_t word[4];
    pilot_cpmem_wr_le32(word, alpha);
    (void)api->cp_mem->write(sva + tgt->tap_alpha_off, word, sizeof(word));
    pthread_mutex_unlock(&g_alpha_lock);
}

static void set_state_and_recovery(const AiWbTargetInfo *tgt, uint32_t sva, int recovering)
{
    pthread_mutex_lock(&g_alpha_lock);
    g_state_va = sva;
    g_recovering = recovering;
    if (recovering && tgt && sva && g_api && g_api->cp_mem && g_api->cp_mem->write) {
        uint8_t zero_w[4] = { 0 };
        (void)g_api->cp_mem->write(sva + tgt->tap_alpha_off, zero_w, sizeof(zero_w));
    }
    pthread_mutex_unlock(&g_alpha_lock);
}

static void on_opt_change(PilotUiOption *opt, void *user)
{
    if (!opt)
        return;
    int idx = (int)(intptr_t)user;
    if (idx == 0) {
        __atomic_store_n(&g_opt_enabled, opt->value ? 1 : 0, __ATOMIC_RELEASE);
        apply_ui_alpha(ai_wb_backend_target());
    } else if (idx == 1) {
        int32_t v = opt->value;
        if (v < 0) v = 0;
        if (v > 4) v = 4;
        __atomic_store_n(&g_opt_strength, v, __ATOMIC_RELEASE);
        apply_ui_alpha(ai_wb_backend_target());
    } else if (idx == 2) {
        int32_t v = opt->value;
        if (v < 0) v = 0;
        if (v > 2) v = 2;
        __atomic_store_n(&g_opt_max_shift, v, __ATOMIC_RELEASE);
    } else if (idx == 3) {
        int32_t v = opt->value;
        if (v < 0) v = 0;
        if (v > AI_WB_MODE_MULTISTAGE) v = AI_WB_MODE_MULTISTAGE;
        __atomic_store_n(&g_opt_mode, v, __ATOMIC_RELEASE);
    }
    save_settings();
}

static PilotUiOption g_ui_opts[4] = {
    { .label = "AI WB",     .kind = PILOT_UI_OPT_BOOL, .value = 0,                     .on_change = on_opt_change, .user = (void *)(intptr_t)0 },
    { .label = "Strength",  .kind = PILOT_UI_OPT_ENUM, .value = 0,                     .choices = kStrengthChoicesEn, .choice_count = 5u, .on_change = on_opt_change, .user = (void *)(intptr_t)1 },
    { .label = "Max Shift", .kind = PILOT_UI_OPT_ENUM, .value = 1,                     .choices = kShiftChoices,      .choice_count = 3u, .on_change = on_opt_change, .user = (void *)(intptr_t)2 },
    { .label = "Mode",      .kind = PILOT_UI_OPT_ENUM, .value = AI_WB_MODE_MULTISTAGE, .choices = kModeChoicesEn,     .choice_count = 3u, .on_change = on_opt_change, .user = (void *)(intptr_t)3 },
};

static void register_ui_menu(void)
{
    pthread_mutex_lock(&g_init_lock);
    if (!g_ui_registered) {
        const PilotUiMenuSpec spec = {
            .struct_size  = sizeof(PilotUiMenuSpec),
            .options      = g_ui_opts,
            .option_count = sizeof(g_ui_opts) / sizeof(g_ui_opts[0]),
            .langs        = kUiLangs,
            .lang_count   = sizeof(kUiLangs) / sizeof(kUiLangs[0]),
        };
        if (pilot_ui_register_menu(MODULE_UI_NAME, &spec) == PILOT_STATUS_OK)
            g_ui_registered = 1;
    }
    pthread_mutex_unlock(&g_init_lock);
}

static void resolve_sd_dir(const PilotApi *api, char out[128])
{
    out[0] = '\0';
    if (api && api->get_module_dir &&
        api->get_module_dir(MODULE_NAME, out, 128u) == PILOT_STATUS_OK && out[0] != '\0') {
        size_t len = strlen(out);
        if (out[len - 1u] != '/' && len + 1u < 128u) {
            out[len] = '/';
            out[len + 1u] = '\0';
        }
        return;
    }
    strncpy(out, FALLBACK_SD_DIR, 127u);
    out[127u] = '\0';
}

static int stage_file_to_tmp(FsysOpenFn f_open, FsysReadFn f_read, FsysCloseFn f_close,
                             const char *sd_path, const char *dst_path, uint32_t *out_bytes)
{
    void *sf = NULL;
    if (f_open(sd_path, &sf, FSYS_OPEN_READ) != 0 || !sf)
        return -1;
    FILE *df = fopen(dst_path, "wb");
    if (!df) {
        f_close(sf);
        return -2;
    }
    static uint8_t buf[65536];
    uint32_t total = 0u;
    int rc = 0;
    for (;;) {
        int n = f_read(sf, buf, sizeof(buf));
        if (n < 0 || (size_t)n > sizeof(buf)) { rc = -3; break; }
        if (n == 0) break;
        if (fwrite(buf, 1u, (size_t)n, df) != (size_t)n) { rc = -4; break; }
        total += (uint32_t)n;
    }
    if (fclose(df) != 0 && rc == 0)
        rc = -5;
    f_close(sf);
    if (out_bytes) *out_bytes = total;
    return rc;
}

static uint32_t run_cp_cmd(const PilotApi *api, const AiWbTargetInfo *tgt,
                           uint32_t state_va, uint32_t *seq, uint32_t cmd, uint8_t *out_hdr)
{
    uint32_t next_seq = ++(*seq);
    uint8_t mbox[8];
    pilot_cpmem_wr_le32(mbox + 0u, cmd);
    pilot_cpmem_wr_le32(mbox + 4u, next_seq);
    if (api->cp_mem->write(state_va + tgt->mbox_offset, mbox, sizeof(mbox)) != PILOT_STATUS_OK)
        return 0xFEu;
    for (uint32_t i = 0u; i < TIMEOUT_ITERS; ++i) {
        if (api->cp_mem->read(state_va, out_hdr, tgt->state_hdr_bytes) == PILOT_STATUS_OK &&
            pilot_cpmem_rd_le32(out_hdr + S_DONE_SEQ * 4u) == next_seq)
            return 7u;
        pm_sleep_us(POLL_US);
    }
    return 0u;
}

static uint32_t wait_flag(const PilotApi *api, uint32_t state_va,
                          uint32_t flag_idx, uint32_t status_idx,
                          uint32_t max_iters, uint32_t *out_status)
{
    uint8_t buf[4];
    uint32_t ran = 0u, st = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < max_iters; ++i) {
        if (api->cp_mem->read(state_va + flag_idx * 4u, buf, 4u) == PILOT_STATUS_OK) {
            ran = pilot_cpmem_rd_le32(buf);
            if (ran == 1u) {
                if (api->cp_mem->read(state_va + status_idx * 4u, buf, 4u) == PILOT_STATUS_OK)
                    st = pilot_cpmem_rd_le32(buf);
                break;
            }
        }
        pm_sleep_us(POLL_US);
    }
    if (out_status) *out_status = st;
    return ran;
}

static int install_cp_stub(const PilotApi *api, const PilotCpTargetConfig *cfg,
                           const AiWbTargetInfo *tgt, uint32_t *out_state_va,
                           uint32_t *out_code_va)
{
    uint32_t state_va = 0u, code_va = 0u;
    uint8_t *zeros = (uint8_t *)calloc(1u, tgt->state_bytes);
    if (!zeros)
        return -1;
    int rc = -2;
    if (pilot_cpmem_alloc_state(api, cfg, tgt->state_tag, tgt->state_bytes, &state_va) == PILOT_STATUS_OK &&
        pilot_cpmem_write_blob(api, state_va, zeros, tgt->state_bytes) == PILOT_STATUS_OK &&
        pilot_cpmem_alloc_code(api, cfg, tgt->code_tag, tgt->cp_stub_len, &code_va) == PILOT_STATUS_OK) {
        uint8_t *stub = (uint8_t *)malloc(tgt->cp_stub_len);
        if (stub) {
            memcpy(stub, tgt->cp_stub, tgt->cp_stub_len);
            int patched = 0;
            for (uint32_t i = 0u; i + 4u <= tgt->cp_stub_len; i += 4u) {
                if (pilot_cpmem_rd_le32(stub + i) == 0xFEEDC0DEu) {
                    pilot_cpmem_wr_le32(stub + i, state_va);
                    patched = 1;
                    break;
                }
            }
            if (patched && pilot_cpmem_write_blob(api, code_va, stub, tgt->cp_stub_len) == PILOT_STATUS_OK) {
                uint8_t req_ready[4];
                pilot_cpmem_wr_le32(req_ready, 1u);
                (void)api->cp_mem->write(state_va + tgt->mbox_offset + 8u, req_ready, 4u);
                *out_state_va = state_va;
                *out_code_va  = code_va;
                rc = 0;
            }
            free(stub);
        }
    }
    free(zeros);
    return rc;
}

static int run_single_net(const PilotApi *api, const AiWbTargetInfo *tgt,
                          uint32_t state_va, uint32_t *seq,
                          uint8_t *job_buf, uint8_t *state_hdr,
                          uint8_t *sentinel_buf, uint8_t *out_all,
                          uint32_t *out_ex_cb)
{
    memset(sentinel_buf, 0xAA, tgt->out_bytes);
    memset(out_all, 0, tgt->out_bytes);
    ai_wb_backend_build_job(job_buf, tgt->job_bytes, tgt->net_id);

    if (api->cp_mem->write(state_va + tgt->job_offset, job_buf, tgt->job_bytes) != PILOT_STATUS_OK)
        return -1;
    (void)pilot_cpmem_write_blob(api, state_va + tgt->out_offset, sentinel_buf, tgt->out_bytes);
    uint32_t ep    = run_cp_cmd(api, tgt, state_va, seq, tgt->cmd_run_npu, state_hdr);
    uint32_t wr_cb = (ep == 7u) ? pilot_cpmem_rd_le32(state_hdr + S_WR_CB_RAN * 4u) : 0u;
    uint32_t wr_st = (ep == 7u) ? pilot_cpmem_rd_le32(state_hdr + S_WR_CB_ST * 4u)  : 0xFFFFFFFFu;
    uint32_t ex_cb = (ep == 7u) ? pilot_cpmem_rd_le32(state_hdr + S_EX_CB_RAN * 4u) : 0u;
    uint32_t ex_st = (ep == 7u) ? pilot_cpmem_rd_le32(state_hdr + S_EX_CB_ST * 4u)  : 0xFFFFFFFFu;
    if (out_ex_cb) *out_ex_cb = ex_cb;
    if (ep != 7u)                   return -3;
    if (wr_cb != 1u || wr_st != 0u) return -2;
    if (ex_cb != 1u || ex_st != 0u) return -3;
    if (api->cp_mem->read(state_va + tgt->out_offset, out_all, tgt->out_bytes) != PILOT_STATUS_OK)
        return -4;
    return 0;
}

static void *worker(void *unused)
{
    (void)unused;
    const PilotApi *api = g_api;
    const AiWbTargetInfo *tgt = ai_wb_backend_target();
    PilotCpTargetConfig cfg = PILOT_ACTIVE_CP_TARGET_CONFIG;
    PilotCpCaveRange code_cave = cfg.code_caves[0];
    uint32_t state_va = 0u, code_va = 0u;
    uint8_t tap_bl[4] = { 0 };
    char sd_dir[128], sd_archive[192], stage_path[128];

    pm_emit_log(api, "AIWB start ver=" AI_WB_VER);
    register_ui_menu();
    if (!(api->feature_flags & PILOT_FEATURE_CP_MEMORY) || !api->cp_mem ||
        !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        pm_emit_log(api, "AIWB fail cp_memory_missing");
        return NULL;
    }

    uintptr_t appfw_base = (uintptr_t)pm_find_so_base("appFw.so");
    AiWbHub *hub = ai_wb_hub_acquire(api);
    if (!hub) {
        pm_emit_log(api, "AIWB fail hub_unavailable");
        return NULL;
    }
    uint32_t my_epoch = 0u;
    if (hub->ensure_hook(hub, 1, &my_epoch) != 0) {
        pm_emit_log(api, "AIWB fail hub_hook");
        return NULL;
    }

    uint8_t *state_hdr    = (uint8_t *)calloc(1u, tgt->state_hdr_bytes);
    uint8_t *job_buf      = (uint8_t *)calloc(1u, tgt->job_bytes);
    uint8_t *in_buf       = (uint8_t *)calloc(1u, tgt->in_bytes);
    uint8_t *out_all      = (uint8_t *)calloc(1u, tgt->out_bytes);
    uint8_t *sentinel_buf = (uint8_t *)calloc(1u, tgt->out_bytes);
    uint8_t *path_buf     = (uint8_t *)calloc(1u, tgt->path_max_bytes);
    if (!state_hdr || !job_buf || !in_buf || !out_all || !sentinel_buf || !path_buf)
        return NULL;

    resolve_sd_dir(api, sd_dir);
    snprintf(sd_archive, sizeof(sd_archive), "%s%s", sd_dir, tgt->archive_name);

    static const char *const kCandidates[] = {
        "/tmp_wbshd/pilot", "/tmp_wbshd", "/dev/shm", "/tmp_network", "/tmp"
    };
    FsysOpenFn  f_open  = (FsysOpenFn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    FsysReadFn  f_read  = (FsysReadFn)dlsym(RTLD_DEFAULT, "Fsys_Read");
    FsysCloseFn f_close = (FsysCloseFn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    if (!f_open || !f_read || !f_close) {
        pm_emit_log(api, "AIWB fail no_fsys_syms");
        return NULL;
    }

    int found = 0;
    for (size_t i = 0u; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        struct statvfs sv;
        if (statvfs(kCandidates[i], &sv) == 0 &&
            (unsigned long long)sv.f_bavail * (unsigned long long)sv.f_frsize >= MIN_FREE_BYTES) {
            snprintf(stage_path, sizeof(stage_path), "%s/%s", kCandidates[i], tgt->archive_name);
            found = 1;
            break;
        }
    }
    uint32_t staged = 0u;
    if (!found || stage_file_to_tmp(f_open, f_read, f_close, sd_archive, stage_path, &staged) != 0 ||
        staged < 0x10000u) {
        unlink(stage_path);
        pm_emit_log(api, "AIWB fail stage_archive");
        return NULL;
    }

    code_cave.requires_rodata_unlock = 0u;
    cfg.code_caves = &code_cave;
    cfg.code_cave_count = 1u;
    cfg.rodata_unlock_enabled = 0u;

    (void)hub->lock_npu(hub);
    if (install_cp_stub(api, &cfg, tgt, &state_va, &code_va) != 0 ||
        hub->set_slot(hub, AI_WB_HUB_SLOT, code_va | 1u) != 0) {
        hub->unlock_npu(hub);
        unlink(stage_path);
        pm_emit_log(api, "AIWB fail stub_install");
        return NULL;
    }
    hub->unlock_npu(hub);

    uint32_t reg_count = 0u;
    for (uint32_t w = 0u; w < 100u; ++w) {
        uint8_t hdr[12];
        if (api->cp_mem->read(tgt->registry_va, hdr, sizeof(hdr)) == PILOT_STATUS_OK) {
            reg_count = pilot_cpmem_rd_le32(hdr + 8u);
            if (reg_count >= tgt->min_reg_count) break;
        }
        pm_sleep_us(100000u);
    }
    if (reg_count < tgt->min_reg_count) {
        unlink(stage_path);
        pm_emit_log(api, "AIWB stop runtime_not_ready");
        return NULL;
    }

    size_t sp_len = strlen(stage_path);
    if (sp_len + 1u > tgt->path_max_bytes) {
        unlink(stage_path);
        pm_emit_log(api, "AIWB fail path_too_long");
        return NULL;
    }
    memcpy(path_buf, stage_path, sp_len + 1u);
    (void)api->cp_mem->write(state_va + tgt->path_offset, path_buf, tgt->path_max_bytes);

    uint32_t cmd_seq = 0u;
    (void)hub->lock_npu(hub);
    uint32_t lp = run_cp_cmd(api, tgt, state_va, &cmd_seq, tgt->cmd_load_pkg, state_hdr);
    uint32_t cb_st = 0xFFFFFFFFu;
    uint32_t cb_ran = (lp == 7u) ? wait_flag(api, state_va, S_CB_RAN, S_CB_STATUS, CB_TIMEOUT_ITERS, &cb_st) : 0u;
    hub->unlock_npu(hub);
    unlink(stage_path);

    uint32_t net_state = 0xFFFFFFFFu;
    ai_wb_backend_query_net_state(api, tgt->registry_va, tgt->net_id, &net_state);
    if (lp != 7u || cb_ran != 1u || cb_st != 0u || net_state != 3u) {
        pm_emit_log(api, "AIWB fail load");
        return NULL;
    }

    /* Install persistent WB hook (starts with alpha=0 observe-only). */
    uint8_t tap_zeros[64] = { 0 };
    (void)api->cp_mem->write(state_va + tgt->tap_offset, tap_zeros, sizeof(tap_zeros));
    int tap_p = 0;
    if (pilot_cpmem_encode_thumb2_branch(tgt->hook_site_va, code_va + tgt->cp_hook_off, 1, tap_bl) == 0) {
        for (uint32_t t = 0u; t < 5u; ++t) {
            if (pm_cp_patch_idempotent(api, tgt->hook_site_va, tgt->hook_orig, tap_bl, 4u, NULL, NULL) == PILOT_STATUS_OK) {
                tap_p = 1;
                break;
            }
            pm_sleep_us(200000u);
        }
    }
    if (!tap_p) {
        pm_emit_log(api, "AIWB fail hook");
        return NULL;
    }
    for (uint32_t t = 0u; t < 5u; ++t) {
        if (pm_cp_patch_idempotent(api, tgt->hook_aux_site_va, tgt->hook_aux_orig,
                                   tgt->hook_aux_patch, 4u, NULL, NULL) == PILOT_STATUS_OK)
            break;
        pm_sleep_us(200000u);
    }

    static AiWbBackendCtx ctx;
    if (ai_wb_backend_init(&ctx) != 0) {
        pm_emit_log(api, "AIWB fail backend_init");
        return NULL;
    }

    set_state_and_recovery(tgt, state_va, 0);
    apply_ui_alpha(tgt);
    register_ui_menu();
    pm_emit_log(api, "AIWB ready");

    int32_t prev_mode = -1;
    uint32_t consec_err = 0u;

    while (consec_err < 5u) {
        /* 1. Pause cleanly outside shooting modes. */
        if (!ai_wb_backend_is_shooting(api, appfw_base)) {
            pm_sleep_us(250000u);
            continue;
        }

        /* 2. Detect warm reboot / soft power-off via hub epoch or restored stock bytes. */
        uint32_t cur_epoch = my_epoch;
        (void)hub->ensure_hook(hub, 0, &cur_epoch);
        uint8_t cur_bytes[4] = { 0 };
        int wiped = (api->cp_mem->read(tgt->hook_site_va, cur_bytes, 4u) == PILOT_STATUS_OK &&
                     memcmp(cur_bytes, tgt->hook_orig, 4u) == 0);
        if (cur_epoch != my_epoch || wiped) {
            if (!ai_wb_backend_npu_ready(api) || hub->ensure_hook(hub, 1, &cur_epoch) != 0) {
                pm_sleep_us(250000u);
                continue;
            }
            set_state_and_recovery(tgt, state_va, 1);
            (void)hub->lock_npu(hub);
            uint32_t n_state = 0u, n_code = 0u;
            int ok = (install_cp_stub(api, &cfg, tgt, &n_state, &n_code) == 0 &&
                      pilot_cpmem_encode_thumb2_branch(tgt->hook_site_va, n_code + tgt->cp_hook_off, 1, tap_bl) == 0);
            if (ok) {
                state_va = n_state;
                code_va  = n_code;
                (void)hub->set_slot(hub, AI_WB_HUB_SLOT, code_va | 1u);
                set_state_and_recovery(tgt, state_va, 1);
                cmd_seq = 0u;
                uint32_t id_st = 0xFFFFFFFFu;
                ai_wb_backend_query_net_state(api, tgt->registry_va, tgt->net_id, &id_st);
                if (id_st != 3u) {
                    uint32_t rbytes = 0u;
                    if (stage_file_to_tmp(f_open, f_read, f_close, sd_archive, stage_path, &rbytes) == 0 &&
                        rbytes >= 0x10000u) {
                        (void)api->cp_mem->write(state_va + tgt->path_offset, path_buf, tgt->path_max_bytes);
                        uint32_t rlp = run_cp_cmd(api, tgt, state_va, &cmd_seq, tgt->cmd_load_pkg, state_hdr);
                        uint32_t rcst = 0xFFFFFFFFu;
                        if (rlp == 7u)
                            (void)wait_flag(api, state_va, S_CB_RAN, S_CB_STATUS, CB_TIMEOUT_ITERS, &rcst);
                        unlink(stage_path);
                    }
                }
            }
            hub->unlock_npu(hub);
            if (!ok) {
                pm_sleep_us(250000u);
                continue;
            }
            (void)pm_cp_patch_idempotent(api, tgt->hook_site_va, tgt->hook_orig, tap_bl, 4u, NULL, NULL);
            (void)pm_cp_patch_idempotent(api, tgt->hook_aux_site_va, tgt->hook_aux_orig,
                                         tgt->hook_aux_patch, 4u, NULL, NULL);
            my_epoch = cur_epoch;
            ai_wb_backend_reset_temporal(&ctx);
            consec_err = 0u;
        }

        if (!ai_wb_backend_npu_ready(api)) {
            pm_sleep_us(250000u);
            continue;
        }

        /* 3. Yield cleanly when higher-priority workload is active. */
        if (ai_wb_hub_should_yield(hub)) {
            pm_sleep_us(60000u);
            continue;
        }

        uint8_t tap_cp[8] = { 0 };
        (void)api->cp_mem->read(state_va + tgt->tap_offset, tap_cp, sizeof(tap_cp));
        uint32_t stock_w = pilot_cpmem_rd_le32(tap_cp + 0u);
        uint32_t app_w   = pilot_cpmem_rd_le32(tap_cp + 4u);
        uint32_t stock0  = stock_w & 0xFFFFu;
        uint32_t stock1  = stock_w >> 16;
        uint32_t base0   = stock0 ? stock0 : ((app_w & 0xFFFFu) ? (app_w & 0xFFFFu) : tgt->default_rg);
        uint32_t base1   = stock1 ? stock1 : ((app_w >> 16) ? (app_w >> 16) : tgt->default_bg);

        int32_t mode = __atomic_load_n(&g_opt_mode, __ATOMIC_ACQUIRE);
        if (mode < 0) mode = 0; else if (mode > AI_WB_MODE_MULTISTAGE) mode = AI_WB_MODE_MULTISTAGE;
        if (prev_mode != mode) {
            ai_wb_backend_reset_temporal(&ctx);
            prev_mode = mode;
        }

        /* 4. Capture & preprocess frame. */
        float clip_frac = 0.0f;
        if (ai_wb_backend_capture_and_preprocess(&ctx, api, in_buf, tgt->in_bytes, &clip_frac) != 0) {
            ++consec_err;
            pm_sleep_us(250000u);
            continue;
        }

        /* 5. Submit inference on the shared bus. */
        if (hub->trylock_npu(hub) != 0) {
            pm_sleep_us(50000u);
            continue;
        }
        if (pilot_cpmem_write_blob(api, state_va + tgt->in_offset, in_buf, tgt->in_bytes) != PILOT_STATUS_OK) {
            hub->unlock_npu(hub);
            ++consec_err;
            pm_sleep_us(250000u);
            continue;
        }
        uint32_t ex_cb = 0u;
        int nr = run_single_net(api, tgt, state_va, &cmd_seq, job_buf, state_hdr,
                                sentinel_buf, out_all, &ex_cb);
        hub->unlock_npu(hub);
        if (nr != 0) {
            if (nr != -2 && !(nr == -3 && ex_cb == 0u))
                ++consec_err;
            pm_sleep_us((nr == -2) ? 500000u : 250000u);
            continue;
        }
        consec_err = 0u;

        /* 6. Decode model output. */
        AiWbEstimate est;
        ai_wb_backend_decode(&ctx, out_all, tgt->out_bytes, (int)mode, (float)base0, (float)base1, &est);
        if (est.failed) {
            set_state_and_recovery(tgt, state_va, 1);
            ai_wb_backend_reset_temporal(&ctx);
            __atomic_store_n(&g_auto_alpha, 0u, __ATOMIC_RELEASE);
            pm_sleep_us(250000u);
            continue;
        }

        /* 7. Optional cross-module subject hint. */
        int det_human = ai_wb_hub_has_human(hub, now_us(), DET_FRESH_US);

        /* 8. Blend & clamp, then write target word BEFORE alpha. */
        int32_t sidx = __atomic_load_n(&g_opt_max_shift, __ATOMIC_ACQUIRE);
        if (sidx < 0) sidx = 0; else if (sidx > 2) sidx = 2;
        int32_t si_now = __atomic_load_n(&g_opt_strength, __ATOMIC_ACQUIRE);
        if (si_now < 0) si_now = 0; else if (si_now > 4) si_now = 4;
        uint32_t manual_alpha = (si_now == 0) ? 0u : kAlphaLevels[si_now - 1];

        AiWbBlendOut bl;
        ai_wb_backend_blend(&ctx, &est, (float)base0, (float)base1, clip_frac,
                            det_human, (int)si_now, manual_alpha, kMaxShifts[sidx], &bl);

        uint32_t ai0 = clamp_u32(bl.ai_rg, tgt->out_min, tgt->out_max);
        uint32_t ai1 = clamp_u32(bl.ai_bg, tgt->out_min, tgt->out_max);
        uint8_t ai_word[4];
        pilot_cpmem_wr_le32(ai_word, (ai0 & 0xFFFFu) | ((ai1 & 0xFFFFu) << 16));
        (void)api->cp_mem->write(state_va + tgt->tap_ai_off, ai_word, sizeof(ai_word));

        __atomic_store_n(&g_auto_alpha, bl.auto_w, __ATOMIC_RELEASE);
        set_state_and_recovery(tgt, state_va, 0);
        apply_ui_alpha(tgt);

        pm_sleep_us(250000u);
    }

    pm_emit_log(api, "AIWB stopped_on_consec_err");
    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    pthread_mutex_lock(&g_init_lock);
    if (!g_started) {
        g_api = api;
        g_sdk = pilot_sdk_bind(&g_sdk_storage, api);
        load_settings();
        pthread_mutex_unlock(&g_init_lock);
        register_ui_menu();
        pthread_mutex_lock(&g_init_lock);
        if (!g_started) {
            pthread_t th;
            if (pthread_create(&th, NULL, worker, NULL) == 0) {
                pthread_detach(th);
                g_started = 1;
            }
        }
    }
    pthread_mutex_unlock(&g_init_lock);
    return PILOT_STATUS_OK;
}
