/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: MIT
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * 4K / 5.76K OpenGate research: https://github.com/ArcaneLantern/a6700-open-gate-test
 * Initial A6700 port: @resaviewsgit (Instagram @resaviews)
 */
/* A6700 Unified Video Modes Pilot Module
 *   (Stock / 2K OpenGate / 6K HS / 1080p 6K OS / 4K OpenGate / 5.76K OpenGate)
 *
 * Combines:
 *   - 2K OpenGate (1920x1280 3:2 on HD 24-60p)
 *   - 6K HS (5760x3240 on XAVC HS 24p NTSC / 50p PAL)
 *   - 1080p 6K OS (5952x3348 full readout on HD 24-60p)
 *   - 4K OpenGate (3840x2560 3:2 on 24p/25p/50p PAL, HS/S/S-I) — Credits: GitHub @resaviewsgit, Instagram @resaviews
 *   - 5.76K OpenGate (5760x3840 3:2 on 24p/25p) — Credits: GitHub @resaviewsgit, Instagram @resaviews
 * into a single mutually-exclusive module:
 *   - Video Mode and session-only Temporal and Spatial NR menu options
 *   - Natural 100% mutual exclusion (never collides on CP idx3/idx10 or 3:2 VDF)
 *   - Single config.txt ("mode=0|1|2|3|4|5"), single worker thread (zero CP DMA race)
 *   - Native 0x260 Processing Dialog during hot-switch
 *   - Dynamic native Movie File Format menu text overrides via pilot_menu_ui
 *   - Automatic appFw pipeline reload: movie format (0xCA), display setup
 *     (0x32E for 4K and 5.76K OpenGate), and display output update (0x32F).
 */

#define _GNU_SOURCE
#include "pilot_mod_util.h"
#include "pilot_pm_hook.h"
#include "pilot_sdk.h"
#include "pilot_ap_hook.h"
#include "pilot_ui_fn.h"
#include "video_mode_patches.h"
#include "og_ddx.h"
#include "lcd_refresh_state.h"
#include "cp_2k_og_tables.h"
#include "cp_1080p_os_tables.h"
#include "al6k_tables.h"
#include "al3k_tables.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

PILOT_MODULE_META("video_modes", "0.2.0", "pm_hub=1,hs50=150/250/300,hs24=100/150/200,og3k=3072x2048,og2k=col4+375si+320m+pin1,proxy=1152x768+1536x1024,nocp,iif_reload,cp_dcache,pb_guard,rec_guard2,ddx_unit_fix")

#define MODULE_SO_NAME    "pilot_video_modes.so"
#define CONFIG_FILE_NAME  "config.txt"

#include "stock_boot_diagnostic.h"
#include "og_lifecycle.h"
#include "lcd_dial_setup.h"
#include "sq_guard.h"
#include "video_mode_menu.h"
#include "og_playback.h"

static const char *const kModeNames[VMODE_COUNT] = {
    "Stock",
    "2K OpenGate (24-100p)",
    "6K 420 (24/50p)",
    "1080p (6K OS)",
    "4K OpenGate (24/25/50p)",
    "5.76K OpenGate (24p/25p)",
    "3K OpenGate (3072x2048)"
};

/* --- Shared hardware bases --- */
#define AVCAM_BASE_PHYS   0x401000000ULL

/* --- 6K constants --- */
#define TARGET_6K_W       5760u
#define TARGET_6K_H       3240u
#define TARGET_6K_STRIDE  8640u
#define TARGET_6K_VCORE0  1632u
#define MPR_ROW5_OFF      0x27E60CULL /* XAVC HS 4K 4:2:0 10-bit */
#define MPR_ROW7_OFF      0x27E63CULL /* XAVC HS 4K 4:2:2 10-bit */
#define AVCAM_TIER3_OFF   0x393678ULL
#define CC_ROW_LEN        0x90u
#define ES_ROW_LEN        0x100u
#define AVCAM_6K_COUNT    17u

#define CP_IDX3_VA        0x0199ECBCULL /* 16B: 4K UHD output slot */
#define CP_IDX5_VA0       0x0199ECDCULL /* 4B:  HD output slot 0 */
#define CP_IDX5_VA1       0x0199ECE4ULL /* 4B:  HD output slot 1 */
#define CP_PIN1_REQ_WH_VA  0x010BF22CULL /* 8B:  InfraBB Pin 1 NotifyOutputRequest (W, H) */
#define CP_PIN2_REQ_WH_VA  0x010BF23CULL /* 8B:  InfraBB Pin 2 NotifyOutputRequest (W, H) */
#define CP_PIN3_REQ_WH_VA  0x010BF24CULL /* 8B:  InfraBB Pin 3 NotifyOutputRequest (W, H) */
#define CP_SLOT1_IMG_WH_VA 0x010B8A38ULL /* 8B:  InfraImaging Slot 1 stored (W, H) */
#define CP_SLOT2_IMG_WH_VA 0x010B8A50ULL /* 8B:  InfraImaging Slot 2 stored (W, H) */
#define CP_SLOT3_IMG_WH_VA 0x010B8A68ULL /* 8B:  InfraImaging Slot 3 stored (W, H) */
#define CP_SYNCTGT_S1_WH_VA 0x01696568ULL /* 8B: SyncTgt+0xB48 Slot 1 clamping (W, H) */
#define CP_SYNCTGT_S2_WH_VA 0x0169657CULL /* 8B: SyncTgt+0xB48 Slot 2 clamping (W, H) */
#define CP_SYNCTGT_S3_WH_VA 0x01696590ULL /* 8B: SyncTgt+0xB48 Slot 3 clamping (W, H) */
#define CP_VDF_YC0_WH_VA   0x010C4888ULL /* 8B:  VdfYcPinManager[0] cached YC (W, H) */
#define CP_VDF_YC1_WH_VA   0x010C48A4ULL /* 8B:  VdfYcPinManager[1] cached YC (W, H) */
#define CP_VDF_YC2_WH_VA   0x010C48C0ULL /* 8B:  VdfYcPinManager[2] cached YC (W, H) */
#define CP_CALCRCOUT_VA    0x016964A4ULL /* 128B: CalcRcOut slot table & map[4] */
#define CP_SCALER_UNITS   0x0199EEB0ULL /* 1B:  0 -> 3 (4 scaler units) */
#define CP_BLK_IDX_TBL    0x02579D00ULL
#define CP_BLK_HDR_ARR    0x023A3D00ULL
#define CP_UNIT_ROW_446   0x025B71D8ULL
#define CP_UNIT_ROW_498   0x025B72B0ULL
#define CP_5F2_NEW_SIZE   0x02180000u   /* 33.50 MiB x 3 = 100.5 MiB <= 102 MiB (parent 0x39) */
#define CP_57F_NEW_SIZE   0x02200000u   /* 34.00 MiB x 2 = 68.0 MiB <= 71 MiB (parent 0x6fa) */

/* --- appFw sequence reload offsets (ILCE-6700 2.00) --- */
#define APPFW_GET_SEQ_MGR_OFF       0x328B434ULL
#define APPFW_SET_REQ_SYSMODE_OFF   0x2D89DD4ULL
#define APPFW_SEQ_SET_MOVIE_FMT_OFF 0x33164ACULL
#define APPFW_SEQ_MODE_TRANS_OFF    0x32E193CULL
#define APPFW_SEQ_DISP_SETUP_OFF    0x33B6168ULL
#define APPFW_SEQ_DISP_UPDATE_OFF   0x33CDE20ULL
#define APPFW_SET_PANEL_OUT_OFF     0x3494384ULL /* void (*)(const u32 req[6], u32 *status_out) */
#define APPFW_PANEL_OUT_PENDING_OFF 0x34B8534ULL
#define APPFW_ENTER_REC_MOVIE_OFF     0x34096ECULL /* outer sequence_mode_transition (0x25) */
#define APPFW_SEQ_START_MOVIE_REC_OFF 0x32E2CC8ULL /* enqueue sequence_start_movie_recording (0x31) */
#define APPFW_REQ_START_REC_1DB3_OFF  0x2E15704ULL /* REQ 0x1DB3 start movie rec (sets AP UI 0xa17/0xa19/0xa1b + seq 0x31) */
#define APPFW_REQ_START_REC_1DB1_OFF  0x2E3D20CULL /* REQ 0x1DB1 start movie rec from PB/trans (sets AP UI + seq 0x31) */
#define APPFW_VDF_CALL_OFF          0x34AD058ULL /* VDF IPC call wrapper */
#define APPFW_YUV_LAYOUT_CALLER     0x034B8E58u  /* SET_YUV_LAYOUT (0x200D:0x014C) return RVA */
#define CP_VDF_DEV_LCD_DIRTY_VA     0x01214752ULL /* CP_VDF_DEV_LCD_BASE(0x01214658) + 0xFA */
/* Native lookup checks both the running slot and the queue under their lock. */
#define APPFW_SEQ_FIND_PENDING_OFF  0x328BA30ULL
#define APPFW_SYSMODE_OFF           0x8D2E298ULL /* u32: 2=REC_STILL, 3=REC_MOVIE, 4=PLAY_STILL */
#define APPFW_MOVIE_REC_STATE_OFF   0x8D3E104ULL /* u32: 0xa18 movie_recording_state (0=idle) */
#define APPFW_MOVIE_REC_STATE2_OFF  0x8D3E114ULL /* u32: 0xa19 movie_recording_state_2nd (1=active) */
#define APPFW_MOVIE_REC_HAITA_OFF   0x8D3E124ULL /* u32: 0xa1a movie_recording_state_haita (2=standby, 1=rec) */
#define APPFW_MOVIE_REC_STARTED_OFF 0x8D3E134ULL /* u32: 0xa1b is_started_sequence_start_movie_recording */
#define APPFW_PANEL_OUT_OFF         0x8D62CF8ULL /* u32: 0=EVF, 1=LCD, 2=OFF (from 0x2F876A8) */
#define APPFW_SEQ_ID_MODE_TRANS     0x25u
#define APPFW_SEQ_ID_MOVIE_FMT      0xCAu
#define APPFW_SEQ_ID_DISP_SETUP     0x32Eu
#define APPFW_SEQ_ID_DISP_UPDATE    0x32Fu
#define APPFW_SEQ_ID_PS_START       0x38u /* sequence_req_start_power_save_for_movie_menu */
#define APPFW_SEQ_ID_PS_END         0x39u /* sequence_req_end_power_save_for_movie_menu */

/* --- Sony UI Movie File Format RIDs (string_*_func_j.uxc, ILCE-6700 2.00) --- */
#define RID_XAVC_HS_4K              0x0200856Fu
#define RID_XAVC_S_4K               0x0200851Eu
#define RID_XAVC_SI_4K              0x020086B8u
#define RID_XAVC_S_HD               0x02008455u
#define RID_XAVC_SI_HD              0x0200898Au
#define RID_HD_100M_420_8B          0x0200809Au /* "100M 4:2:0 8bit" */
#define RID_HD_100M_420_8B_DESC     0x020089F2u /* description for 100M 4:2:0 8bit */
#define RID_HD_60M_420_8B           0x02008182u /* "60M 4:2:0 8bit" */
#define RID_HD_60M_420_8B_DESC      0x02008AF2u /* description for 60M 4:2:0 8bit */

enum {
    OG2K_100P_STOCK = 0,
    OG2K_100P_320M  = 1,
    OG2K_100P_375M  = 2,
    OG2K_100P_COUNT = 3,
};

static pthread_mutex_t g_init_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_state_cond = PTHREAD_COND_INITIALIZER;

static const PilotApi *g_api = 0;
static PilotSdk g_sdk_storage;
static const PilotSdk *g_sdk;
static int g_started       = 0;
static int g_cp_ready      = 0;
static int g_desired_mode  = VMODE_STOCK;
static int g_applied_mode  = VMODE_STOCK;
static int g_og2k_100p_desired = OG2K_100P_375M;
static int g_og2k_100p_applied = OG2K_100P_STOCK;
static int g_og2k_100p_toast = 0;
static int g_lcd_refresh_running = 0;
static int g_active_og_lcd = 0;
static u32 g_yuv_layout_events = 0;
static int g_switch_blocked = 0;
static int g_stock_saved_for_restart = 0;
static volatile int g_in_vmod_switch = 0;
static volatile int g_hook_unpatching = 0;
static int g_native_fmt_ext_ready = 0;
static int g_native_menu_enabled = 1;
static int g_refresh_menu_filter = 0;
static u32 g_pending_stock_format = 0;
static u64 g_appfw_base = 0;
static PilotPmHub *g_pm_hub = NULL;
static int g_pm_handle = -1;
static int g_pm_hooks_active = 0;
static volatile int g_pm_resume_pending = 0;

static inline int native_fmt_ext_active(void) {
    return g_native_fmt_ext_ready &&
           __atomic_load_n(&g_native_menu_enabled, __ATOMIC_ACQUIRE);
}

#define APPFW_EXPOSURE_MODE_OFF 0x8D3DE48ULL

static u32 read_appfw_exposure_mode(void) {
    u64 base = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    if (!base)
        base = pm_find_so_base("appFw.so");
    if (!base)
        return 0u;
    return *(const volatile u32 *)(uintptr_t)(base + APPFW_EXPOSURE_MODE_OFF);
}

static u32 read_appfw_sysmode(const PilotApi *api);

static enum vmod_mode_guard read_sq_guard(const PilotApi *api, u32 *out_sm, u32 *out_em) {
    u32 sm = api ? read_appfw_sysmode(api) : 3u;
    u32 em = read_appfw_exposure_mode();
    if (out_sm) *out_sm = sm;
    if (out_em) *out_em = em;
    return vmod_classify_context(sm, em);
}

static int is_sq_context(const PilotApi *api, u32 *out_sm, u32 *out_em) {
    return read_sq_guard(api, out_sm, out_em) == VMOD_GUARD_SQ_TL;
}

typedef void *(*find_pending_seq_fn)(void *mgr, u32 seq_id);
typedef uintptr_t (*vdf_call_fn)(u32 route, const u8 *data, u32 size, u8 *reply, u32 reply_size);
static vdf_call_fn g_orig_vdf_call = 0;
static int g_vdf_hook_armed = 0;

/* Backups for byte-exact hot restore */
static u8  g_avc_orig_lvl[374];
static int g_avc_lvl_saved = 0;

static int g_avcam6k_saved = 0;
static u8  g_avcam6k_orig_cc[AVCAM_6K_COUNT][CC_ROW_LEN];
static u8  g_avcam6k_orig_es[AVCAM_6K_COUNT][ES_ROW_LEN];

static int g_cp6k_saved = 0;
static u8  g_cp6k_orig_su = 0;
static u32 g_cp6k_orig_kp446 = 0;
static u32 g_cp6k_kp498 = 0;
static int g_timing_pal = -1;
static u32 g_cp6k_rec46_va = 0;
static u32 g_cp6k_rec8a_va = 0;
static u8  g_cp6k_orig_rec46[60];
static u8  g_cp6k_orig_rec8a[60];

struct avcam_pair {
    u32 src_cc_off, dst_cc_off;
    u32 src_es_off, dst_es_off;
    u32 dst_id;
};

static const struct avcam_pair AVCAM_6K_PAIRS[AVCAM_6K_COUNT] = {
    /* 100M 4:2:0 10-bit (qt=0x1A): 29.97p / 25p / 23.98p */
    {0x3A1878u, 0x3A6C48u, 0x3C4C78u, 0x3CE178u, 100100u},
    {0x3A1BD8u, 0x3A6CD8u, 0x3C5278u, 0x3CE278u, 100101u},
    {0x3A1C68u, 0x3A6D68u, 0x3C5378u, 0x3CE378u, 100200u},
    /* 50M 4:2:0 10-bit (qt=0x22): 29.97p / 25p / 23.98p */
    {0x3A5AD8u, 0x3A5028u, 0x3CC278u, 0x3CAF78u, 100304u},
    {0x3A5B68u, 0x3A50B8u, 0x3CC378u, 0x3CB078u, 100305u},
    {0x3A5BF8u, 0x3A51D8u, 0x3CC478u, 0x3CB278u, 100404u},
    /* 100M 4:2:2 10-bit (qt=0x24): 29.97p / 25p / 23.98p */
    {0x3A4458u, 0x3A3768u, 0x3C9A78u, 0x3C8378u, 100202u},
    {0x3A44E8u, 0x3A37F8u, 0x3C9B78u, 0x3C8478u, 100203u},
    {0x3A4578u, 0x3A3918u, 0x3C9C78u, 0x3C8678u, 100205u},
    /* 30M 4:2:0 10-bit (qt=0x29): 29.97p / 25p / 23.98p */
    {0x3A55C8u, 0x3A2E68u, 0x3CB978u, 0x3C7378u, 100306u},
    {0x3A5658u, 0x3A2EF8u, 0x3CBA78u, 0x3C7478u, 100307u},
    {0x3A56E8u, 0x3A3378u, 0x3CBB78u, 0x3C7C78u, 100405u},
    /* 50p PAL (5 pairs, hardware-verified) */
    {0x3A30A8u, 0x3A2CB8u, 0x3C7778u, 0x3C7078u, 100501u},
    {0x3A1AB8u, 0x3A2D48u, 0x3C5078u, 0x3C7178u, 100503u},
    {0x3A2A78u, 0x3A2DD8u, 0x3C6C78u, 0x3C7278u, 100601u},
    {0x3A7938u, 0x3A2F88u, 0x3CF878u, 0x3C7578u, 100403u},
    {0x3A43C8u, 0x3A3888u, 0x3C9978u, 0x3C8578u, 100204u},
};

/* --- Config persistence --- */
struct vmod_config {
    int mode;
    int native_menu;
    int og2k_100p;
};
static const PilotConfigInt vmod_config_fields[] = {
    PILOT_CONFIG_INT(struct vmod_config, mode, VMODE_STOCK, 0, VMODE_COUNT - 1),
    PILOT_CONFIG_INT(struct vmod_config, native_menu, 1, 0, 1),
    PILOT_CONFIG_INT(struct vmod_config, og2k_100p, OG2K_100P_375M, 0, OG2K_100P_COUNT - 1),
};
static const PilotConfigSchema vmod_config_schema =
    PILOT_CONFIG_SCHEMA(struct vmod_config, vmod_config_fields, 128);

static struct vmod_config load_config(const PilotSdk *sdk) {
    struct vmod_config config = {VMODE_STOCK, 1, OG2K_100P_375M};
    sdk->config->load(sdk->config, CONFIG_FILE_NAME, &config, &vmod_config_schema);
    return config;
}

static int save_config_mode(const PilotApi *api, int mode) {
    const PilotSdk *sdk = g_sdk;
    const struct vmod_config config = {
        mode,
        __atomic_load_n(&g_native_menu_enabled, __ATOMIC_ACQUIRE) ? 1 : 0,
        __atomic_load_n(&g_og2k_100p_desired, __ATOMIC_ACQUIRE),
    };
    PilotStatus status = sdk->config->save(sdk->config, CONFIG_FILE_NAME, &config, &vmod_config_schema);
    if (status != PILOT_STATUS_OK) {
        char line[80];
        snprintf(line, sizeof(line), "VMOD_CONFIG_WRITE_FAIL mode=%d rc=%d", mode, (int)status);
        pm_emit_log(api, line);
    }
    return status == PILOT_STATUS_OK;
}

static const char *const kModeNamesDe[VMODE_COUNT] = {
    "Standard",
    "2K OpenGate (24-100p)",
    "6K 420 (24/50p)",
    "1080p (6K OS)",
    "4K OpenGate (24/25/50p)",
    "5,76K OpenGate (24p/25p)",
    "3K OpenGate (3072x2048)",
};

/* Keep fallback banners ASCII and preserve existing messages for other languages. */
static int vmode_german(void) {
    return pilot_ui_get_language() == PILOT_UI_LANG_DE;
}

static const char *vmode_display_name(int mode) {
    return vmode_german() ? kModeNamesDe[mode] : kModeNames[mode];
}

static void show_toast(const char *msg, u32 ms) {
    if (pilot_ui_show_text(msg, ms) != PILOT_STATUS_OK)
        pm_toast_show("vmod", 0, 36, 480, 32, msg, ms);
}

/* Wait for appFw boot / wake init to settle BEFORE touching live CP DMA so the
 * screen never sits in a mismatched DMA-vs-ISP debayer state while waiting. */
static void wait_appfw_settle(const PilotApi *api, u32 settle_ms) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (appfw) {
        typedef void *(*get_seq_mgr_fn)(void);
        get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
        find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
        void *mgr = get_mgr();
        if (mgr) {
            for (u32 w = 0; w < 60u && find_pending(mgr, APPFW_SEQ_ID_MOVIE_FMT); ++w)
                usleep(50000);
        }
    }
    if (settle_ms > 0u)
        usleep((useconds_t)(settle_ms * 1000u));
    (void)api;
}

static u32 read_appfw_sysmode(const PilotApi *api) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw || !api || !api->memory_read) return 0u;
    u32 sm = 0u;
    if (api->memory_read((uintptr_t)(appfw + APPFW_SYSMODE_OFF), &sm, sizeof(sm)) != PILOT_STATUS_OK)
        return 0u;
    return sm;
}

static u32 read_appfw_panel_output(const PilotApi *api, u64 appfw) {
    if (!appfw || !api || !api->memory_read) return 0xFFFFFFFFu;
    u32 out = 0xFFFFFFFFu;
    if (api->memory_read((uintptr_t)(appfw + APPFW_PANEL_OUT_OFF), &out, sizeof(out)) != PILOT_STATUS_OK)
        return 0xFFFFFFFFu;
    return out;
}

static int mark_cp_vdf_lcd_dirty(const PilotApi *api) {
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write)
        return 0;
    u64 aligned = CP_VDF_DEV_LCD_DIRTY_VA & ~3ULL;
    size_t off = (size_t)(CP_VDF_DEV_LCD_DIRTY_VA - aligned);
    u8 buf[4] = {0};
    (void)vmod_cp_dcache_flush_range(api, (uint32_t)aligned, (uint32_t)aligned + 4u);
    if (api->cp_mem->read(aligned, buf, sizeof(buf)) != PILOT_STATUS_OK)
        return 0;
    buf[off] = 1u;
    if (api->cp_mem->write(aligned, buf, sizeof(buf)) != PILOT_STATUS_OK)
        return 0;
    (void)vmod_cp_dcache_flush_range(api, (uint32_t)aligned, (uint32_t)aligned + 4u);
    return 1;
}

static uintptr_t vdf_call_hook(u32 route, const u8 *data, u32 size,
                               u8 *reply, u32 reply_size) {
    u64 base = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    u32 caller = (u32)((uintptr_t)__builtin_return_address(0) - (uintptr_t)base);
    int is_yuv_dev7 = (base != 0ULL && caller == APPFW_YUV_LAYOUT_CALLER &&
                       route == 0x92840747u && size == 40u && data &&
                       pm_rd_u16(data, 0) == 0x200du &&
                       pm_rd_u16(data, 2) == 0x014cu && data[8] == 7u);
    uintptr_t res = g_orig_vdf_call(route, data, size, reply, reply_size);
    if (is_yuv_dev7 &&
        __atomic_load_n(&g_active_og_lcd, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_lcd_refresh_running, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&g_yuv_layout_events, 1u, __ATOMIC_ACQ_REL);
        if (pthread_mutex_trylock(&g_state_lock) == 0) {
            pthread_cond_signal(&g_state_cond);
            pthread_mutex_unlock(&g_state_lock);
        }
    }
    return res;
}

