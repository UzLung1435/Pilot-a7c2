/* A7 C II (ILCE-7CM2 2.01) still-mode PPLUT 3D LUT module.
 *
 * Ported from the working A6700 FW 2.00 pplut_still donor:
 *  - AP: 3-site IPC/disp bypass in set_base_picture_setting_i / set_disp_lut_i
 *        (0x0352C6D8, 0x0352C630, 0x0352C5BC), plus config-gated unlocks:
 *        haita (0x05245DE8..E18), lutgate (0x0303DE48, 16B), nodeflags
 *        (0x059B2B70..D98 +0x04/+0x14/+0x26/+0x2C), fn80 (0x01BB97DC/A4/6C/34),
 *        and displut (0x0352C5A0, 0x034EBB00).
 *  - CP: CC color route (0x0023FBF8 -> 0x0023FEB0) + Gamma (0x0042B220),
 *        Tanzaku capture MLUT stub (0x481080/0x4814A4/0x4814AC), and Still LiveView
 *        VFX0+MLUT stub (9 hooks incl. pool selector 0xB1F5A6) inside 0xC644A0.
 *
 * Everything is RAM-only.  A cold boot restores stock firmware.
 *
 * config.txt (module-scoped):
 *   enable=0    0 = read-only diagnostics (safe default)
 *   cp=0        1 = install CP CC/Gamma + TZ + LV stubs (requires enable=1)
 *   cc=1        1 = patch CP CC route + Gamma (used when cp=1)
 *   lv=1        0=off, 1=LiveView MLUT on (single), 2=bypass (used when cp=1)
 *   haita=0     1 = zero PRM_HAITA_setting_picture_profile_system_mode counts
 *   lutgate=0   1 = patch is_lut_effective (16B at 0x0303DE48)
 *   nodeflags=0 1 = enable PPLUT1..4 availability flags (+0x04/+0x14/+0x26/+0x2C)
 *   fn80=0      1 = route PPLUT1..4 fn80 getters to PP11's byte (+0x20)
 *   displut=0   1 = apply display LUT bypass (0x0352C5A0, 0x034EBB00)
 *   mode=0      0=crop+4 ports, 1=crop+P0, 2=crop+P1, 3=raw+P0, 4=raw+P1,
 *               5=load bypass only
 *   crop=1      1 = apply MLUT_SetHV crop fix
 */
#include "pilot.h"
#include "pilot_mod_util.h"
#include "a7c2_cp_stub.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MOD_TAG "A7C2PPLUT"

struct code_patch4 {
    uint64_t off;              /* VA relative to appFw.so base */
    uint8_t  stock[4];
    uint8_t  patch[4];
};

/* AP IPC/LUT gate bypass (set_base_picture_setting_i + set_disp_lut_i). */
static const struct code_patch4 kIpcSites[3] = {
    { 0x0352C6D8ULL, { 0xA5u, 0x30u, 0x00u, 0x51u }, { 0xDAu, 0xFFu, 0xFFu, 0x17u } }, /* sub w5,w5,#0xc -> b 0x352c640 */
    { 0x0352C630ULL, { 0x60u, 0x00u, 0x80u, 0x52u }, { 0x24u, 0x00u, 0x00u, 0x14u } }, /* mov w0,#3 -> b 0x352c6c0 */
    { 0x0352C5BCULL, { 0x21u, 0x30u, 0x9Fu, 0x1Au }, { 0xC2u, 0xFFu, 0xFFu, 0x54u } }, /* csel w1,w1,wzr,lo -> b.cs 0x352c594 */
};

/* Display LUT exposure bypass (set_disp_lut_i + video_server_set_disp_lut). */
static const struct code_patch4 kDispLutSites[2] = {
    { 0x0352C5A0ULL, { 0xC5u, 0x20u, 0x00u, 0x39u }, { 0xC0u, 0x20u, 0x00u, 0x39u } }, /* strb w5,[x6,#8] -> strb w0,[x6,#8] */
    { 0x034EBB00ULL, { 0x00u, 0x01u, 0x00u, 0x54u }, { 0x09u, 0x01u, 0x00u, 0x54u } }, /* b.eq 0x34ebb20 -> b.ls 0x34ebb20 */
};

/* is_lut_effective @ 0x0303DE48 (16B): allow w0==2 and shift cmp w0,#6 -> #4. */
#define AP_IS_LUT_EFF_OFF 0x0303DE48ULL
static const uint8_t kLutEffStock[16] = {
    0x1Fu, 0x0Cu, 0x00u, 0x71u, 0xC0u, 0x00u, 0x00u, 0x54u,
    0x03u, 0x02u, 0x00u, 0x54u, 0x1Fu, 0x18u, 0x00u, 0x71u,
};
static const uint8_t kLutEffPatch[16] = {
    0x00u, 0x08u, 0x00u, 0x51u, 0x1Fu, 0x04u, 0x00u, 0x71u,
    0xA9u, 0x00u, 0x00u, 0x54u, 0x1Fu, 0x10u, 0x00u, 0x71u,
};

/* PRM_setting_picture_profile fn80 getters (PP11 @ 0x01BB9814 reads +0x20;
 * PPLUT1..4 @ 0x01BB97DC/A4/6C/34 read +0x21..+0x24 -> patch to +0x20). */