static void install_vdf_call_hook(const PilotApi *api) {
    if (g_vdf_hook_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;

    u64 site = appfw + APPFW_VDF_CALL_OFF;
    static const u32 expected[4] = {
        0xA9B87BFDu,
        0x910003FDu,
        0xA9025BF5u,
        0x9101C3B6u
    };
    u32 orig[4] = {0, 0, 0, 0};
    if (api->memory_read((uintptr_t)site, orig, sizeof(orig)) != PILOT_STATUS_OK ||
        memcmp(orig, expected, sizeof(orig)) != 0) {
        pm_emit_log(api, "VMOD_VDF_HOOK skip=BYTES_MISMATCH");
        return;
    }

    void *island = mmap(0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (island == MAP_FAILED) {
        pm_emit_log(api, "VMOD_VDF_HOOK skip=MMAP_FAILED");
        return;
    }

    u32 *stub = (u32 *)island;
    stub[0] = expected[0];
    stub[1] = expected[1];
    stub[2] = expected[2];
    stub[3] = expected[3];
    stub[4] = 0x58000050u; /* ldr x16, [pc, #8] */
    stub[5] = 0xD61F0200u; /* br x16 */
    u64 cont = site + 16ULL;
    memcpy(&stub[6], &cont, sizeof(cont));
    __builtin___clear_cache((char *)island, (char *)island + 64);
    if (mprotect(island, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(island, 4096);
        pm_emit_log(api, "VMOD_VDF_HOOK skip=MPROTECT_FAILED");
        return;
    }

    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);
    g_orig_vdf_call = (vdf_call_fn)(uintptr_t)island;
    struct {
        u32 ldr_x16;
        u32 br_x16;
        u64 target;
    } tramp;
    tramp.ldr_x16 = 0x58000050u; /* ldr x16, [pc, #8] */
    tramp.br_x16  = 0xD61F0200u; /* br x16 */
    tramp.target  = (u64)(uintptr_t)vdf_call_hook;
    if (api->memory_patch((uintptr_t)site, orig, &tramp, sizeof(tramp)) == PILOT_STATUS_OK) {
        g_vdf_hook_armed = 1;
        pm_emit_log(api, "VMOD_VDF_HOOK ok=1 site=0x34ad058");
    } else {
        pm_emit_log(api, "VMOD_VDF_HOOK skip=PATCH_FAILED");
    }
}

/* =========================================================================
 *  S&Q pre-entry protection: synchronous unpatch on foreign sysmode writes
 * =========================================================================
 * S&Q (sysmode 0) configures its hardware pipeline at mode entry from MPR/CP
 * tables and freezes if unlocked video mode patches are active. Hooking both
 * set_req_sysmode (0x2D89DD4) and the commit/req store thunks (0x2E5C7FC /
 * 0x2E5C814 via verified zero cave 0x370BBE0) lets us revert to Stock BEFORE
 * the sysmode write commits and S&Q reads the tables. */
static int  apply_video_mode(const PilotApi *api, int mode, int enable);
static u32  read_movie_setting(u64 appfw, u32 off);
static int  apply_movie_menu_filter(const PilotApi *api, u64 appfw, int mode, int pal);
static void update_format_labels(int mode);
static void set_lv_spec_mode(const PilotApi *api, int mode);
static void vmod_sync_menu_stock(void);

#define APPFW_SYSMODE_REQ_OFF 0x8D2E29CULL
#define APPFW_EXPMODE_OFF     0x8D3DE48ULL /* u32: 0..11=STILL, 12..16/27=MOVIE, 17..21/28=S&Q, 22..26/29=TL */
#define APPFW_EXPMODE_REQ_OFF 0x8D3DE4CULL
#define VMOD_SITE_COMMIT_STR  0x2E5C800ULL /* str w0, [x1, #0x298] */
#define VMOD_SITE_REQ_STR     0x2E5C818ULL /* str w0, [x1, #0x29c] */
#define VMOD_SITE_EM_COMMIT   0x2E9D128ULL /* str w0, [x1, #0xe48] */
#define VMOD_SITE_EM_REQ      0x2E9D140ULL /* str w0, [x1, #0xe4c] */

typedef void (*vmod_set_req_sysmode_fn)(u32, u32);
typedef void (*vmod_seq_0x25_fn)(void *self);
typedef void (*vmod_seq_start_rec_fn)(void *mgr, u32 seq_id, const void *arg, u32 flag);
typedef void (*vmod_rec_req_fn)(void *ctx);
static vmod_set_req_sysmode_fn g_orig_sysmode_set = 0;
static vmod_seq_0x25_fn g_orig_seq_0x25 = 0;
static vmod_seq_start_rec_fn g_orig_seq_start_rec = 0;
static vmod_rec_req_fn g_orig_rec_req_1db3 = 0;
static vmod_rec_req_fn g_orig_rec_req_1db1 = 0;
static int g_sysmode_hook_armed = 0;
static int g_seq_0x25_hook_armed = 0;
static int g_seq_start_rec_hook_armed = 0;
static volatile int g_rec_block_depth = 0;
static volatile u32 g_rec_blocked_count = 0u;

static void vmod_rec_block_enter(void) {
    if (__atomic_fetch_add(&g_rec_block_depth, 1, __ATOMIC_ACQ_REL) == 0)
        __atomic_store_n(&g_rec_blocked_count, 0u, __ATOMIC_RELEASE);
}

static void vmod_rec_block_leave(void) {
    if (__atomic_sub_fetch(&g_rec_block_depth, 1, __ATOMIC_ACQ_REL) < 0)
        __atomic_store_n(&g_rec_block_depth, 0, __ATOMIC_RELEASE);
}
static int g_sysmode_commit_hooks_armed = 0;
static int g_pending_sq_toast = 0;
static int g_saw_still_sysmode = 0;
static int g_pending_movie_disp_setup = 0;

/* Playback patch-window mutual-exclusion guard:
 * Prevents external triggers (e.g. half-shutter S1 0x01F1, buttons) from
 * exiting PLAY_STILL(4) or running seq 0x25 while switch_mode() rewrites CP/AV/AP tables. */
static volatile int g_pb_patch_guard = 0;
static volatile int g_pb_guard_allow_0x25 = 1;
static volatile int g_in_seq_0x25 = 0;
static volatile u32 g_pb_guard_dropped = 0u;
static volatile u32 g_pb_guard_deferred = 0u;
static volatile int g_pb_guard_has_tid = 0;
static pthread_t g_pb_guard_tid;

static int vmod_pb_guard_is_owner(void) {
    return __atomic_load_n(&g_pb_guard_has_tid, __ATOMIC_ACQUIRE) &&
           pthread_equal(pthread_self(), g_pb_guard_tid);
}

static void vmod_pb_guard_begin_enter(void) {
    __atomic_store_n(&g_pb_guard_dropped, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pb_guard_deferred, 0u, __ATOMIC_RELEASE);
    g_pb_guard_tid = pthread_self();
    __atomic_store_n(&g_pb_guard_has_tid, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pb_guard_allow_0x25, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pb_patch_guard, 1, __ATOMIC_RELEASE);
}

static void vmod_pb_guard_lock_0x25(void) {
    __atomic_store_n(&g_pb_guard_allow_0x25, 0, __ATOMIC_RELEASE);
    for (u32 w = 0u; w < 150u && __atomic_load_n(&g_in_seq_0x25, __ATOMIC_ACQUIRE) > 0; ++w)
        usleep(10000);
}

static void vmod_pb_guard_end(void) {
    __atomic_store_n(&g_pb_guard_allow_0x25, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pb_patch_guard, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pb_guard_has_tid, 0, __ATOMIC_RELEASE);
}

static void vmod_pb_guard_wait_seq_idle(void) {
    for (u32 w = 0u; w < 150u && __atomic_load_n(&g_in_seq_0x25, __ATOMIC_ACQUIRE) > 0; ++w)
        usleep(10000);
}

static int check_al_dmm_busy(const PilotApi *api, u32 *out_key);

static void vmod_pb_guard_release_and_log(const PilotApi *api, int *pb_guard_active) {
    if (!pb_guard_active || !*pb_guard_active)
        return;
    u32 sm_pre_exit = read_appfw_sysmode(api);
    int busy_pre_exit = check_al_dmm_busy(api, NULL);
    u32 dropped = __atomic_load_n(&g_pb_guard_dropped, __ATOMIC_ACQUIRE);
    u32 deferred = __atomic_load_n(&g_pb_guard_deferred, __ATOMIC_ACQUIRE);
    char gline[128];
    snprintf(gline, sizeof(gline),
             "VMOD_PB_GUARD_DONE sm=%u busy=%d dropped=%u deferred=%u",
             sm_pre_exit, busy_pre_exit, dropped, deferred);
    pm_emit_log(api, gline);
    vmod_pb_guard_end();
    *pb_guard_active = 0;
    vmod_pb_guard_wait_seq_idle();
}

static void vmod_acquire_switch_lock(void) {
    int exp = 0;
    while (!__atomic_compare_exchange_n(&g_in_vmod_switch, &exp, 1,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        exp = 0;
        usleep(2000);
    }
}

static int vmod_unpatch_for_foreign(u32 new_sm, enum vmod_mode_guard guard) {
    int permanent = vmod_guard_permits_revert_config(guard);
    int mode = __atomic_load_n(&g_applied_mode, __ATOMIC_ACQUIRE);
    if (mode == VMODE_STOCK || !g_api) {
        if (permanent) {
            update_format_labels(VMODE_STOCK);
            vmod_sync_menu_stock();
        }
        return 1;
    }
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_in_vmod_switch, &expected, 1,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 0; /* worker busy - its fallback foreign revert handles it */

    char line[96];
    snprintf(line, sizeof(line), "%s start mode=%s sm=%u",
             permanent ? "VMOD_SQ_UNPATCH" : "VMOD_SUSPEND_UNPATCH",
             kModeNames[mode], new_sm);
    pm_emit_log(g_api, line);

    /* Mark intentional unpatch BEFORE touching tables so CP-reset watchdog
     * cannot misread the restored stock tables as a CP wipe and re-apply. */
    __atomic_store_n(&g_hook_unpatching, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_applied_mode, VMODE_STOCK, __ATOMIC_RELEASE);
    if (permanent)
        vmod_sync_menu_stock();

    vmod_patch_begin(g_api);
    int done = 0;
    for (int attempt = 0; attempt < 3 && !done; ++attempt) {
        done = apply_video_mode(g_api, mode, 0);
        if (!done)
            usleep(10000);
    }
    if (done) {
        u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
        if (!appfw)
            appfw = pm_find_so_base("appFw.so");
        if (appfw) {
            u32 region = read_movie_setting(appfw, VMOD_REGION_GETTER_OFF);
            if (region <= 1u)
                (void)apply_movie_menu_filter(g_api, appfw, VMODE_STOCK, region == 1u);
        }
    }
    vmod_patch_end();

    if (done) {
        update_format_labels(VMODE_STOCK);
        set_lv_spec_mode(g_api, VMODE_STOCK);
        __atomic_store_n(&g_active_og_lcd, 0, __ATOMIC_RELEASE);
        if (permanent) {
            (void)save_config_mode(g_api, VMODE_STOCK);
            __atomic_store_n(&g_pending_sq_toast, 1, __ATOMIC_RELEASE);
            if (pthread_mutex_trylock(&g_state_lock) == 0) {
                pthread_cond_signal(&g_state_cond);
                pthread_mutex_unlock(&g_state_lock);
            }
        }
    } else {
        /* Unpatch failed: restore applied mode so worker / wake watchdog retries. */
        __atomic_store_n(&g_applied_mode, mode, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_hook_unpatching, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);

    snprintf(line, sizeof(line), "%s %s sm=%u",
             permanent ? "VMOD_SQ_UNPATCH" : "VMOD_SUSPEND_UNPATCH",
             done ? "ok" : "FAIL", new_sm);
    pm_emit_log(g_api, line);
    return done;
}

static void sysmode_set_hook(u32 sysmode, u32 option) {
    if (__atomic_load_n(&g_pb_patch_guard, __ATOMIC_ACQUIRE) != 0 &&
        !vmod_pb_guard_is_owner() &&
        !vmod_is_foreign_sysmode(sysmode)) {
        u32 n = __atomic_add_fetch(&g_pb_guard_dropped, 1u, __ATOMIC_ACQ_REL);
        if (n <= 4u && g_api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_PB_GUARD_DROP_SET sm=%u opt=%u n=%u",
                     sysmode, option, n);
            pm_emit_log(g_api, msg);
        }
        return;
    }
    enum vmod_mode_guard guard = vmod_classify_context(sysmode, read_appfw_exposure_mode());
    if (vmod_guard_needs_unpatch(guard))
        (void)vmod_unpatch_for_foreign(sysmode, guard);
    g_orig_sysmode_set(sysmode, option);
}

static void install_sysmode_hook(const PilotApi *api) {
    if (g_sysmode_hook_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;
    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);

    static const u32 expected[4] = {
        0xA9B67BFDu, 0x910003FDu, 0xA90153F3u, 0x910203B3u
    };
    u64 site = appfw + APPFW_SET_REQ_SYSMODE_OFF;
    u32 orig[4] = {0, 0, 0, 0};
    if (api->memory_read((uintptr_t)site, orig, sizeof(orig)) != PILOT_STATUS_OK ||
        memcmp(orig, expected, sizeof(orig)) != 0) {
        pm_emit_log(api, "VMOD_SYSMODE_HOOK skip=BYTES_MISMATCH");
        return;
    }
    void *island = mmap(0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (island == MAP_FAILED) {
        pm_emit_log(api, "VMOD_SYSMODE_HOOK skip=MMAP_FAILED");
        return;
    }
    u32 *stub = (u32 *)island;
    stub[0] = expected[0];
    stub[1] = expected[1];
    stub[2] = expected[2];
    stub[3] = expected[3];
    stub[4] = 0x58000050u; /* ldr x16, [pc, #8] */
    stub[5] = 0xD61F0200u; /* br x16 */
    u64 cont = site + 16ULL;
    memcpy(&stub[6], &cont, sizeof(cont));
    __builtin___clear_cache((char *)island, (char *)island + 64);
    if (mprotect(island, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(island, 4096);
        pm_emit_log(api, "VMOD_SYSMODE_HOOK skip=MPROTECT_FAILED");
        return;
    }
    g_orig_sysmode_set = (vmod_set_req_sysmode_fn)(uintptr_t)island;
    struct {
        u32 ldr_x16;
        u32 br_x16;
        u64 target;
    } tramp = { 0x58000050u, 0xD61F0200u, (u64)(uintptr_t)sysmode_set_hook };
    if (api->memory_patch((uintptr_t)site, orig, &tramp, sizeof(tramp)) != PILOT_STATUS_OK) {
        pm_emit_log(api, "VMOD_SYSMODE_HOOK skip=PATCH_FAILED");
        return;
    }
    g_sysmode_hook_armed = 1;
    pm_emit_log(api, "VMOD_SYSMODE_HOOK ok=1 site=0x2d89dd4");
}

static void seq_0x25_hook(void *self) {
    if (__atomic_load_n(&g_pb_patch_guard, __ATOMIC_ACQUIRE) != 0 &&
        __atomic_load_n(&g_pb_guard_allow_0x25, __ATOMIC_ACQUIRE) == 0) {
        u32 d = __atomic_add_fetch(&g_pb_guard_deferred, 1u, __ATOMIC_ACQ_REL);
        const PilotApi *api = g_api;
        if (api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_PB_GUARD_DEFER_0X25 n=%u sm=%u",
                     d, read_appfw_sysmode(api));
            pm_emit_log(api, msg);
        }
        u32 waited = 0u;
        for (u32 step = 0u; step < 600u; ++step) {
            if (__atomic_load_n(&g_pb_patch_guard, __ATOMIC_ACQUIRE) == 0 ||
                __atomic_load_n(&g_pb_guard_allow_0x25, __ATOMIC_ACQUIRE) != 0)
                break;
            usleep(10000);
            waited += 10u;
        }
        if (api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_PB_GUARD_RESUME_0X25 waited_ms=%u sm=%u",
                     waited, read_appfw_sysmode(api));
            pm_emit_log(api, msg);
        }
    }
    __atomic_add_fetch(&g_in_seq_0x25, 1, __ATOMIC_ACQ_REL);
    g_orig_seq_0x25(self);
    __atomic_sub_fetch(&g_in_seq_0x25, 1, __ATOMIC_ACQ_REL);
}

/* Optional query for Shutter Angle. Publish only after the original
 * prologue was verified and the complete trampoline was installed. */
__attribute__((visibility("default")))
int pilot_video_modes_transition_ready_v1(uint64_t target) {
    return __atomic_load_n(&g_seq_0x25_hook_armed, __ATOMIC_ACQUIRE) &&
           target == (uint64_t)(uintptr_t)seq_0x25_hook &&
           !__atomic_load_n(&g_pb_patch_guard, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&g_in_seq_0x25, __ATOMIC_ACQUIRE);
}

static void install_seq_0x25_hook(const PilotApi *api) {
    if (__atomic_load_n(&g_seq_0x25_hook_armed, __ATOMIC_ACQUIRE) || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;
    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);

    static const u32 expected[4] = {
        0xA9B67BFDu, 0x910003FDu, 0xA90363F7u, 0x9101C3B7u
    };
    u64 site = appfw + APPFW_ENTER_REC_MOVIE_OFF;
    u32 orig[4] = {0, 0, 0, 0};
    if (api->memory_read((uintptr_t)site, orig, sizeof(orig)) != PILOT_STATUS_OK ||
        memcmp(orig, expected, sizeof(orig)) != 0) {
        pm_emit_log(api, "VMOD_SEQ0X25_HOOK skip=BYTES_MISMATCH");
        return;
    }
    void *island = mmap(0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (island == MAP_FAILED) {
        pm_emit_log(api, "VMOD_SEQ0X25_HOOK skip=MMAP_FAILED");
        return;
    }
    u32 *stub = (u32 *)island;
    stub[0] = expected[0];
    stub[1] = expected[1];
    stub[2] = expected[2];
    stub[3] = expected[3];
    stub[4] = 0x58000050u; /* ldr x16, [pc, #8] */
    stub[5] = 0xD61F0200u; /* br x16 */
    u64 cont = site + 16ULL;
    memcpy(&stub[6], &cont, sizeof(cont));
    __builtin___clear_cache((char *)island, (char *)island + 64);
    if (mprotect(island, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(island, 4096);
        pm_emit_log(api, "VMOD_SEQ0X25_HOOK skip=MPROTECT_FAILED");
        return;
    }
    g_orig_seq_0x25 = (vmod_seq_0x25_fn)(uintptr_t)island;
    struct {
        u32 ldr_x16;
        u32 br_x16;
        u64 target;
    } tramp = { 0x58000050u, 0xD61F0200u, (u64)(uintptr_t)seq_0x25_hook };
    if (api->memory_patch((uintptr_t)site, orig, &tramp, sizeof(tramp)) != PILOT_STATUS_OK) {
        pm_emit_log(api, "VMOD_SEQ0X25_HOOK skip=PATCH_FAILED");
        return;
    }
    __atomic_store_n(&g_seq_0x25_hook_armed, 1, __ATOMIC_RELEASE);
    pm_emit_log(api, "VMOD_SEQ0X25_HOOK ok=1 site=0x34096ec");
}

static void seq_start_movie_rec_hook(void *mgr, u32 seq_id, const void *arg, u32 flag) {
    if (__atomic_load_n(&g_rec_block_depth, __ATOMIC_ACQUIRE) > 0) {
        u32 c = __atomic_add_fetch(&g_rec_blocked_count, 1u, __ATOMIC_ACQ_REL);
        const PilotApi *api = g_api;
        if (c <= 8u && api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_REC_BLOCKED seq=0x%x count=%u sm=%u",
                     seq_id, c, read_appfw_sysmode(api));
            pm_emit_log(api, msg);
        }
        return;
    }
    g_orig_seq_start_rec(mgr, seq_id, arg, flag);
}

static void req_start_rec_1db3_hook(void *ctx) {
    if (__atomic_load_n(&g_rec_block_depth, __ATOMIC_ACQUIRE) > 0) {
        u32 c = __atomic_add_fetch(&g_rec_blocked_count, 1u, __ATOMIC_ACQ_REL);
        const PilotApi *api = g_api;
        if (c <= 8u && api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_REC_BLOCKED req=0x1db3 count=%u sm=%u",
                     c, read_appfw_sysmode(api));
            pm_emit_log(api, msg);
        }
        return;
    }
    g_orig_rec_req_1db3(ctx);
}

static void req_start_rec_1db1_hook(void *ctx) {
    if (__atomic_load_n(&g_rec_block_depth, __ATOMIC_ACQUIRE) > 0) {
        u32 c = __atomic_add_fetch(&g_rec_blocked_count, 1u, __ATOMIC_ACQ_REL);
        const PilotApi *api = g_api;
        if (c <= 8u && api) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "VMOD_REC_BLOCKED req=0x1db1 count=%u sm=%u",
                     c, read_appfw_sysmode(api));
            pm_emit_log(api, msg);
        }
        return;
    }
    g_orig_rec_req_1db1(ctx);
}

static void install_seq_start_rec_hook(const PilotApi *api) {
    if (g_seq_start_rec_hook_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;
    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);

    struct RecGuardSite {
        u64 off;
        u32 expected[4];
        void *hook;
        void **orig_out;
    };
    const struct RecGuardSite sites[3] = {
        {
            APPFW_SEQ_START_MOVIE_REC_OFF,
            { 0xA9BC7BFDu, 0x910003FDu, 0xA90153F3u, 0xAA0003F3u },
            (void *)(uintptr_t)seq_start_movie_rec_hook,
            (void **)&g_orig_seq_start_rec
        },
        {
            APPFW_REQ_START_REC_1DB3_OFF,
            { 0xA9BC7BFDu, 0xD2800002u, 0xD2800001u, 0x910003FDu },
            (void *)(uintptr_t)req_start_rec_1db3_hook,
            (void **)&g_orig_rec_req_1db3
        },
        {
            APPFW_REQ_START_REC_1DB1_OFF,
            { 0xA9BC7BFDu, 0xD2800002u, 0xD2800001u, 0x910003FDu },
            (void *)(uintptr_t)req_start_rec_1db1_hook,
            (void **)&g_orig_rec_req_1db1
        },
    };

    void *island = mmap(0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (island == MAP_FAILED) {
        pm_emit_log(api, "VMOD_REC_GUARD_HOOK skip=MMAP_FAILED");
        return;
    }

    int verified[3] = {0, 0, 0};
    for (u32 i = 0u; i < 3u; ++i) {
        u64 site = appfw + sites[i].off;
        u32 orig[4] = {0, 0, 0, 0};
        if (api->memory_read((uintptr_t)site, orig, sizeof(orig)) != PILOT_STATUS_OK ||
            memcmp(orig, sites[i].expected, sizeof(orig)) != 0)
            continue;
        u32 *stub = (u32 *)((u8 *)island + i * 64u);
        stub[0] = sites[i].expected[0];
        stub[1] = sites[i].expected[1];
        stub[2] = sites[i].expected[2];
        stub[3] = sites[i].expected[3];
        stub[4] = 0x58000050u; /* ldr x16, [pc, #8] */
        stub[5] = 0xD61F0200u; /* br x16 */
        u64 cont = site + 16ULL;
        memcpy(&stub[6], &cont, sizeof(cont));
        *sites[i].orig_out = (void *)(uintptr_t)stub;
        verified[i] = 1;
    }
    __builtin___clear_cache((char *)island, (char *)island + 192);
    if (mprotect(island, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(island, 4096);
        pm_emit_log(api, "VMOD_REC_GUARD_HOOK skip=MPROTECT_FAILED");
        return;
    }

    u32 mask = 0u;
    for (u32 i = 0u; i < 3u; ++i) {
        if (!verified[i])
            continue;
        u64 site = appfw + sites[i].off;
        struct {
            u32 ldr_x16;
            u32 br_x16;
            u64 target;
        } tramp = { 0x58000050u, 0xD61F0200u, (u64)(uintptr_t)sites[i].hook };
        if (api->memory_patch((uintptr_t)site, sites[i].expected, &tramp, sizeof(tramp)) == PILOT_STATUS_OK)
            mask |= (1u << i);
    }
    g_seq_start_rec_hook_armed = 1;
    char msg[96];
    snprintf(msg, sizeof(msg), "VMOD_REC_GUARD_HOOK ok=1 mask=0x%x", mask);
    pm_emit_log(api, msg);
}

static void vmod_store_sysmode(u64 off, u32 val) {
    u64 base = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    if (!base)
        base = pm_find_so_base("appFw.so");
    if (base)
        *(volatile u32 *)(uintptr_t)(base + off) = val;
}

static void sysmode_commit_hook(u32 val) {
    enum vmod_mode_guard guard = vmod_classify_context(val, read_appfw_exposure_mode());
    if (vmod_guard_needs_unpatch(guard)) {
        __atomic_store_n(&g_saw_still_sysmode, 0, __ATOMIC_RELEASE);
        (void)vmod_unpatch_for_foreign(val, guard);
    } else if (val == VMOD_CAPTURE_STILL) {
        __atomic_store_n(&g_saw_still_sysmode, 1, __ATOMIC_RELEASE);
    } else if (val == VMOD_CAPTURE_MOVIE &&
               __atomic_exchange_n(&g_saw_still_sysmode, 0, __ATOMIC_ACQ_REL) &&
               vmod_is_large_og(__atomic_load_n(&g_applied_mode, __ATOMIC_ACQUIRE))) {
        __atomic_store_n(&g_pending_movie_disp_setup, 1, __ATOMIC_RELEASE);
    }
    vmod_store_sysmode(APPFW_SYSMODE_OFF, val);
}

static void sysmode_req_hook(u32 val) {
    if (__atomic_load_n(&g_pb_patch_guard, __ATOMIC_ACQUIRE) != 0 &&
        !vmod_pb_guard_is_owner() &&
        !vmod_is_foreign_sysmode(val))
        return;
    enum vmod_mode_guard guard = vmod_classify_context(val, read_appfw_exposure_mode());
    if (vmod_guard_needs_unpatch(guard))
        (void)vmod_unpatch_for_foreign(val, guard);
    vmod_store_sysmode(APPFW_SYSMODE_REQ_OFF, val);
}

static void expmode_commit_hook(u32 val) {
    enum vmod_mode_guard guard = vmod_classify_context(3u, val);
    if (vmod_guard_needs_unpatch(guard))
        (void)vmod_unpatch_for_foreign(3u, guard);
    vmod_store_sysmode(APPFW_EXPMODE_OFF, val);
}

static void expmode_req_hook(u32 val) {
    enum vmod_mode_guard guard = vmod_classify_context(3u, val);
    if (vmod_guard_needs_unpatch(guard))
        (void)vmod_unpatch_for_foreign(3u, guard);
    vmod_store_sysmode(APPFW_EXPMODE_REQ_OFF, val);
}

static void install_sysmode_commit_hooks(const PilotApi *api) {
    if (g_sysmode_commit_hooks_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;
    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);

    PilotApHookHub *hub = pilot_ap_hub_acquire();
    PilotApProcMaps maps;
    if (!hub || !pilot_ap_load_maps(&maps)) {
        pm_emit_log(api, "VMOD_SYSMODE_CAVE skip=NO_HUB");
        return;
    }

    /* All 4 thunk sites lie within 0x2E5C800..0x2E9D140; allocate 64B inside
     * the shared +-128MB RX trampoline pool instead of touching appFw .rodata. */
    u64 anchor_hi = appfw + VMOD_SITE_EM_REQ;
    u64 anchor_lo = appfw + VMOD_SITE_COMMIT_STR;
    u64 first = (anchor_hi > 0x07000000ULL) ? (anchor_hi - 0x07000000ULL) : 0x10000ULL;
    u64 last  = anchor_lo + 0x07000000ULL;

    struct {
        u32 ldr_x17;
        u32 br_x17;
        u64 target;
    } stubs[4] = {
        { 0x58000051u, 0xD61F0220u, (u64)(uintptr_t)sysmode_commit_hook },
        { 0x58000051u, 0xD61F0220u, (u64)(uintptr_t)sysmode_req_hook },
        { 0x58000051u, 0xD61F0220u, (u64)(uintptr_t)expmode_commit_hook },
        { 0x58000051u, 0xD61F0220u, (u64)(uintptr_t)expmode_req_hook },
    };

    u64 cave_va = 0ULL;
    if (!pilot_ap_pool_alloc(hub, &maps, first, last, sizeof(stubs), 16u,
                             NULL, NULL, &cave_va, NULL)) {
        pm_emit_log(api, "VMOD_SYSMODE_CAVE skip=POOL_ALLOC_FAILED");
        return;
    }
    if (!pilot_ap_pool_write(hub, cave_va, stubs, sizeof(stubs))) {
        pm_emit_log(api, "VMOD_SYSMODE_CAVE skip=POOL_WRITE_FAILED");
        return;
    }

    u32 br_commit = 0u, br_req = 0u, br_em_commit = 0u, br_em_req = 0u;
    if (!pilot_ap_encode_branch(appfw + VMOD_SITE_COMMIT_STR, cave_va, 0, &br_commit) ||
        !pilot_ap_encode_branch(appfw + VMOD_SITE_REQ_STR, cave_va + 16ULL, 0, &br_req) ||
        !pilot_ap_encode_branch(appfw + VMOD_SITE_EM_COMMIT, cave_va + 32ULL, 0, &br_em_commit) ||
        !pilot_ap_encode_branch(appfw + VMOD_SITE_EM_REQ, cave_va + 48ULL, 0, &br_em_req)) {
        pm_emit_log(api, "VMOD_SYSMODE_CAVE skip=BRANCH_RANGE");
        return;
    }

    u32 orig_commit    = 0xB9029820u; /* str w0, [x1, #0x298] */
    u32 orig_req       = 0xB9029C20u; /* str w0, [x1, #0x29c] */
    u32 orig_em_commit = 0xB90E4820u; /* str w0, [x1, #0xe48] */
    u32 orig_em_req    = 0xB90E4C20u; /* str w0, [x1, #0xe4c] */

    int ok = api->memory_patch((uintptr_t)(appfw + VMOD_SITE_COMMIT_STR), &orig_commit,    &br_commit,    4u) == PILOT_STATUS_OK &&
             api->memory_patch((uintptr_t)(appfw + VMOD_SITE_REQ_STR),    &orig_req,       &br_req,       4u) == PILOT_STATUS_OK &&
             api->memory_patch((uintptr_t)(appfw + VMOD_SITE_EM_COMMIT),  &orig_em_commit, &br_em_commit, 4u) == PILOT_STATUS_OK &&
             api->memory_patch((uintptr_t)(appfw + VMOD_SITE_EM_REQ),     &orig_em_req,    &br_em_req,    4u) == PILOT_STATUS_OK;
    u32 s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    if (!ok ||
        api->memory_read((uintptr_t)(appfw + VMOD_SITE_COMMIT_STR), &s0, 4u) != PILOT_STATUS_OK || s0 != br_commit ||
        api->memory_read((uintptr_t)(appfw + VMOD_SITE_REQ_STR),    &s1, 4u) != PILOT_STATUS_OK || s1 != br_req ||
        api->memory_read((uintptr_t)(appfw + VMOD_SITE_EM_COMMIT),  &s2, 4u) != PILOT_STATUS_OK || s2 != br_em_commit ||
        api->memory_read((uintptr_t)(appfw + VMOD_SITE_EM_REQ),     &s3, 4u) != PILOT_STATUS_OK || s3 != br_em_req) {
        pm_emit_log(api, "VMOD_SYSMODE_CAVE skip=VERIFY_FAILED");
        return;
    }
    g_sysmode_commit_hooks_armed = 1;
    char msg[96];
    snprintf(msg, sizeof(msg), "VMOD_SYSMODE_CAVE ok=1 cave=0x%llx hooks=4",
             (unsigned long long)(cave_va - appfw));
    pm_emit_log(api, msg);
}

/* =========================================================================
 *  Setting-commit guard: clamp forbidden format/rate/quality writes
 * =========================================================================
 * Menu UI, MR1/MR2/MR3 preset recall, and PC Remote all commit movie settings
 * through appFw + 0x361810c(ctx, sid, avail, u32 *val_ptr, size) and then
 * mirror *val_ptr into live BSS. Clamping *val_ptr here prevents MR presets
 * (e.g. PAL 4K 100p) from writing unsupported rates while an unlocked mode
 * is active. */
#define APPFW_SETTING_WRITE_OFF 0x361810CULL
#define VMOD_SID_FILE_FORMAT    0x40Fu
#define VMOD_SID_RATE_FIRST     0x412u
#define VMOD_SID_RATE_LAST      0x416u
#define VMOD_SID_HS_QUAL_50P    0x419u
#define VMOD_SID_HS_QUAL_24P    0x41Au

typedef uintptr_t (*vmod_setting_write_fn)(void *ctx, u32 sid, void *avail, void *val_ptr, u64 size);
static vmod_setting_write_fn g_orig_setting_write = 0;
static int g_setting_write_hook_armed = 0;

static uintptr_t setting_write_hook(void *ctx, u32 sid, void *avail, void *val_ptr, u64 size) {
    if (val_ptr && size == 4u &&
        (sid == VMOD_SID_FILE_FORMAT ||
         (sid >= VMOD_SID_RATE_FIRST && sid <= VMOD_SID_RATE_LAST) ||
         sid == VMOD_SID_HS_QUAL_50P || sid == VMOD_SID_HS_QUAL_24P)) {
        int mode = __atomic_load_n(&g_applied_mode, __ATOMIC_ACQUIRE);
        if (mode != VMODE_STOCK && !__atomic_load_n(&g_in_vmod_switch, __ATOMIC_ACQUIRE)) {
            u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
            if (appfw) {
                u32 region = read_movie_setting(appfw, VMOD_REGION_GETTER_OFF);
                if (region <= 1u) {
                    int pal = region == 1u;
                    u32 orig = *(const u32 *)val_ptr;
                    u32 safe = orig;
                    if (sid == VMOD_SID_FILE_FORMAT) {
                        safe = movie_clamp_format(mode, pal, orig);
                    } else if (sid >= VMOD_SID_RATE_FIRST && sid <= VMOD_SID_RATE_LAST) {
                        u32 fmt = VMOD_FMT_HS_4K + (sid - VMOD_SID_RATE_FIRST);
                        safe = movie_clamp_rate(mode, pal, fmt, orig);
                    } else if (sid == VMOD_SID_HS_QUAL_50P && mode == VMODE_6K) {
                        safe = movie_target_6k_quality(VMOD_RATE_50P, orig);
                        if (g_api && pal) {
                            char msg[96];
                            snprintf(msg, sizeof(msg), "VMOD_HS50 setting=%u selected=%u target_mbps=%u",
                                     orig, safe, safe == 21u ? 250u : safe == 26u ? 300u : 150u);
                            pm_emit_log(g_api, msg);
                        }
                    } else if (sid == VMOD_SID_HS_QUAL_24P &&
                               (mode == VMODE_6K || mode == VMODE_OG57K)) {
                        safe = movie_target_6k_quality(VMOD_RATE_24P, orig);
                        if (g_api && !pal && mode == VMODE_6K) {
                            char msg[96];
                            snprintf(msg, sizeof(msg), "VMOD_HS24 setting=%u selected=%u target_mbps=%u",
                                     orig, safe, safe == 27u ? 200u : safe == 24u ? 150u : 100u);
                            pm_emit_log(g_api, msg);
                        }
                    }
                    if (safe != orig) {
                        *(u32 *)val_ptr = safe;
                        if (g_api) {
                            char line[96];
                            snprintf(line, sizeof(line),
                                     "VMOD_SETTING_CLAMP mode=%d pal=%d sid=0x%x %u->%u",
                                     mode, pal, sid, orig, safe);
                            pm_emit_log(g_api, line);
                        }
                    }
                }
            }
        }
    }
    return g_orig_setting_write(ctx, sid, avail, val_ptr, size);
}

static void install_setting_write_hook(const PilotApi *api) {
    if (g_setting_write_hook_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return;
    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);

    static const u32 expected[4] = {
        0xA9BC7BFDu, 0x910003FDu, 0xA90153F3u, 0xAA0003F3u
    };
    u64 site = appfw + APPFW_SETTING_WRITE_OFF;
    u32 orig[4] = {0, 0, 0, 0};
    if (api->memory_read((uintptr_t)site, orig, sizeof(orig)) != PILOT_STATUS_OK ||
        memcmp(orig, expected, sizeof(orig)) != 0) {
        pm_emit_log(api, "VMOD_SET_HOOK skip=BYTES_MISMATCH");
        return;
    }
    void *island = mmap(0, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (island == MAP_FAILED) {
        pm_emit_log(api, "VMOD_SET_HOOK skip=MMAP_FAILED");
        return;
    }
    u32 *stub = (u32 *)island;
    stub[0] = expected[0];
    stub[1] = expected[1];
    stub[2] = expected[2];
    stub[3] = expected[3];
    stub[4] = 0x58000050u; /* ldr x16, [pc, #8] */
    stub[5] = 0xD61F0200u; /* br x16 */
    u64 cont = site + 16ULL;
    memcpy(&stub[6], &cont, sizeof(cont));
    __builtin___clear_cache((char *)island, (char *)island + 64);
    if (mprotect(island, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(island, 4096);
        pm_emit_log(api, "VMOD_SET_HOOK skip=MPROTECT_FAILED");
        return;
    }
    g_orig_setting_write = (vmod_setting_write_fn)(uintptr_t)island;
    struct {
        u32 ldr_x16;
        u32 br_x16;
        u64 target;
    } tramp = { 0x58000050u, 0xD61F0200u, (u64)(uintptr_t)setting_write_hook };
    if (api->memory_patch((uintptr_t)site, orig, &tramp, sizeof(tramp)) != PILOT_STATUS_OK) {
        pm_emit_log(api, "VMOD_SET_HOOK skip=PATCH_FAILED");
        return;
    }
    g_setting_write_hook_armed = 1;
    pm_emit_log(api, "VMOD_SET_HOOK ok=1 site=0x361810c");
}

/* Run a single appFw sequence (e.g. 0x38 / 0x39 power-save pause/resume around
 * live Movie LV) and wait for completion. */
static int run_appfw_seq(const PilotApi *api, u32 seq_id) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return 0;
    typedef void *(*get_seq_mgr_fn)(void);
    typedef void  (*start_seq_fn)(void *mgr, u32 seq_id, void *arg);

    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    start_seq_fn   start_s = (start_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_SET_MOVIE_FMT_OFF);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);

    void *mgr = get_mgr();
    if (!mgr) return 0;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    start_s(mgr, seq_id, 0);
    usleep(30000);
    for (u32 w = 0; w < 60u && find_pending(mgr, seq_id); ++w)
        usleep(30000);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;

    int idle = find_pending(mgr, seq_id) == NULL;
    char line[96];
    snprintf(line, sizeof(line), "VMOD_PS seq=0x%x ms=%ld idle=%d", seq_id, ms, idle);
    pm_emit_log(api, line);
    return idle;
}

/* Trigger sequence_mode_transition (0x25) to switch between REC_MOVIE (3) and
 * PLAY_STILL (4), which runs exit_rec_movie_mode_proc / enter_rec_movie_mode_proc
 * and cleanly frees/reallocates CP DMM 0x57f. Returns 1 if sysmode reached target. */
static int run_mode_transition(const PilotApi *api, u32 target_sysmode) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) return 0;
    typedef void *(*get_seq_mgr_fn)(void);
    typedef void  (*set_req_sysmode_fn)(u32 sysmode, u32 option);
    typedef void  (*start_mt_fn)(void *mgr, u32 seq_id, const void *done_cond, u32 flag);

    get_seq_mgr_fn     get_mgr     = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    set_req_sysmode_fn set_sysmode = (set_req_sysmode_fn)(uintptr_t)(appfw + APPFW_SET_REQ_SYSMODE_OFF);
    start_mt_fn        start_mt    = (start_mt_fn)(uintptr_t)(appfw + APPFW_SEQ_MODE_TRANS_OFF);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);

    void *mgr = get_mgr();
    if (!mgr) return 0;

    for (u32 pre = 0u; pre < 100u && find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS); ++pre)
        usleep(20000);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    u32 sm_in = read_appfw_sysmode(api);

    set_sysmode(target_sysmode, 0u);
    u64 done_cond = 0;
    start_mt(mgr, APPFW_SEQ_ID_MODE_TRANS, &done_cond, 1u);
    usleep(50000);
    u32 w = 0;
    for (w = 0; w < 100u && find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS); ++w)
        usleep(30000);
    int still_running = find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS) != NULL;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;

    u32 cur_sm = read_appfw_sysmode(api);
    char line[128];
    snprintf(line, sizeof(line), "VMOD_MODE_TRANS target=%u from=%u cur=%u run=%d ms=%ld",
             target_sysmode, sm_in, cur_sm, still_running, ms);
    pm_emit_log(api, line);
    return (!still_running && cur_sm == target_sysmode);
}

/* These start functions enqueue synchronously. The lookup only observes queue state. */
static int wait_appfw_reload_stage(const PilotApi *api, find_pending_seq_fn find_pending,
                                   void *mgr, u32 seq_id) {
    unsigned waited_ms = 0;
    while (waited_ms < 2500u && find_pending(mgr, seq_id)) {
        usleep(10000);
        waited_ms += 10u;
    }
    int idle = find_pending(mgr, seq_id) == NULL;
    char line[96];
    snprintf(line, sizeof(line), "VMOD_RELOAD_STAGE seq=0x%x idle=%d wait_ms=%u",
             seq_id, idle, waited_ms);
    pm_emit_log(api, line);
    return idle;
}

static void read_cp_wh(const PilotApi *api, u64 va, u32 *w_out, u32 *h_out) {
    u32 wh[2] = {0u, 0u};
    if (api && api->cp_mem && api->cp_mem->read &&
        api->cp_mem->read(va, (u8 *)wh, sizeof(wh)) == PILOT_STATUS_OK) {
        *w_out = wh[0];
        *h_out = wh[1];
    } else {
        *w_out = 0xFFFFu;
        *h_out = 0xFFFFu;
    }
}

static void log_og_post_reload_cp(const PilotApi *api, int mode) {
    if (!api || !api->cp_mem || !api->cp_mem->read) return;
    static const u64 vas[12] = {
        CP_VDF_YC0_WH_VA, CP_VDF_YC1_WH_VA, CP_VDF_YC2_WH_VA,
        CP_PIN1_REQ_WH_VA, CP_PIN2_REQ_WH_VA, CP_PIN3_REQ_WH_VA,
        CP_SLOT1_IMG_WH_VA, CP_SLOT2_IMG_WH_VA, CP_SLOT3_IMG_WH_VA,
        CP_SYNCTGT_S1_WH_VA, CP_SYNCTGT_S2_WH_VA, CP_SYNCTGT_S3_WH_VA,
    };
    u32 w[12], h[12];
    for (size_t i = 0; i < 12u; ++i)
        read_cp_wh(api, vas[i], &w[i], &h[i]);

    char line[256];
    snprintf(line, sizeof(line),
             "VMOD_OG_POST_RELOAD m=%d vdf=%ux%u,%ux%u,%ux%u pin=%ux%u,%ux%u,%ux%u "
             "slot=%ux%u,%ux%u,%ux%u sync=%ux%u,%ux%u,%ux%u",
             mode,
             w[0], h[0], w[1], h[1], w[2], h[2],
             w[3], h[3], w[4], h[4], w[5], h[5],
             w[6], h[6], w[7], h[7], w[8], h[8],
             w[9], h[9], w[10], h[10], w[11], h[11]);
    pm_emit_log(api, line);

    u8 rc_buf[128];
    if (api->cp_mem->read(CP_CALCRCOUT_VA, rc_buf, sizeof(rc_buf)) == PILOT_STATUS_OK) {
        u32 r0 = pm_rd_u32(rc_buf, 0x04u), r1 = pm_rd_u32(rc_buf, 0x1Cu);
        u32 r2 = pm_rd_u32(rc_buf, 0x34u), r3 = pm_rd_u32(rc_buf, 0x4Cu);
        u16 vw0 = pm_rd_u16(rc_buf, 0x0Cu), vh0 = pm_rd_u16(rc_buf, 0x0Eu);
        u16 vw1 = pm_rd_u16(rc_buf, 0x24u), vh1 = pm_rd_u16(rc_buf, 0x26u);
        u16 vw2 = pm_rd_u16(rc_buf, 0x3Cu), vh2 = pm_rd_u16(rc_buf, 0x3Eu);
        u16 vw3 = pm_rd_u16(rc_buf, 0x54u), vh3 = pm_rd_u16(rc_buf, 0x56u);
        u32 m0 = pm_rd_u32(rc_buf, 0x6Cu), m1 = pm_rd_u32(rc_buf, 0x70u);
        u32 m2 = pm_rd_u32(rc_buf, 0x74u), m3 = pm_rd_u32(rc_buf, 0x78u);
        snprintf(line, sizeof(line),
                 "VMOD_OG_CALCRC m=%d s0=%u:%ux%u s1=%u:%ux%u s2=%u:%ux%u s3=%u:%ux%u map=%u/%u/%u/%u",
                 mode, r0, vw0, vh0, r1, vw1, vh1, r2, vw2, vh2, r3, vw3, vh3, m0, m1, m2, m3);
        pm_emit_log(api, line);
    }
}

static int reload_movie_pipeline(const PilotApi *api, int mode, int is_boot) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) {
        pm_emit_log(api, "VMOD_RELOAD skip=NO_APPFW");
        return 0;
    }

    typedef void *(*get_seq_mgr_fn)(void);
    typedef void (*start_seq_fn)(void *mgr, u32 seq_id, void *arg);
    typedef void (*start_disp_fn)(void *mgr, u32 seq_id, const void *arg, u32 flag);

    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    start_seq_fn start_movie = (start_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_SET_MOVIE_FMT_OFF);
    start_disp_fn start_update = (start_disp_fn)(uintptr_t)(appfw + APPFW_SEQ_DISP_UPDATE_OFF);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);

    void *mgr = get_mgr();
    if (!mgr) {
        pm_emit_log(api, "VMOD_RELOAD skip=NO_SEQ_MGR");
        return 0;
    }

    char line[96];
    u32 sysmode = read_appfw_sysmode(api);
    int rebuild_lcd = vmod_is_large_og(mode);
    __atomic_store_n(&g_active_og_lcd, rebuild_lcd ? 1 : 0, __ATOMIC_RELEASE);
    snprintf(line, sizeof(line), "VMOD_RELOAD mode=%d boot=%d sysmode=%u lcd=%d",
             mode, is_boot, sysmode, rebuild_lcd);
    pm_emit_log(api, line);

    if (!wait_appfw_reload_stage(api, find_pending, mgr, APPFW_SEQ_ID_MODE_TRANS))
        return 0;

    start_movie(mgr, APPFW_SEQ_ID_MOVIE_FMT, NULL);
    if (!wait_appfw_reload_stage(api, find_pending, mgr, APPFW_SEQ_ID_MOVIE_FMT))
        return 0;

    if (rebuild_lcd && read_appfw_sysmode(api) == 3u && read_appfw_panel_output(api, appfw) == 1u) {
        if (!mark_cp_vdf_lcd_dirty(api)) {
            pm_emit_log(api, "VMOD_LCD_SWITCH dirty_failed");
            return 0;
        }
        pm_emit_log(api, "VMOD_LCD_SWITCH dirty=1");
    }
    start_update(mgr, APPFW_SEQ_ID_DISP_UPDATE, NULL, 1u);
    if (!wait_appfw_reload_stage(api, find_pending, mgr, APPFW_SEQ_ID_DISP_UPDATE))
        return 0;
    if (mode == VMODE_OG2K || vmod_is_large_og(mode))
        log_og_post_reload_cp(api, mode);
    return 1;
}

/* Use the existing LCD update only after movie/panel routing is stable.
 * A deferred update does not acknowledge the layout generation. */
static int lcd_refresh_mode_current(int mode) {
    pthread_mutex_lock(&g_state_lock);
    int current = g_desired_mode == mode && g_applied_mode == mode;
    pthread_mutex_unlock(&g_state_lock);
    return current && !__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE);
}

#if VMOD_EXPERIMENTAL_LCD_REFRESH
static const char *lcd_refresh_busy(const PilotApi *api, u64 appfw, void *mgr,
                                    find_pending_seq_fn find_pending,
                                    int mode, u32 event) {
    if (!lcd_refresh_mode_current(mode))
        return "mode_changed";
    if (__atomic_load_n(&g_yuv_layout_events, __ATOMIC_ACQUIRE) != event)
        return "layout_changed";
    if (find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS))
        return "mode_transition";
    if (find_pending(mgr, APPFW_SEQ_ID_DISP_UPDATE))
        return "display_busy";
    if (read_appfw_sysmode(api) != 3u)
        return "not_movie";
    if (read_appfw_panel_output(api, appfw) != 1u)
        return "panel_not_lcd";
    return NULL;
}

static const char *try_movie_reentry_lcd_reinit(const PilotApi *api, int mode, u32 event) {
    static struct timespec last_reinit;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw)
        return "no_appfw";

    typedef void *(*get_seq_mgr_fn)(void);
    typedef void (*start_disp_fn)(void *mgr, u32 seq_id, const void *arg, u32 flag);
    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    start_disp_fn start_update = (start_disp_fn)(uintptr_t)(appfw + APPFW_SEQ_DISP_UPDATE_OFF);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
    void *mgr = get_mgr();
    if (!mgr)
        return "no_seq_mgr";

    struct timespec now;
    if ((last_reinit.tv_sec != 0 || last_reinit.tv_nsec != 0) &&
        clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        long since_ms = (now.tv_sec - last_reinit.tv_sec) * 1000L +
                        (now.tv_nsec - last_reinit.tv_nsec) / 1000000L;
        if (since_ms < 800L)
            return "cooldown";
    }

    /* Check the same generation throughout the existing 240ms settle period. */
    for (unsigned step = 0u; step <= 6u; ++step) {
        const char *busy = lcd_refresh_busy(api, appfw, mgr, find_pending, mode, event);
        if (busy)
            return busy;
        if (step != 6u)
            usleep(40000);
    }

    if (!mark_cp_vdf_lcd_dirty(api))
        return "dirty_failed";

    const char *busy = lcd_refresh_busy(api, appfw, mgr, find_pending, mode, event);
    if (busy)
        return busy;
    __atomic_store_n(&g_lcd_refresh_running, 1, __ATOMIC_RELEASE);
    start_update(mgr, APPFW_SEQ_ID_DISP_UPDATE, NULL, 1u);
    int idle = wait_appfw_reload_stage(api, find_pending, mgr, APPFW_SEQ_ID_DISP_UPDATE);
    __atomic_store_n(&g_lcd_refresh_running, 0, __ATOMIC_RELEASE);
    if (!idle)
        return "update_timeout";
    clock_gettime(CLOCK_MONOTONIC, &last_reinit);
    return lcd_refresh_busy(api, appfw, mgr, find_pending, mode, event);
}
#endif

/* =========================================================================
 *  PART 1: 2K OpenGate (1920x1280 3:2 on HD 24-60p)
 * ========================================================================= */
static const char *apply_libmpr_item(u64 address, u64 offset, const u8 *expected,
                                    const u8 *replacement, size_t len, u32 *skipped) {
    const u8 *current = (const u8 *)(uintptr_t)address;
    if (memcmp(current, replacement, len) == 0) {
        if (skipped) ++*skipped;
        return "APPLY_OK";
    }
    if (memcmp(current, expected, len) != 0) {
        char line[128];
        snprintf(line, sizeof(line),
                 "VMOD_LIBMPR_MISMATCH off=0x%llx len=%zu exp=%02x%02x%02x%02x cur=%02x%02x%02x%02x",
                 (unsigned long long)offset, len,
                 expected[0], len > 1 ? expected[1] : 0, len > 2 ? expected[2] : 0, len > 3 ? expected[3] : 0,
                 current[0], len > 1 ? current[1] : 0, len > 2 ? current[2] : 0, len > 3 ? current[3] : 0);
        pm_emit_log(g_api, line);
        return "LIBMPR_MISMATCH";
    }
    int protection = PROT_READ | (offset < 0x270000ULL ? PROT_EXEC : 0);
    return vmod_patch_ap(address, replacement, len, protection) ? "APPLY_OK" : "LIBMPR_WRITE_FAIL";
}

typedef struct {
    u64 off;
    u8 stock[4];
    u8 patch[4];
} OgU32Patch;

static const char *apply_libmpr_patch_list(u64 base, const OgU32Patch *items,
                                          size_t count, int enable) {
    for (size_t i = 0; i < count; ++i) {
        const char *rc = apply_libmpr_item(
            base + items[i].off, items[i].off,
            enable ? items[i].stock : items[i].patch,
            enable ? items[i].patch : items[i].stock,
            4u, NULL);
        if (strcmp(rc, "APPLY_OK") != 0) return rc;
    }
    return "APPLY_OK";
}

/* Shared 3:2 Proxy AP patches (2K OG, 4K OG, 5.76K OG):
 * - libmpr.so param comb data (0x27e624 HEVC 1920x1280, 0x27e69c AVC 1152x768)
 * - libmpr.so MP4 container metadata & whitelists (tkhd/stsd/avcC/pasp)
 * - appFw.so VDT output pin dimensions (0x34B481C/878/880) */
static const char *apply_og_proxy_ap(int enable) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";

    static const OgU32Patch kOgProxyLibmpr[] = {
        { 0x27e624ULL, {0x80, 0x07, 0x38, 0x04}, {0x80, 0x07, 0x00, 0x05} },
        { 0x27e69cULL, {0x00, 0x05, 0xD0, 0x02}, {0x80, 0x04, 0x00, 0x03} },
        { 0x1ec300ULL, {0x05, 0x87, 0x80, 0x52}, {0x05, 0xA0, 0x80, 0x52} },
        { 0x1ec198ULL, {0x05, 0x5A, 0x80, 0x52}, {0x05, 0x60, 0x80, 0x52} },
        { 0x1ec19cULL, {0x06, 0xA0, 0x80, 0x52}, {0x06, 0x90, 0x80, 0x52} },
        { 0x1ed728ULL, {0x1F, 0x00, 0x14, 0x71}, {0x1F, 0x00, 0x12, 0x71} },
        { 0x1ef404ULL, {0x1F, 0x00, 0x14, 0x71}, {0x1F, 0x00, 0x12, 0x71} },
        { 0x1ef9b8ULL, {0x3F, 0x00, 0x14, 0x71}, {0x3F, 0x00, 0x12, 0x71} },
        { 0x1ed81cULL, {0x7F, 0x40, 0x0B, 0x71}, {0x7F, 0x00, 0x0C, 0x71} },
        { 0x1ed958ULL, {0x7F, 0x40, 0x0B, 0x71}, {0x7F, 0x00, 0x0C, 0x71} },
    };
    const char *rc = apply_libmpr_patch_list(
        base, kOgProxyLibmpr, sizeof(kOgProxyLibmpr) / sizeof(kOgProxyLibmpr[0]), enable);
    if (strcmp(rc, "APPLY_OK") != 0) return rc;

    /* Patch appFw.so VDT output pin dimensions:
     * - 0x34B481C: FHD/HS Proxy height #0x438 (1080) <-> #0x500 (1280)
     * - 0x34B4878: S HD 6M Proxy width  #0x500 (1280) <-> #0x480 (1152)
     * - 0x34B4880: S HD 6M Proxy height #0x2d0 (720)  <-> #0x300 (768) */
    u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    if (!appfw) appfw = pm_find_so_base("appFw.so");
    if (!appfw) return "APPFW_NOT_FOUND";
    static const OgU32Patch kAppfwVdt[] = {
        { 0x34B481CULL, {0x00, 0x87, 0x80, 0x52}, {0x00, 0xA0, 0x80, 0x52} },
        { 0x34B4878ULL, {0x00, 0xA0, 0x80, 0x52}, {0x00, 0x90, 0x80, 0x52} },
        { 0x34B4880ULL, {0x00, 0x5A, 0x80, 0x52}, {0x00, 0x60, 0x80, 0x52} },
    };
    for (size_t i = 0; i < sizeof(kAppfwVdt) / sizeof(kAppfwVdt[0]); ++i) {
        const u8 *exp = enable ? kAppfwVdt[i].stock : kAppfwVdt[i].patch;
        const u8 *rep = enable ? kAppfwVdt[i].patch : kAppfwVdt[i].stock;
        const u8 *cur = (const u8 *)(uintptr_t)(appfw + kAppfwVdt[i].off);
        if (memcmp(cur, rep, 4u) != 0) {
            if (memcmp(cur, exp, 4u) != 0)
                return "APPFW_VDT_MISMATCH";
            if (!vmod_patch_ap(appfw + kAppfwVdt[i].off, rep, 4u, PROT_READ | PROT_EXEC))
                return "APPFW_VDT_WRITE_FAIL";
        }
    }
    return "APPLY_OK";
}

/* Zero-CP, Zero-DMM, Zero-Race 3:2 Proxy AP patches for large OG (3K/4K/5.76K):
 * - libmpr.so param comb data: comb[1/6/8] -> 1536x1024, comb[11] -> 1152x768
 * - libmpr.so MP4 container metadata & whitelists (tkhd/stsd/avcC/pasp)
 * - appFw.so isolated VDT 0x303 PROXY dispatcher (0x34B47A8..0x34B47D7),
 *   leaving shared 0x34B4814 (1920x1080) and 0x34B4878 (1280x720) untouched. */
static const char *apply_large_og_proxy_ap(int enable) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";

    static const OgU32Patch kLargeOgProxyLibmpr[26] = {
        { 0x27E5ACULL, {0x80, 0x07, 0x38, 0x04}, {0x00, 0x06, 0x00, 0x04} }, /* comb[1] AVC 9M */
        { 0x27E624ULL, {0x80, 0x07, 0x38, 0x04}, {0x00, 0x06, 0x00, 0x04} }, /* comb[6] HEVC 4:2:0 9M */
        { 0x27E654ULL, {0x80, 0x07, 0x38, 0x04}, {0x00, 0x06, 0x00, 0x04} }, /* comb[8] HEVC 4:2:2 16M */
        { 0x27E69CULL, {0x00, 0x05, 0xD0, 0x02}, {0x80, 0x04, 0x00, 0x03} }, /* comb[11] AVC 6M */
        { 0x1EBDA4ULL, {0x1F, 0xE0, 0x10, 0x71}, {0x1F, 0x00, 0x10, 0x71} }, /* cmp w0, #0x438 -> #0x400 */
        { 0x1EBF0CULL, {0x1F, 0xE0, 0x10, 0x71}, {0x1F, 0x00, 0x10, 0x71} }, /* cmp w0, #0x438 -> #0x400 */
        { 0x1EC180ULL, {0x05, 0x87, 0x80, 0x52}, {0x05, 0x80, 0x80, 0x52} }, /* mov w5, #0x438 -> #0x400 */
        { 0x1EC184ULL, {0x06, 0xF0, 0x80, 0x52}, {0x06, 0xC0, 0x80, 0x52} }, /* mov w6, #0x780 -> #0x600 */
        { 0x1EC198ULL, {0x05, 0x5A, 0x80, 0x52}, {0x05, 0x60, 0x80, 0x52} }, /* mov w5, #0x2d0 -> #0x300 */
        { 0x1EC19CULL, {0x06, 0xA0, 0x80, 0x52}, {0x06, 0x90, 0x80, 0x52} }, /* mov w6, #0x500 -> #0x480 */
        { 0x1EC300ULL, {0x05, 0x87, 0x80, 0x52}, {0x05, 0x80, 0x80, 0x52} }, /* mov w5, #0x438 -> #0x400 */
        { 0x1EC304ULL, {0x06, 0xF0, 0x80, 0x52}, {0x06, 0xC0, 0x80, 0x52} }, /* mov w6, #0x780 -> #0x600 */
        { 0x1ED728ULL, {0x1F, 0x00, 0x14, 0x71}, {0x1F, 0x00, 0x12, 0x71} }, /* cmp w0, #0x500 -> #0x480 */
        { 0x1ED768ULL, {0x1F, 0x00, 0x1E, 0x71}, {0x1F, 0x00, 0x18, 0x71} }, /* cmp w0, #0x780 -> #0x600 */
        { 0x1ED81CULL, {0x7F, 0x40, 0x0B, 0x71}, {0x7F, 0x00, 0x0C, 0x71} }, /* cmp w3, #0x2d0 -> #0x300 */
        { 0x1ED934ULL, {0x7F, 0xE0, 0x10, 0x71}, {0x7F, 0x00, 0x10, 0x71} }, /* cmp w3, #0x438 -> #0x400 */
        { 0x1ED958ULL, {0x7F, 0x40, 0x0B, 0x71}, {0x7F, 0x00, 0x0C, 0x71} }, /* cmp w3, #0x2d0 -> #0x300 */
        { 0x1EEB9CULL, {0x1F, 0xE0, 0x10, 0x71}, {0x1F, 0x00, 0x10, 0x71} }, /* cmp w0, #0x438 -> #0x400 */
        { 0x1EEBACULL, {0x1F, 0x00, 0x1E, 0x71}, {0x1F, 0x00, 0x18, 0x71} }, /* cmp w0, #0x780 -> #0x600 */
        { 0x1EEBB8ULL, {0x04, 0xA0, 0x80, 0x52}, {0x04, 0x90, 0x80, 0x52} }, /* mov w4, #0x500 -> #0x480 */
        { 0x1EEBC0ULL, {0x04, 0x5A, 0xA0, 0x72}, {0x04, 0x60, 0xA0, 0x72} }, /* movk w4, #0x2d0 -> #0x300 */
        { 0x1EF404ULL, {0x1F, 0x00, 0x14, 0x71}, {0x1F, 0x00, 0x12, 0x71} }, /* cmp w0, #0x500 -> #0x480 */
        { 0x1EF428ULL, {0x1F, 0x00, 0x1E, 0x71}, {0x1F, 0x00, 0x18, 0x71} }, /* cmp w0, #0x780 -> #0x600 */
        { 0x1EF88CULL, {0x1F, 0x00, 0x1E, 0x71}, {0x1F, 0x00, 0x18, 0x71} }, /* cmp w0, #0x780 -> #0x600 */
        { 0x1EF9B8ULL, {0x3F, 0x00, 0x14, 0x71}, {0x3F, 0x00, 0x12, 0x71} }, /* cmp w1, #0x500 -> #0x480 */
        { 0x1EF9E4ULL, {0x3F, 0x00, 0x1E, 0x71}, {0x3F, 0x00, 0x18, 0x71} }, /* cmp w1, #0x780 -> #0x600 */
    };
    const char *rc = apply_libmpr_patch_list(
        base, kLargeOgProxyLibmpr, sizeof(kLargeOgProxyLibmpr) / sizeof(kLargeOgProxyLibmpr[0]), enable);
    if (strcmp(rc, "APPLY_OK") != 0) return rc;

    u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    if (!appfw) appfw = pm_find_so_base("appFw.so");
    if (!appfw) return "APPFW_NOT_FOUND";

    static const u32 kAppfwProxyStock[12] = {
        0x34000360u, 0x7100041Fu, 0x54000640u, 0xF0005F96u,
        0xD0000BF8u, 0x9101F2D6u, 0x913EB318u, 0xAA1603E1u,
        0xAA1803E0u, 0x52869FE2u, 0xB0005FB4u, 0xB00050B7u,
    };
    static const u32 kAppfwProxyPatch[12] = {
        0x34000080u, 0x7100041Fu, 0x540000C0u, 0x17FFFFD3u,
        0x5280C000u, 0x7900E3A0u, 0x52808000u, 0x17FFFFC4u,
        0x52809000u, 0x7900E3A0u, 0x52806000u, 0x17FFFFC0u,
    };
    const u64 site = appfw + 0x34B47A8ULL;
    const u8 *exp = (const u8 *)(enable ? kAppfwProxyStock : kAppfwProxyPatch);
    const u8 *rep = (const u8 *)(enable ? kAppfwProxyPatch : kAppfwProxyStock);
    const u8 *cur = (const u8 *)(uintptr_t)site;
    if (memcmp(cur, rep, sizeof(kAppfwProxyStock)) == 0)
        return "APPLY_OK";
    if (memcmp(cur, exp, sizeof(kAppfwProxyStock)) != 0)
        return "APPFW_PROXY_MISMATCH";

    if (enable) {
        if (!vmod_patch_ap(site + 12u, rep + 12u, 36u, PROT_READ | PROT_EXEC) ||
            !vmod_patch_ap(site, rep, 12u, PROT_READ | PROT_EXEC))
            return "APPFW_PROXY_WRITE_FAIL";
    } else {
        if (!vmod_patch_ap(site, rep, 12u, PROT_READ | PROT_EXEC) ||
            !vmod_patch_ap(site + 12u, rep + 12u, 36u, PROT_READ | PROT_EXEC))
            return "APPFW_PROXY_WRITE_FAIL";
    }
    return "APPLY_OK";
}

static const char *apply_og2k_ap(int enable) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    static const OgU32Patch kOg2kMainLibmpr[] = {
        { 0x27e5acULL, {0x80, 0x07, 0x38, 0x04}, {0x80, 0x07, 0x00, 0x05} },
        { 0x27e5dcULL, {0x80, 0x07, 0x38, 0x04}, {0x80, 0x07, 0x00, 0x05} },
        { 0x27e684ULL, {0x80, 0x07, 0x38, 0x04}, {0x80, 0x07, 0x00, 0x05} },
        /* HD container writer height (0x1EC180) and level_idc height check (0x1EBDA4) single-owned here. */
        { 0x1ec180ULL, {0x05, 0x87, 0x80, 0x52}, {0x05, 0xA0, 0x80, 0x52} },
        { 0x1ebda4ULL, {0x1F, 0xE0, 0x10, 0x71}, {0x1F, 0x00, 0x14, 0x71} },
    };
    const char *rc = apply_libmpr_patch_list(
        base, kOg2kMainLibmpr, sizeof(kOg2kMainLibmpr) / sizeof(kOg2kMainLibmpr[0]), enable);
    if (strcmp(rc, "APPLY_OK") != 0) return rc;

    /* Playback CompareResolution (0x15e4f4) is applied permanently at boot
     * by apply_always_on_og_playback() so 2K/4K OG clips play in Stock too. */
    return apply_og_proxy_ap(enable);
}

/* Optional 2K 100p PAL 320 Mbps 4:2:2 10-bit encoder patch (libmpr.so + AV-CAM).
 * Upgrades the XAVC S HD 100p 100M 4:2:0 8-bit slot to 320M 4:2:2 10-bit
 * (H.264 High 4:2:2 Profile 122, Level 5.1) while leaving 60M 4:2:0 8-bit and Stock untouched. */
static const char *apply_og2k_320m_avcam(int enable, u32 *applied) {
    static const struct { u32 off; u8 len; u8 stock[24]; u8 patch[24]; } kOg2k320mAvcam[] = {
        /* 4x stream format descriptors (+2 past 1080->1280 u16): 8-bit 4:2:0 -> 10-bit 4:2:2 */
        { 0x393D9Au, 6u, {0x00,0x01,0x01,0x02,0x01,0x05}, {0x01,0x02,0x01,0x03,0x00,0x04} },
        { 0x393EBAu, 6u, {0x00,0x01,0x01,0x02,0x01,0x05}, {0x01,0x02,0x01,0x03,0x00,0x04} },
        { 0x396CDAu, 6u, {0x00,0x01,0x01,0x02,0x01,0x05}, {0x01,0x02,0x01,0x03,0x00,0x04} },
        { 0x396DFAu, 6u, {0x00,0x01,0x01,0x02,0x01,0x05}, {0x01,0x02,0x01,0x03,0x00,0x04} },
        /* 4x H.264 encoder blocks (0x3AC490, 0x3AC690, 0x3B1890, 0x3B1A90): Profile 122 + 320M RC
         * Skip +0x8F (level_idc), which apply_og2k_avcam already sets to 52 (0x34). */
        { 0x3AC490u, 5u, {0x00,0x00,0x00,0x00,0x00}, {0x01,0x00,0x00,0x00,0x01} },
        { 0x3AC50Au, 10u, {0x00,0x01,0x01,0x02,0x01,0x05,0x01,0x00,0x00,0x02}, {0x01,0x02,0x01,0x03,0x00,0x04,0x01,0x00,0x00,0x03} },
        { 0x3AC51Eu, 1u, {0x64}, {0x7A} },
        { 0x3AC520u, 2u, {0x01,0x00}, {0x02,0x01} },
        { 0x3AC528u, 23u, {0x00,0x00,0x00,0x00,0x68,0x20,0x17,0x00,0x07,0x00,0x00,0x00,0xAE,0x2F,0x00,0x00,0x05,0x00,0x00,0x00,0x74,0x19,0x03},
                          {0x09,0x00,0x00,0x00,0x24,0x26,0x00,0x00,0x09,0x00,0x00,0x00,0xF5,0x29,0x00,0x00,0x07,0x00,0x00,0x00,0x62,0x9F,0x02} },
        { 0x3AC690u, 5u, {0x00,0x00,0x00,0x00,0x00}, {0x01,0x00,0x00,0x00,0x01} },
        { 0x3AC70Au, 10u, {0x00,0x01,0x01,0x02,0x01,0x05,0x01,0x00,0x00,0x02}, {0x01,0x02,0x01,0x03,0x00,0x04,0x01,0x00,0x00,0x03} },
        { 0x3AC71Eu, 1u, {0x64}, {0x7A} },
        { 0x3AC720u, 2u, {0x01,0x00}, {0x02,0x01} },
        { 0x3AC728u, 23u, {0x00,0x00,0x00,0x00,0x00,0x97,0x0D,0x00,0x06,0x00,0x00,0x00,0x37,0x39,0x00,0x00,0x04,0x00,0x00,0x00,0x8F,0xD0,0x03},
                          {0x09,0x00,0x00,0x00,0x24,0x26,0x00,0x00,0x09,0x00,0x00,0x00,0xF5,0x29,0x00,0x00,0x07,0x00,0x00,0x00,0x62,0x9F,0x02} },
        { 0x3B1890u, 5u, {0x00,0x00,0x00,0x00,0x00}, {0x01,0x00,0x00,0x00,0x01} },
        { 0x3B190Au, 10u, {0x00,0x01,0x01,0x02,0x01,0x05,0x01,0x00,0x00,0x02}, {0x01,0x02,0x01,0x03,0x00,0x04,0x01,0x00,0x00,0x03} },
        { 0x3B191Eu, 1u, {0x64}, {0x7A} },
        { 0x3B1920u, 2u, {0x01,0x00}, {0x02,0x01} },
        { 0x3B1928u, 23u, {0x00,0x00,0x00,0x00,0x68,0x20,0x17,0x00,0x07,0x00,0x00,0x00,0xAE,0x2F,0x00,0x00,0x05,0x00,0x00,0x00,0x74,0x19,0x03},
                          {0x09,0x00,0x00,0x00,0x24,0x26,0x00,0x00,0x09,0x00,0x00,0x00,0xF5,0x29,0x00,0x00,0x07,0x00,0x00,0x00,0x62,0x9F,0x02} },
        { 0x3B1A90u, 5u, {0x00,0x00,0x00,0x00,0x00}, {0x01,0x00,0x00,0x00,0x01} },
        { 0x3B1B0Au, 10u, {0x00,0x01,0x01,0x02,0x01,0x05,0x01,0x00,0x00,0x02}, {0x01,0x02,0x01,0x03,0x00,0x04,0x01,0x00,0x00,0x03} },
        { 0x3B1B1Eu, 1u, {0x64}, {0x7A} },
        { 0x3B1B20u, 2u, {0x01,0x00}, {0x02,0x01} },
        { 0x3B1B28u, 23u, {0x00,0x00,0x00,0x00,0x00,0x97,0x0D,0x00,0x06,0x00,0x00,0x00,0x37,0x39,0x00,0x00,0x04,0x00,0x00,0x00,0x8F,0xD0,0x03},
                          {0x09,0x00,0x00,0x00,0x24,0x26,0x00,0x00,0x09,0x00,0x00,0x00,0xF5,0x29,0x00,0x00,0x07,0x00,0x00,0x00,0x62,0x9F,0x02} },
    };
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";
    const u64 map_off = 0x393000ULL;
    const size_t map_len = 0x20000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, (off_t)(AVCAM_BASE_PHYS + map_off));
    if (m == MAP_FAILED) { close(fd); return "MMAP_FAIL"; }
    u8 *base = (u8 *)m;
    const char *rc = "APPLY_OK";
    for (size_t i = 0; i < sizeof(kOg2k320mAvcam) / sizeof(kOg2k320mAvcam[0]); ++i) {
        size_t rel = (size_t)(kOg2k320mAvcam[i].off - map_off);
        const u8 *exp = enable ? kOg2k320mAvcam[i].stock : kOg2k320mAvcam[i].patch;
        const u8 *rep = enable ? kOg2k320mAvcam[i].patch : kOg2k320mAvcam[i].stock;
        u8 *dst = base + rel;
        if (memcmp(dst, rep, kOg2k320mAvcam[i].len) == 0)
            continue;
        if (memcmp(dst, exp, kOg2k320mAvcam[i].len) != 0) {
            rc = "AVCAM_320M_MISMATCH";
            break;
        }
        if (!vmod_patch_avcam(fd, AVCAM_BASE_PHYS + kOg2k320mAvcam[i].off, rep, kOg2k320mAvcam[i].len)) {
            rc = "AVCAM_320M_WRITE_FAIL";
            break;
        }
        if (applied) ++(*applied);
    }
    munmap(m, map_len);
    close(fd);
    return rc;
}

static const char *apply_og2k_320m_raw(int enable, u32 *applied) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    static const struct { u64 off; u32 stock; u32 patch; } kOg2k320mMpr[] = {
        { 0x27E654ULL, 0x04380780u, 0x05000780u }, /* 4:2:2 10-bit HD height 1080 -> 1280 */
        { 0x1EC178ULL, 0x52800103u, 0x52800143u }, /* mov w3, #8 -> #10 (10-bit) */
        { 0x1EC17CULL, 0x52800024u, 0x52800044u }, /* mov w4, #1 -> #2 (4:2:2) */
        /* 0x1EC180 (mov w5, #1080 -> #1280) moved to apply_og2k_ap() */
        { 0x2850C0ULL, 0x000186A0u, 0x0004E200u }, /* 100,000 kbps -> 320,000 kbps */
        /* 0x1EBDA4 (cmp w0, #1080 -> #1280) moved to apply_og2k_ap() */
        { 0x1EF534ULL, 0x54FFFC80u, 0x54FFFDC1u }, /* AVC Level 5.1 (0x33) validation */
        { 0x1EF538ULL, 0x529C29E3u, 0xB9401820u },
        { 0x1EF53CULL, 0x72A00EE3u, 0x7100081Fu },
        { 0x1EF540ULL, 0x6B03001Fu, 0x54FFFC21u },
        { 0x1EF544ULL, 0x54FFFC00u, 0x52800660u },
        { 0x1EF548ULL, 0x17FFFFE9u, 0x1400000Du },
    };
    for (size_t i = 0; i < sizeof(kOg2k320mMpr) / sizeof(kOg2k320mMpr[0]); ++i) {
        u32 exp_u = enable ? kOg2k320mMpr[i].stock : kOg2k320mMpr[i].patch;
        u32 rep_u = enable ? kOg2k320mMpr[i].patch : kOg2k320mMpr[i].stock;
        u8 exp[4], rep[4];
        memcpy(exp, &exp_u, 4u);
        memcpy(rep, &rep_u, 4u);
        u32 sk = 0;
        const char *rc = apply_libmpr_item(base + kOg2k320mMpr[i].off,
                                           kOg2k320mMpr[i].off, exp, rep, 4u, &sk);
        if (strcmp(rc, "APPLY_OK") != 0)
            return rc;
        if (!sk && applied)
            ++(*applied);
    }
    return apply_og2k_320m_avcam(enable, applied);
}

#include "og2k_375m_si.h"

static const char *apply_og2k_100p_raw(int mode, int enable, u32 *applied) {
    if (mode == OG2K_100P_320M)
        return apply_og2k_320m_raw(enable, applied);
    if (mode == OG2K_100P_375M)
        return apply_og2k_375m_raw(enable, applied);
    return "APPLY_OK";
}

static void update_og2k_100p_rids(int applied_100p) {
    if (applied_100p == OG2K_100P_375M) {
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B,      "SI 375Mbps 4:2:2 10b");
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B_DESC, "Open Gate: SI 375Mbps All-Intra, 4:2:2, 10bit.");
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B,       "100M 4:2:0 8bit");
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B_DESC,  "Open Gate: 100Mbps, 4:2:0, 8bit.");
    } else if (applied_100p == OG2K_100P_320M) {
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B,      "320M 4:2:2 10bit");
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B_DESC, "Open Gate: 320Mbps, 4:2:2, 10bit.");
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B,       0);
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B_DESC,  0);
    } else {
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B,      0);
        (void)pilot_ui_set_rid_override(RID_HD_100M_420_8B_DESC, 0);
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B,       0);
        (void)pilot_ui_set_rid_override(RID_HD_60M_420_8B_DESC,  0);
    }
}