static const struct code_patch4 kFn80Sites[4] = {
    { 0x01BB97DCULL, { 0x14u, 0x84u, 0x40u, 0x39u }, { 0x14u, 0x80u, 0x40u, 0x39u } }, /* PPLUT1: +0x21 -> +0x20 */
    { 0x01BB97A4ULL, { 0x14u, 0x88u, 0x40u, 0x39u }, { 0x14u, 0x80u, 0x40u, 0x39u } }, /* PPLUT2: +0x22 -> +0x20 */
    { 0x01BB976CULL, { 0x14u, 0x8Cu, 0x40u, 0x39u }, { 0x14u, 0x80u, 0x40u, 0x39u } }, /* PPLUT3: +0x23 -> +0x20 */
    { 0x01BB9734ULL, { 0x14u, 0x90u, 0x40u, 0x39u }, { 0x14u, 0x80u, 0x40u, 0x39u } }, /* PPLUT4: +0x24 -> +0x20 */
};

/* PRM_HAITA_setting_picture_profile_system_mode static action counts in
 * .data.rel.ro (step 0x10): [4, 4, 5, 4] -> 0. */
static const struct code_patch4 kHaitaSites[4] = {
    { 0x05245DE8ULL, { 0x04u, 0x00u, 0x00u, 0x00u }, { 0x00u, 0x00u, 0x00u, 0x00u } },
    { 0x05245DF8ULL, { 0x04u, 0x00u, 0x00u, 0x00u }, { 0x00u, 0x00u, 0x00u, 0x00u } },
    { 0x05245E08ULL, { 0x05u, 0x00u, 0x00u, 0x00u }, { 0x00u, 0x00u, 0x00u, 0x00u } },
    { 0x05245E18ULL, { 0x04u, 0x00u, 0x00u, 0x00u }, { 0x00u, 0x00u, 0x00u, 0x00u } },
};

/* MLUT_SetHV crop fix (post-crop fp+0x30/0x34 instead of +0x20/0x24). */
static const uint8_t kHv0Stock[2] = { 0x01u, 0x6Au };
static const uint8_t kHv0Patch[2] = { 0x01u, 0x6Bu };
static const uint8_t kHv1Stock[2] = { 0x40u, 0x6Au };
static const uint8_t kHv1Patch[2] = { 0x40u, 0x6Bu };

/* Verified A7 C II AP .bss offsets (relative to appFw.so base) & CP SHM/VFX. */
#define AP_SYSMODE_OFF    0x07E5D428ULL
#define AP_LOGSHOOT_OFF   0x07E6E478ULL
#define AP_DISPLUT_OFF    0x07E6FB60ULL
#define AP_PP_VAL_OFF     0x07E70620ULL
#define AP_LUTSLOT0_OFF   0x07EEBFF8ULL
#define CP_SHM_BASE_VA    0x0165A720ULL
#define CP_ULUT_VA        0x0165A788ULL
#define CP_ULUT_SEQ_VA    0x0165A7E0ULL
#define CP_BASEPIC_VA     0x0165B218ULL
#define CP_VFX_CTRL_VA    0x01A7E538ULL

static const PilotApi *g_api;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_base;
static int g_started;
static int g_enabled;
/* CP injection is OFF by default.  A7 C II CP panic leaves no AP log, so it
 * must be enabled explicitly via config.txt cp=1 after the AP-only step is
 * verified stable. */
static int g_cp_enable;
static int g_cc_enable = 1;
static int g_haita_enable;
static int g_lutgate_enable;
static int g_nodeflags_enable;
static int g_fn80_enable;
static int g_displut_enable;
static int g_mode;
static int g_lv_mode = 1;
static int g_crop = 1;
static int g_ap_done;
static int g_cp_done;
static uint32_t g_last_magic;
static uint32_t g_last_xfer;
static uint32_t g_last_loads;
static uint32_t g_last_tz_flags;
static uint32_t g_last_tz_rc;
static uint32_t g_last_lv_magic;
static uint32_t g_last_lv_frames;
static uint32_t g_last_lv_fail;
static uint64_t g_state_va;

struct pplut_diag_snap {
    uint32_t sm;
    uint32_t lg;
    uint32_t dl;
    uint32_t pp;
    uint32_t slots[4];
    uint32_t bp[2];
    uint32_t ulut[6];
    uint32_t useq;
    uint32_t vc[4];
    uint32_t cc_br;
    uint16_t gam_w0;
    uint32_t tz_w0;
    uint32_t lv_w0;
};
static struct pplut_diag_snap g_last_diag;
static int g_has_diag;

/* PRM_setting_picture_profile value nodes v=12..15 (PPLUT1..4) in .data.rel.ro
 * (PP11 at 0x059B2AB8, step 0xB8). Availability bytes: +0x04/+0x14/+0x26/+0x2C. */
static const uint64_t kPplutNodes[4] = {
    0x059B2B70ULL, 0x059B2C28ULL, 0x059B2CE0ULL, 0x059B2D98ULL,
};
/* PRM_setting_picture_profile enum list entries v=12..15 at 0x5ACD360 (step 0x10). */
static const uint64_t kPpNodes[4] = {
    0x05ACD360ULL, 0x05ACD370ULL, 0x05ACD380ULL, 0x05ACD390ULL,
};
static uint8_t g_last_nodes[4][0x30];
static uint8_t g_last_pp[4][0x50];
static int g_nodes_logged;