#define OG2K_AVCAM_KVA       0xffffffc001000000ULL
#define OG2K_AVCAM_ALIGN     0x200000ULL
#define OG2K_AVCAM_PAGE_SIZE 0x1000ULL
#define OG2K_AVCAM_POOL_PAGE 0x21C000ULL

static void og2k_sync_icache_pair(const volatile void *p0, const volatile void *p1) {
#if defined(__aarch64__)
    __asm__ volatile("dc cvau, %0" : : "r"(p0) : "memory");
    __asm__ volatile("dc cvau, %0" : : "r"(p1) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
    __asm__ volatile("ic ivau, %0" : : "r"(p0) : "memory");
    __asm__ volatile("ic ivau, %0" : : "r"(p1) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
    __asm__ volatile("isb" : : : "memory");
#else
    (void)p0;
    (void)p1;
#endif
}

static const char *apply_og2k_avcam_pool_code(int enable, u32 *patched_out) {
    if (patched_out) *patched_out = 0u;

#if defined(__aarch64__)
    u64 ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    if (((ctr >> 14) & 3u) < 2u) return "AVCAM_POOL_ICACHE_UNSUP";
#endif

    const struct {
        u64 off;
        u32 from;
        u32 to;
    } sites[2] = {
        /* alloc_create_ch_mem (0x21C808): raise FHD/Proxy area cutoff 0x21C000 (2048x1080) -> 0x258000 (1920x1280) */
        {0x21C8B8ULL, enable ? 0xF148731Fu : 0xF149631Fu, enable ? 0xF149631Fu : 0xF148731Fu},
        /* raise pixel-rate cutoff 0x7E90000 -> 0x8CA0000 (1920x1280x60) */
        {0x21C8C0ULL, enable ? 0x52A0FD28u : 0x52A11948u, enable ? 0x52A11948u : 0x52A0FD28u},
    };

    int fd = open("/dev/mem", O_RDWR);
    if (fd < 0) return "AVCAM_POOL_DEVMEM_FAIL";

    void *res = mmap(NULL, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (res == MAP_FAILED) {
        close(fd);
        return "AVCAM_POOL_RESERVE_FAIL";
    }

    u64 want = (OG2K_AVCAM_KVA + OG2K_AVCAM_POOL_PAGE) & (OG2K_AVCAM_ALIGN - 1ULL);
    u64 va = (u64)(uintptr_t)res + ((want - (u64)(uintptr_t)res) & (OG2K_AVCAM_ALIGN - 1ULL));
    void *c = mmap((void *)(uintptr_t)va, OG2K_AVCAM_PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FIXED, fd, (off_t)(AVCAM_BASE_PHYS + OG2K_AVCAM_POOL_PAGE));
    if (c == MAP_FAILED || (u64)(uintptr_t)c != va) {
        munmap(res, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE);
        close(fd);
        return "AVCAM_POOL_ALIAS_FAIL";
    }

    volatile u8 *code_map = (volatile u8 *)c;
    const char *err = NULL;
    u32 mv[2] = {0u, 0u}, kv[2] = {0u, 0u};
    int need[2] = {0, 0};

    for (size_t i = 0; i < 2u; ++i) {
        u64 loc = sites[i].off - OG2K_AVCAM_POOL_PAGE;
        mv[i] = *(const volatile u32 *)(code_map + loc);
        if (pread(fd, &kv[i], sizeof(u32), (off_t)(AVCAM_BASE_PHYS + sites[i].off)) != (ssize_t)sizeof(u32) ||
            kv[i] != mv[i]) {
            err = "AVCAM_POOL_VIEW_MISMATCH";
            goto out;
        }
        if (mv[i] == sites[i].from) {
            need[i] = 1;
        } else if (mv[i] != sites[i].to) {
            err = "AVCAM_POOL_CODE_UNEXPECTED";
            goto out;
        }
    }

    if (!need[0] && !need[1]) goto out;

    volatile u8 *p0 = code_map + (sites[0].off - OG2K_AVCAM_POOL_PAGE);
    volatile u8 *p1 = code_map + (sites[1].off - OG2K_AVCAM_POOL_PAGE);

    if (need[0]) *(volatile u32 *)p0 = sites[0].to;
    if (need[1]) *(volatile u32 *)p1 = sites[1].to;
    og2k_sync_icache_pair(p0, p1);

    int ok = 1;
    for (size_t i = 0; i < 2u; ++i) {
        u64 loc = sites[i].off - OG2K_AVCAM_POOL_PAGE;
        u32 rb_m = *(const volatile u32 *)(code_map + loc);
        u32 rb_k = 0u;
        if (pread(fd, &rb_k, sizeof(u32), (off_t)(AVCAM_BASE_PHYS + sites[i].off)) != (ssize_t)sizeof(u32) ||
            rb_m != sites[i].to || rb_k != sites[i].to) {
            ok = 0;
        }
    }
    if (!ok) {
        if (need[0]) *(volatile u32 *)p0 = sites[0].from;
        if (need[1]) *(volatile u32 *)p1 = sites[1].from;
        og2k_sync_icache_pair(p0, p1);
        err = "AVCAM_POOL_WRITE_FAIL";
        goto out;
    }

    if (patched_out) *patched_out = (u32)(need[0] + need[1]);

out:
    munmap(res, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE);
    close(fd);
    return err;
}

static const char *apply_large_og_avcam_rc_code(int enable, u32 *patched_out) {
    if (patched_out) *patched_out = 0u;

#if defined(__aarch64__)
    u64 ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    if (((ctr >> 14) & 3u) < 2u) return "AVCAM_RC_ICACHE_UNSUP";
#endif

    const u64 page_off = 0x1CB000ULL;
    const u64 site_off = 0x1CBE90ULL;
    const u32 from = enable ? 0x1AC90960u : 0x2A1903E0u; /* udiv w0,w11,w9 <-> mov w0,w25 */
    const u32 to   = enable ? 0x2A1903E0u : 0x1AC90960u;

    int fd = open("/dev/mem", O_RDWR);
    if (fd < 0) return "AVCAM_RC_DEVMEM_FAIL";

    void *res = mmap(NULL, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (res == MAP_FAILED) {
        close(fd);
        return "AVCAM_RC_RESERVE_FAIL";
    }

    u64 want = (OG2K_AVCAM_KVA + page_off) & (OG2K_AVCAM_ALIGN - 1ULL);
    u64 va = (u64)(uintptr_t)res + ((want - (u64)(uintptr_t)res) & (OG2K_AVCAM_ALIGN - 1ULL));
    void *c = mmap((void *)(uintptr_t)va, OG2K_AVCAM_PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FIXED, fd, (off_t)(AVCAM_BASE_PHYS + page_off));
    if (c == MAP_FAILED || (u64)(uintptr_t)c != va) {
        munmap(res, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE);
        close(fd);
        return "AVCAM_RC_ALIAS_FAIL";
    }

    volatile u8 *code_map = (volatile u8 *)c;
    const char *err = NULL;
    u64 loc = site_off - page_off;
    u32 mv = *(const volatile u32 *)(code_map + loc);
    u32 kv = 0u;
    if (pread(fd, &kv, sizeof(u32), (off_t)(AVCAM_BASE_PHYS + site_off)) != (ssize_t)sizeof(u32) ||
        kv != mv) {
        err = "AVCAM_RC_VIEW_MISMATCH";
        goto out;
    }
    if (mv == to)
        goto out;
    if (mv != from) {
        err = "AVCAM_RC_CODE_UNEXPECTED";
        goto out;
    }

    volatile u8 *p0 = code_map + loc;
    *(volatile u32 *)p0 = to;
    og2k_sync_icache_pair(p0, p0);

    u32 rb_m = *(const volatile u32 *)p0;
    u32 rb_k = 0u;
    if (pread(fd, &rb_k, sizeof(u32), (off_t)(AVCAM_BASE_PHYS + site_off)) != (ssize_t)sizeof(u32) ||
        rb_m != to || rb_k != to) {
        *(volatile u32 *)p0 = from;
        og2k_sync_icache_pair(p0, p0);
        err = "AVCAM_RC_WRITE_FAIL";
        goto out;
    }

    if (patched_out) *patched_out = 1u;

out:
    munmap(res, OG2K_AVCAM_ALIGN + OG2K_AVCAM_PAGE_SIZE);
    close(fd);
    return err;
}

static int cid_in_list(u32 cid, const u32 *list, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        if (list[i] == cid) return 1;
    }
    return 0;
}

static const char *apply_large_og_proxy_avcam(const PilotApi *api, int enable) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";

    const u64 map_off = 0x393000ULL;
    const size_t map_len = 0x52000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, (off_t)(AVCAM_BASE_PHYS + map_off));
    if (m == MAP_FAILED) { close(fd); return "MMAP_FAIL"; }
    u8 *base = (u8 *)m;

    const u16 f720_w = enable ? 1280u : 1152u, f720_h = enable ? 720u : 768u;
    const u16 t720_w = enable ? 1152u : 1280u, t720_h = enable ? 768u : 720u;
    const u16 fhd_w  = enable ? 1920u : 1536u, fhd_h  = enable ? 1080u : 1024u;
    const u16 thd_w  = enable ? 1536u : 1920u, thd_h  = enable ? 1024u : 1080u;

    u32 cids_720[64], cids_1080[96];
    u32 n720 = 0u, n1080 = 0u;
    for (u32 i = 0; i < 689u; ++i) {
        u8 *r = base + (0x3936E8u - (u32)map_off) + i * 0x90u;
        u32 codec = pm_rd_u32(r, 0u);
        if (codec != 20u && codec != 21u) continue;
        u16 w = pm_rd_u16(r, 0x7Eu), h = pm_rd_u16(r, 0x80u);
        u32 cid = pm_rd_u32(r, 0x28u);
        if ((w == 1280u && h == 720u) || (w == 1152u && h == 768u)) {
            if (n720 < 64u) cids_720[n720] = cid;
            n720++;
            if (w == f720_w && h == f720_h) {
                u8 wh[4];
                pm_wr_u16(wh, 0u, t720_w);
                pm_wr_u16(wh, 2u, t720_h);
                u64 address = AVCAM_BASE_PHYS + map_off + (u64)(r - base) + 0x7Eu;
                if (!vmod_patch_avcam_mapped(r + 0x7Eu, address, wh, sizeof(wh)))
                    goto row_write_failed;
            }
        } else if ((w == 1920u && h == 1080u) || (w == 1536u && h == 1024u)) {
            if (n1080 < 96u) cids_1080[n1080] = cid;
            n1080++;
            if (w == fhd_w && h == fhd_h) {
                u8 wh[4];
                pm_wr_u16(wh, 0u, thd_w);
                pm_wr_u16(wh, 2u, thd_h);
                u64 address = AVCAM_BASE_PHYS + map_off + (u64)(r - base) + 0x7Eu;
                if (!vmod_patch_avcam_mapped(r + 0x7Eu, address, wh, sizeof(wh)))
                    goto row_write_failed;
            }
        }
    }
    if (n720 != 50u || n1080 != 75u) {
        munmap(m, map_len);
        close(fd);
        return "PROXY_CC_COUNT_ERR";
    }

    u32 avc720 = 0u, avc1080 = 0u;
    for (u32 idx = 0; idx < 374u; ++idx) {
        u32 off = 0x3ABA78u + idx * ES_ROW_LEN;
        u8 *r = base + (off - (u32)map_off);
        u32 cid = pm_rd_u32(r, 0x20u);
        int is720 = cid_in_list(cid, cids_720, n720);
        int is1080 = !is720 && cid_in_list(cid, cids_1080, n1080);
        if (!is720 && !is1080) continue;

        u16 fw = is720 ? f720_w : fhd_w, fh = is720 ? f720_h : fhd_h;
        u16 tw = is720 ? t720_w : thd_w, th = is720 ? t720_h : thd_h;
        u16 w = pm_rd_u16(r, 0x04u), h = pm_rd_u16(r, 0x06u);
        if (w == fw && h == fh) {
            u8 row[ES_ROW_LEN];
            memcpy(row, r, sizeof(row));
            if (pm_rd_u32(row, 0x34u) != fw || pm_rd_u32(row, 0x38u) != fh ||
                pm_rd_u16(row, 0x8Eu) != fw || pm_rd_u16(row, 0x90u) != fh)
                goto row_write_failed;
            pm_wr_u16(row, 0x04u, tw);
            pm_wr_u16(row, 0x06u, th);
            pm_wr_u32(row, 0x34u, (u32)tw);
            pm_wr_u32(row, 0x38u, (u32)th);
            pm_wr_u16(row, 0x8Eu, tw);
            pm_wr_u16(row, 0x90u, th);
            if (is720) {
                if (pm_rd_u16(row, 0x56u) == (enable ? 0x0160u : 0x0180u))
                    pm_wr_u16(row, 0x56u, enable ? 0x0180u : 0x0160u);
            } else {
                if (pm_rd_u16(row, 0x56u) == (enable ? 0x0220u : 0x0200u))
                    pm_wr_u16(row, 0x56u, enable ? 0x0200u : 0x0220u);
            }
            if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
                goto row_write_failed;
        }
        if (is720) avc720++; else avc1080++;
    }

    u32 hevc1080 = 0u;
    for (u32 idx = 0; idx < 317u; ++idx) {
        u32 off = 0x3C3078u + idx * ES_ROW_LEN;
        u8 *r = base + (off - (u32)map_off);
        u32 cid = pm_rd_u32(r, 0x20u);
        if (!cid_in_list(cid, cids_1080, n1080)) continue;

        u16 w = pm_rd_u16(r, 0x04u), h = pm_rd_u16(r, 0x06u);
        if (w == fhd_w && h == fhd_h) {
            u8 row[ES_ROW_LEN];
            memcpy(row, r, sizeof(row));
            if (pm_rd_u32(row, 0x34u) != fhd_w || pm_rd_u32(row, 0x38u) != fhd_h ||
                pm_rd_u16(row, 0x8Au) != fhd_w || pm_rd_u16(row, 0x8Cu) != fhd_h)
                goto row_write_failed;
            pm_wr_u16(row, 0x04u, thd_w);
            pm_wr_u16(row, 0x06u, thd_h);
            pm_wr_u32(row, 0x34u, (u32)thd_w);
            pm_wr_u32(row, 0x38u, (u32)thd_h);
            pm_wr_u16(row, 0x8Au, thd_w);
            pm_wr_u16(row, 0x8Cu, thd_h);
            if (pm_rd_u16(row, 0x56u) == (enable ? 0x0220u : 0x0200u))
                pm_wr_u16(row, 0x56u, enable ? 0x0200u : 0x0220u);
            if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
                goto row_write_failed;
        }
        hevc1080++;
    }

    munmap(m, map_len);
    close(fd);

    u32 rc_code = 0u;
    const char *rc_err = apply_large_og_avcam_rc_code(enable, &rc_code);
    if (rc_err) return rc_err;

    char diag[160];
    snprintf(diag, sizeof(diag),
             "VMOD_OG_PROXY_NOCP en=%d cc=%u/%u avc=%u/%u hevc=%u rc=%u",
             enable, n720, n1080, avc720, avc1080, hevc1080, rc_code);
    pm_emit_log(api, diag);
    if (avc720 != 50u || avc1080 != 45u || hevc1080 != 30u)
        return "PROXY_ES_COUNT_ERR";
    return "APPLY_OK";

row_write_failed:
    munmap(m, map_len);
    close(fd);
    return "AVCAM_ROW_WRITE_FAIL";
}

static const char *apply_og_avcam_ex(const PilotApi *api, int enable, int include_fhd_avc) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";

    const u64 map_off = 0x393000ULL;
    const size_t map_len = 0x52000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, (off_t)(AVCAM_BASE_PHYS + map_off));
    if (m == MAP_FAILED) { close(fd); return "MMAP_FAIL"; }
    u8 *base = (u8 *)m;

    const u16 from_h = enable ? 1080u : 1280u;
    const u16 to_h   = enable ? 1280u : 1080u;
    const u16 from_pw = enable ? 1280u : 1152u;
    const u16 from_ph = enable ? 720u  : 768u;
    const u16 to_pw   = enable ? 1152u : 1280u;
    const u16 to_ph   = enable ? 768u  : 720u;

    u32 cc_count = 0, cc720_count = 0;
    for (u32 i = 0; i < 689u; ++i) {
        u8 *r = base + (0x3936E8u - (u32)map_off) + i * 0x90u;
        u16 w = pm_rd_u16(r, 0x7Eu), h = pm_rd_u16(r, 0x80u);
        if (w == 1920u && (h == 1080u || h == 1280u)) {
            if (h == from_h) {
                u8 height[2];
                pm_wr_u16(height, 0u, to_h);
                u64 address = AVCAM_BASE_PHYS + map_off + (u64)(r - base) + 0x80u;
                if (!vmod_patch_avcam_mapped(r + 0x80u, address, height, sizeof(height)))
                    goto row_write_failed;
            }
            cc_count++;
        } else if ((w == 1280u && h == 720u) || (w == 1152u && h == 768u)) {
            if (w == from_pw && h == from_ph) {
                u8 wh[4];
                pm_wr_u16(wh, 0u, to_pw);
                pm_wr_u16(wh, 2u, to_ph);
                u64 address = AVCAM_BASE_PHYS + map_off + (u64)(r - base) + 0x7Eu;
                if (!vmod_patch_avcam_mapped(r + 0x7Eu, address, wh, sizeof(wh)))
                    goto row_write_failed;
            }
            cc720_count++;
        }
    }

    u32 avc_count = 0, avc720_count = 0;
    for (u32 idx = 0; idx < 374u; ++idx) {
        u32 off = 0x3ABA78u + idx * 0x100u;
        u8 *r = base + (off - (u32)map_off);
        if (include_fhd_avc && !g_avc_lvl_saved)
            g_avc_orig_lvl[idx] = r[0xA7u];
        u16 w = pm_rd_u16(r, 0x04u), h = pm_rd_u16(r, 0x06u);
        if (w == 1920u && (h == 1080u || h == 1280u)) {
            if (include_fhd_avc) {
                if (h == from_h) {
                    u8 row[ES_ROW_LEN];
                    memcpy(row, r, sizeof(row));
                    pm_wr_u16(row, 0x06u, to_h);
                    pm_wr_u32(row, 0x38u, (u32)to_h);
                    pm_wr_u16(row, 0x90u, to_h);
                    {
                        u16 from_mb_half = enable ? 0x0210u : 0x0280u;
                        u16 to_mb_half   = enable ? 0x0280u : 0x0210u;
                        if (pm_rd_u16(row, 0x56u) == from_mb_half)
                            pm_wr_u16(row, 0x56u, to_mb_half);
                    }
                    if (enable) {
                        if (row[0xA7u] < 52u) row[0xA7u] = 52u;
                    } else if (g_avc_lvl_saved) {
                        row[0xA7u] = g_avc_orig_lvl[idx];
                    }
                    if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
                        goto row_write_failed;
                }
                avc_count++;
            }
        } else if ((w == 1280u && h == 720u) || (w == 1152u && h == 768u)) {
            if (w == from_pw && h == from_ph) {
                u8 row[ES_ROW_LEN];
                memcpy(row, r, sizeof(row));
                if (pm_rd_u32(row, 0x34u) != from_pw || pm_rd_u32(row, 0x38u) != from_ph ||
                    pm_rd_u16(row, 0x8Eu) != from_pw || pm_rd_u16(row, 0x90u) != from_ph)
                    goto row_write_failed;
                pm_wr_u16(row, 0x04u, to_pw);
                pm_wr_u16(row, 0x06u, to_ph);
                pm_wr_u32(row, 0x34u, (u32)to_pw);
                pm_wr_u32(row, 0x38u, (u32)to_ph);
                pm_wr_u16(row, 0x8Eu, to_pw);
                pm_wr_u16(row, 0x90u, to_ph);
                if (pm_rd_u16(row, 0x56u) == (enable ? 0x0160u : 0x0180u))
                    pm_wr_u16(row, 0x56u, enable ? 0x0180u : 0x0160u);
                if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
                    goto row_write_failed;
            }
            avc720_count++;
        }
    }
    if (include_fhd_avc)
        g_avc_lvl_saved = 1;

    static u8 orig_level[317], saved[317];
    static u32 orig_crop_b[317];
    u32 hevc = 0, split = 0, crop = 0, hevc720 = 0;
    for (u32 idx = 0; idx < 317u; ++idx) {
        u32 off = 0x3C3078u + idx * ES_ROW_LEN;
        u8 *r = base + (off - (u32)map_off);
        u16 w = pm_rd_u16(r, 4u), h = pm_rd_u16(r, 6u);
        if (w == from_pw && h == from_ph) {
            if (pm_rd_u32(r, 0x34u) != from_pw || pm_rd_u32(r, 0x38u) != from_ph ||
                pm_rd_u16(r, 0x8Au) != from_pw || pm_rd_u16(r, 0x8Cu) != from_ph)
                goto row_write_failed;
            u8 row[ES_ROW_LEN];
            memcpy(row, r, sizeof(row));
            pm_wr_u16(row, 4u, to_pw);
            pm_wr_u16(row, 6u, to_ph);
            pm_wr_u32(row, 0x34u, (u32)to_pw);
            pm_wr_u32(row, 0x38u, (u32)to_ph);
            pm_wr_u16(row, 0x8Au, to_pw);
            pm_wr_u16(row, 0x8Cu, to_ph);
            if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
                goto row_write_failed;
            ++hevc720;
            continue;
        }
        if (w != 1920u || h != from_h) continue;
        if (pm_rd_u32(r, 0x38) != from_h || pm_rd_u16(r, 0x8c) != from_h)
            goto row_write_failed;
        u8 row[ES_ROW_LEN];
        memcpy(row, r, sizeof(row));
        pm_wr_u16(row, 6, to_h);
        pm_wr_u32(row, 0x38, to_h);
        pm_wr_u16(row, 0x8c, to_h);
        if (pm_rd_u16(row, 0x56)) {
            if (pm_rd_u16(row, 0x56) != (enable ? 544u : 640u)) goto row_write_failed;
            pm_wr_u16(row, 0x56, enable ? 640u : 544u);
            ++split;
        }
        if (enable) {
            orig_level[idx] = row[0x9e];
            orig_crop_b[idx] = pm_rd_u32(row, 0x48u);
            saved[idx] = 1;
            if (row[0x9e] < 150u) row[0x9e] = 150u;
            if (orig_crop_b[idx] != 0u) {
                if (orig_crop_b[idx] != 8u) goto row_write_failed;
                pm_wr_u32(row, 0x48u, 0u);
                ++crop;
            }
        } else {
            if (!saved[idx]) goto row_write_failed;
            row[0x9e] = orig_level[idx];
            if (orig_crop_b[idx] != 0u) {
                if (pm_rd_u32(row, 0x48u) != 0u) goto row_write_failed;
                pm_wr_u32(row, 0x48u, orig_crop_b[idx]);
                ++crop;
            }
        }
        if (!vmod_patch_avcam_mapped(r, AVCAM_BASE_PHYS + off, row, sizeof(row)))
            goto row_write_failed;
        ++hevc;
    }
    munmap(m, map_len);
    close(fd);

    u32 pool_code = 0;
    const char *pool_err = apply_og2k_avcam_pool_code(enable, &pool_code);
    if (pool_err) return pool_err;

    char diag[160];
    snprintf(diag, sizeof(diag),
             "VMOD_OG_PROXY v=10 en=%d fhd=%d cc=%u avc=%u hevc=%u split=%u crop=%u pool_code=%u p720=%u/%u/%u",
             enable, include_fhd_avc, cc_count, avc_count, hevc, split, crop, pool_code, cc720_count, avc720_count, hevc720);
    pm_emit_log(api, diag);
    if (cc_count < 100u || (include_fhd_avc && avc_count < 100u) || cc720_count != 77u || avc720_count != 64u)
        return "ROW_COUNT_LOW";
    return "APPLY_OK";

row_write_failed:
    munmap(m, map_len);
    close(fd);
    return "AVCAM_ROW_WRITE_FAIL";
}

/* Always-on in-camera playback patches & 50p/60p DMM/pool fix live in og_playback.c
 * (vmod_pb_init / vmod_pb_reapply). */

static u8  g_og2k_dma_saved[sizeof(CP_2K_DMA_PAL) / sizeof(CP_2K_DMA_PAL[0])][40];
static u8  g_og2k_dma_has_saved[sizeof(CP_2K_DMA_PAL) / sizeof(CP_2K_DMA_PAL[0])];

static const char *apply_cp_dma_table_ex(const PilotApi *api,
                                         const struct cp_2k_patch *tbl, size_t n_dma,
                                         int enable, u8 saved_buf[][40], u8 *has_saved,
                                         u32 *applied, u32 *skipped) {
    for (size_t i = 0; i < n_dma; ++i) {
        u8 cur[40];
        u8 ln = tbl[i].len;
        const u8 *exp = enable ? tbl[i].stock : tbl[i].patch;
        const u8 *rep = enable ? tbl[i].patch : tbl[i].stock;

        if (!enable && saved_buf && has_saved && has_saved[i])
            rep = saved_buf[i];

        if (api->cp_mem->read(tbl[i].va, cur, ln) != PILOT_STATUS_OK) {
            char err[96];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=rd", (unsigned)i, tbl[i].va);
            pm_emit_log(api, err);
            return "CP_DMA_RD_FAIL";
        }
        if (memcmp(cur, rep, ln) == 0) { (*skipped)++; continue; }
        if (enable && saved_buf && has_saved) {
            /* Accept any stock NTSC/PAL value and preserve it for clean revert */
            memcpy(saved_buf[i], cur, ln);
            has_saved[i] = 1u;
        } else if (memcmp(cur, exp, ln) != 0) {
            char err[128];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=cmp cur=%02x%02x%02x%02x",
                     (unsigned)i, tbl[i].va, cur[0], ln > 1u ? cur[1] : 0u,
                     ln > 2u ? cur[2] : 0u, ln > 3u ? cur[3] : 0u);
            pm_emit_log(api, err);
            return "CP_DMA_MISMATCH";
        }
        if (vmod_patch_cp(tbl[i].va, cur, rep, ln, 0, NULL, NULL) != PILOT_STATUS_OK)
            return "CP_DMA_WR_FAIL";
        (*applied)++;
    }
    return "APPLY_OK";
}

static const char *apply_cp_uipc_table(const PilotApi *api,
                                       const struct cp_2k_patch *tbl, size_t n_uipc,
                                       int enable, u32 *applied, u32 *skipped) {
    for (size_t k = 0; k < n_uipc; ++k) {
        size_t i = enable ? k : (n_uipc - 1u - k);
        const u8 *exp = enable ? tbl[i].stock : tbl[i].patch;
        const u8 *rep = enable ? tbl[i].patch : tbl[i].stock;
        PilotStatus rc = vmod_patch_cp(tbl[i].va, exp, rep, tbl[i].len, 1, applied, skipped);
        if (rc != PILOT_STATUS_OK) {
            u8 cur[4] = {0};
            (void)api->cp_mem->read(tbl[i].va, cur, tbl[i].len < 4u ? tbl[i].len : 4u);
            char err[128];
            snprintf(err, sizeof(err),
                     "VMOD_UIPC_ERR idx=%u va=0x%08x len=%u en=%d rc=%d cur=%02x%02x%02x%02x",
                     (unsigned)i, tbl[i].va, (unsigned)tbl[i].len, enable, (int)rc,
                     cur[0], cur[1], cur[2], cur[3]);
            pm_emit_log(api, err);
            return "CP_UIPC_FAIL";
        }
    }
    return "APPLY_OK";
}

static int detect_timing_pal(const PilotApi *api);

static const char *apply_og2k_cp_dma(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    const int pal = detect_timing_pal(api);
    if (g_timing_pal < 0)
        return "CP_TIMING_UNKNOWN";
    const struct cp_2k_patch *tbl = pal ? CP_2K_DMA_PAL : CP_2K_DMA;
    const size_t count = pal ? (sizeof(CP_2K_DMA_PAL) / sizeof(CP_2K_DMA_PAL[0]))
                             : (sizeof(CP_2K_DMA) / sizeof(CP_2K_DMA[0]));
    return apply_cp_dma_table_ex(api, tbl, count,
                                 enable, g_og2k_dma_saved, g_og2k_dma_has_saved, applied, skipped);
}

static const char *apply_og2k_cp_uipc(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    return apply_cp_uipc_table(api, CP_2K_UIPC, sizeof(CP_2K_UIPC) / sizeof(CP_2K_UIPC[0]),
                               enable, applied, skipped);
}

/* =========================================================================
 *  PART 3: 6K -> 1080p Oversampling (5952x3348 full readout on HD 24-60p)
 * ========================================================================= */
static int run_1080os(const PilotApi *api, int enable) {
    u32 w = 0, sk = 0;
    const char *u = apply_cp_uipc_table(api, CP_1080OS_UIPC,
                                        sizeof(CP_1080OS_UIPC) / sizeof(CP_1080OS_UIPC[0]),
                                        enable, &w, &sk);
    char line[192];
    snprintf(line, sizeof(line), "VMOD_1080OS en=%d uipc=%s w=%u sk=%u",
             enable, u, w, sk);
    pm_emit_log(api, line);
    return strcmp(u, "APPLY_OK") == 0;
}

static const char *apply_og2k_cp_idx5(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    static const u8 hd_stock[4] = {0x80, 0x07, 0x38, 0x04};
    static const u8 hd_patch[4] = {0x80, 0x07, 0x00, 0x05};
    static const u32 hd_vas[2]  = {(u32)CP_IDX5_VA0, (u32)CP_IDX5_VA1};
    const u8 *exp = enable ? hd_stock : hd_patch;
    const u8 *rep = enable ? hd_patch : hd_stock;
    for (size_t i = 0; i < 2u; ++i) {
        u8 cur[4];
        if (api->cp_mem->read(hd_vas[i], cur, 4u) == PILOT_STATUS_OK &&
            (memcmp(cur, hd_stock, 4u) == 0 || memcmp(cur, hd_patch, 4u) == 0)) {
            if (vmod_patch_cp(hd_vas[i], exp, rep, 4u, 0, applied, skipped) != PILOT_STATUS_OK)
                return "CP_IDX5_FAIL";
        }
    }
    static const u8 h_stock[4] = {0x38, 0x04, 0x00, 0x00}; /* 1080 */
    static const u8 h_patch[4] = {0x00, 0x05, 0x00, 0x00}; /* 1280 */
    static const u32 pin1_vas[3] = {
        (u32)CP_PIN1_REQ_WH_VA,
        (u32)CP_SLOT1_IMG_WH_VA,
        (u32)CP_SYNCTGT_S1_WH_VA,
    };
    const u8 *h_exp = enable ? h_stock : h_patch;
    const u8 *h_rep = enable ? h_patch : h_stock;
    u32 pin1_vals[3] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    for (size_t i = 0; i < 3u; ++i) {
        u32 wh[2];
        if (api->cp_mem->read(pin1_vas[i], (u8 *)wh, sizeof(wh)) == PILOT_STATUS_OK) {
            pin1_vals[i] = wh[1];
            if (wh[0] == 1920u && (wh[1] == 1080u || wh[1] == 1280u)) {
                if (vmod_patch_cp(pin1_vas[i] + 4u, h_exp, h_rep, 4u, 0, applied, skipped) != PILOT_STATUS_OK)
                    return "CP_PIN1_FAIL";
                pin1_vals[i] = enable ? 1280u : 1080u;
            }
        }
    }
    char diag[128];
    snprintf(diag, sizeof(diag),
             "VMOD_OG2K_CP_PIN1 en=%d p1=0x%08x s1=0x%08x t1=0x%08x",
             enable, pin1_vals[0], pin1_vals[1], pin1_vals[2]);
    pm_emit_log(api, diag);
    return "APPLY_OK";
}

static int run_og2k(const PilotApi *api, int enable) {
    u32 w = 0, sk = 0;
    if (!enable) {
        int cur_100p = __atomic_load_n(&g_og2k_100p_applied, __ATOMIC_ACQUIRE);
        if (cur_100p != OG2K_100P_STOCK) {
            (void)apply_og2k_100p_raw(cur_100p, 0, NULL);
            __atomic_store_n(&g_og2k_100p_applied, OG2K_100P_STOCK, __ATOMIC_RELEASE);
            update_og2k_100p_rids(OG2K_100P_STOCK);
        }
    }
    const char *ap = apply_og2k_ap(enable);
    const char *av = strcmp(ap, "APPLY_OK") == 0 ? apply_og_avcam_ex(api, enable, 1) : "SKIP";
    const char *cp = "SKIP";
    if (strcmp(av, "APPLY_OK") != 0)
        goto done;
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        cp = "CP_API_MISSING";
    } else {
        static const VmodCpSpan og2k_pre[3] = {
            { (uint32_t)CP_SYNCTGT_S1_WH_VA, (uint32_t)CP_SYNCTGT_S1_WH_VA + 8u },
            { (uint32_t)CP_IDX5_VA0, (uint32_t)CP_IDX5_VA1 + 4u },
            { 0x025DB922u, 0x025DBD08u },
        };
        (void)vmod_cp_dcache_flush_spans(api, og2k_pre, 3u);
        if (enable) {
            /* Patch cold UIPC tables & idx5 FIRST, live DRVREC_idx10 DMA LAST right before 0xCA
             * so LiveView never runs with mismatched DMA readout vs ISP demosaic geometry. */
            cp = apply_og2k_cp_uipc(api, 1, &w, &sk);
            if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_idx5(api, 1, &w, &sk);
            if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_dma(api, 1, &w, &sk);
        } else {
            cp = apply_og2k_cp_idx5(api, 0, &w, &sk);
            if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_uipc(api, 0, &w, &sk);
            if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_dma(api, 0, &w, &sk);
        }
    }
    if (enable && strcmp(cp, "APPLY_OK") == 0) {
        int want = __atomic_load_n(&g_og2k_100p_desired, __ATOMIC_ACQUIRE);
        if (want != OG2K_100P_STOCK) {
            u32 w100 = 0;
            const char *rc100 = apply_og2k_100p_raw(want, 1, &w100);
            char bmsg[96];
            snprintf(bmsg, sizeof(bmsg), "VMOD_OG2K_100P mode=%d rc=%s w=%u", want, rc100, w100);
            pm_emit_log(api, bmsg);
            if (strcmp(rc100, "APPLY_OK") == 0) {
                __atomic_store_n(&g_og2k_100p_applied, want, __ATOMIC_RELEASE);
                update_og2k_100p_rids(want);
            }
        }
    }