static const uint64_t kStateCandidates[] = {
    0x01B80000ULL, 0x01B70000ULL, 0x01B60000ULL, 0x01B50000ULL,
    0x01B40000ULL, 0x01B30000ULL, 0x01B20000ULL, 0x01B10000ULL,
    0x01B00000ULL, 0x01AF0000ULL, 0x01AE0000ULL, 0x01810000ULL,
    0x01800000ULL, 0x01700000ULL, 0x01ABD800ULL,
};

PILOT_DECLARE_MODULE_MODEL();


static void logf_line(const PilotApi *api, const char *fmt, ...)
{
    char line[384];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (api && api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);
    else if (api && api->log && api->log->print)
        (void)api->log->print(line);
}


static int patch_bytes(const PilotApi *api, uint64_t addr,
                       const uint8_t *stock, const uint8_t *patch, size_t len)
{
    uint8_t cur[16];

    if (!api || !api->memory_read || !api->memory_patch || len == 0 || len > sizeof(cur))
        return -1;
    if (api->memory_read((uintptr_t)addr, cur, len) != PILOT_STATUS_OK)
        return -1;
    if (memcmp(cur, patch, len) == 0)
        return 0;
    if (memcmp(cur, stock, len) != 0)
        return -2;
    return api->memory_patch((uintptr_t)addr, stock, patch, len) == PILOT_STATUS_OK ? 0 : -3;
}


static int cp_blob_idempotent(const PilotApi *api, uint64_t va,
                              const uint8_t *stock, const uint8_t *patch,
                              size_t len, int *applied)
{
    uint8_t cur[2560];
    PilotStatus rc;

    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch ||
        len == 0 || len > sizeof(cur))
        return -1;
    rc = api->cp_mem->read(va, cur, len);
    if (rc != PILOT_STATUS_OK)
        return -1;
    if (memcmp(cur, patch, len) == 0)
        return 0;
    if (memcmp(cur, stock, len) != 0)
        return -2;
    rc = api->cp_mem->patch(va, stock, patch, len);
    if (rc == PILOT_STATUS_OK && applied)
        ++*applied;
    return rc == PILOT_STATUS_OK ? 0 : -3;
}


static int cp_word_idempotent(const PilotApi *api, uint64_t va,
                              const void *stock, const void *patch, size_t len)
{
    uint8_t cur[8];
    PilotStatus rc;

    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch ||
        len == 0 || len > sizeof(cur))
        return -1;
    rc = api->cp_mem->read(va, cur, len);
    if (rc != PILOT_STATUS_OK)
        return -1;
    if (memcmp(cur, patch, len) == 0)
        return 0;
    if (memcmp(cur, stock, len) != 0)
        return -2;
    return api->cp_mem->patch(va, stock, patch, len) == PILOT_STATUS_OK ? 0 : -3;
}


/* Patch a table of 4-byte sites forward on enable, reverse on disable. */
static int patch4_table(const PilotApi *api, const struct code_patch4 *sites,
                        size_t count, int enable)
{
    if (!g_base)
        return -1;
    for (size_t k = 0; k < count; ++k) {
        size_t i = enable ? k : (count - 1u - k);
        const struct code_patch4 *s = &sites[i];
        int r = patch_bytes(api, g_base + s->off,
                            enable ? s->stock : s->patch,
                            enable ? s->patch : s->stock, 4);
        if (r != 0)
            return r;
    }
    return 0;
}


static int nodeflags_apply(const PilotApi *api, int enable)
{
    static const uint64_t offs[4] = { 0x04ULL, 0x14ULL, 0x26ULL, 0x2CULL };
    uint8_t one = 1u, zero = 0u;
    int applied = 0, skipped = 0, failed = 0;

    if (!api || !g_base || !api->memory_read || !api->memory_patch)
        return -1;
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            uint64_t va = g_base + kPplutNodes[i] + offs[j];
            uint8_t cur = 0xFF;
            if (api->memory_read((uintptr_t)va, &cur, 1) != PILOT_STATUS_OK) {
                ++failed;
                continue;
            }
            if (enable) {
                if (cur == 1u) { ++skipped; continue; }
                if (cur != 0u) { ++failed; continue; }
                if (api->memory_patch((uintptr_t)va, &zero, &one, 1) == PILOT_STATUS_OK)
                    ++applied;
                else
                    ++failed;
            } else {
                if (cur == 0u) { ++skipped; continue; }
                if (cur != 1u) { ++failed; continue; }
                if (api->memory_patch((uintptr_t)va, &one, &zero, 1) == PILOT_STATUS_OK)
                    ++applied;
                else
                    ++failed;
            }
        }
    }
    if (applied || failed)
        logf_line(api, MOD_TAG " nodeflags=%d app=%d sk=%d fail=%d",
                  enable, applied, skipped, failed);
    return failed ? -3 : 0;
}


static int lutgate_apply(const PilotApi *api, int enable)
{
    if (!g_base)
        return -1;
    return patch_bytes(api, g_base + AP_IS_LUT_EFF_OFF,
                       enable ? kLutEffStock : kLutEffPatch,
                       enable ? kLutEffPatch : kLutEffStock,
                       sizeof(kLutEffStock));
}


static int fn80_apply(const PilotApi *api, int enable)
{
    return patch4_table(api, kFn80Sites, 4, enable);
}


static int haita_apply(const PilotApi *api, int enable)
{
    return patch4_table(api, kHaitaSites, 4, enable);
}


static int ap_gate_apply(const PilotApi *api, int enable)
{
    return patch4_table(api, kIpcSites, 3, enable);
}