done:;
    char line[192];
    snprintf(line, sizeof(line), "VMOD_OG2K en=%d ap=%s av=%s cp=%s w=%u skip=%u",
             enable, ap, av, cp, w, sk);
    pm_emit_log(api, line);
    int ok_ap = strcmp(ap, "APPLY_OK") == 0;
    int ok = ok_ap && (strcmp(av, "APPLY_OK") == 0) && (strcmp(cp, "APPLY_OK") == 0);
    return ok;
}

/* =========================================================================
 *  PART 2: 6K XAVC HS 4:2:0 10-bit (5760x3240, 24p/25p/30p/50p)
 *  Note: Only patches MPR_ROW5_OFF (4:2:0 10-bit); MPR_ROW7_OFF (4:2:2 10-bit)
 *  stays stock 4K because 6K 4:2:2 (~44.5 MiB/frame) exceeds CP 0x57F parent
 *  pool (71 MiB for 2 slots).
 * ========================================================================= */
#include "hs50_bitrate.h"

static const char *apply_6k_ap(int enable, int pal) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    static const u8 dim_4k[4] = {0x00, 0x0F, 0x70, 0x08};
    static const u8 dim_6k[4] = {0x80, 0x16, 0xA8, 0x0C};
    const char *rc = apply_libmpr_item(base + MPR_ROW5_OFF, MPR_ROW5_OFF,
                                       enable ? dim_4k : dim_6k,
                                       enable ? dim_6k : dim_4k, 4u, NULL);
    if (strcmp(rc, "APPLY_OK") != 0) return rc;

    /* Reuse the nine verified writer sites in AL6K_57K_LIBMPR, selecting the
     * 5760x3240 dimensions for this mode while keeping the UHD profile IDs.
     * apply_libmpr_item records every change in the transition journal. */
    static const u64 writer_sites[] = {
        0x1ec1b8ULL, 0x1ec1bcULL, 0x1ec2e8ULL, 0x1ec2ecULL,
        0x1ed78cULL, 0x1ef400ULL, 0x1ef828ULL, 0x1ef874ULL, 0x1efa00ULL
    };
    static const u8 height_6k[4] = {0x05, 0x95, 0x81, 0x52}; /* movz w5, #3240 */
    size_t found = 0;
    for (size_t site = 0; site < sizeof(writer_sites) / sizeof(writer_sites[0]); ++site) {
        const al6k_ap_patch_t *item = NULL;
        for (size_t i = 0; i < AL6K_57K_LIBMPR_COUNT; ++i) {
            if (AL6K_57K_LIBMPR[i].addr == writer_sites[site]) {
                item = &AL6K_57K_LIBMPR[i];
                break;
            }
        }
        if (!item) return "6K_WRITER_SITE_MISSING";
        const u8 *replacement = item->new_b;
        if (writer_sites[site] == 0x1ec1b8ULL || writer_sites[site] == 0x1ec2e8ULL)
            replacement = height_6k;
        rc = apply_libmpr_item(base + item->addr, item->addr,
                               enable ? item->old_b : replacement,
                               enable ? replacement : item->old_b,
                               item->len, NULL);
        if (strcmp(rc, "APPLY_OK") != 0) return rc;
        ++found;
    }
    if (found != 9u) return "6K_WRITER_SITE_COUNT";
    static int g_hs_applied_pal = -1;
    if (enable) {
        const char *rc2 = pal ? apply_hs50_bitrate(base, 1) : apply_hs24_bitrate(base, 1);
        if (strcmp(rc2, "APPLY_OK") == 0) g_hs_applied_pal = pal ? 1 : 0;
        return rc2;
    }
    if (g_hs_applied_pal == 1) {
        g_hs_applied_pal = -1;
        return apply_hs50_bitrate(base, 0);
    }
    if (g_hs_applied_pal == 0) {
        g_hs_applied_pal = -1;
        return apply_hs24_bitrate(base, 0);
    }
    return "APPLY_OK";
}

static const char *apply_6k_avcam(int enable, int pal) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";
    u8 cc_buf[CC_ROW_LEN], es_buf[ES_ROW_LEN];

    if (!g_avcam6k_saved) {
        for (u32 i = 0; i < AVCAM_6K_COUNT; ++i) {
            const struct avcam_pair *p = &AVCAM_6K_PAIRS[i];
            if (pread(fd, g_avcam6k_orig_cc[i], CC_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->dst_cc_off)) != CC_ROW_LEN ||
                pread(fd, g_avcam6k_orig_es[i], ES_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->dst_es_off)) != ES_ROW_LEN) {
                close(fd); return "AVCAM_SAVE_FAIL";
            }
            if (pm_rd_u32(g_avcam6k_orig_cc[i], 0x28u) != p->dst_id ||
                pm_rd_u32(g_avcam6k_orig_es[i], 0x20u) != p->dst_id) {
                close(fd); return "AVCAM_ID_MISMATCH";
            }
        }
        g_avcam6k_saved = 1;
    }

    for (u32 i = 0; i < AVCAM_6K_COUNT; ++i) {
        const struct avcam_pair *p = &AVCAM_6K_PAIRS[i];
        if (enable) {
            if (pread(fd, cc_buf, CC_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->src_cc_off)) != CC_ROW_LEN ||
                pread(fd, es_buf, ES_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->src_es_off)) != ES_ROW_LEN) {
                close(fd); return "AVCAM_SRC_RD_FAIL";
            }
            if (pal && (p->src_cc_off == 0x3A2A78u || p->src_cc_off == 0x3A7938u ||
                        p->src_cc_off == 0x3A43C8u)) {
                int ok = set_hs50_rows(p->src_cc_off, cc_buf, es_buf);
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "VMOD_HS50_ES dst=%x ok=%d cc=%u es=%u target=%u/%u hrd=%u/%u cpb=%u/%u",
                         p->dst_es_off, ok, pm_rd_u32(cc_buf, 0x10), pm_rd_u32(es_buf, 0x14),
                         pm_rd_u32(es_buf, 0xac), pm_rd_u32(es_buf, 0xb0),
                         pm_rd_u32(es_buf, 0xb4), pm_rd_u32(es_buf, 0xb8),
                         pm_rd_u32(es_buf, 0xbc), pm_rd_u32(es_buf, 0xc0));
                pm_emit_log(g_api, msg);
                if (!ok) { close(fd); return "HS50_SOURCE_RATE_MISMATCH"; }
            }
            if (!pal && (p->src_cc_off == 0x3A5AD8u || p->src_cc_off == 0x3A5B68u ||
                         p->src_cc_off == 0x3A5BF8u || p->src_cc_off == 0x3A55C8u ||
                         p->src_cc_off == 0x3A5658u || p->src_cc_off == 0x3A56E8u)) {
                int ok = set_hs24_rows(p->src_cc_off, cc_buf, es_buf);
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "VMOD_HS24_ES dst=%x ok=%d cc=%u es=%u target=%u/%u hrd=%u/%u cpb=%u/%u",
                         p->dst_es_off, ok, pm_rd_u32(cc_buf, 0x10), pm_rd_u32(es_buf, 0x14),
                         pm_rd_u32(es_buf, 0xac), pm_rd_u32(es_buf, 0xb0),
                         pm_rd_u32(es_buf, 0xb4), pm_rd_u32(es_buf, 0xb8),
                         pm_rd_u32(es_buf, 0xbc), pm_rd_u32(es_buf, 0xc0));
                pm_emit_log(g_api, msg);
                if (!ok) { close(fd); return "HS24_SOURCE_RATE_MISMATCH"; }
            }
            pm_wr_u32(cc_buf, 0x28u, p->dst_id);
            pm_wr_u32(cc_buf, 0x38u, 2u);
            pm_wr_u32(cc_buf, 0x3Cu, 8u);
            cc_buf[0x78u] = 2u; cc_buf[0x7Au] = 0u; cc_buf[0x85u] = 1u; cc_buf[0x86u] = 4u;
            pm_wr_u16(cc_buf, 0x7Eu, (u16)TARGET_6K_W);
            pm_wr_u16(cc_buf, 0x80u, (u16)TARGET_6K_H);

            pm_wr_u16(es_buf, 0x04u, (u16)TARGET_6K_W);
            pm_wr_u16(es_buf, 0x06u, (u16)TARGET_6K_H);
            pm_wr_u32(es_buf, 0x20u, p->dst_id);
            pm_wr_u32(es_buf, 0x34u, TARGET_6K_W);
            pm_wr_u32(es_buf, 0x38u, TARGET_6K_H);
            pm_wr_u32(es_buf, 0x4Cu, TARGET_6K_STRIDE);
            pm_wr_u16(es_buf, 0x56u, (u16)TARGET_6K_VCORE0);
            pm_wr_u16(es_buf, 0x8Au, (u16)TARGET_6K_W);
            pm_wr_u16(es_buf, 0x8Cu, (u16)TARGET_6K_H);
            es_buf[0x97u] = 1u; es_buf[0x9Eu] = 0xB7u;

            if (!vmod_patch_avcam(fd, AVCAM_BASE_PHYS + p->dst_cc_off, cc_buf, CC_ROW_LEN) ||
                !vmod_patch_avcam(fd, AVCAM_BASE_PHYS + p->dst_es_off, es_buf, ES_ROW_LEN)) {
                close(fd); return "AVCAM_WR_FAIL";
            }
        } else {
            if (!vmod_patch_avcam(fd, AVCAM_BASE_PHYS + p->dst_cc_off, g_avcam6k_orig_cc[i], CC_ROW_LEN) ||
                !vmod_patch_avcam(fd, AVCAM_BASE_PHYS + p->dst_es_off, g_avcam6k_orig_es[i], ES_ROW_LEN)) {
                close(fd); return "AVCAM_RESTORE_FAIL";
            }
        }
    }

    static const u8 tier3_stock[16] = {
        0x00,0x00,0x00,0x00, 0x73,0x04,0x00,0x00, 0x76,0x04,0x00,0x00, 0x79,0x04,0x00,0x00
    };
    static const u8 tier2_map[16] = {
        0x86,0x04,0x00,0x00, 0x74,0x04,0x00,0x00, 0x77,0x04,0x00,0x00, 0x7A,0x04,0x00,0x00
    };
    if (!vmod_patch_avcam(fd, AVCAM_BASE_PHYS + AVCAM_TIER3_OFF,
                          enable ? tier2_map : tier3_stock, 16u)) {
        close(fd); return "AVCAM_TIER3_FAIL";
    }
    close(fd);
    return "APPLY_OK";
}

static void make_cp_rec(u8 rec[20], u32 align_shift, u32 ext_id, u32 sz, u32 fl) {
    pm_wr_u32(rec, 0u,  0u);
    pm_wr_u32(rec, 4u,  align_shift);
    pm_wr_u32(rec, 8u,  ext_id);
    pm_wr_u32(rec, 12u, sz);
    pm_wr_u32(rec, 16u, fl);
}

static u32 cp_lookup_blk(const PilotApi *api, u32 blk_id) {
    u8 b2[2], b4[4];
    if (api->cp_mem->read(CP_BLK_IDX_TBL + (u64)blk_id * 2ULL, b2, 2u) != PILOT_STATUS_OK) return 0;
    u16 bidx = pm_rd_u16(b2, 0u);
    if (bidx >= 0x400u) return 0;
    if (api->cp_mem->read(CP_BLK_HDR_ARR + (u64)bidx * 0x50ULL, b4, 4u) != PILOT_STATUS_OK) return 0;
    return pm_rd_u32(b4, 0u);
}

static const char *apply_6k_cp(const PilotApi *api, int enable) {
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write)
        return "CP_API_MISSING";

    if (!g_cp6k_saved) {
        u8 su = 0xff, r446[8], r498[8];
        if (api->cp_mem->read(CP_SCALER_UNITS, &su, 1u) != PILOT_STATUS_OK || (su != 0u && su != 3u))
            return "CP_SU_RD_FAIL";
        if (api->cp_mem->read(CP_UNIT_ROW_446, r446, 8u) != PILOT_STATUS_OK ||
            api->cp_mem->read(CP_UNIT_ROW_498, r498, 8u) != PILOT_STATUS_OK)
            return "CP_ROW_RD_FAIL";
        u32 id446 = pm_rd_u32(r446, 0u), kp446 = pm_rd_u32(r446, 4u);
        u32 id498 = pm_rd_u32(r498, 0u), kp498 = pm_rd_u32(r498, 4u);
        if ((id446 != 0x446u && id446 != 0x43Fu) || id498 != 0x498u || kp498 < 0x025B8000u)
            return "CP_ROW_FOREIGN";
        u32 r46 = cp_lookup_blk(api, 0x46u), r8a = cp_lookup_blk(api, 0x8Au);
        if (r46 < 0x02570000u || r46 >= 0x02600000u || r8a < 0x02570000u || r8a >= 0x02600000u)
            return "CP_BLK_RANGE_FAIL";
        if (api->cp_mem->read(r46, g_cp6k_orig_rec46, 60u) != PILOT_STATUS_OK ||
            api->cp_mem->read(r8a, g_cp6k_orig_rec8a, 60u) != PILOT_STATUS_OK)
            return "CP_REC_RD_FAIL";
        if (pm_rd_u32(g_cp6k_orig_rec46, 8u) != 0x05F2u || pm_rd_u32(g_cp6k_orig_rec8a, 8u) != 0x057Fu)
            return "CP_REC_FOREIGN";
        g_cp6k_orig_su = 0u;
        g_cp6k_orig_kp446 = kp446;
        g_cp6k_kp498 = kp498;
        g_cp6k_rec46_va = r46;
        g_cp6k_rec8a_va = r8a;
        g_cp6k_saved = 1;
    }

    static const u8 idx3_stock[16] = {
        0x00,0x0F,0x70,0x08, 0x3E,0x04,0x00,0x00, 0x00,0x0F,0x70,0x08, 0xD9,0x02,0x00,0x00
    };
    static const u8 idx3_patch[16] = {
        0x80,0x16,0xA8,0x0C, 0x3E,0x04,0x00,0x00, 0x80,0x16,0xA8,0x0C, 0x3F,0x04,0x00,0x00
    };

    u8 su_val = enable ? 3u : g_cp6k_orig_su;
    u8 row446[8];
    pm_wr_u32(row446, 0u, enable ? 0x0000043Fu : 0x00000446u);
    pm_wr_u32(row446, 4u, enable ? g_cp6k_kp498 : g_cp6k_orig_kp446);

    u8 rec46[60], rec8a[60];
    const VmodCpSpan cp6k_pre[4] = {
        { (uint32_t)CP_IDX3_VA, (uint32_t)CP_SCALER_UNITS + 4u },
        { (uint32_t)CP_UNIT_ROW_446, (uint32_t)CP_UNIT_ROW_446 + 8u },
        { g_cp6k_rec46_va, g_cp6k_rec46_va + 60u },
        { g_cp6k_rec8a_va, g_cp6k_rec8a_va + 60u },
    };
    (void)vmod_cp_dcache_flush_spans(api, cp6k_pre, 4u);
    if (enable) {
        for (int i = 0; i < 3; ++i)
            make_cp_rec(rec46 + i * 20, 7u, 0x05F2u, CP_5F2_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 0,  7u, 0x057Fu, CP_57F_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 20, 7u, 0x057Fu, CP_57F_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 40, 4u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x0000010Fu);

        if (vmod_patch_cp(CP_SCALER_UNITS, NULL, &su_val, 1u, 0, NULL, NULL) != PILOT_STATUS_OK) return "CP_SU_WR_FAIL";
        if (vmod_patch_cp(CP_UNIT_ROW_446, NULL, row446, 8u, 0, NULL, NULL) != PILOT_STATUS_OK)  return "CP_ROW_WR_FAIL";
        if (vmod_patch_cp(g_cp6k_rec46_va, NULL, rec46, 60u, 0, NULL, NULL) != PILOT_STATUS_OK)  return "CP_R46_WR_FAIL";
        if (vmod_patch_cp(g_cp6k_rec8a_va, NULL, rec8a, 60u, 0, NULL, NULL) != PILOT_STATUS_OK)  return "CP_R8A_WR_FAIL";
        if (vmod_patch_cp(CP_IDX3_VA, NULL, idx3_patch, 16u, 0, NULL, NULL) != PILOT_STATUS_OK)  return "CP_IDX3_WR_FAIL";
    } else {
        if (vmod_patch_cp(CP_IDX3_VA, NULL, idx3_stock, 16u, 0, NULL, NULL) != PILOT_STATUS_OK)           return "CP_IDX3_UN_FAIL";
        if (vmod_patch_cp(g_cp6k_rec8a_va, NULL, g_cp6k_orig_rec8a, 60u, 0, NULL, NULL) != PILOT_STATUS_OK) return "CP_R8A_UN_FAIL";
        if (vmod_patch_cp(g_cp6k_rec46_va, NULL, g_cp6k_orig_rec46, 60u, 0, NULL, NULL) != PILOT_STATUS_OK) return "CP_R46_UN_FAIL";
        if (vmod_patch_cp(CP_UNIT_ROW_446, NULL, row446, 8u, 0, NULL, NULL) != PILOT_STATUS_OK)           return "CP_ROW_UN_FAIL";
        if (vmod_patch_cp(CP_SCALER_UNITS, NULL, &su_val, 1u, 0, NULL, NULL) != PILOT_STATUS_OK)          return "CP_SU_UN_FAIL";
    }
    return "APPLY_OK";
}

static int run_6k(const PilotApi *api, int enable) {
    u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    u32 pal = enable && appfw ? read_movie_setting(appfw, VMOD_REGION_GETTER_OFF) : 0;
    if (enable && (!appfw || pal > 1u)) {
        pm_emit_log(api, "VMOD_6K REGION_UNAVAILABLE");
        return 0;
    }
    const char *ap = apply_6k_ap(enable, pal);
    const char *av = strcmp(ap, "APPLY_OK") == 0 ? apply_6k_avcam(enable, pal) : "SKIP";
    const char *cp = strcmp(av, "APPLY_OK") == 0 ? apply_6k_cp(api, enable) : "SKIP";
    char line[192];
    snprintf(line, sizeof(line), "VMOD_6K en=%d hs50=%u ap=%s av=%s cp=%s", enable, pal, ap, av, cp);
    pm_emit_log(api, line);
    int ok_ap = strcmp(ap, "APPLY_OK") == 0;
    int ok = ok_ap && (strcmp(av, "APPLY_OK") == 0) && (strcmp(cp, "APPLY_OK") == 0);
    return ok;
}

/* =========================================================================
 *  PART 4: 4K OpenGate (3840x2560) & 5.76K OpenGate (5760x3840)
 *          Credits: GitHub @resaviewsgit, Instagram @resaviews
 * ========================================================================= */
#define AL6K_DMM_WS_PTR_VA    0x019D8058ULL
#define AL6K_DMM_UNITS_PTR_VA 0x019D7BACULL
#define AL6K_DMM_WS_UNITS_OFF 0x000107E0u
#define AL6K_DMM_N_OBJ        1408u
#define AL6K_DMM_OBJ_SIZE     80u
#define AL6K_DMM_POOL_BYTES   (AL6K_DMM_N_OBJ * AL6K_DMM_OBJ_SIZE)
#define AL6K_CP_LO            0x01000000u
#define AL6K_CP_HI            0x03000000u

/* Check CP DMM unit objects for live divisions of movie buffer keys
 * (0x57f, 0x634, 0x635). Returns 1 if busy (or unreadable), 0 if clear. */
static int check_al_dmm_busy(const PilotApi *api, u32 *out_key) {
    if (out_key) *out_key = 0u;
    if (!api || !api->cp_mem || !api->cp_mem->read)
        return 1;

    u8 b_ws[4], b_units[4];
    if (api->cp_mem->read(AL6K_DMM_WS_PTR_VA, b_ws, 4u) != PILOT_STATUS_OK ||
        api->cp_mem->read(AL6K_DMM_UNITS_PTR_VA, b_units, 4u) != PILOT_STATUS_OK)
        return 1;

    u32 ws    = pm_rd_u32(b_ws, 0u);
    u32 units = pm_rd_u32(b_units, 0u);
    if ((ws & 3u) || ws < AL6K_CP_LO || ws >= AL6K_CP_HI ||
        units != ws + AL6K_DMM_WS_UNITS_OFF ||
        (u64)units + AL6K_DMM_POOL_BYTES > AL6K_CP_HI) {
        return 1;
    }

    static u8 pool[AL6K_DMM_POOL_BYTES];
    for (u32 done = 0u; done < AL6K_DMM_POOL_BYTES; ) {
        u32 chunk = AL6K_DMM_POOL_BYTES - done;
        if (chunk > 4096u) chunk = 4096u;
        if (api->cp_mem->read((u64)units + done, pool + done, chunk) != PILOT_STATUS_OK)
            return 1;
        done += chunk;
    }

    static const u32 busy_keys[3] = {0x57Fu, 0x634u, 0x635u};
    for (u32 i = 0u; i < AL6K_DMM_N_OBJ; ++i) {
        const u8 *o = pool + i * AL6K_DMM_OBJ_SIZE;
        u32 key    = pm_rd_u32(o, 0x24u);
        u32 size   = pm_rd_u32(o, 0x14u);
        u32 parent = pm_rd_u32(o, 0x20u);
        int listed = 0;
        for (u32 k = 0u; k < 3u; ++k) {
            if (key == busy_keys[k]) { listed = 1; break; }
        }
        if (!listed || (key == 0u && size == 0u))
            continue;
        int live = 1;
        if (parent >= units && parent < units + AL6K_DMM_POOL_BYTES &&
            ((parent - units) % AL6K_DMM_OBJ_SIZE) == 0u) {
            live = (pool[(parent - units) + 2u] & 1u) ? 1 : 0;
        }
        if (live) {
            if (out_key) *out_key = key;
            return 1;
        }
    }
    return 0;
}

static int detect_timing_pal(const PilotApi *api) {
    if (g_timing_pal >= 0)
        return g_timing_pal;
    u8 b = 0;
    if (!api || !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(0x025DAEACULL + 0xBCULL, &b, 1u) != PILOT_STATUS_OK)
        return 0;
    if (b == 0x66u || b == 0x22u) {
        g_timing_pal = 1;
        return 1;
    }
    if (b == 0x7Fu || b == 0x3Eu) {
        g_timing_pal = 0;
        return 0;
    }
    return 0;
}

static const char *apply_al_libmpr_items(const al6k_ap_patch_t *items, size_t count,
                                         int enable, u32 *applied, u32 *skipped) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    for (size_t i = 0; i < count; ++i) {
        const al6k_ap_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        u32 before = *skipped;
        const char *rc = apply_libmpr_item(base + it->addr, it->addr, exp, rep, it->len, skipped);
        if (strcmp(rc, "APPLY_OK") != 0) return rc;
        if (*skipped == before) ++*applied;
    }
    return "APPLY_OK";
}

static const char *apply_al_avcam_items(const al6k_ap_patch_t *items, size_t count,
                                        int enable, u32 *applied, u32 *skipped) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";
    u8 cur[32];
    for (size_t i = 0; i < count; ++i) {
        const al6k_ap_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        u64 phys = AVCAM_BASE_PHYS + it->addr;
        if (it->len == 0u || it->len > sizeof(cur)) { close(fd); return "AVCAM_LEN_ERR"; }
        if (pread(fd, cur, it->len, (off_t)phys) != (ssize_t)it->len) { close(fd); return "AVCAM_RD_FAIL"; }
        if (memcmp(cur, rep, it->len) == 0) { (*skipped)++; continue; }
        if (memcmp(cur, exp, it->len) != 0) { close(fd); return "AVCAM_MISMATCH"; }
        if (!vmod_patch_avcam(fd, phys, rep, it->len)) {
            close(fd);
            return "AVCAM_WRITE_FAIL";
        }
        (*applied)++;
    }
    close(fd);
    return "APPLY_OK";
}

static const char *apply_al_cp_ro_items(const PilotApi *api, const al6k_cp_patch_t *items,
                                        size_t count, int enable, u32 *applied, u32 *skipped) {
    for (size_t k = 0; k < count; ++k) {
        size_t i = enable ? k : (count - 1u - k);
        const al6k_cp_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        PilotStatus rc = vmod_patch_cp((u64)it->addr, exp, rep, (size_t)it->len, 1, applied, skipped);
        if (rc != PILOT_STATUS_OK) {
            u8 cur[4] = {0};
            (void)api->cp_mem->read((u64)it->addr, cur, it->len < 4u ? it->len : 4u);
            char err[128];
            snprintf(err, sizeof(err),
                     "VMOD_UIPC_ERR idx=%u va=0x%08x len=%u en=%d rc=%d cur=%02x%02x%02x%02x",
                     (unsigned)i, it->addr, (unsigned)it->len, enable, (int)rc,
                     cur[0], cur[1], cur[2], cur[3]);
            pm_emit_log(api, err);
            return "CP_UIPC_FAIL";
        }
    }
    return "APPLY_OK";
}

static const char *apply_al_cp_ram_items(const PilotApi *api, const al6k_cp_patch_t *items,
                                         size_t count, int enable, u32 *applied, u32 *skipped) {
    u8 cur[64];
    for (size_t k = 0; k < count; ++k) {
        size_t i = enable ? k : (count - 1u - k);
        const al6k_cp_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        if (it->len == 0u || it->len > sizeof(cur)) return "CP_LEN_ERR";
        if (api->cp_mem->read((u64)it->addr, cur, it->len) != PILOT_STATUS_OK) return "CP_DMA_RD_FAIL";
        if (memcmp(cur, rep, it->len) == 0) { (*skipped)++; continue; }
        if (memcmp(cur, exp, it->len) != 0) {
            char err[128];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=cmp cur=%02x%02x%02x%02x",
                     (unsigned)i, it->addr, cur[0], it->len > 1u ? cur[1] : 0u,
                     it->len > 2u ? cur[2] : 0u, it->len > 3u ? cur[3] : 0u);
            pm_emit_log(api, err);
            return "CP_DMA_MISMATCH";
        }
        if (vmod_patch_cp(it->addr, cur, rep, it->len, 0, NULL, NULL) != PILOT_STATUS_OK)
            return "CP_DMA_WR_FAIL";
        (*applied)++;
    }
    return "APPLY_OK";
}

static int run_al_og(const PilotApi *api, int kind, int enable) {
    if (!vmod_ddx_apply(api, enable)) return 0;
    u32 w_cp = 0, sk_cp = 0, w_mp = 0, sk_mp = 0, w_av = 0, sk_av = 0;
    const char *rc_mp = "SKIP", *rc_av = "SKIP", *rc_lcd = "SKIP";
    const char *rc_sen_ro = "SKIP", *rc_dmm = "SKIP", *rc_sen_ram = "SKIP";
    const char *rc_srec = "SKIP", *rc_cp = "SKIP";
    const char *rc_50ro = "SKIP", *rc_50ram = "SKIP", *rc_50sr = "SKIP";
    const char *rc_px_ap = "SKIP", *rc_px_av = "SKIP", *rc_pins = "SKIP";

    int pal = detect_timing_pal(api);
    int use_50p = (kind == 1 || kind == 2) && pal;
    const al6k_cp_patch_t *srec_ptr = pal ? AL6K_SREC_PAL_CP_RAM : AL6K_SREC_NTSC_CP_RAM;
    size_t srec_n = pal ? AL6K_SREC_PAL_CP_RAM_COUNT : AL6K_SREC_NTSC_CP_RAM_COUNT;
    const al6k_cp_patch_t *mode_cp = kind == 2 ? AL3K_CP_RAM : (kind == 1 ? AL6K_4K_CP_RAM : AL6K_57K_CP_RAM);
    size_t mode_cp_n = kind == 2 ? AL3K_CP_RAM_COUNT : (kind == 1 ? AL6K_4K_CP_RAM_COUNT : AL6K_57K_CP_RAM_COUNT);
    const al6k_ap_patch_t *mode_mp = kind == 2 ? AL3K_LIBMPR : (kind == 1 ? AL6K_4K_LIBMPR : AL6K_57K_LIBMPR);
    size_t mode_mp_n = kind == 2 ? AL3K_LIBMPR_COUNT : (kind == 1 ? AL6K_4K_LIBMPR_COUNT : AL6K_57K_LIBMPR_COUNT);
    const al6k_ap_patch_t *mode_av = kind == 2 ? AL3K_AVCAM : (kind == 1 ? AL6K_4K_AVCAM : AL6K_57K_AVCAM);
    size_t mode_av_n = kind == 2 ? AL3K_AVCAM_COUNT : (kind == 1 ? AL6K_4K_AVCAM_COUNT : AL6K_57K_AVCAM_COUNT);

    const VmodCpSpan al_pre[4] = {
        { 0x0199ECC4u, 0x0199EEB4u },
        { 0x02580CD8u, 0x02580DF4u },
        { 0x025DAEB2u, 0x025DB747u },
        { 0x025B71D8u, 0x025B71E0u },
    };
    (void)vmod_cp_dcache_flush_spans(api, al_pre, kind == 0 ? 4u : 3u);

    if (enable) {
        /* Cold AP + AV-CAM + CP RO tables first; live DMM/Sensor/idx3 RAM last right before 0xCA.
         * Gate every layer on the previous layer succeeding to avoid half-patched hybrids. */
        rc_mp = apply_al_libmpr_items(mode_mp, mode_mp_n, 1, &w_mp, &sk_mp);
        if (strcmp(rc_mp, "APPLY_OK") == 0)
            rc_av = apply_al_avcam_items(mode_av, mode_av_n, 1, &w_av, &sk_av);
        if (strcmp(rc_av, "APPLY_OK") == 0)
            rc_lcd = apply_al_cp_ro_items(api, AL6K_LCD_CP_RO, AL6K_LCD_CP_RO_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_lcd, "APPLY_OK") == 0)
            rc_sen_ro = apply_al_cp_ro_items(api, AL6K_SENSOR_CP_RO, AL6K_SENSOR_CP_RO_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_sen_ro, "APPLY_OK") == 0)
            rc_50ro = use_50p
                ? apply_al_cp_ro_items(api, AL6K_50P_SENSOR_CP_RO, AL6K_50P_SENSOR_CP_RO_COUNT, 1, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50ro, "APPLY_OK") == 0)
            rc_dmm = apply_al_cp_ram_items(api, AL6K_DMM_CP_RAM, AL6K_DMM_CP_RAM_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_dmm, "APPLY_OK") == 0)
            rc_sen_ram = apply_al_cp_ram_items(api, AL6K_SENSOR_CP_RAM, AL6K_SENSOR_CP_RAM_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_sen_ram, "APPLY_OK") == 0)
            rc_srec = apply_al_cp_ram_items(api, srec_ptr, srec_n, 1, &w_cp, &sk_cp);
        if (strcmp(rc_srec, "APPLY_OK") == 0)
            rc_50ram = use_50p
                ? apply_al_cp_ram_items(api, AL6K_50P_SENSOR_CP_RAM, AL6K_50P_SENSOR_CP_RAM_COUNT, 1, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50ram, "APPLY_OK") == 0)
            rc_50sr = use_50p
                ? apply_al_cp_ram_items(api, AL6K_50P_SREC_PAL_CP_RAM, AL6K_50P_SREC_PAL_CP_RAM_COUNT, 1, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50sr, "APPLY_OK") == 0)
            rc_cp = apply_al_cp_ram_items(api, mode_cp, mode_cp_n, 1, &w_cp, &sk_cp);
        if (strcmp(rc_cp, "APPLY_OK") == 0)
            rc_px_ap = apply_large_og_proxy_ap(1);
        if (strcmp(rc_px_ap, "APPLY_OK") == 0)
            rc_px_av = apply_large_og_proxy_avcam(api, 1);
        if (strcmp(rc_px_av, "APPLY_OK") == 0)
            rc_pins = "NOCP";
    } else {
        rc_pins = "NOCP";
        rc_cp = apply_al_cp_ram_items(api, mode_cp, mode_cp_n, 0, &w_cp, &sk_cp);
        if (strcmp(rc_cp, "APPLY_OK") == 0)
            rc_50sr = use_50p
                ? apply_al_cp_ram_items(api, AL6K_50P_SREC_PAL_CP_RAM, AL6K_50P_SREC_PAL_CP_RAM_COUNT, 0, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50sr, "APPLY_OK") == 0)
            rc_50ram = use_50p
                ? apply_al_cp_ram_items(api, AL6K_50P_SENSOR_CP_RAM, AL6K_50P_SENSOR_CP_RAM_COUNT, 0, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50ram, "APPLY_OK") == 0)
            rc_srec = apply_al_cp_ram_items(api, srec_ptr, srec_n, 0, &w_cp, &sk_cp);
        if (strcmp(rc_srec, "APPLY_OK") == 0)
            rc_sen_ram = apply_al_cp_ram_items(api, AL6K_SENSOR_CP_RAM, AL6K_SENSOR_CP_RAM_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_sen_ram, "APPLY_OK") == 0)
            rc_dmm = apply_al_cp_ram_items(api, AL6K_DMM_CP_RAM, AL6K_DMM_CP_RAM_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_dmm, "APPLY_OK") == 0)
            rc_50ro = use_50p
                ? apply_al_cp_ro_items(api, AL6K_50P_SENSOR_CP_RO, AL6K_50P_SENSOR_CP_RO_COUNT, 0, &w_cp, &sk_cp)
                : "APPLY_OK";
        if (strcmp(rc_50ro, "APPLY_OK") == 0)
            rc_sen_ro = apply_al_cp_ro_items(api, AL6K_SENSOR_CP_RO, AL6K_SENSOR_CP_RO_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_sen_ro, "APPLY_OK") == 0)
            rc_lcd = apply_al_cp_ro_items(api, AL6K_LCD_CP_RO, AL6K_LCD_CP_RO_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_lcd, "APPLY_OK") == 0)
            rc_mp = apply_al_libmpr_items(mode_mp, mode_mp_n, 0, &w_mp, &sk_mp);
        if (strcmp(rc_mp, "APPLY_OK") == 0)
            rc_av = apply_al_avcam_items(mode_av, mode_av_n, 0, &w_av, &sk_av);
        if (strcmp(rc_av, "APPLY_OK") == 0)
            rc_px_ap = apply_large_og_proxy_ap(0);
        if (strcmp(rc_px_ap, "APPLY_OK") == 0)
            rc_px_av = apply_large_og_proxy_avcam(api, 0);
    }

    char line[384];
    snprintf(line, sizeof(line),
             "%s en=%d pal=%d dmm=%s sro=%s sram=%s srec=%s s50=%s/%s/%s cp=%s lcd=%s mpr=%s av=%s px=%s/%s/%s w=%u/%u/%u sk=%u/%u/%u",
             kind == 2 ? "VMOD_OG3K" : (kind == 1 ? "VMOD_OG4K" : "VMOD_OG57K"), enable, pal,
             rc_dmm, rc_sen_ro, rc_sen_ram, rc_srec, rc_50ro, rc_50ram, rc_50sr,
             rc_cp, rc_lcd, rc_mp, rc_av, rc_px_ap, rc_px_av, rc_pins,
             w_cp, w_mp, w_av, sk_cp, sk_mp, sk_av);
    pm_emit_log(api, line);

    return (strcmp(rc_dmm, "APPLY_OK") == 0) &&
           (strcmp(rc_sen_ro, "APPLY_OK") == 0) &&
           (strcmp(rc_sen_ram, "APPLY_OK") == 0) &&
           (strcmp(rc_srec, "APPLY_OK") == 0) &&
           (strcmp(rc_50ro, "APPLY_OK") == 0) &&
           (strcmp(rc_50ram, "APPLY_OK") == 0) &&
           (strcmp(rc_50sr, "APPLY_OK") == 0) &&
           (strcmp(rc_cp, "APPLY_OK") == 0) &&
           (strcmp(rc_lcd, "APPLY_OK") == 0) &&
           (strcmp(rc_mp, "APPLY_OK") == 0) &&
           (strcmp(rc_av, "APPLY_OK") == 0) &&
           (strcmp(rc_px_ap, "APPLY_OK") == 0) &&
           (strcmp(rc_px_av, "APPLY_OK") == 0) &&
           (strcmp(rc_pins, "NOCP") == 0);
}