static int displut_apply(const PilotApi *api, int enable)
{
    return patch4_table(api, kDispLutSites, 2, enable);
}


static int find_state_area(const PilotApi *api, uint64_t *out)
{
    uint8_t block[A7C2_LV_TOTAL_BYTES];
    int reported = 0;

    if (!api || !api->cp_mem || !api->cp_mem->read || !out)
        return -1;
    for (size_t i = 0; i < sizeof(kStateCandidates) / sizeof(kStateCandidates[0]); ++i) {
        uint64_t va = kStateCandidates[i];
        int zero = 1;
        uint32_t magic = 0;

        if (api->cp_mem->read(va, block, sizeof(block)) != PILOT_STATUS_OK)
            continue;
        memcpy(&magic, block, 4);
        for (size_t j = 0; j < sizeof(block); ++j) {
            if (block[j] != 0) { zero = 0; break; }
        }
        if (zero && magic == 0) {
            pm_sleep_ms(20u);
            if (api->cp_mem->read(va, block, sizeof(block)) != PILOT_STATUS_OK)
                continue;
            for (size_t j = 0; j < sizeof(block); ++j) {
                if (block[j] != 0) { zero = 0; break; }
            }
        }
        if (zero || magic == A7C2_TZ_MAGIC) {
            *out = va;
            logf_line(api, MOD_TAG " state_va=0x%llx (zero=%d magic=%d)",
                      (unsigned long long)va, zero, magic == A7C2_TZ_MAGIC);
            return 0;
        }
        if (!reported) {
            logf_line(api, MOD_TAG " state_conflict 0x%llx %02x%02x%02x%02x",
                      (unsigned long long)va, block[0], block[1], block[2], block[3]);
            reported++;
        }
    }
    return -2;
}


static int cp_install(const PilotApi *api, int *applied)
{
    uint8_t zeros[A7C2_LV_TOTAL_BYTES];
    uint8_t ctrl[24];
    uint32_t cur_magic = 0;
    uint32_t mode = (uint32_t)g_mode;
    uint32_t enable = 1u;
    uint32_t lv_mode = (uint32_t)g_lv_mode;
    uint32_t lv_gen = 1u;
    uint32_t tz_ptr, lv_ptr;
    int rc;

    if (!api || !(api->feature_flags & PILOT_FEATURE_CP_MEMORY) ||
        !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch)
        return -1;

    if (!g_state_va && find_state_area(api, &g_state_va) != 0) {
        logf_line(api, MOD_TAG " no_clean_state_area");
        return -3;
    }

    tz_ptr = (uint32_t)g_state_va;
    lv_ptr = (uint32_t)(g_state_va + A7C2_LV_STATE_OFF);
    if (api->cp_mem->read(A7C2_TZ_CTRL_VA, ctrl, sizeof(ctrl)) != PILOT_STATUS_OK)
        return -4;
    if (memcmp(ctrl, kA7C2TzCtrlStock, sizeof(ctrl)) != 0) {
        uint32_t existing_tz = 0;
        memcpy(&existing_tz, ctrl + 8, 4);
        if (existing_tz != tz_ptr) {
            logf_line(api, MOD_TAG " ctrl_area_conflict va=0x%llx ptr=0x%x",
                      (unsigned long long)A7C2_TZ_CTRL_VA, existing_tz);
            return -4;
        }
    }

    if (api->cp_mem->read(g_state_va, &cur_magic, 4) != PILOT_STATUS_OK)
        return -5;
    if (cur_magic != A7C2_TZ_MAGIC) {
        memset(zeros, 0, sizeof(zeros));
        if (api->cp_mem->write(g_state_va, zeros, sizeof(zeros)) != PILOT_STATUS_OK)
            return -5;
    }
    if (api->cp_mem->write(A7C2_TZ_STATE_PTR_VA, &tz_ptr, 4) != PILOT_STATUS_OK ||
        api->cp_mem->write(A7C2_LV_STATE_PTR_VA, &lv_ptr, 4) != PILOT_STATUS_OK)
        return -6;

    if (g_cc_enable) {
        rc = cp_blob_idempotent(api, A7C2_CC_ROUTE_VA, kA7C2CcRouteStock,
                                kA7C2CcRoutePatch, A7C2_CC_ROUTE_LEN, applied);
        if (rc == 0)
            rc = cp_word_idempotent(api, A7C2_GAM_PROBE_VA, kA7C2GamStock, kA7C2GamPatch, 2);
        if (rc == 0)
            rc = cp_word_idempotent(api, A7C2_CC_ENTRY_VA, kA7C2CcEntryStock, kA7C2CcEntryPatch, 4);
        if (rc) {
            logf_line(api, MOD_TAG " cc_patch_rc=%d", rc);
            return -11;
        }
    }

    rc = cp_blob_idempotent(api, A7C2_TZ_STUB_VA, kA7C2TzCaveStock,
                            kA7C2TzCavePatch, A7C2_TZ_STUB_LEN, applied);
    if (rc)
        return -6;

    if (api->cp_mem->write(A7C2_TZ_MODE_VA, &mode, 4) != PILOT_STATUS_OK)
        return -7;

    if (g_crop) {
        rc = cp_word_idempotent(api, A7C2_MLUT_HV0_VA, kHv0Stock, kHv0Patch, 2);
        if (rc == 0)
            rc = cp_word_idempotent(api, A7C2_MLUT_HV1_VA, kHv1Stock, kHv1Patch, 2);
        if (rc) {
            uint8_t b0[2] = { 0, 0 }, b1[2] = { 0, 0 };
            (void)api->cp_mem->read(A7C2_MLUT_HV0_VA, b0, 2);
            (void)api->cp_mem->read(A7C2_MLUT_HV1_VA, b1, 2);
            logf_line(api, MOD_TAG " crop_patch_rc=%d at=%02x%02x/%02x%02x",
                      rc, b0[0], b0[1], b1[0], b1[1]);
            return -8;
        }
    }

    for (size_t i = 0; i < A7C2_TZ_HOOK_COUNT; ++i) {
        rc = cp_word_idempotent(api, kA7C2TzHookVa[i],
                                kA7C2TzHookStock[i], kA7C2TzHookPatch[i], 4);
        if (rc) {
            logf_line(api, MOD_TAG " tz_hook[%u]_rc=%d", (unsigned)i, rc);
            return -9;
        }
    }

    if (api->cp_mem->write(A7C2_TZ_ENABLE_VA, &enable, 4) != PILOT_STATUS_OK)
        return -10;

    if (g_lv_mode > 0) {
        rc = cp_blob_idempotent(api, A7C2_LV_STUB_VA, kA7C2LvCaveStock,
                                kA7C2LvCavePatch, A7C2_LV_STUB_LEN, applied);
        if (rc) {
            logf_line(api, MOD_TAG " lv_stub_rc=%d", rc);
            return -12;
        }
        if (api->cp_mem->write(A7C2_LV_LUTGEN_VA, &lv_gen, 4) != PILOT_STATUS_OK ||
            api->cp_mem->write(A7C2_LV_MODE_VA, &lv_mode, 4) != PILOT_STATUS_OK)
            return -13;
        for (size_t i = 2u; i < A7C2_LV_HOOK_COUNT; ++i) {
            rc = cp_word_idempotent(api, kA7C2LvHookVa[i],
                                    kA7C2LvHookStock[i], kA7C2LvHookPatch[i], 4);
            if (rc) {
                logf_line(api, MOD_TAG " lv_hook[%u]_rc=%d", (unsigned)i, rc);
                return -14;
            }
        }
        for (size_t i = 2u; i > 0u; --i) {
            size_t idx = i - 1u;
            rc = cp_word_idempotent(api, kA7C2LvHookVa[idx],
                                    kA7C2LvHookStock[idx], kA7C2LvHookPatch[idx], 4);
            if (rc) {
                logf_line(api, MOD_TAG " lv_hook[%u]_rc=%d", (unsigned)idx, rc);
                return -14;
            }
        }
    }
    return 0;
}


static void __attribute__((unused)) cp_disable(const PilotApi *api)
{
    uint32_t zero = 0;

    if (!api || !api->cp_mem || !api->cp_mem->write)
        return;
    (void)api->cp_mem->write(A7C2_LV_MODE_VA, &zero, 4);
    (void)api->cp_mem->write(A7C2_TZ_ENABLE_VA, &zero, 4);
    if (g_crop) {
        (void)cp_word_idempotent(api, A7C2_MLUT_HV0_VA, kHv0Patch, kHv0Stock, 2);
        (void)cp_word_idempotent(api, A7C2_MLUT_HV1_VA, kHv1Patch, kHv1Stock, 2);
    }
}


static void log_state(const PilotApi *api, const uint8_t *st)
{
    uint32_t w[A7C2_TZ_STATE_WORDS];
    uint32_t magic;

    memcpy(w, st, sizeof(w));
    memcpy(&magic, w, 4);
    if (magic != A7C2_TZ_MAGIC)
        return;
    if (w[1] == g_last_xfer && w[15] == g_last_loads &&
        w[13] == g_last_tz_flags && w[10] == g_last_tz_rc &&
        magic == g_last_magic)
        return;
    g_last_xfer = w[1];
    g_last_loads = w[15];
    g_last_tz_flags = w[13];
    g_last_tz_rc = w[10];
    g_last_magic = magic;
    logf_line(api, MOD_TAG " tz magic=%08x xfer=%u loads=%u mode=%u rc_pre=%x/rc_u3d=%x/"
              "cb=%u/%x wait=%u ei=%x post=%x l3d=%x,%x reg=%x,%x sz=%x,%x "
              "in=%ux%u crop=%ux%u",
              magic, w[1], w[15], w[22], w[8], w[9], w[7], w[6], w[12], w[23],
              w[11], w[10], w[4], w[5], w[13], w[16], w[17],
              w[18] >> 16, w[18] & 0xFFFFu, w[19] >> 16, w[19] & 0xFFFFu);
}


static void log_lv_state(const PilotApi *api, const uint8_t *st)
{
    uint32_t w[A7C2_LV_STATE_WORDS];
    uint32_t magic;

    memcpy(w, st, sizeof(w));
    memcpy(&magic, w, 4);
    if (magic != A7C2_LV_MAGIC)
        return;
    if (magic == g_last_lv_magic && w[5] == g_last_lv_frames && w[9] == g_last_lv_fail && w[5] > 2u)
        return;
    g_last_lv_magic = magic;
    g_last_lv_frames = w[5];
    g_last_lv_fail = w[9];
    logf_line(api, MOD_TAG " lv md=%u gen=%x s=%u e=%u ml=%u cb=%u fail=%x "
              "rc=p:%x,u:%x(%u/%x),x:%x,r:%x wh=%ux%u fmt=%x pool=%x sz=%x "
              "dst=%x/%x vdf=%u/%u(%x,%x)",
              w[1], w[2], w[3], w[5], w[6], w[21], w[9],
              w[23], w[24], w[19], w[20], w[26], w[28],
              w[30] >> 16, w[30] & 0xFFFFu, w[31] >> 16, w[43], w[32],
              w[36], w[37], w[49], w[50], w[51], w[33]);
}