/* Direct swap between 4K OG and 5.76K OG without tearing down shared L13/L5/S16
 * (avoids 640+ UIPC calls and keeps DMM 0x57f untouched). On PAL, also toggles
 * Q5 (50p sensor mode 0x830) since 4K OG supports 50p while 5.76K OG does not. */
static int swap_al_og(const PilotApi *api, int from_kind, int to_kind) {
    u32 w_cp = 0, sk_cp = 0, w_mp = 0, sk_mp = 0, w_av = 0, sk_av = 0;
    int pal = detect_timing_pal(api);
    const al6k_cp_patch_t *old_cp   = from_kind == 2 ? AL3K_CP_RAM : (from_kind == 1 ? AL6K_4K_CP_RAM : AL6K_57K_CP_RAM);
    size_t                 old_cp_n = from_kind == 2 ? AL3K_CP_RAM_COUNT : (from_kind == 1 ? AL6K_4K_CP_RAM_COUNT : AL6K_57K_CP_RAM_COUNT);
    const al6k_ap_patch_t *old_mp   = from_kind == 2 ? AL3K_LIBMPR : (from_kind == 1 ? AL6K_4K_LIBMPR : AL6K_57K_LIBMPR);
    size_t                 old_mp_n = from_kind == 2 ? AL3K_LIBMPR_COUNT : (from_kind == 1 ? AL6K_4K_LIBMPR_COUNT : AL6K_57K_LIBMPR_COUNT);
    const al6k_ap_patch_t *old_av   = from_kind == 2 ? AL3K_AVCAM : (from_kind == 1 ? AL6K_4K_AVCAM : AL6K_57K_AVCAM);
    size_t                 old_av_n = from_kind == 2 ? AL3K_AVCAM_COUNT : (from_kind == 1 ? AL6K_4K_AVCAM_COUNT : AL6K_57K_AVCAM_COUNT);

    const al6k_cp_patch_t *new_cp   = to_kind == 2 ? AL3K_CP_RAM : (to_kind == 1 ? AL6K_4K_CP_RAM : AL6K_57K_CP_RAM);
    size_t                 new_cp_n = to_kind == 2 ? AL3K_CP_RAM_COUNT : (to_kind == 1 ? AL6K_4K_CP_RAM_COUNT : AL6K_57K_CP_RAM_COUNT);
    const al6k_ap_patch_t *new_mp   = to_kind == 2 ? AL3K_LIBMPR : (to_kind == 1 ? AL6K_4K_LIBMPR : AL6K_57K_LIBMPR);
    size_t                 new_mp_n = to_kind == 2 ? AL3K_LIBMPR_COUNT : (to_kind == 1 ? AL6K_4K_LIBMPR_COUNT : AL6K_57K_LIBMPR_COUNT);
    const al6k_ap_patch_t *new_av   = to_kind == 2 ? AL3K_AVCAM : (to_kind == 1 ? AL6K_4K_AVCAM : AL6K_57K_AVCAM);
    size_t                 new_av_n = to_kind == 2 ? AL3K_AVCAM_COUNT : (to_kind == 1 ? AL6K_4K_AVCAM_COUNT : AL6K_57K_AVCAM_COUNT);

    const char *rc_ocp = "SKIP", *rc_omp = "SKIP", *rc_oav = "SKIP";
    const char *rc_ncp = "SKIP", *rc_nmp = "SKIP", *rc_nav = "SKIP";
    const char *rc_50ro = "APPLY_OK", *rc_50ram = "APPLY_OK", *rc_50sr = "APPLY_OK";
    const char *rc_pins = "SKIP";

    VmodCpSpan swap_pre[3];
    size_t swap_pre_n = 0u;
    swap_pre[swap_pre_n++] = (VmodCpSpan){ 0x0199ECC4u, 0x0199EEB4u };
    if (from_kind == 0 || to_kind == 0)
        swap_pre[swap_pre_n++] = (VmodCpSpan){ 0x025B71D8u, 0x025B71E0u };
    if (pal && ((from_kind == 0) != (to_kind == 0)))
        swap_pre[swap_pre_n++] = (VmodCpSpan){ 0x025DB022u, 0x025DB188u };
    (void)vmod_cp_dcache_flush_spans(api, swap_pre, swap_pre_n);

    rc_omp = apply_al_libmpr_items(old_mp, old_mp_n, 0, &w_mp, &sk_mp);
    if (strcmp(rc_omp, "APPLY_OK") == 0)
        rc_oav = apply_al_avcam_items(old_av, old_av_n, 0, &w_av, &sk_av);
    if (strcmp(rc_oav, "APPLY_OK") == 0)
        rc_nmp = apply_al_libmpr_items(new_mp, new_mp_n, 1, &w_mp, &sk_mp);
    if (strcmp(rc_nmp, "APPLY_OK") == 0)
        rc_nav = apply_al_avcam_items(new_av, new_av_n, 1, &w_av, &sk_av);
    if (strcmp(rc_nav, "APPLY_OK") == 0 && pal && (from_kind == 1 || from_kind == 2) && to_kind == 0) {
        rc_50sr = apply_al_cp_ram_items(api, AL6K_50P_SREC_PAL_CP_RAM, AL6K_50P_SREC_PAL_CP_RAM_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_50sr, "APPLY_OK") == 0)
            rc_50ram = apply_al_cp_ram_items(api, AL6K_50P_SENSOR_CP_RAM, AL6K_50P_SENSOR_CP_RAM_COUNT, 0, &w_cp, &sk_cp);
        if (strcmp(rc_50ram, "APPLY_OK") == 0)
            rc_50ro = apply_al_cp_ro_items(api, AL6K_50P_SENSOR_CP_RO, AL6K_50P_SENSOR_CP_RO_COUNT, 0, &w_cp, &sk_cp);
    } else if (strcmp(rc_nav, "APPLY_OK") == 0 && pal && from_kind == 0 && (to_kind == 1 || to_kind == 2)) {
        rc_50ro = apply_al_cp_ro_items(api, AL6K_50P_SENSOR_CP_RO, AL6K_50P_SENSOR_CP_RO_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_50ro, "APPLY_OK") == 0)
            rc_50ram = apply_al_cp_ram_items(api, AL6K_50P_SENSOR_CP_RAM, AL6K_50P_SENSOR_CP_RAM_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_50ram, "APPLY_OK") == 0)
            rc_50sr = apply_al_cp_ram_items(api, AL6K_50P_SREC_PAL_CP_RAM, AL6K_50P_SREC_PAL_CP_RAM_COUNT, 1, &w_cp, &sk_cp);
    }
    if (strcmp(rc_nav, "APPLY_OK") == 0 &&
        strcmp(rc_50ro, "APPLY_OK") == 0 &&
        strcmp(rc_50ram, "APPLY_OK") == 0 &&
        strcmp(rc_50sr, "APPLY_OK") == 0)
        rc_ocp = apply_al_cp_ram_items(api, old_cp, old_cp_n, 0, &w_cp, &sk_cp);
    if (strcmp(rc_ocp, "APPLY_OK") == 0)
        rc_ncp = apply_al_cp_ram_items(api, new_cp, new_cp_n, 1, &w_cp, &sk_cp);
    if (strcmp(rc_ncp, "APPLY_OK") == 0)
        rc_pins = "NOCP";

    char line[320];
    snprintf(line, sizeof(line),
             "VMOD_AL_SWAP %s->%s pal=%d ocp=%s omp=%s oav=%s ncp=%s nmp=%s nav=%s pins=%s s50=%s/%s/%s w=%u/%u/%u sk=%u/%u/%u",
             from_kind == 2 ? "3K" : (from_kind == 1 ? "4K" : "57K"),
             to_kind == 2 ? "3K" : (to_kind == 1 ? "4K" : "57K"), pal,
             rc_ocp, rc_omp, rc_oav, rc_ncp, rc_nmp, rc_nav, rc_pins, rc_50ro, rc_50ram, rc_50sr,
             w_cp, w_mp, w_av, sk_cp, sk_mp, sk_av);
    pm_emit_log(api, line);

    return (strcmp(rc_ocp, "APPLY_OK") == 0) &&
           (strcmp(rc_omp, "APPLY_OK") == 0) &&
           (strcmp(rc_oav, "APPLY_OK") == 0) &&
           (strcmp(rc_ncp, "APPLY_OK") == 0) &&
           (strcmp(rc_nmp, "APPLY_OK") == 0) &&
           (strcmp(rc_nav, "APPLY_OK") == 0) &&
           (strcmp(rc_pins, "NOCP") == 0) &&
           (strcmp(rc_50ro, "APPLY_OK") == 0) &&
           (strcmp(rc_50ram, "APPLY_OK") == 0) &&
           (strcmp(rc_50sr, "APPLY_OK") == 0);
}

/* --- Native movie settings and menu filtering --- */
typedef const volatile u32 *(*movie_setting_get_fn)(void);
typedef void (*movie_setting_set_fn)(u32 value);

static u32 read_movie_setting(u64 appfw, u32 off) {
    movie_setting_get_fn get = (movie_setting_get_fn)(uintptr_t)(appfw + off);
    return *get();
}

static int write_movie_setting(u64 appfw, VmodMovieSetting setting, u32 value) {
    /* Use the menu group's enum writer. The normal Video Modes reload follows. */
    movie_setting_set_fn set = (movie_setting_set_fn)(uintptr_t)(appfw + setting.set_value);
    set(value);
    return read_movie_setting(appfw, setting.get_value) == value;
}

static int apply_movie_menu_filter(const PilotApi *api, u64 appfw, int mode, int pal) {
    const u64 hide = appfw + VMOD_MENU_HIDE_OFF;
    const u32 bit = 1u << (unsigned)mode;
    unsigned written = 0, skipped = 0, failed = 0;
    char line[144];

    for (size_t i = 0; i < sizeof(kMovieMenuItems) / sizeof(kMovieMenuItems[0]); ++i) {
        const VmodMenuItem *item = &kMovieMenuItems[i];
        u64 slot = appfw + item->slot;
        u64 stock = appfw + item->stock;
        int is_fmt_row = (item->slot >= 0x4BA1EF8u && item->slot <= 0x4BA2538u);
        int hide_row = (item->hide_mask & bit) && (!item->pal_only || pal) &&
                       !(native_fmt_ext_active() && is_fmt_row);
        u64 wanted = hide_row ? hide : stock;
        u64 current;
        memcpy(&current, (const void *)(uintptr_t)slot, sizeof(current));
        if (current == wanted) {
            ++skipped;
            continue;
        }
        if ((current == stock || current == hide) &&
            vmod_patch_ap(slot, (const u8 *)&wanted, sizeof(wanted), PROT_READ)) {
            ++written;
            continue;
        }
        ++failed;
        snprintf(line, sizeof(line), "VMOD_MENU_SLOT mode=%d slot=0x%x orig=0x%llx",
                 mode, item->slot, (unsigned long long)(current - appfw));
        pm_emit_log(api, line);
    }

    snprintf(line, sizeof(line), "VMOD_FPS_MENU mode=%d pal=%d w=%u sk=%u fail=%u",
             mode, pal, written, skipped, failed);
    pm_emit_log(api, line);
    return failed == 0;
}

static int apply_movie_settings(const PilotApi *api, int mode, int *restore_ok) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) {
        pm_emit_log(api, "VMOD_MOVIE_SETTING error=NO_APPFW");
        return 0;
    }

    u32 region = read_movie_setting(appfw, VMOD_REGION_GETTER_OFF);
    if (region > 1u) {
        char line[80];
        snprintf(line, sizeof(line), "VMOD_MOVIE_SETTING error=REGION value=%u", region);
        pm_emit_log(api, line);
        return 0;
    }
    int pal = region == 1u;
    if (!apply_movie_menu_filter(api, appfw, mode, pal))
        return 0;
    if (mode == VMODE_STOCK) {
        u32 pending_fmt = __atomic_exchange_n(&g_pending_stock_format, 0u, __ATOMIC_ACQ_REL);
        if (pending_fmt >= VMOD_FMT_HS_4K && pending_fmt <= VMOD_FMT_SI_HD) {
            u32 old_fmt = read_movie_setting(appfw, kMovieFileFormat.get_value);
            if (old_fmt != pending_fmt)
                (void)write_movie_setting(appfw, kMovieFileFormat, pending_fmt);
        }
        return 1;
    }

    struct MovieSettingChange {
        VmodMovieSetting setting;
        u32 old_value;
        u32 new_value;
    } changes[8];

    u32 old_format = read_movie_setting(appfw, kMovieFileFormat.get_value);
    u32 format = movie_target_format(mode, pal, old_format);
    VmodMovieSetting fps = kMovieFrameRates[format - VMOD_FMT_HS_4K];
    u32 old_rate = read_movie_setting(appfw, fps.get_value);
    u32 rate = movie_target_rate(mode, pal, format, old_format == format ? old_rate : UINT32_MAX);

    /* Stage the destination recording banks before selecting the file format.
     * Also sanitize sibling format banks valid in this mode so switching file
     * format later in the menu cannot land on a stale/hidden rate (e.g. 60p). */
    unsigned count = 0;
    int clamp_hs_quality = (mode == VMODE_6K) || (mode == VMODE_OG57K && !pal);
    if (clamp_hs_quality) {
        VmodMovieSetting quality = pal ? kHs4kQuality50p : kHs4kQuality24p;
        u32 old_quality = read_movie_setting(appfw, quality.get_value);
        u32 hs_rate = pal ? VMOD_RATE_50P : VMOD_RATE_24P;
        changes[count++] = (struct MovieSettingChange){
            quality, old_quality, movie_target_6k_quality(hs_rate, old_quality)
        };
    }
    changes[count++] = (struct MovieSettingChange){ fps, old_rate, rate };
    for (u32 other_fmt = VMOD_FMT_HS_4K; other_fmt <= VMOD_FMT_SI_HD; ++other_fmt) {
        if (other_fmt == format || !movie_format_in_mode(mode, pal, other_fmt))
            continue;
        VmodMovieSetting other_fps = kMovieFrameRates[other_fmt - VMOD_FMT_HS_4K];
        u32 other_old = read_movie_setting(appfw, other_fps.get_value);
        u32 other_new = movie_clamp_rate(mode, pal, other_fmt, other_old);
        if (other_new != other_old) {
            changes[count++] = (struct MovieSettingChange){ other_fps, other_old, other_new };
        }
    }
    changes[count++] = (struct MovieSettingChange){ kMovieFileFormat, old_format, format };

    char line[148];
    snprintf(line, sizeof(line),
             "VMOD_MOVIE_SETTING mode=%d pal=%d fmt=%u->%u fps_enum=%u->%u quality_enum=%u->%u",
             mode, pal, old_format, format, old_rate, rate,
             clamp_hs_quality ? changes[0].old_value : 0u,
             clamp_hs_quality ? changes[0].new_value : 0u);
    pm_emit_log(api, line);

    for (unsigned i = 0; i < count; ++i) {
        const struct MovieSettingChange *change = &changes[i];
        if (change->old_value == change->new_value ||
            write_movie_setting(appfw, change->setting, change->new_value))
            continue;
        snprintf(line, sizeof(line), "VMOD_MOVIE_SETTING error=READBACK setter=0x%x wanted=%u got=%u",
                 change->setting.set_value, change->new_value,
                 read_movie_setting(appfw, change->setting.get_value));
        pm_emit_log(api, line);
        for (unsigned j = i + 1; j > 0; --j) {
            const struct MovieSettingChange *previous = &changes[j - 1];
            if (read_movie_setting(appfw, previous->setting.get_value) != previous->old_value &&
                !write_movie_setting(appfw, previous->setting, previous->old_value)) {
                *restore_ok = 0;
                snprintf(line, sizeof(line), "VMOD_MOVIE_SETTING error=RESTORE setter=0x%x wanted=%u",
                         previous->setting.set_value, previous->old_value);
                pm_emit_log(api, line);
            }
        }
        return 0;
    }
    return 1;
}

/* =========================================================================
 *  Dynamic Native UI File Format Label Overrides
 * ========================================================================= */
static void update_format_labels(int mode) {
    u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    int hs_pal = appfw ? (int)read_movie_setting(appfw, VMOD_REGION_GETTER_OFF) : -1;
    int hs50 = mode == VMODE_6K && hs_pal == 1;
    int hs24 = mode == VMODE_6K && hs_pal == 0;
    (void)pilot_ui_set_rid_override(0x02008326u, hs50 ? "250M 4:2:0 10bit" : NULL);
    (void)pilot_ui_set_rid_override(0x020089DAu, hs50 ? "250M" : NULL);
    (void)pilot_ui_set_rid_override(0x02008B68u, hs50 ? "300M 4:2:0 10bit" : NULL);
    (void)pilot_ui_set_rid_override(0x02008F4Du, hs50 ? "300M" : NULL);
    (void)pilot_ui_set_rid_override(0x0200804Fu, hs24 ? "150M 4:2:0 10bit" : NULL);
    (void)pilot_ui_set_rid_override(0x020085B4u, hs24 ? "150M" : NULL);
    (void)pilot_ui_set_rid_override(0x0200832Au, hs24 ? "200M 4:2:0 10bit" : NULL);
    (void)pilot_ui_set_rid_override(0x02008743u, hs24 ? "200M" : NULL);
    update_og2k_100p_rids(mode == VMODE_OG2K
                          ? __atomic_load_n(&g_og2k_100p_applied, __ATOMIC_ACQUIRE)
                          : OG2K_100P_STOCK);
    if (native_fmt_ext_active())
        mode = VMODE_STOCK;
    if (mode == VMODE_6K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 6K 420 (24/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG2K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  "S/SI 2K OG (24-100p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, "S-I 2K OG (24-60p)");
    } else if (mode == VMODE_1080OS) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  "S HD 6KOS (24-60p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, "S-I HD 6KOS (24-60p)");
    } else if (mode == VMODE_OG4K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 4K OG (24/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  "S 4K OG (24/25/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, "S-I 4K OG (24/25/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG3K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 3K OG (24/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  "S 3K OG (24/25/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, "S-I 3K OG (24/25/50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG57K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 5.76K OG (24p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  "S 5.76K OG (24p/25p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, "S-I 5.76K OG (24p/25p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_4K,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    }
}

/* =========================================================================
 *  Live View Native Movie Spec Text Hook (view_movie_format::update)
 * ========================================================================= */
#define APPFW_MOVIE_FMT_VTABLE_UPDATE_OFF 0x4A039C8ULL
#define APPFW_MOVIE_FMT_UPDATE_ORIG_OFF   0x19989DCULL
#define APPFW_VIEW_STRING_UPDATE_OFF      0x19A78E8ULL
#define MOVIE_FMT_VISIBLE_OFF             0x1FCu
#define MOVIE_FMT_ROW_OFF                 0x200u
#define MOVIE_FMT_STR_WIDGET_OFF          0x568u
#define MOVIE_FMT_STR_PARAM_OFF           0x738u /* 0x568 + 0x1D0 */
#define LV_STR_PARAM_VISIBLE_OFF          0x2Cu
#define LV_STR_PARAM_RID_OFF              0x30u
#define LV_STR_PARAM_CSTR_OFF             0x38u
#define LV_STR_PARAM_ARGC_OFF             0x328u

typedef void (*movie_format_update_fn)(void *widget);
typedef void (*lv_view_string_update_fn)(void *str_widget);

static movie_format_update_fn g_orig_movie_format_update = 0;
static int g_movie_fmt_hook_armed = 0;
static int g_lv_spec_mode = VMODE_STOCK;
static int g_lv_spec_last_logged_mode = -1;
static u32 g_lv_spec_last_logged_fmt = UINT32_MAX;

static const char *vmod_lv_spec_label(int mode, u32 fmt) {
    if (mode == VMODE_OG2K && (fmt == VMOD_FMT_S_HD || fmt == VMOD_FMT_SI_HD))
        return "2K";
    if (mode == VMODE_1080OS && (fmt == VMOD_FMT_S_HD || fmt == VMOD_FMT_SI_HD))
        return "OS";
    if (mode == VMODE_6K && fmt == VMOD_FMT_HS_4K)
        return "6K";
    if (mode == VMODE_OG4K &&
        (fmt == VMOD_FMT_HS_4K || fmt == VMOD_FMT_S_4K || fmt == VMOD_FMT_SI_4K))
        return "4G";
    if (mode == VMODE_OG3K &&
        (fmt == VMOD_FMT_HS_4K || fmt == VMOD_FMT_S_4K || fmt == VMOD_FMT_SI_4K))
        return "3G";
    if (mode == VMODE_OG57K &&
        (fmt == VMOD_FMT_HS_4K || fmt == VMOD_FMT_S_4K || fmt == VMOD_FMT_SI_4K))
        return "5G";
    return 0;
}

static void vmod_movie_format_update_hook(void *widget) {
    movie_format_update_fn orig = g_orig_movie_format_update;
    if (!orig)
        return;

    int mode = __atomic_load_n(&g_lv_spec_mode, __ATOMIC_ACQUIRE);
    u64 appfw = __atomic_load_n(&g_appfw_base, __ATOMIC_ACQUIRE);
    if (!widget || !appfw || mode == VMODE_STOCK) {
        orig(widget);
        return;
    }

    uint8_t *w = (uint8_t *)widget;
    if (w[MOVIE_FMT_VISIBLE_OFF] == 0u) {
        orig(widget);
        return;
    }

    u32 fmt = read_movie_setting(appfw, kMovieFileFormat.get_value);
    const char *spec = vmod_lv_spec_label(mode, fmt);
    if (!spec) {
        orig(widget);
        return;
    }

    /* Force text mode (row=2) during orig() so view_image is hidden and
     * view_string font/style is prepared, then render spec via setString(cstr). */
    int32_t orig_row = 0;
    memcpy(&orig_row, w + MOVIE_FMT_ROW_OFF, sizeof(orig_row));
    int32_t text_row = 2;
    memcpy(w + MOVIE_FMT_ROW_OFF, &text_row, sizeof(text_row));
    orig(widget);
    memcpy(w + MOVIE_FMT_ROW_OFF, &orig_row, sizeof(orig_row));

    uint8_t *str_widget = w + MOVIE_FMT_STR_WIDGET_OFF;
    uint8_t *param = w + MOVIE_FMT_STR_PARAM_OFF;
    uint8_t p_vis = param[LV_STR_PARAM_VISIBLE_OFF];
    uint32_t p_rid = 0;
    const char *p_cstr = 0;
    uint32_t p_argc = 0;
    memcpy(&p_rid, param + LV_STR_PARAM_RID_OFF, sizeof(p_rid));
    memcpy(&p_cstr, param + LV_STR_PARAM_CSTR_OFF, sizeof(p_cstr));
    memcpy(&p_argc, param + LV_STR_PARAM_ARGC_OFF, sizeof(p_argc));

    param[LV_STR_PARAM_VISIBLE_OFF] = 1u;
    uint32_t no_rid = 0xFFFFFFFFu;
    uint32_t zero_argc = 0u;
    memcpy(param + LV_STR_PARAM_RID_OFF, &no_rid, sizeof(no_rid));
    memcpy(param + LV_STR_PARAM_CSTR_OFF, &spec, sizeof(spec));
    memcpy(param + LV_STR_PARAM_ARGC_OFF, &zero_argc, sizeof(zero_argc));

    lv_view_string_update_fn str_update =
        (lv_view_string_update_fn)(uintptr_t)(appfw + APPFW_VIEW_STRING_UPDATE_OFF);
    str_update(str_widget);

    param[LV_STR_PARAM_VISIBLE_OFF] = p_vis;
    memcpy(param + LV_STR_PARAM_RID_OFF, &p_rid, sizeof(p_rid));
    memcpy(param + LV_STR_PARAM_CSTR_OFF, &p_cstr, sizeof(p_cstr));
    memcpy(param + LV_STR_PARAM_ARGC_OFF, &p_argc, sizeof(p_argc));

    if (g_api && (g_lv_spec_last_logged_mode != mode || g_lv_spec_last_logged_fmt != fmt)) {
        g_lv_spec_last_logged_mode = mode;
        g_lv_spec_last_logged_fmt = fmt;
        char msg[96];
        snprintf(msg, sizeof(msg), "VMOD_LV_SPEC mode=%d fmt=%u row=%d spec=%s",
                 mode, fmt, (int)orig_row, spec);
        pm_emit_log(g_api, msg);
    }
}

static void install_movie_format_hook(const PilotApi *api) {
    if (g_movie_fmt_hook_armed || !api || !api->memory_read || !api->memory_patch)
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw)
        return;

    uintptr_t slot = (uintptr_t)(appfw + APPFW_MOVIE_FMT_VTABLE_UPDATE_OFF);
    uintptr_t expected = (uintptr_t)(appfw + APPFW_MOVIE_FMT_UPDATE_ORIG_OFF);
    uintptr_t cur = 0;
    if (api->memory_read(slot, &cur, sizeof(cur)) != PILOT_STATUS_OK || cur != expected) {
        pm_emit_log(api, "VMOD_LV_SPEC_HOOK skip=SLOT_MISMATCH");
        return;
    }

    __atomic_store_n(&g_appfw_base, appfw, __ATOMIC_RELEASE);
    g_orig_movie_format_update = (movie_format_update_fn)cur;
    uintptr_t hook = (uintptr_t)vmod_movie_format_update_hook;
    if (api->memory_patch(slot, &cur, &hook, sizeof(hook)) == PILOT_STATUS_OK) {
        g_movie_fmt_hook_armed = 1;
        pm_emit_log(api, "VMOD_LV_SPEC_HOOK ok=1 slot=0x4a039c8");
    } else {
        pm_emit_log(api, "VMOD_LV_SPEC_HOOK skip=PATCH_FAILED");
    }
}

static void set_lv_spec_mode(const PilotApi *api, int mode) {
    __atomic_store_n(&g_lv_spec_mode, mode, __ATOMIC_RELEASE);
    if (mode != VMODE_STOCK)
        install_movie_format_hook(api);
}

/* =========================================================================
 *  Mutually-Exclusive State Machine
 *  (Stock <-> 2K OG <-> 6K <-> 1080p 6K OS <-> 4K OG <-> 5.76K OG)
 * ========================================================================= */
static int mode_uses_uipc(int mode) {
    return mode == VMODE_OG2K || mode == VMODE_1080OS ||
           vmod_is_large_og(mode);
}

static int check_mode_uipc(const PilotApi *api, int from_mode, int to_mode) {
    if (!mode_uses_uipc(from_mode) && !mode_uses_uipc(to_mode))
        return 1;
    const PilotCpMemApi *cp = api->cp_mem;
    PilotCpUipcProbeResult result = PILOT_CP_UIPC_API_MISSING;
    if (cp && cp->struct_size >= offsetof(PilotCpMemApi, probe_uipc) + sizeof(cp->probe_uipc) &&
        cp->probe_uipc)
        result = cp->probe_uipc();

    const char *stage;
    switch (result) {
    case PILOT_CP_UIPC_READY_V3: stage = "READY_V3"; break;
    case PILOT_CP_UIPC_READY_V4: stage = "READY_V4"; break;
    case PILOT_CP_UIPC_DISABLED: stage = "DISABLED"; break;
    case PILOT_CP_UIPC_NO_OSAL: stage = "NO_OSAL"; break;
    case PILOT_CP_UIPC_ALLOC_FAILED: stage = "ALLOC_FAILED"; break;
    case PILOT_CP_UIPC_SEND_FAILED: stage = "SEND_FAILED"; break;
    case PILOT_CP_UIPC_ACK_TIMEOUT: stage = "ACK_TIMEOUT"; break;
    case PILOT_CP_UIPC_API_MISSING: stage = "API_MISSING"; break;
    default: stage = "BAD_REPLY"; break;
    }
    char line[96];
    if (result == PILOT_CP_UIPC_API_MISSING && cp && cp->read && cp->write) {
        snprintf(line, sizeof(line), "VMOD_UIPC_PREFLIGHT from=%d to=%d result=API_MISSING fallback=ALLOW",
                 from_mode, to_mode);
        pm_emit_log(api, line);
        return 1;
    }
    snprintf(line, sizeof(line), "VMOD_UIPC_PREFLIGHT from=%d to=%d result=%s",
             from_mode, to_mode, stage);
    pm_emit_log(api, line);
    if (result != PILOT_CP_UIPC_READY_V3 && result != PILOT_CP_UIPC_READY_V4) {
        char toast[96];
        snprintf(toast, sizeof(toast), (vmode_german() ? "Videomodus: CP UIPC %s" : "Video Mode: CP UIPC %s"), stage);
        show_toast(toast, 4000u);
        return 0;
    }
    return 1;
}

static int apply_video_mode(const PilotApi *api, int mode, int enable) {
    switch (mode) {
    case VMODE_STOCK: return 1;
    case VMODE_OG2K: return run_og2k(api, enable);
    case VMODE_6K: return run_6k(api, enable);
    case VMODE_1080OS: return run_1080os(api, enable);
    case VMODE_OG4K: return run_al_og(api, 1, enable);
    case VMODE_OG57K: return run_al_og(api, 0, enable);
    case VMODE_OG3K: return run_al_og(api, 2, enable);
    default: return 0;
    }
}

enum SwitchResult {
    SWITCH_RESTART = -1,
    SWITCH_DEFERRED = -2,
    SWITCH_FAILED = 0,
    SWITCH_OK = 1
};

static void block_mode_switches(const PilotApi *api) {
    pthread_mutex_lock(&g_state_lock);
    __atomic_store_n(&g_switch_blocked, 1, __ATOMIC_RELEASE);
    g_desired_mode = g_applied_mode;
    g_stock_saved_for_restart = VMOD_STOCK_BOOT_DIAGNOSTIC ||
                                save_config_mode(api, VMODE_STOCK);
    pthread_mutex_unlock(&g_state_lock);
    pm_emit_log(api, VMOD_STOCK_BOOT_DIAGNOSTIC ? "VMOD_SWITCH_BLOCKED next_boot=Stock diagnostic=1 config=preserved"
                    : g_stock_saved_for_restart ? "VMOD_SWITCH_BLOCKED next_boot=Stock"
                                                : "VMOD_SWITCH_BLOCKED stock_save_failed");
    show_toast(g_stock_saved_for_restart ? (vmode_german() ? "Neustart stellt Standard wieder her" : "Video Mode: restart to restore Stock")
                                        : (vmode_german() ? "Modul deaktivieren und neu starten" : "Video Mode: disable module and restart"), 6000u);
}

static int leave_playback_mode(const PilotApi *api, u32 target_sysmode) {
    int ok = 0;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
        if (attempt > 0)
            wait_appfw_settle(api, 350u);
        ok = run_mode_transition(api, target_sysmode);
    }
    return ok;
}

/* DMM-backed modes must release the movie buffers before editing their tables. */
static int prepare_al_dmm(const PilotApi *api, u32 original_sysmode, int *in_playback) {
    u32 busy_key = 0;
    int busy = check_al_dmm_busy(api, &busy_key);
    char line[96];
    snprintf(line, sizeof(line), "VMOD_DMM_PRE busy=%d key=0x%x sm=%u",
             busy, busy_key, original_sysmode);
    pm_emit_log(api, line);
    if (original_sysmode != 3u && !busy)
        return 1;
    int entered_pb = 0;
    for (int attempt = 0; attempt < 3 && !entered_pb; ++attempt) {
        if (attempt > 0)
            wait_appfw_settle(api, 350u);
        entered_pb = run_mode_transition(api, 4u);
    }
    if (!entered_pb)
        return 0;
    *in_playback = original_sysmode != 4u;
    usleep(250000);
    busy = check_al_dmm_busy(api, &busy_key);
    if (busy) {
        usleep(250000);
        busy = check_al_dmm_busy(api, &busy_key);
    }
    snprintf(line, sizeof(line), "VMOD_DMM_POST_PB busy=%d key=0x%x", busy, busy_key);
    pm_emit_log(api, line);
    return !busy;
}

static int is_movie_recording_active(const PilotApi *api, u64 appfw) {
    if (!api || !api->memory_read || !appfw)
        return 0;
    u32 r0 = 0u, r1 = 0u, r2 = 0u, r3 = 0u;
    if (api->memory_read((uintptr_t)(appfw + APPFW_MOVIE_REC_STATE_OFF), &r0, sizeof(r0)) != PILOT_STATUS_OK ||
        api->memory_read((uintptr_t)(appfw + APPFW_MOVIE_REC_STATE2_OFF), &r1, sizeof(r1)) != PILOT_STATUS_OK ||
        api->memory_read((uintptr_t)(appfw + APPFW_MOVIE_REC_HAITA_OFF), &r2, sizeof(r2)) != PILOT_STATUS_OK ||
        api->memory_read((uintptr_t)(appfw + APPFW_MOVIE_REC_STARTED_OFF), &r3, sizeof(r3)) != PILOT_STATUS_OK)
        return 0;
    return (r0 != 0u || r1 != 0u || (r2 != 0u && r2 != 2u) || r3 != 0u) ? 1 : 0;
}

/* Observe only. Never start a sequence just to make a native mode ready. */
static u32 read_idle_capture_mode(const PilotApi *api) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw)
        return 0u;
    if (is_movie_recording_active(api, appfw))
        return 0u;
    typedef void *(*get_seq_mgr_fn)(void);
    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
    void *mgr = get_mgr();
    u32 mode = read_appfw_sysmode(api);
    if (!mgr || (mode != VMOD_CAPTURE_STILL && mode != VMOD_CAPTURE_MOVIE) ||
        find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS) ||
        find_pending(mgr, APPFW_SEQ_ID_MOVIE_FMT) ||
        find_pending(mgr, APPFW_SEQ_ID_DISP_UPDATE) ||
        read_appfw_sysmode(api) != mode ||
        is_movie_recording_active(api, appfw) ||
        find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS))
        return 0u;
    return mode;
}