static uint32_t read_ap_u32(const PilotApi *api, uint64_t off)
{
    uint32_t v = 0xFFFFFFFFu;
    if (api && g_base && api->memory_read)
        (void)api->memory_read((uintptr_t)(g_base + off), &v, 4);
    return v;
}


static void log_diag_snap(const PilotApi *api)
{
    struct pplut_diag_snap d;

    if (!api || !g_base)
        return;
    memset(&d, 0xFF, sizeof(d));
    d.sm = read_ap_u32(api, AP_SYSMODE_OFF);
    d.lg = read_ap_u32(api, AP_LOGSHOOT_OFF);
    d.dl = read_ap_u32(api, AP_DISPLUT_OFF);
    d.pp = read_ap_u32(api, AP_PP_VAL_OFF);
    for (size_t i = 0; i < 4; ++i)
        d.slots[i] = read_ap_u32(api, AP_LUTSLOT0_OFF + i * 0x30ULL);

    if ((api->feature_flags & PILOT_FEATURE_CP_MEMORY) && api->cp_mem && api->cp_mem->read) {
        (void)api->cp_mem->read(CP_BASEPIC_VA, d.bp, sizeof(d.bp));
        (void)api->cp_mem->read(CP_ULUT_VA, d.ulut, sizeof(d.ulut));
        (void)api->cp_mem->read(CP_ULUT_SEQ_VA, &d.useq, sizeof(d.useq));
        (void)api->cp_mem->read(CP_VFX_CTRL_VA, d.vc, sizeof(d.vc));
        (void)api->cp_mem->read(A7C2_CC_ENTRY_VA, &d.cc_br, sizeof(d.cc_br));
        (void)api->cp_mem->read(A7C2_GAM_PROBE_VA, &d.gam_w0, sizeof(d.gam_w0));
        (void)api->cp_mem->read(kA7C2TzHookVa[0], &d.tz_w0, sizeof(d.tz_w0));
        (void)api->cp_mem->read(kA7C2LvHookVa[0], &d.lv_w0, sizeof(d.lv_w0));
    }

    if (g_has_diag && memcmp(&d, &g_last_diag, sizeof(d)) == 0)
        return;
    g_last_diag = d;
    g_has_diag = 1;
    logf_line(api, MOD_TAG " diag sm=%u lg=%u dl=%u pp=%u sl=%u,%u,%u,%u "
              "bp=%u,%u ulut=%x,%x(%x,%x) seq=%u vc=%x,%x,%x,%x cc=%08x gam=%04x tz=%08x lv=%08x",
              d.sm, d.lg, d.dl, d.pp, d.slots[0], d.slots[1], d.slots[2], d.slots[3],
              d.bp[0], d.bp[1], d.ulut[0], d.ulut[2], d.ulut[4], d.ulut[5],
              d.useq, d.vc[0], d.vc[1], d.vc[2], d.vc[3],
              d.cc_br, (unsigned)d.gam_w0, d.tz_w0, d.lv_w0);
}


static void log_nodes(const PilotApi *api, int force)
{
    uint8_t block[0x30];
    int changed = 0;

    if (!api || !g_base || !api->memory_read)
        return;
    for (size_t i = 0; i < 4; ++i) {
        char hex[0x30 * 2 + 1];
        if (api->memory_read((uintptr_t)(g_base + kPplutNodes[i]), block, sizeof(block)) != PILOT_STATUS_OK)
            continue;
        if (!force && memcmp(block, g_last_nodes[i], sizeof(block)) == 0)
            continue;
        memcpy(g_last_nodes[i], block, sizeof(block));
        for (size_t j = 0; j < sizeof(block); ++j)
            snprintf(hex + j * 2, 3, "%02x", block[j]);
        hex[sizeof(block) * 2] = '\0';
        logf_line(api, MOD_TAG " node[%u]@0x%llx %s f04=%02x f14=%02x f26=%02x f2c=%02x",
                  (unsigned)i, (unsigned long long)kPplutNodes[i], hex,
                  block[0x04], block[0x14], block[0x26], block[0x2C]);
        changed++;
    }
    if (changed)
        g_nodes_logged++;
}


static void log_actions(const PilotApi *api, int force)
{
    static const uint64_t vas[] = {
        0x05245DE0ULL, 0x05245DF0ULL, 0x05245E00ULL, 0x05245E10ULL,
    };
    static uint8_t cache[sizeof(vas) / sizeof(vas[0])][0x20];
    uint8_t p[0x20];

    if (!api || !g_base || !api->memory_read)
        return;
    for (size_t k = 0; k < sizeof(vas) / sizeof(vas[0]); ++k) {
        char hex[0x20 * 2 + 1];
        if (!vas[k])
            continue;
        if (api->memory_read((uintptr_t)(g_base + vas[k]), p, sizeof(p)) != PILOT_STATUS_OK)
            continue;
        if (!force && memcmp(p, cache[k], sizeof(p)) == 0)
            continue;
        memcpy(cache[k], p, sizeof(p));
        for (size_t j = 0; j < sizeof(p); ++j)
            snprintf(hex + j * 2, 3, "%02x", p[j]);
        hex[sizeof(p) * 2] = '\0';
        logf_line(api, MOD_TAG " act[%u]@0x%llx %s", (unsigned)k,
                  (unsigned long long)(g_base + vas[k]), hex);
    }
}


static void log_pp_nodes(const PilotApi *api, int force)
{
    uint8_t entry[0x10];

    if (!api || !g_base || !api->memory_read)
        return;
    /* SAFETY: the old version dereferenced entry[0..7] as a heap pointer and
     * read 0x40 bytes from it.  That runtime heap read is what crashed the
     * camera (log always stopped right after ppnode[0]->0x7f...).  Reading a
     * heap pointer that is being freed/reallocated faults the AP.  Only read
     * the fixed, file-backed node slots themselves from now on. */
    for (size_t i = 0; i < 4; ++i) {
        if (api->memory_read((uintptr_t)(g_base + kPpNodes[i]), entry, 0x10) != PILOT_STATUS_OK)
            continue;
        if (!force && memcmp(entry, g_last_pp[i], sizeof(entry)) == 0)
            continue;
        memcpy(g_last_pp[i], entry, sizeof(entry));
        {
            char hex[0x10 * 2 + 1];
            for (size_t j = 0; j < sizeof(entry); ++j)
                snprintf(hex + j * 2, 3, "%02x", entry[j]);
            hex[sizeof(entry) * 2] = '\0';
            logf_line(api, MOD_TAG " ppnode[%u]@0x%llx %s (heap-deref disabled)",
                      (unsigned)i, (unsigned long long)kPpNodes[i], hex);
        }
    }
}