static void run_movie_disp_setup_once(const PilotApi *api, int mode, const char *reason) {
    if (!vmod_is_large_og(mode) || !lcd_refresh_mode_current(mode))
        return;
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw)
        return;

    typedef void *(*get_mgr_fn)(void);
    void *mgr = ((get_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF))();
    if (!mgr)
        return;
    find_pending_seq_fn queued = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
    /* sysmode_req fires before APPFW_SYSMODE_OFF flips 2->3 and before 0x25 settles. */
    for (int w = 0; w < 30; ++w) {
        if (read_appfw_sysmode(api) == VMOD_CAPTURE_MOVIE)
            break;
        usleep(10000);
    }
    if (!wait_appfw_reload_stage(api, queued, mgr, APPFW_SEQ_ID_MODE_TRANS))
        return;
    if (!lcd_refresh_mode_current(mode) ||
        read_appfw_panel_output(api, appfw) != 1u ||
        read_idle_capture_mode(api) != VMOD_CAPTURE_MOVIE ||
        is_sq_context(api, NULL, NULL))
        return;

    typedef void (*start_disp_fn)(void *mgr, u32 seq_id, const void *arg, u32 flag);
    start_disp_fn start_update = (start_disp_fn)(uintptr_t)(appfw + APPFW_SEQ_DISP_UPDATE_OFF);
    (void)mark_cp_vdf_lcd_dirty(api);
    start_update(mgr, APPFW_SEQ_ID_DISP_UPDATE, NULL, 1u);
    int disp_ok = wait_appfw_reload_stage(api, queued, mgr, APPFW_SEQ_ID_DISP_UPDATE);
    char line[128];
    snprintf(line, sizeof(line), "VMOD_LV_REBUILD reason=%s og=%d ca=0 disp=%d sm=%u panel=%u",
             reason, mode, disp_ok, read_appfw_sysmode(api), read_appfw_panel_output(api, appfw));
    pm_emit_log(api, line);
}

/* The native display-setup constructor reads the selected panel itself. */
static void service_dial_lcd_setup(const PilotApi *api, struct vmod_dial_setup *dial,
                                   int mode, u32 capture) {
    u64 appfw = pm_find_so_base("appFw.so");
    u32 panel = read_appfw_panel_output(api, appfw);
    vmod_dial_observe(dial, capture, panel);
    if (!dial->pending || !appfw || panel != 1u ||
        (capture != VMOD_CAPTURE_STILL && capture != VMOD_CAPTURE_MOVIE))
        return;

    typedef void *(*get_mgr_fn)(void);
    typedef void (*setup_fn)(void *, u32, const void *, u32);
    typedef void (*get_pending_fn)(const void *, u32 *);
    void *mgr = ((get_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF))();
    find_pending_seq_fn queued = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
    get_pending_fn panel_pending = (get_pending_fn)(uintptr_t)(appfw + APPFW_PANEL_OUT_PENDING_OFF);
    u32 pending = 0;
    panel_pending(NULL, &pending);
    int ready = mgr && !pending && read_idle_capture_mode(api) == capture &&
                !queued(mgr, APPFW_SEQ_ID_DISP_SETUP);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    u64 now_ms = (u64)ts.tv_sec * 1000u + (u64)ts.tv_nsec / 1000000u;
    if (!vmod_dial_due(dial, ready, now_ms))
        return;
    if (!lcd_refresh_mode_current(mode) || read_appfw_panel_output(api, appfw) != 1u ||
        read_idle_capture_mode(api) != capture || queued(mgr, APPFW_SEQ_ID_DISP_SETUP))
        return;
    panel_pending(NULL, &pending);
    if (pending)
        return;

    dial->pending = 0;
    const u8 arg = 0;
    char line[128];
    snprintf(line, sizeof(line), "VMOD_DIAL_LCD request og=%d capture=%u panel=1", mode, capture);
    pm_emit_log(api, line);
    ((setup_fn)(uintptr_t)(appfw + APPFW_SEQ_DISP_SETUP_OFF))(mgr, APPFW_SEQ_ID_DISP_SETUP, &arg, 1u);
    int idle = wait_appfw_reload_stage(api, queued, mgr, APPFW_SEQ_ID_DISP_SETUP);
    panel_pending(NULL, &pending);
    for (unsigned i = 0; idle && pending && i < 100u; ++i) {
        usleep(10000);
        panel_pending(NULL, &pending);
    }
    snprintf(line, sizeof(line), "VMOD_DIAL_LCD end idle=%d pending=%u capture=%u panel=%u",
             idle, pending, read_appfw_sysmode(api), read_appfw_panel_output(api, appfw));
    pm_emit_log(api, line);
}

/* SetParamIPIif (0x0025BBBC) skips reprogramming IifPre/IifCam/IifClv when
 * [ctrl+0x108] matches the current sensor drive mode ID (e.g. 0x820 PAL 25p),
 * and SplitEEController::vtable+0x74 / Close never clear +0x108.
 * Temporarily NOP the beq at 0x0025BC06 via UIPC V4 around mode-switch reload
 * so V-OB/Active lines always match the sensor readout. */
#define CP_SETPARAM_IPIIF_SKIP_VA 0x0025BC06ULL

static int set_cp_iif_force_reload(const PilotApi *api, int enable) {
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch)
        return 0;
    static const u8 stock[2] = {0x52u, 0xD0u}; /* beq #0x25bcae */
    static const u8 nop[2]   = {0x00u, 0xBFu}; /* nop */
    u8 cur[2] = {0u, 0u};
    char line[96];
    if (api->cp_mem->read(CP_SETPARAM_IPIIF_SKIP_VA, cur, sizeof(cur)) != PILOT_STATUS_OK) {
        snprintf(line, sizeof(line), "VMOD_IIF_FORCE en=%d err=RD_FAIL", enable);
        pm_emit_log(api, line);
        return 0;
    }
    const u8 *exp = enable ? stock : nop;
    const u8 *rep = enable ? nop : stock;
    if (memcmp(cur, rep, 2u) == 0)
        return 1;
    if (memcmp(cur, exp, 2u) != 0) {
        snprintf(line, sizeof(line), "VMOD_IIF_FORCE en=%d mismatch=%02x%02x",
                 enable, cur[0], cur[1]);
        pm_emit_log(api, line);
        return 0;
    }
    PilotStatus rc = api->cp_mem->patch(CP_SETPARAM_IPIIF_SKIP_VA, exp, rep, 2u);
    snprintf(line, sizeof(line), "VMOD_IIF_FORCE en=%d rc=%d", enable, (int)rc);
    pm_emit_log(api, line);
    return rc == PILOT_STATUS_OK;
}

static enum SwitchResult switch_mode(const PilotApi *api, int from_mode, int to_mode,
                                     int is_boot, int suspend_for_still) {
    if (from_mode == to_mode)
        return SWITCH_OK;
    if (to_mode != VMODE_STOCK) {
        u32 entry_sm = 0, entry_em = 0;
        enum vmod_mode_guard guard = read_sq_guard(api, &entry_sm, &entry_em);
        if (guard == VMOD_GUARD_SQ_TL) {
            char rline[96];
            snprintf(rline, sizeof(rline), "VMOD_SWITCH_REFUSED sm=%u em=%u to=%d",
                     entry_sm, entry_em, to_mode);
            pm_emit_log(api, rline);
            show_toast((vmode_german() ? "Videomodus: bei S&Q deaktiviert" : "Video Mode: disabled in S&Q"), 4000u);
            return SWITCH_FAILED;
        }
        if (guard == VMOD_GUARD_TRANSIENT)
            return SWITCH_DEFERRED;
    }
    if (suspend_for_still &&
        (read_idle_capture_mode(api) != VMOD_CAPTURE_STILL || check_al_dmm_busy(api, NULL)))
        return SWITCH_DEFERRED;
    if (!check_mode_uipc(api, from_mode, to_mode))
        return SWITCH_FAILED;
    if (suspend_for_still && read_idle_capture_mode(api) != VMOD_CAPTURE_STILL)
        return SWITCH_DEFERRED;

    struct timespec start, finish;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int from_al = vmod_is_large_og(from_mode);
    int to_al = vmod_is_large_og(to_mode);
    int direct_swap = from_al && to_al;
    int needs_pb = (from_al != to_al) || (from_mode == VMODE_OG2K) || (to_mode == VMODE_OG2K);
    u32 original_sysmode = suspend_for_still ? VMOD_CAPTURE_STILL : read_appfw_sysmode(api);
    int did_ps = !is_boot && original_sysmode == 3u &&
                 (direct_swap ||
                  (!needs_pb && (from_mode == VMODE_1080OS || to_mode == VMODE_1080OS)));
    int in_playback = 0;
    int left_playback = 0;
    int pb_guard_active = 0;
    int iif_forced = 0;
    int need_iif_force = mode_uses_uipc(from_mode) || mode_uses_uipc(to_mode);
    size_t playback_writes = 0;
    int ok = 1;
    int rollback_ok = 1;
    int settings_restore_ok = 1;
    int prev_100p_applied = __atomic_load_n(&g_og2k_100p_applied, __ATOMIC_ACQUIRE);

    vmod_rec_block_enter();
    vmod_acquire_switch_lock();
    vmod_patch_begin(api);
    if (needs_pb && !suspend_for_still) {
        vmod_pb_guard_begin_enter();
        pb_guard_active = 1;
        ok = prepare_al_dmm(api, original_sysmode, &in_playback);
        if (ok && in_playback) {
            vmod_pb_guard_lock_0x25();
            if (read_appfw_sysmode(api) != 4u || check_al_dmm_busy(api, NULL)) {
                pm_emit_log(api, "VMOD_PB_GUARD_RETRY reason=ESCAPED_PB");
                __atomic_store_n(&g_pb_guard_allow_0x25, 1, __ATOMIC_RELEASE);
                ok = prepare_al_dmm(api, original_sysmode, &in_playback);
                if (ok && in_playback) {
                    vmod_pb_guard_lock_0x25();
                    if (read_appfw_sysmode(api) != 4u || check_al_dmm_busy(api, NULL)) {
                        pm_emit_log(api, "VMOD_PB_GUARD_FAIL reason=NOT_IN_PB");
                        ok = 0;
                    }
                }
            }
        }
        if (!ok || !in_playback) {
            vmod_pb_guard_end();
            pb_guard_active = 0;
        }
    }
    if (did_ps && !run_appfw_seq(api, APPFW_SEQ_ID_PS_START)) {
        if (pb_guard_active) {
            vmod_pb_guard_end();
            pb_guard_active = 0;
        }
        vmod_patch_end();
        __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);
        block_mode_switches(api);
        vmod_rec_block_leave();
        return SWITCH_RESTART;
    }

    if (ok && direct_swap) {
        ok = swap_al_og(api, from_mode == VMODE_OG3K ? 2 : (from_mode == VMODE_OG4K ? 1 : 0), to_mode == VMODE_OG3K ? 2 : (to_mode == VMODE_OG4K ? 1 : 0));
    } else if (ok) {
        ok = apply_video_mode(api, from_mode, 0);
        if (ok && in_playback && !to_al && to_mode != VMODE_OG2K) {
            playback_writes = vmod_patch_checkpoint();
            ok = vmod_patch_flush_cp_dcache("pre_leave_pb");
            if (ok && need_iif_force && !iif_forced)
                iif_forced = set_cp_iif_force_reload(api, 1);
            if (ok) {
                vmod_pb_guard_release_and_log(api, &pb_guard_active);
                ok = leave_playback_mode(api, original_sysmode);
            }
            if (ok) {
                in_playback = 0;
                left_playback = 1;
                wait_appfw_settle(api, 150u);
            }
        }
        if (ok)
            ok = apply_video_mode(api, to_mode, 1);
    }
    if (ok)
        ok = apply_movie_settings(api, to_mode, &settings_restore_ok);
    if (ok)
        ok = vmod_patch_flush_cp_dcache("commit");

    int wrote = vmod_patch_checkpoint() != 0;
    if (!ok) {
        if (left_playback) {
            rollback_ok = vmod_patch_rollback(playback_writes);
            if (playback_writes) {
                __atomic_store_n(&g_pb_guard_allow_0x25, 1, __ATOMIC_RELEASE);
                in_playback = run_mode_transition(api, 4u);
                rollback_ok = in_playback && vmod_patch_rollback(0) && rollback_ok;
            }
        } else if (!in_playback || read_appfw_sysmode(api) == 4u) {
            rollback_ok = vmod_patch_rollback(0);
        } else {
            rollback_ok = 0;
        }
        int restored_100p = rollback_ok ? prev_100p_applied : OG2K_100P_STOCK;
        __atomic_store_n(&g_og2k_100p_applied, restored_100p, __ATOMIC_RELEASE);
        update_og2k_100p_rids(restored_100p);
    }
    vmod_patch_end();
    __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);

    if (did_ps && !run_appfw_seq(api, APPFW_SEQ_ID_PS_END)) {
        if (pb_guard_active) {
            vmod_pb_guard_end();
            pb_guard_active = 0;
        }
        if (iif_forced) {
            (void)set_cp_iif_force_reload(api, 0);
            iif_forced = 0;
        }
        block_mode_switches(api);
        vmod_rec_block_leave();
        return SWITCH_RESTART;
    }
    if (ok) {
        update_format_labels(to_mode);
        set_lv_spec_mode(api, to_mode);
        __atomic_store_n(&g_active_og_lcd, vmod_is_large_og(to_mode) ? 1 : 0,
                         __ATOMIC_RELEASE);
        if (vmod_is_large_og(to_mode) && read_appfw_sysmode(api) == VMOD_CAPTURE_STILL)
            __atomic_store_n(&g_saw_still_sysmode, 1, __ATOMIC_RELEASE);
    }
    if (need_iif_force && !iif_forced && (ok || (rollback_ok && settings_restore_ok && wrote)))
        iif_forced = set_cp_iif_force_reload(api, 1);
    vmod_pb_guard_release_and_log(api, &pb_guard_active);
    int movie_ready = 1;
    if (in_playback || (!left_playback && needs_pb && original_sysmode == 3u &&
                        read_appfw_sysmode(api) != original_sysmode))
        movie_ready = leave_playback_mode(api, original_sysmode);
    int reload_ok = 0;
    if (ok) {
        u32 sm_now = 0, em_now = 0;
        if (read_sq_guard(api, &sm_now, &em_now) != VMOD_GUARD_SAFE) {
            /* 0xCA / 0x32F sequences hang in S&Q or shutdown; tables are already reverted. */
            char rline[96];
            snprintf(rline, sizeof(rline), "VMOD_RELOAD skip=NON_SAFE sm=%u em=%u", sm_now, em_now);
            pm_emit_log(api, rline);
            reload_ok = 1;
        } else {
            reload_ok = movie_ready && (suspend_for_still || reload_movie_pipeline(api, to_mode, is_boot));
        }
    } else if (!suspend_for_still && rollback_ok && settings_restore_ok && movie_ready && wrote) {
        rollback_ok = reload_movie_pipeline(api, from_mode, is_boot);
    }
    if (iif_forced)
        (void)set_cp_iif_force_reload(api, 0);

    clock_gettime(CLOCK_MONOTONIC, &finish);
    long ms = (finish.tv_sec - start.tv_sec) * 1000L + (finish.tv_nsec - start.tv_nsec) / 1000000L;
    char line[192];
    snprintf(line, sizeof(line), "VMOD_SWITCH %s -> %s ok=%d reload=%d rollback=%d ms=%ld suspend_still=%d",
             kModeNames[from_mode], kModeNames[to_mode], ok,
             suspend_for_still ? 0 : reload_ok, rollback_ok, ms, suspend_for_still);
    pm_emit_log(api, line);

    if (!rollback_ok || !settings_restore_ok || !movie_ready || (ok && !reload_ok)) {
        block_mode_switches(api);
        vmod_rec_block_leave();
        return SWITCH_RESTART;
    }
    if (suspend_for_still) {
        vmod_rec_block_leave();
        return ok ? SWITCH_OK : SWITCH_FAILED;
    }
    char toast[96];
    if (ok)
        snprintf(toast, sizeof(toast), (vmode_german() ? "Videomodus: %s" : "Video Mode: %s"), vmode_display_name(to_mode));
    else
        snprintf(toast, sizeof(toast), (vmode_german() ? "Videomodus: Fehler (%s)" : "Video Mode err (%s)"), vmode_display_name(to_mode));
    show_toast(toast, 4000u);
    vmod_rec_block_leave();
    return ok ? SWITCH_OK : SWITCH_FAILED;
}

static PilotUiOption g_vmode_options[];

/* --- Declarative Pilot Menu Option & Native File Format Extension --- */
static void vmod_request_mode(int next, PilotUiOption *opt) {
    if (next < 0 || next >= VMODE_COUNT) next = VMODE_STOCK;

    if (next != VMODE_STOCK && g_api) {
        u32 sm = 0, em = 0;
        if (is_sq_context(g_api, &sm, &em)) {
            char rline[96];
            snprintf(rline, sizeof(rline), "VMOD_MENU_REFUSED sm=%u em=%u to=%d", sm, em, next);
            pm_emit_log(g_api, rline);
            show_toast((vmode_german() ? "Videomodus: bei S&Q deaktiviert" : "Video Mode: disabled in S&Q"), 4000u);
            pthread_mutex_lock(&g_state_lock);
            if (opt) opt->value = VMODE_STOCK;
            g_vmode_options[0].value = VMODE_STOCK;
            g_desired_mode = VMODE_STOCK;
            pthread_mutex_unlock(&g_state_lock);
            return;
        }
    }

    int need_switch;
    pthread_mutex_lock(&g_state_lock);
    if (__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE)) {
        if (opt) opt->value = g_applied_mode;
        g_vmode_options[0].value = g_applied_mode;
        int stock_saved = g_stock_saved_for_restart;
        pthread_mutex_unlock(&g_state_lock);
        show_toast(stock_saved ? (vmode_german() ? "Neustart stellt Standard wieder her" : "Video Mode: restart to restore Stock")
                               : (vmode_german() ? "Modul deaktivieren und neu starten" : "Video Mode: disable module and restart"), 6000u);
        return;
    }
    need_switch = g_cp_ready && next != g_applied_mode;
    pthread_mutex_unlock(&g_state_lock);

    char line[112];
    snprintf(line, sizeof(line), "VMOD_MENU_SET desired=%d(%s)", next, kModeNames[next]);
    pm_emit_log(g_api, line);

    if (need_switch && opt) {
        char busy[128];
        snprintf(busy, sizeof(busy), (vmode_german() ? "Wechsel zu %s...\nBitte warten" : "Switching to %s...\nPlease wait"), vmode_display_name(next));
        (void)pilot_ui_show_busy(busy);
    }

    pthread_mutex_lock(&g_state_lock);
    int blocked = __atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE);
    if (blocked) {
        if (opt) opt->value = g_applied_mode;
        g_vmode_options[0].value = g_applied_mode;
    } else {
        if (!VMOD_STOCK_BOOT_DIAGNOSTIC && next == VMODE_STOCK &&
            g_applied_mode == VMODE_STOCK && vmod_is_large_og(g_desired_mode))
            save_config_mode(g_api, VMODE_STOCK);
        g_desired_mode = next;
        g_vmode_options[0].value = next;
        pthread_cond_signal(&g_state_cond);
    }
    pthread_mutex_unlock(&g_state_lock);
    if (blocked && need_switch && opt)
        (void)pilot_ui_hide_busy();
}

static void on_vmode_changed(PilotUiOption *opt, void *user) {
    (void)user;
    if (!opt) return;
    vmod_request_mode(opt->value, opt);
}

static const char *const kNativeMenuChoices[] = {"Off", "On"};

static void on_native_menu_changed(PilotUiOption *opt, void *user) {
    (void)user;
    if (!opt) return;
    int enabled = opt->value ? 1 : 0;
    __atomic_store_n(&g_native_menu_enabled, enabled, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_state_lock);
    int cur = g_applied_mode;
    int desired = g_desired_mode;
    __atomic_store_n(&g_refresh_menu_filter, 1, __ATOMIC_RELEASE);
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
    update_format_labels(cur);
    if (g_api && !VMOD_STOCK_BOOT_DIAGNOSTIC)
        (void)save_config_mode(g_api, desired);
    show_toast(enabled ? (vmode_german() ? "Sony-Formatmenue: Ein" : "Native Format Menu: On") : (vmode_german() ? "Sony-Formatmenue: Aus" : "Native Format Menu: Off"), 2500u);
}

#define VMOD_NATIVE_FMT_GROUP_ID 0x22u
#define VMOD_NATIVE_EXT_VAL_BASE 100u

static const uint32_t kNativeFmtExtraValues[VMODE_COUNT - 1] = {
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_OG2K,
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_6K,
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_1080OS,
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_OG4K,
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_OG57K,
    VMOD_NATIVE_EXT_VAL_BASE + VMODE_OG3K,
};

static int vmod_native_fmt_is_visible(size_t extra_idx, void *user) {
    (void)extra_idx;
    (void)user;
    if (!native_fmt_ext_active())
        return 0;
    if (__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE))
        return 0;
    if (g_api && is_sq_context(g_api, NULL, NULL))
        return 0;
    return 1;
}

static int vmod_native_fmt_get_override(uint32_t *out_value, void *user) {
    (void)user;
    if (!out_value || !native_fmt_ext_active())
        return 0;
    pthread_mutex_lock(&g_state_lock);
    int mode = g_desired_mode;
    pthread_mutex_unlock(&g_state_lock);
    if (mode >= VMODE_OG2K && mode < VMODE_COUNT) {
        *out_value = VMOD_NATIVE_EXT_VAL_BASE + (uint32_t)mode;
        return 1;
    }
    return 0;
}

static int vmod_native_fmt_on_apply(uint32_t item_key, int is_extra,
                                    size_t extra_idx, void *user) {
    (void)user;
    if (!native_fmt_ext_active())
        return 0;
    if (is_extra) {
        int next = VMODE_OG2K + (int)extra_idx;
        if (next >= VMODE_OG2K && next < VMODE_COUNT) {
            __atomic_store_n(&g_pending_stock_format, 0u, __ATOMIC_RELEASE);
            vmod_request_mode(next, NULL);
        }
        return 1; /* Never write virtual enum to Sony NVRAM 0x40F */
    }
    pthread_mutex_lock(&g_state_lock);
    int active = (g_applied_mode != VMODE_STOCK) || (g_desired_mode != VMODE_STOCK);
    pthread_mutex_unlock(&g_state_lock);
    if (!active)
        return 0; /* Already in Stock: let Sony native 0x236CE84 apply it */
    if (item_key >= 0x82u && item_key <= 0x86u) {
        u32 stock_fmt = VMOD_FMT_HS_4K + (item_key - 0x82u);
        __atomic_store_n(&g_pending_stock_format, stock_fmt, __ATOMIC_RELEASE);
    }
    vmod_request_mode(VMODE_STOCK, NULL);
    return 1; /* Intercepted: switch back to Stock first, then apply stock_fmt */
}

#include "video_nr.h"

static const char *const nr_choices[] = {"Stock", "Off"};
static int nr_requested, nr_applied, nr_busy;

static void set_nr_option(PilotUiOption *opt, int bit) {
    pthread_mutex_lock(&g_state_lock);
    int reject = !g_cp_ready || nr_busy || VMOD_STOCK_BOOT_DIAGNOSTIC ||
                 __atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE);
    if (reject) {
        opt->value = !!(nr_applied & bit);
    } else {
        nr_requested = (nr_requested & ~bit) | (opt->value ? bit : 0);
        pthread_cond_signal(&g_state_cond);
    }
    pthread_mutex_unlock(&g_state_lock);
    if (reject) show_toast((vmode_german() ? "NR: nicht verfuegbar" : "NR: unavailable"), 2500u);
}

static void on_nr_changed(PilotUiOption *opt, void *user) {
    (void)user;
    set_nr_option(opt, NR_TIME);
}
static void on_spatial_changed(PilotUiOption *opt, void *user) {
    (void)user;
    set_nr_option(opt, NR_SPACE);
}

static const char *const kOg2k100pChoices[OG2K_100P_COUNT] = {
    "100M 4:2:0 8b",
    "320M 4:2:2 10b",
    "SI 375Mbps + 100M",
};

static const char *og2k_100p_toast_label(int mode) {
    if (mode == OG2K_100P_375M) return "2K 100p: SI 375Mbps + 100M";
    if (mode == OG2K_100P_320M) return "2K 100p: 320M 4:2:2 10bit";
    return "2K 100p: 100M 4:2:0 8bit";
}

static void on_og2k_100p_changed(PilotUiOption *opt, void *user) {
    (void)user;
    if (!opt) return;
    int val = opt->value;
    if (val < 0 || val >= OG2K_100P_COUNT) val = OG2K_100P_375M;
    pthread_mutex_lock(&g_state_lock);
    __atomic_store_n(&g_og2k_100p_desired, val, __ATOMIC_RELEASE);
    g_og2k_100p_toast = 1;
    int mode = g_applied_mode;
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
    if (!VMOD_STOCK_BOOT_DIAGNOSTIC)
        (void)save_config_mode(g_api, mode);
}

static void service_og2k_100p(const PilotApi *api) {
    pthread_mutex_lock(&g_state_lock);
    int cur_mode = g_applied_mode;
    int desired = __atomic_load_n(&g_og2k_100p_desired, __ATOMIC_ACQUIRE);
    int applied = __atomic_load_n(&g_og2k_100p_applied, __ATOMIC_ACQUIRE);
    int want = (cur_mode == VMODE_OG2K) ? desired : OG2K_100P_STOCK;
    int do_toast = g_og2k_100p_toast;
    g_og2k_100p_toast = 0;
    pthread_mutex_unlock(&g_state_lock);

    if (want == applied) {
        if (do_toast && cur_mode != VMODE_OG2K && desired != OG2K_100P_STOCK)
            show_toast((vmode_german() ? "2K 100p: Bitrate aktiv in 2K OG" : "2K 100p bitrate: active in 2K OG"), 3000u);
        return;
    }

    vmod_acquire_switch_lock();
    vmod_patch_begin(api);
    u32 writes = 0;
    const char *rc = "APPLY_OK";
    if (applied != OG2K_100P_STOCK)
        rc = apply_og2k_100p_raw(applied, 0, &writes);
    if (strcmp(rc, "APPLY_OK") == 0 && want != OG2K_100P_STOCK)
        rc = apply_og2k_100p_raw(want, 1, &writes);
    int ok = strcmp(rc, "APPLY_OK") == 0;
    if (!ok)
        (void)vmod_patch_rollback(0);
    vmod_patch_end();
    __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);

    char line[112];
    snprintf(line, sizeof(line), "VMOD_OG2K_100P from=%d to=%d rc=%s w=%u", applied, want, rc, writes);
    pm_emit_log(api, line);

    if (ok) {
        __atomic_store_n(&g_og2k_100p_applied, want, __ATOMIC_RELEASE);
        update_og2k_100p_rids(want);
        if (do_toast && read_appfw_sysmode(api) == 3u)
            (void)run_appfw_seq(api, APPFW_SEQ_ID_MOVIE_FMT);
        if (do_toast)
            show_toast(og2k_100p_toast_label(want), 3500u);
    } else {
        pthread_mutex_lock(&g_state_lock);
        __atomic_store_n(&g_og2k_100p_desired, applied, __ATOMIC_RELEASE);
        g_vmode_options[1].value = applied;
        pthread_mutex_unlock(&g_state_lock);
        if (!VMOD_STOCK_BOOT_DIAGNOSTIC)
            (void)save_config_mode(api, cur_mode);
        if (do_toast)
            show_toast((vmode_german() ? "2K 100p: Bitraten-Patch fehlgeschlagen" : "2K 100p bitrate: patch failed"), 3000u);
    }
}
static PilotUiOption g_vmode_options[] = {
    {
        .label = "Video Mode",
        .kind = PILOT_UI_OPT_ENUM,
        .value = VMODE_STOCK,
        .choices = kModeNames,
        .choice_count = VMODE_COUNT,
        .on_change = on_vmode_changed,
        .fn_id = 1,
        .fn_modes = PILOT_FN_VIDEO_ONLY,
    },
    {
        .label = "2K 100p Bitrate",
        .kind = PILOT_UI_OPT_ENUM,
        .value = OG2K_100P_375M,
        .choices = kOg2k100pChoices,
        .choice_count = OG2K_100P_COUNT,
        .on_change = on_og2k_100p_changed,
    },
    {
        .label = "Temporal NR",
        .kind = PILOT_UI_OPT_ENUM,
        .choices = nr_choices,
        .choice_count = 2,
        .on_change = on_nr_changed,
    },
    {
        .label = "Spatial NR",
        .kind = PILOT_UI_OPT_ENUM,
        .choices = nr_choices,
        .choice_count = 2,
        .on_change = on_spatial_changed,
    },
    {
        .label = "Native Format Menu",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 1,
        .choices = kNativeMenuChoices,
        .choice_count = 2,
        .on_change = on_native_menu_changed,
    },
};

static const char *const kModeNamesZh[VMODE_COUNT] = {
    "原厂模式",
    "2K OpenGate (24-100p)",
    "6K 420 (24/50p)",
    "1080p (6K 超采)",
    "4K OpenGate (24/25/50p)",
    "5.76K OpenGate (24/25p)",
    "3K OpenGate (24/25/50p)",
};
static const char *const kNrChoicesZh[] = {"原厂", "关闭"};
static const char *const kNativeMenuChoicesZh[] = {"关闭", "开启"};

static const PilotUiOptionText kVmodeMenuEn[5] = {
    { .label = "Video Mode",         .choices = kModeNames },
    { .label = "2K 100p Bitrate",    .choices = kOg2k100pChoices },
    { .label = "Temporal NR",        .choices = nr_choices },
    { .label = "Spatial NR",         .choices = nr_choices },
    { .label = "Native Format Menu", .choices = kNativeMenuChoices },
};

static const PilotUiOptionText kVmodeMenuZh[5] = {
    { .label = "视频模式",      .choices = kModeNamesZh },
    { .label = "2K 100p 码率", .choices = kOg2k100pChoices },
    { .label = "时域降噪",      .choices = kNrChoicesZh },
    { .label = "空域降噪",      .choices = kNrChoicesZh },
    { .label = "原生格式菜单",  .choices = kNativeMenuChoicesZh },
};