static void *watchdog(void *unused)
{
    const PilotApi *api = g_api;
    uint8_t state[A7C2_TZ_STATE_WORDS * 4];
    uint8_t lv_state[A7C2_LV_STATE_WORDS * 4];
    int last_ap = g_ap_done ? 0 : -1;
    int last_cp = g_cp_done ? 0 : -1;
    unsigned tick = 0;

    (void)unused;
    for (;;) {
        pm_sleep_ms(1000u);
        ++tick;
        pthread_mutex_lock(&g_lock);
        if (!g_enabled) {
            pthread_mutex_unlock(&g_lock);
            continue;
        }
        if (g_haita_enable)
            (void)haita_apply(api, 1);
        if (g_lutgate_enable)
            (void)lutgate_apply(api, 1);
        if (g_nodeflags_enable)
            (void)nodeflags_apply(api, 1);
        if (g_fn80_enable)
            (void)fn80_apply(api, 1);
        if (g_displut_enable)
            (void)displut_apply(api, 1);
        if (last_ap != 0) {
            int r = ap_gate_apply(api, 1);
            if (r == 0) {
                last_ap = 0;
                g_ap_done = 1;
                logf_line(api, MOD_TAG " ap_gate=ok");
            }
        }
        if (g_cp_enable && g_cp_done && api->cp_mem && api->cp_mem->read) {
            uint8_t cur[4];
            if (g_cc_enable &&
                api->cp_mem->read(A7C2_CC_ENTRY_VA, cur, 4) == PILOT_STATUS_OK &&
                memcmp(cur, kA7C2CcEntryStock, 4) == 0)
                last_cp = -1;
            else if (api->cp_mem->read(kA7C2TzHookVa[0], cur, 4) == PILOT_STATUS_OK &&
                     memcmp(cur, kA7C2TzHookStock[0], 4) == 0)
                last_cp = -1;
            else if (g_lv_mode > 0 &&
                     api->cp_mem->read(kA7C2LvHookVa[0], cur, 4) == PILOT_STATUS_OK &&
                     memcmp(cur, kA7C2LvHookStock[0], 4) == 0)
                last_cp = -1;
        }
        if (g_cp_enable && g_ap_done && last_cp != 0) {
            int applied = 0;
            int r = cp_install(api, &applied);
            if (r == 0) {
                last_cp = 0;
                g_cp_done = 1;
                logf_line(api, MOD_TAG " cp_install=ok applied=%d", applied);
            }
        }
        if (g_cp_done && api->cp_mem && api->cp_mem->read) {
            if (api->cp_mem->read(g_state_va, state, sizeof(state)) == PILOT_STATUS_OK)
                log_state(api, state);
            if (g_lv_mode > 0 &&
                api->cp_mem->read(g_state_va + A7C2_LV_STATE_OFF,
                                  lv_state, sizeof(lv_state)) == PILOT_STATUS_OK)
                log_lv_state(api, lv_state);
        }
        log_diag_snap(api);
        /* Camera crashed with per-second probing; keep all read-only probes
         * at a 5-second cadence. */
        if (tick % 5u == 0) {
            log_nodes(api, 0);
            log_pp_nodes(api, 0);
            log_actions(api, 0);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}


static void read_config(const PilotApi *api)
{
    static char buf[4096];
    PilotStatus rc;
    size_t n = 0;

    /* Fail-safe: no config means no patches at all. */
    g_enabled = 0;
    g_cp_enable = 0;
    g_cc_enable = 1;
    g_haita_enable = 0;
    g_lutgate_enable = 0;
    g_nodeflags_enable = 0;
    g_fn80_enable = 0;
    g_displut_enable = 0;
    g_mode = 0;
    g_lv_mode = 1;
    g_crop = 1;
    if (!api || !api->file || !api->file->read) {
        logf_line(api, MOD_TAG " config=no_api");
        return;
    }
    memset(buf, 0, sizeof(buf));
    rc = api->file->read(api->file, "config.txt", buf, sizeof(buf) - 1);
    if (rc != PILOT_STATUS_OK) {
        logf_line(api, MOD_TAG " config=FAIL rc=%d (defaults: no patch)", (int)rc);
        return;
    }
    n = strlen(buf);
    logf_line(api, MOD_TAG " config=ok bytes=%u", (unsigned)n);

    /* Line-based parsing: ignore '#', blank lines and inline comments. */
    for (char *line = buf; *line;) {
        char *end = strchr(line, '\n');
        char *next;
        char *hash;
        size_t len;
        if (!end)
            end = line + strlen(line);
        next = *end ? end + 1 : end;
        len = (size_t)(end - line);
        line[len] = '\0';
        hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        while (*line == ' ' || *line == '\t' || *line == '\r')
            ++line;
        if (!strncmp(line, "enable=", 7))
            g_enabled = (line[7] == '1') ? 1 : 0;
        else if (!strncmp(line, "cp=", 3))
            g_cp_enable = (line[3] == '1') ? 1 : 0;
        else if (!strncmp(line, "cc=", 3))
            g_cc_enable = (line[3] == '0') ? 0 : 1;
        else if (!strncmp(line, "haita=", 6))
            g_haita_enable = (line[6] == '1') ? 1 : 0;
        else if (!strncmp(line, "lutgate=", 8))
            g_lutgate_enable = (line[8] == '1') ? 1 : 0;
        else if (!strncmp(line, "nodeflags=", 10))
            g_nodeflags_enable = (line[10] == '1') ? 1 : 0;
        else if (!strncmp(line, "fn80=", 5))
            g_fn80_enable = (line[5] == '1') ? 1 : 0;
        else if (!strncmp(line, "displut=", 8))
            g_displut_enable = (line[8] == '1') ? 1 : 0;
        else if (!strncmp(line, "mode=", 5) && line[5] >= '0' && line[5] <= '5')
            g_mode = line[5] - '0';
        else if (!strncmp(line, "lv=", 3) && line[3] >= '0' && line[3] <= '2')
            g_lv_mode = line[3] - '0';
        else if (!strncmp(line, "crop=", 5))
            g_crop = (line[5] == '0') ? 0 : 1;
        line = next;
    }
}


__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    pthread_t tid;
    int applied = 0;

    if (!api || api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_started = 1;
    g_base = pm_find_so_base("appFw.so");
    read_config(api);
    logf_line(api, MOD_TAG " init base=0x%llx enable=%d cp=%d cc=%d lv=%d haita=%d lutgate=%d nodeflags=%d fn80=%d displut=%d mode=%d crop=%d",
              (unsigned long long)g_base, g_enabled, g_cp_enable, g_cc_enable, g_lv_mode,
              g_haita_enable, g_lutgate_enable, g_nodeflags_enable, g_fn80_enable,
              g_displut_enable, g_mode, g_crop);

    if (g_enabled && g_haita_enable && g_base) {
        int r = haita_apply(api, 1);
        logf_line(api, r == 0 ? MOD_TAG " haita=ok" : MOD_TAG " haita=FAIL rc=%d", r);
    }

    if (g_enabled && g_lutgate_enable && g_base) {
        int r = lutgate_apply(api, 1);
        logf_line(api, r == 0 ? MOD_TAG " lutgate=ok" : MOD_TAG " lutgate=FAIL rc=%d", r);
    }
    if (g_enabled && g_nodeflags_enable && g_base) {
        (void)nodeflags_apply(api, 1);
    }
    if (g_enabled && g_fn80_enable && g_base) {
        int r = fn80_apply(api, 1);
        logf_line(api, r == 0 ? MOD_TAG " fn80=ok" : MOD_TAG " fn80=FAIL rc=%d", r);
    }
    if (g_enabled && g_displut_enable && g_base) {
        int r = displut_apply(api, 1);
        logf_line(api, r == 0 ? MOD_TAG " displut=ok" : MOD_TAG " displut=FAIL rc=%d", r);
    }

    if (g_enabled && g_base) {
        int r = ap_gate_apply(api, 1);
        if (r == 0) {
            g_ap_done = 1;
            logf_line(api, MOD_TAG " ap_gate=ok");
        } else {
            logf_line(api, MOD_TAG " ap_gate=FAIL rc=%d", r);
        }
        if (g_cp_enable && g_ap_done) {
            r = cp_install(api, &applied);
            if (r == 0) {
                g_cp_done = 1;
                logf_line(api, MOD_TAG " cp_install=ok applied=%d", applied);
            } else {
                logf_line(api, MOD_TAG " cp_install=FAIL rc=%d", r);
            }
        }
    } else if (!g_base) {
        logf_line(api, MOD_TAG " no_appfw_base");
    }

    if (g_base) {
        log_nodes(api, 1);
        log_pp_nodes(api, 1);
        log_actions(api, 1);
        log_diag_snap(api);
    }

    if (g_enabled && g_base) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, watchdog, NULL) != 0)
            logf_line(api, MOD_TAG " watchdog_create_failed");
        pthread_attr_destroy(&attr);
    }
    pthread_mutex_unlock(&g_lock);
    return PILOT_STATUS_OK;
}