static const char *const kNrChoicesDe[] = {"Standard", "Aus"};
static const char *const kNativeMenuChoicesDe[] = {"Aus", "Ein"};

static const PilotUiOptionText kVmodeMenuDe[5] = {
    { .label = "Videomodus",           .choices = kModeNamesDe },
    { .label = "Bitrate 2K 100p",      .choices = kOg2k100pChoices },
    { .label = "Zeitliche Rauschred.", .choices = kNrChoicesDe },
    { .label = "Räumliche Rauschred.", .choices = kNrChoicesDe },
    { .label = "Sony-Formatmenü",      .choices = kNativeMenuChoicesDe },
};

static const PilotUiLangTexts kVmodeLangs[] = {
    { .language = "en", .items = kVmodeMenuEn, .item_count = 5u },
    { .language = "zh", .items = kVmodeMenuZh, .item_count = 5u },
    { .language = "de", .items = kVmodeMenuDe, .item_count = 5u },
};

/* Only the Video Modes worker accesses CP. Off expires on leaving Movie. */
static void service_nr(const PilotApi *api, int stopping) {
    static struct nr_state state;
    static PilotStatus last_error;
    static int64_t last_check_ms;
    if (!stopping && pilot_pm_is_suspending(g_pm_hub))
        return;
    pthread_mutex_lock(&g_state_lock);
    int request = stopping ? 0 : nr_requested;
    int previous = nr_applied;
    if (!request && !previous) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    if (!stopping && previous && request == previous) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t now = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        if (now - last_check_ms < 200) {
            pthread_mutex_unlock(&g_state_lock);
            return;
        }
        last_check_ms = now;
    }
    nr_busy = 1;
    pthread_mutex_unlock(&g_state_lock);
    u32 sm = 0;
    int off = request && !is_sq_context(api, &sm, NULL) && sm == VMOD_CAPTURE_MOVIE ? request : 0;
    if ((off & ~previous) && read_idle_capture_mode(api) != VMOD_CAPTURE_MOVIE) off = 0;
    int before = nr_active(&state);
    PilotStatus rc = nr_sync(api->cp_mem, off, &state);
    int owned = nr_active(&state);
    if (rc != last_error || (!rc && (request != previous || off != previous)) || before != owned) {
        char msg[144];
        snprintf(msg, sizeof(msg),
                 "VMOD_NR request=%d movie=%u target=%d owned=%d status=%d time=1 space=2",
                 request, sm, off, owned, (int)rc);
        pm_emit_log(api, msg);
        if (rc) show_toast(owned ? (vmode_german() ? "NR: Wiederherstellung fehlgeschlagen, neu starten" : "NR: restore failed, restart") :
                                   (vmode_german() ? "NR: Pruefung fehlgeschlagen, Standard aktiv" : "NR: check failed, reset to Stock"), 4000u);
        else if (request && !off) show_toast((vmode_german() ? "NR: Standard (nur im Filmmodus)" : "NR: Stock (Movie only)"), 2500u);
        else {
            const char *const *labels = vmode_german() ? kNrChoicesDe : nr_choices;
            snprintf(msg, sizeof(msg), (vmode_german() ? "Zeitlich: %s / Raeumlich: %s" : "Temporal: %s / Spatial: %s"),
                     labels[!!(off & NR_TIME)], labels[!!(off & NR_SPACE)]);
            show_toast(msg, 2000u);
        }
    }
    last_error = rc;
    pthread_mutex_lock(&g_state_lock);
    nr_applied = owned;
    nr_requested = rc ? 0 : off;
    g_vmode_options[2].value = !!(owned & NR_TIME);
    g_vmode_options[3].value = !!(owned & NR_SPACE);
    nr_busy = 0;
    pthread_mutex_unlock(&g_state_lock);
}

static void vmod_sync_menu_stock(void) {
    pthread_mutex_lock(&g_state_lock);
    g_desired_mode = VMODE_STOCK;
    g_vmode_options[0].value = VMODE_STOCK;
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
}

/* Check whether CP RAM was wiped back to stock (e.g., after soft power-off/on
 * STR wake or Auto Power Off standby wake where AP stays alive while CP reboots).
 * Returns 1 ONLY when CP DMA read succeeds AND bytes explicitly match stock. */
static int check_cp_reset_to_stock(const PilotApi *api, int mode) {
    if (!api || !api->cp_mem || !api->cp_mem->read || mode == VMODE_STOCK)
        return 0;

    if (mode == VMODE_OG2K) {
        u8 b_dma[4] = {0}, b_uipc[4] = {0};
        const struct cp_2k_patch *p_dma  = &CP_2K_DMA[1];  /* DRVREC_idx10_0x054 (2B) */
        const struct cp_2k_patch *p_uipc = &CP_2K_UIPC[0]; /* DIST_ASP_0x4C9684  (1B) */
        if (api->cp_mem->read(p_dma->va, b_dma, p_dma->len) == PILOT_STATUS_OK &&
            memcmp(b_dma, p_dma->stock, p_dma->len) == 0)
            return 1;
        if (api->cp_mem->read(p_uipc->va, b_uipc, p_uipc->len) == PILOT_STATUS_OK &&
            memcmp(b_uipc, p_uipc->stock, p_uipc->len) == 0)
            return 1;
        return 0;
    }

    if (mode == VMODE_1080OS) {
        u8 b_uipc[4] = {0};
        const struct cp_2k_patch *p_uipc = &CP_1080OS_UIPC[0];
        if (api->cp_mem->read(p_uipc->va, b_uipc, p_uipc->len) == PILOT_STATUS_OK &&
            memcmp(b_uipc, p_uipc->stock, p_uipc->len) == 0)
            return 1;
        return 0;
    }

    if (mode == VMODE_6K) {
        static const u8 idx3_4k[4] = {0x00, 0x0F, 0x70, 0x08};
        u8 cur[4] = {0};
        if (api->cp_mem->read(CP_IDX3_VA, cur, 4u) == PILOT_STATUS_OK &&
            memcmp(cur, idx3_4k, 4u) == 0)
            return 1;
        return 0;
    }

    if (vmod_is_large_og(mode)) {
        static const u8 idx3_4k[4] = {0x00, 0x0F, 0x70, 0x08};
        u8 cur[4] = {0};
        if (api->cp_mem->read(0x0199ECC4ULL, cur, 4u) == PILOT_STATUS_OK &&
            memcmp(cur, idx3_4k, 4u) == 0)
            return 1;
        return 0;
    }

    return 0;
}

static int reapply_mode_after_wake(const PilotApi *api, int cur) {
    char line[128];
    if (pilot_pm_is_suspending(g_pm_hub))
        return 0;
    /* Hard guard: never run 0x25 mode transitions outside normal REC_MOVIE
     * (sm=3, non-S&Q/TL) or while the sysmode hook is unpatching for S&Q. */
    u32 cur_sm = 0, cur_em = 0;
    int in_sq = is_sq_context(api, &cur_sm, &cur_em);
    if (cur_sm != 3u || in_sq || __atomic_load_n(&g_hook_unpatching, __ATOMIC_ACQUIRE)) {
        snprintf(line, sizeof(line), "VMOD_WAKE_REAPPLY skip sm=%u em=%u", cur_sm, cur_em);
        pm_emit_log(api, line);
        return 0;
    }
    PilotStatus ready = pm_cp_wait_nonzero_u16(api, CP_IDX3_VA, 16u, 50u, 50u);
    if (pilot_pm_is_suspending(g_pm_hub))
        return 0;
    if (ready != PILOT_STATUS_OK || !check_mode_uipc(api, cur, cur)) {
        snprintf(line, sizeof(line), "VMOD_WAKE_REAPPLY mode=%s preflight_retry ready=%d",
                 kModeNames[cur], (int)ready);
        pm_emit_log(api, line);
        /* Nothing was written yet; let the wake watchdog retry once CP/UIPC settles. */
        if (!pilot_pm_is_suspending(g_pm_hub))
            usleep(500000);
        return 0;
    }

    wait_appfw_settle(api, 0u);
    if (pilot_pm_is_suspending(g_pm_hub))
        return 0;
    vmod_acquire_switch_lock();
    vmod_patch_begin(api);
    u32 original_sysmode = read_appfw_sysmode(api);
    int in_playback = 0;
    int uses_al = vmod_is_large_og(cur);
    int uses_pb = uses_al || cur == VMODE_OG2K;
    int ok = (!uses_pb || prepare_al_dmm(api, original_sysmode, &in_playback)) &&
             apply_video_mode(api, cur, 1);
    int settings_restore_ok = 1;
    if (ok)
        ok = apply_movie_settings(api, cur, &settings_restore_ok);
    if (ok)
        ok = vmod_patch_flush_cp_dcache("wake_commit");
    if (!ok)
        (void)vmod_patch_rollback(0);
    vmod_patch_end();
    __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);
    int restore_mode = in_playback ||
                       (uses_pb && original_sysmode == 3u && read_appfw_sysmode(api) != original_sysmode);
    if (ok) {
        update_format_labels(cur);
        set_lv_spec_mode(api, cur);
        __atomic_store_n(&g_active_og_lcd, uses_al ? 1 : 0, __ATOMIC_RELEASE);
    }
    vmod_pb_reapply(api, "wake");
    int iif_forced = (ok && mode_uses_uipc(cur)) ? set_cp_iif_force_reload(api, 1) : 0;
    int movie_ready = !restore_mode || leave_playback_mode(api, original_sysmode);
    int reload_ok = 0;
    if (ok && movie_ready)
        reload_ok = reload_movie_pipeline(api, cur, 1);
    if (iif_forced)
        (void)set_cp_iif_force_reload(api, 0);
    int cp_still_stock = reload_ok && check_cp_reset_to_stock(api, cur);
    snprintf(line, sizeof(line), "VMOD_WAKE_REAPPLY mode=%s ok=%d reload=%d cp_still_stock=%d",
             kModeNames[cur], ok, reload_ok, cp_still_stock);
    pm_emit_log(api, line);
    if (pilot_pm_is_suspending(g_pm_hub))
        return 0;
    /* The wake baseline can already contain stale AP and AV-CAM state. */
    if (!ok || !settings_restore_ok || !reload_ok || cp_still_stock) {
        block_mode_switches(api);
    } else {
        char toast[96];
        snprintf(toast, sizeof(toast), (vmode_german() ? "Videomodus: %s" : "Video Mode: %s"), vmode_display_name(cur));
        show_toast(toast, 4000u);
    }
    return 1;
}

static void on_vmod_pm_suspend(uint32_t suspend_count, void *user_data) {
    (void)suspend_count;
    (void)user_data;
}

static void on_vmod_pm_resume(const PilotPmResumeInfo *info, void *user_data) {
    (void)user_data;
    if (!info || !g_api)
        return;

    if (!__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE) &&
        !pilot_pm_is_interrupted(info->hub, info->epoch)) {
        pthread_mutex_lock(&g_state_lock);
        int cur = g_applied_mode;
        pthread_mutex_unlock(&g_state_lock);

        if (cur == VMODE_STOCK) {
            if (info->cp_ready && !pilot_pm_is_interrupted(info->hub, info->epoch))
                vmod_pb_reapply(g_api, "wake");
            __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
        } else if (VMOD_STOCK_BOOT_DIAGNOSTIC && vmod_is_large_og(cur)) {
            __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
        } else {
            int wiped = check_cp_reset_to_stock(g_api, cur);
            char msg[128];
            snprintf(msg, sizeof(msg),
                     "VMOD_PM_RESUME ep=%u mode=%s ap=%d cp=%d wiped=%d",
                     info->epoch, kModeNames[cur], info->ap_ready, info->cp_ready, wiped);
            pm_emit_log(g_api, msg);

            if (!wiped) {
                if (info->cp_ready && !pilot_pm_is_interrupted(info->hub, info->epoch))
                    vmod_pb_reapply(g_api, "wake");
                __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
            } else if (!pilot_pm_is_interrupted(info->hub, info->epoch)) {
                vmod_rec_block_enter();
                int done = reapply_mode_after_wake(g_api, cur);
                vmod_rec_block_leave();
                __atomic_store_n(&g_pm_resume_pending, done ? 0 : 1, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&g_pm_resume_pending, 1, __ATOMIC_RELEASE);
            }
        }
    }

    pthread_mutex_lock(&g_state_lock);
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
}

/* Diagnostic build: allow explicit OG changes only from settled movie mode.
 * Do not attempt to make the native transition finish ourselves. */
static const char *diagnostic_og_readiness(const PilotApi *api, int target) {
    const char *reason = "not_movie";
    unsigned stable = 0u;
    for (unsigned i = 0; i < VMOD_DIAG_MAX_CHECKS; ++i) {
        pthread_mutex_lock(&g_state_lock);
        int requested = g_desired_mode == target;
        pthread_mutex_unlock(&g_state_lock);
        if (!requested)
            return "selection_changed";
        if (__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE))
            return "switch_blocked";

        u64 appfw = pm_find_so_base("appFw.so");
        if (!appfw) {
            reason = "no_appfw";
        } else if (read_appfw_sysmode(api) != 3u) {
            reason = "not_movie";
        } else {
            typedef void *(*get_seq_mgr_fn)(void);
            get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
            find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_FIND_PENDING_OFF);
            void *mgr = get_mgr();
            if (!mgr)
                reason = "no_seq_mgr";
            else if (find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS) ||
                     find_pending(mgr, APPFW_SEQ_ID_MOVIE_FMT) ||
                     find_pending(mgr, APPFW_SEQ_ID_DISP_UPDATE) ||
                     read_appfw_sysmode(api) != 3u ||
                     find_pending(mgr, APPFW_SEQ_ID_MODE_TRANS))
                reason = "movie_transition";
            else
                reason = NULL;
        }
        if (vmod_diag_steady_sample(&stable, !reason))
            return NULL;
        if (!reason)
            reason = "stability_window";
        if (i + 1u < VMOD_DIAG_MAX_CHECKS)
            usleep(VMOD_DIAG_SAMPLE_US);
    }
    return reason;
}

#if VMOD_EXPERIMENTAL_LCD_REFRESH
/* Selection survives the Stock fallback; no in-photo movie reload. */
static void service_experimental_lcd(const PilotApi *api, int cur,
                                     struct vmod_lcd_refresh_state *lcd) {
    u32 event = __atomic_load_n(&g_yuv_layout_events, __ATOMIC_ACQUIRE);
    if (!vmod_lcd_pending(lcd, event))
        return;
    const char *reason = try_movie_reentry_lcd_reinit(api, cur, event);
    char line[160];
    if (!reason) {
        vmod_lcd_confirm(lcd, event);
        snprintf(line, sizeof(line), "VMOD_LCD_REFRESH event=%u update_idle=1", event);
    } else {
        unsigned attempt = lcd->failures + 1u;
        int retry = vmod_lcd_defer(lcd, event);
        snprintf(line, sizeof(line), "VMOD_LCD_REFRESH event=%u result=%s reason=%s attempt=%u",
                 event, retry ? "deferred" : "exhausted", reason, attempt);
    }
    pm_emit_log(api, line);
}
#endif

/* --- Single Background Worker --- */
#include "og3k_record_diag.h"

static void *vmode_worker(void *unused) {
    (void)unused;
    const PilotApi *api = g_api;
    char line[128];

    pm_emit_log(api, "VMOD_START unified=1 modes=Stock|2K_OG|6K_HS|1080p_6K_OS|4K_OG|5.76K_OG|3K_OG");

    /* Wait until CP output table (idx3/idx5) is initialized & /dev/pcidma ready */
    PilotStatus prc = pm_cp_wait_nonzero_u16(api, CP_IDX3_VA, 16u, 150u, 100u);
    if (prc != PILOT_STATUS_OK) {
        snprintf(line, sizeof(line), "VMOD_CP_NOT_READY rc=%d", (int)prc);
        pm_emit_log(api, line);
        block_mode_switches(api);
        return 0;
    }

    pthread_mutex_lock(&g_state_lock);
    g_cp_ready = 1;
    int init_mode = vmod_boot_target(g_desired_mode, VMOD_STOCK_BOOT_DIAGNOSTIC);
    pthread_mutex_unlock(&g_state_lock);

    vmod_pb_init(api);
    install_sysmode_hook(api);
    install_seq_0x25_hook(api);
    install_seq_start_rec_hook(api);
    install_sysmode_commit_hooks(api);
    install_setting_write_hook(api);

    {
        PilotPmStats pm_st;
        memset(&pm_st, 0, sizeof(pm_st));
        g_pm_hub = pilot_pm_hub_acquire(api);
        if (g_pm_hub && g_pm_hub->register_listener) {
            const PilotPmListenerSpec lspec = {
                .name       = "pilot_video_modes",
                .priority   = PILOT_PM_PRIO_DEFAULT,
                .on_suspend = on_vmod_pm_suspend,
                .on_resume  = on_vmod_pm_resume,
                .user_data  = NULL,
            };
            g_pm_handle = g_pm_hub->register_listener(g_pm_hub, &lspec);
            if (g_pm_hub->get_stats)
                g_pm_hub->get_stats(g_pm_hub, &pm_st);
            g_pm_hooks_active = (g_pm_handle >= 0 && pm_st.suspend_hooked && pm_st.resume_hooked);
        }
        snprintf(line, sizeof(line), "VMOD_PM_HUB reg=%d sus=%d res=%d",
                 (g_pm_handle >= 0) ? 1 : 0, pm_st.suspend_hooked, pm_st.resume_hooked);
        pm_emit_log(api, line);
    }

    if (init_mode != VMODE_STOCK) {
        u32 boot_sm = 0, boot_em = 0;
        enum vmod_mode_guard boot_guard = read_sq_guard(api, &boot_sm, &boot_em);
        for (u32 w = 0; w < 60u && boot_guard == VMOD_GUARD_TRANSIENT; ++w) {
            usleep(50000);
            boot_guard = read_sq_guard(api, &boot_sm, &boot_em);
        }
        if (boot_guard == VMOD_GUARD_SQ_TL) {
            snprintf(line, sizeof(line), "VMOD_BOOT_FOREIGN sm=%u em=%u -> Stock", boot_sm, boot_em);
            pm_emit_log(api, line);
            init_mode = VMODE_STOCK;
            update_format_labels(VMODE_STOCK);
            set_lv_spec_mode(api, VMODE_STOCK);
            vmod_sync_menu_stock();
            (void)save_config_mode(api, VMODE_STOCK);
        } else if (boot_guard == VMOD_GUARD_TRANSIENT) {
            snprintf(line, sizeof(line), "VMOD_BOOT_DEFER sm=%u em=%u target=%d", boot_sm, boot_em, init_mode);
            pm_emit_log(api, line);
            init_mode = VMODE_STOCK;
        }
    }

    if (init_mode != VMODE_STOCK)
        wait_appfw_settle(api, 0u);
    if (!VMOD_STOCK_BOOT_DIAGNOSTIC && VMOD_EXPERIMENTAL_LCD_REFRESH)
        install_vdf_call_hook(api);

    if (init_mode != VMODE_STOCK) {
        enum SwitchResult result = switch_mode(api, VMODE_STOCK, init_mode, 1, 0);
        if ((result == SWITCH_FAILED || result == SWITCH_DEFERRED) && !is_sq_context(api, NULL, NULL)) {
            snprintf(line, sizeof(line), "VMOD_BOOT_RETRY init=%d", init_mode);
            pm_emit_log(api, line);
            sleep(2);
            result = switch_mode(api, VMODE_STOCK, init_mode, 1, 0);
        }
        if (result != SWITCH_DEFERRED) {
            pthread_mutex_lock(&g_state_lock);
            if (result == SWITCH_OK)
                g_applied_mode = init_mode;
            if (g_desired_mode == init_mode || result == SWITCH_RESTART || result != SWITCH_OK) {
                g_desired_mode = g_applied_mode;
                g_vmode_options[0].value = g_applied_mode;
            }
            if (result != SWITCH_RESTART)
                save_config_mode(api, g_applied_mode);
            __atomic_store_n(&g_active_og_lcd,
                             vmod_is_large_og(g_applied_mode) ? 1 : 0,
                             __ATOMIC_RELEASE);
            pthread_mutex_unlock(&g_state_lock);
        }
    } else {
        pm_emit_log(api, VMOD_STOCK_BOOT_DIAGNOSTIC ? "VMOD_INIT_STOCK diagnostic=1 active=0" : "VMOD_INIT_STOCK config mode=0");
    }

    struct vmod_lcd_refresh_state lcd = {0};
    u32 last_diag_capture = UINT32_MAX;
    struct vmod_dial_setup dial = {0};
    while (!__atomic_load_n(&g_switch_blocked, __ATOMIC_ACQUIRE)) {
        service_og2k_100p(api);
        service_nr(api, 0);
        if (__atomic_exchange_n(&g_pending_sq_toast, 0, __ATOMIC_ACQ_REL))
            show_toast((vmode_german() ? "Videomodus: Standard wiederhergestellt (S&Q)" : "Video Mode: reverted to Stock (S&Q)"), 4000u);
        if (__atomic_exchange_n(&g_pending_movie_disp_setup, 0, __ATOMIC_ACQ_REL)) {
            pthread_mutex_lock(&g_state_lock);
            int cur_mode = g_applied_mode;
            pthread_mutex_unlock(&g_state_lock);
            run_movie_disp_setup_once(api, cur_mode, "still_to_movie");
        }
        if (__atomic_exchange_n(&g_refresh_menu_filter, 0, __ATOMIC_ACQ_REL)) {
            u64 appfw = pm_find_so_base("appFw.so");
            if (appfw) {
                u32 region = read_movie_setting(appfw, VMOD_REGION_GETTER_OFF);
                if (region <= 1u) {
                    pthread_mutex_lock(&g_state_lock);
                    int cur_mode = g_applied_mode;
                    pthread_mutex_unlock(&g_state_lock);
                    vmod_acquire_switch_lock();
                    vmod_patch_begin(api);
                    (void)apply_movie_menu_filter(api, appfw, cur_mode, region == 1u);
                    vmod_patch_end();
                    __atomic_store_n(&g_in_vmod_switch, 0, __ATOMIC_RELEASE);
                }
            }
        }
        pthread_mutex_lock(&g_state_lock);
        int do_wake_reapply = 0;
        if (!VMOD_STOCK_BOOT_DIAGNOSTIC &&
            !vmod_is_large_og(g_applied_mode)) {
            u32 event = __atomic_load_n(&g_yuv_layout_events, __ATOMIC_ACQUIRE);
            if (vmod_lcd_pending(&lcd, event)) {
                char line[96];
                snprintf(line, sizeof(line), "VMOD_LCD_REFRESH event=%u result=canceled reason=left_og pending=0", event);
                vmod_lcd_cancel(&lcd, event);
                pm_emit_log(api, line);
            }
        }
        while (pilot_pm_is_suspending(g_pm_hub) ||
               (g_desired_mode == g_applied_mode &&
                ((g_applied_mode == VMODE_OG2K ? __atomic_load_n(&g_og2k_100p_desired, __ATOMIC_ACQUIRE) : OG2K_100P_STOCK) ==
                 __atomic_load_n(&g_og2k_100p_applied, __ATOMIC_ACQUIRE)) &&
                !g_og2k_100p_toast &&
                !__atomic_load_n(&g_refresh_menu_filter, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&g_pending_sq_toast, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&g_pending_movie_disp_setup, __ATOMIC_ACQUIRE) &&
                (VMOD_STOCK_BOOT_DIAGNOSTIC ||
                 !vmod_lcd_pending(&lcd, __atomic_load_n(&g_yuv_layout_events, __ATOMIC_ACQUIRE))))) {
            if (pilot_pm_is_suspending(g_pm_hub)) {
                pthread_cond_wait(&g_state_cond, &g_state_lock);
                continue;
            }
            if (nr_requested != nr_applied) {
                pthread_mutex_unlock(&g_state_lock);
                service_nr(api, 0);
                pthread_mutex_lock(&g_state_lock);
            }
            if (g_desired_mode != g_applied_mode) break;
            if (g_applied_mode == VMODE_STOCK && !nr_applied && !nr_requested) {
                pthread_cond_wait(&g_state_cond, &g_state_lock);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 250000000L; /* 250ms wake watchdog */
                if (ts.tv_nsec >= 1000000000L) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000L;
                }
                (void)pthread_cond_timedwait(&g_state_cond, &g_state_lock, &ts);
                if (pilot_pm_is_suspending(g_pm_hub)) continue;
                if (nr_requested || nr_applied) {
                    pthread_mutex_unlock(&g_state_lock);
                    service_nr(api, 0);
                    pthread_mutex_lock(&g_state_lock);
                    if (g_applied_mode == VMODE_STOCK) continue;
                }
                if (g_desired_mode == g_applied_mode &&
                    (VMOD_STOCK_BOOT_DIAGNOSTIC ||
                     !vmod_lcd_pending(&lcd, __atomic_load_n(&g_yuv_layout_events, __ATOMIC_ACQUIRE)))) {
                    int active = g_applied_mode;
                    pthread_mutex_unlock(&g_state_lock);
                    vmod_pb_trace_tick(api);
                    if (active == VMODE_OG3K) observe_og3k_rec(api);
                    u32 sm = 0, em = 0;
                    if (is_sq_context(api, &sm, &em)) {
                        snprintf(line, sizeof(line), "VMOD_FOREIGN_REVERT sm=%u em=%u active=%d", sm, em, active);
                        pm_emit_log(api, line);
                        show_toast((vmode_german() ? "Videomodus: Standard wiederhergestellt (S&Q)" : "Video Mode: reverted to Stock (S&Q)"), 4000u);
                        pthread_mutex_lock(&g_state_lock);
                        g_desired_mode = VMODE_STOCK;
                        g_vmode_options[0].value = VMODE_STOCK;
                        break;
                    }
                    if (VMOD_STOCK_BOOT_DIAGNOSTIC && vmod_is_large_og(active)) {
                        /* Physical dial service uses appFw on the AP only. */
                        if (sm != last_diag_capture) {
                            snprintf(line, sizeof(line),
                                     "VMOD_DIAG_DIAL og=%d from=%u to=%u cp_watch=off",
                                     active, last_diag_capture, sm);
                            pm_emit_log(api, line);
                            last_diag_capture = sm;
                        }
                        service_dial_lcd_setup(api, &dial, active, sm);
                    } else if ((!g_pm_hooks_active ||
                                __atomic_load_n(&g_pm_resume_pending, __ATOMIC_ACQUIRE)) &&
                               sm == 3u &&
                               !__atomic_load_n(&g_hook_unpatching, __ATOMIC_ACQUIRE) &&
                               !pilot_pm_is_suspending(g_pm_hub)) {
                        if (check_cp_reset_to_stock(api, active)) {
                            usleep(50000);
                            if (!pilot_pm_is_suspending(g_pm_hub) &&
                                !is_sq_context(api, &sm, NULL) && sm == 3u &&
                                !__atomic_load_n(&g_hook_unpatching, __ATOMIC_ACQUIRE) &&
                                __atomic_load_n(&g_applied_mode, __ATOMIC_ACQUIRE) == active &&
                                check_cp_reset_to_stock(api, active)) {
                                do_wake_reapply = 1;
                                pthread_mutex_lock(&g_state_lock);
                                break;
                            }
                        } else {
                            __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
                        }
                    }
                    pthread_mutex_lock(&g_state_lock);
                }
            }
        }
        int cur    = g_applied_mode;
        int target = g_desired_mode;
        pthread_mutex_unlock(&g_state_lock);

        if (do_wake_reapply && target == cur && cur != VMODE_STOCK) {
            vmod_rec_block_enter();
            if (reapply_mode_after_wake(api, cur))
                __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
            vmod_rec_block_leave();
            continue;
        }
        if (cur == target)
            continue;

        if (target != VMODE_STOCK && read_sq_guard(api, NULL, NULL) == VMOD_GUARD_TRANSIENT) {
            usleep(100000);
            continue;
        }

        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        dial = (struct vmod_dial_setup){0};
        const char *diag_rejection = NULL;
        if (VMOD_STOCK_BOOT_DIAGNOSTIC && (vmod_is_large_og(cur) || vmod_is_large_og(target)))
            diag_rejection = diagnostic_og_readiness(api, target);
        enum SwitchResult result;
        int rec_blocked = 0;
        if (diag_rejection) {
            snprintf(line, sizeof(line),
                     "VMOD_DIAG_SWITCH result=not_ready target=%d reason=%s config=preserved",
                     target, diag_rejection);
            pm_emit_log(api, line);
            show_toast((vmode_german() ? "Filmmodus: Livebild abwarten, dann erneut waehlen" : "Video Mode: enter Movie, wait for live view, then reselect"), 4000u);
            result = SWITCH_FAILED;
        } else {
            vmod_rec_block_enter();
            rec_blocked = 1;
            usleep(80000); /* Allow native 0x2A7 picker to close before showing 0x260 busy */
            {
                char busy[128];
                snprintf(busy, sizeof(busy), (vmode_german() ? "Wechsel zu %s...\nBitte warten" : "Switching to %s...\nPlease wait"), vmode_display_name(target));
                (void)pilot_ui_show_busy(busy);
            }
            result = switch_mode(api, cur, target, 0, 0);
        }
        if (result == SWITCH_DEFERRED) {
            (void)pilot_ui_hide_busy();
            if (rec_blocked) {
                vmod_rec_block_leave();
                rec_blocked = 0;
            }
            usleep(100000);
            continue;
        }
        pthread_mutex_lock(&g_state_lock);
        if (result == SWITCH_OK) {
            g_applied_mode = target;
            __atomic_store_n(&g_pm_resume_pending, 0, __ATOMIC_RELEASE);
        }
        if (g_desired_mode == target || result == SWITCH_RESTART) {
            g_desired_mode = g_applied_mode;
            g_vmode_options[0].value = g_applied_mode;
        }
        if (result == SWITCH_OK && !VMOD_STOCK_BOOT_DIAGNOSTIC)
            save_config_mode(api, g_applied_mode);
        __atomic_store_n(&g_active_og_lcd,
                         vmod_is_large_og(g_applied_mode) ? 1 : 0,
                         __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_state_lock);

        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
        if (ms < 280L)
            usleep((useconds_t)((280L - ms) * 1000L));
        (void)pilot_ui_hide_busy();
        if (rec_blocked) {
            vmod_rec_block_leave();
            rec_blocked = 0;
        }
    }
    service_nr(api, 1);
    return 0;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api) {
    if (!pm_api_compatible(api, sizeof(PilotApi)))
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_init_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_init_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_sdk = pilot_sdk_bind(&g_sdk_storage, api);
    g_started = 1;

    struct vmod_config cfg = load_config(g_sdk);
    int saved = cfg.mode;
    int boot_mode = vmod_boot_target(saved, VMOD_STOCK_BOOT_DIAGNOSTIC);
    g_desired_mode = boot_mode;
    g_vmode_options[0].value = boot_mode;
    __atomic_store_n(&g_native_menu_enabled, cfg.native_menu ? 1 : 0, __ATOMIC_RELEASE);
    g_vmode_options[4].value = cfg.native_menu ? 1 : 0;
    __atomic_store_n(&g_og2k_100p_desired, cfg.og2k_100p, __ATOMIC_RELEASE);
    g_vmode_options[1].value = cfg.og2k_100p;
    if (VMOD_STOCK_BOOT_DIAGNOSTIC) {
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "VMOD_DIAG_STOCK_BOOT saved=%d active=%d async_lcd=off config=preserved", saved, boot_mode);
        pm_emit_log(api, msg);
    }
    update_format_labels(VMODE_STOCK);
    set_lv_spec_mode(api, VMODE_STOCK);

    const PilotUiMenuSpec menu_spec = {
        .struct_size = sizeof(PilotUiMenuSpec),
        .options = g_vmode_options,
        .option_count = sizeof(g_vmode_options) / sizeof(g_vmode_options[0]),
        .langs = kVmodeLangs,
        .lang_count = sizeof(kVmodeLangs) / sizeof(kVmodeLangs[0]),
        .on_lang_change = NULL,
        .lang_user = NULL,
    };
    PilotStatus ust = pilot_ui_register_menu(MODULE_SO_NAME, &menu_spec);
    if (ust != PILOT_STATUS_OK) {
        char msg[96];
        snprintf(msg, sizeof(msg), "VMOD_MENU_REG_FAIL status=%d", (int)ust);
        pm_emit_log(api, msg);
    } else {
        char msg[96];
        snprintf(msg, sizeof(msg), "VMOD_MENU_READY mode=%d(%s)", boot_mode, kModeNames[boot_mode]);
        pm_emit_log(api, msg);
    }

    const PilotUiNativeOptionExt fmt_ext = {
        .struct_size = sizeof(PilotUiNativeOptionExt),
        .group_id = VMOD_NATIVE_FMT_GROUP_ID,
        .extra_count = VMODE_COUNT - 1u,
        .extra_labels = &kModeNames[1],
        .extra_values = kNativeFmtExtraValues,
        .is_visible = vmod_native_fmt_is_visible,
        .get_override_value = vmod_native_fmt_get_override,
        .on_apply = vmod_native_fmt_on_apply,
        .user = NULL,
    };
    if (pilot_ui_register_native_option_ext(&fmt_ext) == PILOT_STATUS_OK) {
        g_native_fmt_ext_ready = 1;
        update_format_labels(VMODE_STOCK);
        pm_emit_log(api, "VMOD_NATIVE_FMT_EXT ok=1 group=0x22 extra=5");
    }
    pthread_mutex_unlock(&g_init_lock);

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, vmode_worker, 0);
    pthread_attr_destroy(&attr);
    if (rc != 0) return PILOT_STATUS_SYSTEM;
    return PILOT_STATUS_OK;
}
