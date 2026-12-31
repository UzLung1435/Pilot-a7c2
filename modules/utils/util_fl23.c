/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: MIT
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * A7C II FL2/FL3 workflow reference: https://github.com/MDHan/a7c2-fl23-macos
 * ILCE-6700 FW 2.00 port and patch tables: Himpq / FireHydrant (fl2_fl3).
 */
/* Pilot Utils sub-tool: FL2 / FL3 + SD Card Color Filter (.bin) Hot-Swap
 *
 * Target: Sony ILCE-6700 (FW 2.00)
 *   1. AP (appFw.so + 0x34E5604, 112 B): Custom5+ST -> CP 19, Custom6+ST -> CP 20
 *   2. CP (cp_mem, 48 spans = 4,456 B): cp.delta 33 windows + selector0 (0x0023DF0A)
 *   3. Color Units (cp_mem):
 *        - 0x02a40001 -> CP RAM 0x016F1094 (8,192 B)
 *        - 0x02a4000d -> CP RAM 0x016F3594 (28,672 B)
 *      Custom 5+ST and Custom 6+ST independently select Off, FL2, FL3,
 *      or a filters.json preset with SD color units and optional gamma LUT.
 *      All layers auto-detect pre-flashed (PREPATCHED) state and only revert
 *      spans owned by this module.
 */

#define _GNU_SOURCE
#include "pilot_utils.h"
#include "pilot_mod_util.h"
#include "pilot_ui.h"
#include "cp_targets/cp_target_a6700_fw200.h"
#include "fl23_tables.h"

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define FL23_CP_CHUNK      256u
#define FL23_GAMMA_VA      0x011D82B8u
#define FL23_GAMMA_SIZE    2304u /* 4x 576B Gamma LUT curves (0x011D82B8..0x011D8BB8, pure data) */
#define FL23_U01_IDX_C5    0x1237u
#define FL23_U01_IDX_C6    0x1238u
#define FL23_U01_SLOT_BASE 0x1250u
#define FL23_U01_SLOT_SIZE 64u
#define FL23_U0D_IDX_C5    0x01CDu
#define FL23_U0D_IDX_C6    0x01CEu
#define FL23_U0D_SLOT_BASE 0x01E0u
#define FL23_U0D_SLOT_SIZE 768u
#define FL23_C5_SLOT       23u
#define FL23_C6_SLOT       25u
#define FL23_RID_C5_VIRT   0x02FF0005u
#define FL23_RID_C6_VIRT   0x02FF0006u
#define FL23_AP_LOOK_RID_HOOK_OFF 0x22D0520ULL
#define FL23_AP_LOOK_RID_TBL_OFF  0x3745588ULL
#define FL23_MAX_PRESETS   16u
#define FL23_CP_DATA_SPAN_START 31u
#define FL23_CP_L1_IDX_11       0x11u
#define FL23_CP_L2_IDX_D8       0xD8u
#define FL23_CP_L2_POOL_MIN     0x01AD8000u
#define FL23_CP_L2_POOL_MAX     0x01ADFC00u
#define FL23_CP_PTE_D8_EXP      0x011D841Fu
#define FL23_CP_PTE_D9_NEW      0x011D941Fu
#define FL23_CP_PTE_DA_EXP      0x011DA41Fu
#define FL23_CP_DCACHE_START    0x011D82C0u
#define FL23_CP_DCACHE_END      0x011D9280u
#define FL23_CP_DCACHE_CI_FN    0x006106B0u
#define FL23_CP_CACHE_OBJ_VA    0x019DF78Cu
#define FL23_GAMMA_BOUNDARY_LEN 8u

#ifndef FL23_FIND_APPFW_BASE
#define FL23_FIND_APPFW_BASE() pm_find_so_base("appFw.so")
#endif
#ifndef FL23_SKIP_TITLE_HOOK
#define FL23_SKIP_TITLE_HOOK 0
#endif

static uint64_t g_title_tramp_va = 0u;
static int      g_title_hook_on  = 0;

enum {
    FL23_PRESET_OFF         = 0,
    FL23_PRESET_BUILTIN_FL2 = 1,
    FL23_PRESET_BUILTIN_FL3 = 2,
    FL23_PRESET_SD_START    = 3
};

typedef struct {
    char name[32];
    char unit01[96];
    char unit0d[96];
    char gamma[96];
} Fl23Preset;

static Fl23Preset  g_presets[FL23_MAX_PRESETS];
static const char *g_preset_labels[FL23_MAX_PRESETS];
static size_t      g_preset_count = 0u;

static int patch_ap_u32(uint64_t va, uint32_t expected, uint32_t replacement, int is_exec)
{
    uint32_t cur = 0u;
    memcpy(&cur, (const void *)(uintptr_t)va, sizeof(cur));
    if (cur == replacement)
        return 1;
    if (cur != expected)
        return 0;
    uint64_t p_start = va & ~(PM_PAGE_SIZE - 1ULL);
    int prot_after = is_exec ? (PROT_READ | PROT_EXEC) : PROT_READ;
    if (mprotect((void *)(uintptr_t)p_start, PM_PAGE_SIZE,
                 is_exec ? (PROT_READ | PROT_WRITE | PROT_EXEC) : (PROT_READ | PROT_WRITE)) != 0)
        return 0;
    memcpy((void *)(uintptr_t)va, &replacement, sizeof(replacement));
    if (is_exec)
        __builtin___clear_cache((char *)(uintptr_t)va, (char *)(uintptr_t)(va + 4u));
    (void)mprotect((void *)(uintptr_t)p_start, PM_PAGE_SIZE, prot_after);
    return 1;
}

static void update_title_hook(uint64_t ap_base, int c5_on, int c6_on)
{
    if (!ap_base || FL23_SKIP_TITLE_HOOK)
        return;

    uint64_t hook_va = ap_base + FL23_AP_LOOK_RID_HOOK_OFF;
    if (!c5_on && !c6_on) {
        if (g_title_hook_on) {
            uint32_t b_insn = 0u;
            if (g_title_tramp_va && pilot_ap_encode_branch(hook_va, g_title_tramp_va, 0, &b_insn))
                (void)patch_ap_u32(hook_va, b_insn, 0xa9bf7bfdu, 1);
            g_title_hook_on = 0;
        }
        return;
    }

    PilotApHookHub *hub = pilot_ap_hub_acquire();
    PilotApProcMaps maps;
    if (!hub || !pilot_ap_load_maps(&maps))
        return;

    if (!g_title_tramp_va) {
        uint64_t first = (hook_va > 0x07000000ULL) ? (hook_va - 0x07000000ULL) : 0x10000ULL;
        uint64_t last  = hook_va + 0x07000000ULL;
        if (!pilot_ap_pool_alloc(hub, &maps, first, last, 32u * 4u, 16u, NULL, NULL,
                                 &g_title_tramp_va, NULL))
            return;
    }

    uint64_t tbl = ap_base + FL23_AP_LOOK_RID_TBL_OFF;
    uint32_t code[32];
    size_t n = 0u;
    code[n++] = 0xa9be7bfdu; /* stp x29, x30, [sp, #-32]! */
    code[n++] = 0x910003fdu; /* mov x29, sp */
    code[n++] = 0xf9000bf3u; /* str x19, [sp, #16] (64-bit!) */
    code[n++] = 0x2a0103f3u; /* mov w19, w1 */
    code[n++] = 0xf9400002u; /* ldr x2, [x0] */
    code[n++] = 0xf943c442u; /* ldr x2, [x2, #1928] */
    code[n++] = 0xd63f0040u; /* blr x2 */
    code[n++] = 0x350000e0u; /* cbnz w0, +7 -> normal (idx 14) */
    code[n++] = 0x5280d722u; /* mov w2, #0x6b9 (Custom 5) */
    code[n++] = 0x6b02027fu; /* cmp w19, w2 */
    code[n++] = c5_on ? 0x54000180u : 0xd503201fu; /* b.eq +12 -> c5_hit (idx 22) */
    code[n++] = 0x5280d742u; /* mov w2, #0x6ba (Custom 6) */
    code[n++] = 0x6b02027fu; /* cmp w19, w2 */
    code[n++] = c6_on ? 0x540001c0u : 0xd503201fu; /* b.eq +14 -> c6_hit (idx 27) */
    /* idx 14: normal */
    code[n++] = 0xf9400bf3u; /* ldr x19, [sp, #16] */
    code[n++] = 0xa8c27bfdu; /* ldp x29, x30, [sp], #32 */
    code[n++] = 0xd2800001u | (((uint32_t)((tbl >>  0) & 0xffffu)) << 5);
    code[n++] = 0xf2a00001u | (((uint32_t)((tbl >> 16) & 0xffffu)) << 5);
    code[n++] = 0xf2c00001u | (((uint32_t)((tbl >> 32) & 0xffffu)) << 5);
    code[n++] = 0xf2e00001u | (((uint32_t)((tbl >> 48) & 0xffffu)) << 5);
    code[n++] = 0xb860d820u; /* ldr w0, [x1, w0, sxtw #2] */
    code[n++] = 0xd65f03c0u; /* ret */
    /* idx 22: c5_hit */
    code[n++] = 0xf9400bf3u; /* ldr x19, [sp, #16] */
    code[n++] = 0xa8c27bfdu; /* ldp x29, x30, [sp], #32 */
    code[n++] = 0x528000a0u; /* mov w0, #0x0005 */
    code[n++] = 0x72a05fe0u; /* movk w0, #0x02ff, lsl #16 */
    code[n++] = 0xd65f03c0u; /* ret */
    /* idx 27: c6_hit */
    code[n++] = 0xf9400bf3u; /* ldr x19, [sp, #16] */
    code[n++] = 0xa8c27bfdu; /* ldp x29, x30, [sp], #32 */
    code[n++] = 0x528000c0u; /* mov w0, #0x0006 */
    code[n++] = 0x72a05fe0u; /* movk w0, #0x02ff, lsl #16 */
    code[n++] = 0xd65f03c0u; /* ret */

    if (!pilot_ap_pool_write(hub, g_title_tramp_va, code, n * 4u))
        return;

    uint32_t b_insn = 0u;
    if (pilot_ap_encode_branch(hook_va, g_title_tramp_va, 0, &b_insn) &&
        patch_ap_u32(hook_va, 0xa9bf7bfdu, b_insn, 1))
        g_title_hook_on = 1;
}

static int apply_title_overrides(uint64_t ap_base, const char *c5_name, const char *c6_name)
{
    int ro = 1;
    if (c5_name) {
        if (pilot_ui_set_rid_override(FL23_RID_C5_SHORT, c5_name) != PILOT_STATUS_OK) ro = 0;
        if (pilot_ui_set_rid_override(FL23_RID_C5_VIRT,  c5_name) != PILOT_STATUS_OK) ro = 0;
    } else {
        (void)pilot_ui_set_rid_override(FL23_RID_C5_SHORT, NULL);
        (void)pilot_ui_set_rid_override(FL23_RID_C5_VIRT,  NULL);
    }
    if (c6_name) {
        if (pilot_ui_set_rid_override(FL23_RID_C6_SHORT, c6_name) != PILOT_STATUS_OK) ro = 0;
        if (pilot_ui_set_rid_override(FL23_RID_C6_VIRT,  c6_name) != PILOT_STATUS_OK) ro = 0;
    } else {
        (void)pilot_ui_set_rid_override(FL23_RID_C6_SHORT, NULL);
        (void)pilot_ui_set_rid_override(FL23_RID_C6_VIRT,  NULL);
    }
    update_title_hook(ap_base, c5_name != NULL, c6_name != NULL);
    return (c5_name || c6_name) ? ro : 0;
}

enum {
    FL23_COLOR_NONE = 0,
    FL23_COLOR_BUILTIN = 1,
    FL23_COLOR_SD_BIN = 2
};

typedef struct {
    int     active;
    int     ap_owned;
    int     ap_parked;
    uint8_t cp_owned[ARRAY_LEN(kFl23CpSpans)];
    int     color_mode;
    uint8_t color_owned[ARRAY_LEN(kFl23ColorSpans)];
    int     sd_has_u01;
    int     sd_has_u0d;
    int     sd_has_gamma;
    uint8_t u01_saved[FL23_UNIT01_SIZE];
    uint8_t u01_target[FL23_UNIT01_SIZE];
    uint8_t u0d_saved[FL23_UNIT0D_SIZE];
    uint8_t u0d_target[FL23_UNIT0D_SIZE];
    uint8_t gamma_saved[FL23_GAMMA_SIZE];
    uint8_t gamma_target[FL23_GAMMA_SIZE];
} Fl23Runtime;

static Fl23Runtime g_fl23;
static volatile int g_fl23_busy = 0;

static int patch_ap_window(uint64_t va, const uint8_t *expected, const uint8_t *replacement)
{
    const uint8_t *cur = (const uint8_t *)(uintptr_t)va;
    if (memcmp(cur, expected, FL23_AP_LEN) != 0)
        return 0;

    uint64_t p_start = va & ~(PM_PAGE_SIZE - 1ULL);
    uint64_t p_end   = (va + FL23_AP_LEN + PM_PAGE_SIZE - 1ULL) & ~(PM_PAGE_SIZE - 1ULL);
    size_t   p_len   = (size_t)(p_end - p_start);

    if (mprotect((void *)(uintptr_t)p_start, p_len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return 0;

    memcpy((void *)(uintptr_t)va, replacement, FL23_AP_LEN);
    __builtin___clear_cache((char *)(uintptr_t)va, (char *)(uintptr_t)(va + FL23_AP_LEN));
    (void)mprotect((void *)(uintptr_t)p_start, p_len, PROT_READ | PROT_EXEC);
    return memcmp((const void *)(uintptr_t)va, replacement, FL23_AP_LEN) == 0;
}

static int cp_read_buf(const PilotCpMemApi *cp, uint32_t va, uint8_t *out, size_t len)
{
    for (size_t off = 0; off < len; off += FL23_CP_CHUNK) {
        size_t n = len - off;
        if (n > FL23_CP_CHUNK)
            n = FL23_CP_CHUNK;
        if (cp->read(va + (uint32_t)off, out + off, n) != PILOT_STATUS_OK)
            return 0;
    }
    return 1;
}

static int cp_patch_diff(const PilotCpMemApi *cp, uint32_t base_va,
                         const uint8_t *cur, const uint8_t *target, size_t len,
                         size_t *patched_bytes_out)
{
    size_t i = 0;
    size_t written = 0;
    while (i < len) {
        if (cur[i] == target[i]) {
            ++i;
            continue;
        }
        size_t end = i + 1u;
        while (end < len && (end - i) < FL23_CP_CHUNK) {
            if (cur[end] != target[end]) {
                ++end;
                continue;
            }
            /* Merge small <=4B equal gaps to reduce UIPC calls */
            size_t look = end + 1u;
            while (look < len && (look - end) <= 4u && cur[look] == target[look])
                ++look;
            if (look < len && (look - end) <= 4u && (look - i) < FL23_CP_CHUNK)
                end = look + 1u;
            else
                break;
        }
        size_t slen = end - i;
        if (cp->patch(base_va + (uint32_t)i, cur + i, target + i, slen) != PILOT_STATUS_OK)
            return 0;
        written += slen;
        i = end;
    }
    if (patched_bytes_out)
        *patched_bytes_out += written;
    return 1;
}

static int wait_cp_ready(const PilotApi *api)
{
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch)
        return 0;
    uint32_t probe = 0u;
    for (uint32_t t = 0; t < 50u; ++t) {
        if (api->cp_mem->read(kFl23CpSpans[0].va, &probe, sizeof(probe)) == PILOT_STATUS_OK)
            return 1;
        pm_sleep_ms(100u);
    }
    return 0;
}

/* Thumb-2 CP scratch stub (0x00C12FC0, 64 B): map L2[0xD9] = 0x011D941F
 * if currently 0x00000000, flush TLB (local + IS), then chain orig 0x005D5B90. */
static const uint8_t kFl23MapPageStubTemplate[64] = {
    0x1Fu, 0xB5u,                         /* push {r0, r1, r2, r3, r4, lr} */
    0x45u, 0xF6u, 0x90u, 0x33u,           /* movw r3, #0x5b90 */
    0xC0u, 0xF2u, 0x5Du, 0x03u,           /* movt r3, #0x005d */
    0x98u, 0x47u,                         /* blx  r3 */
    0xEFu, 0xF3u, 0x00u, 0x84u,           /* mrs  r4, cpsr */
    0x72u, 0xB6u,                         /* cpsid i */
    0x09u, 0x48u,                         /* ldr  r0, [pc, #0x24] -> +56 (l2_pte_d9_va) */
    0x09u, 0x49u,                         /* ldr  r1, [pc, #0x24] -> +60 (0x011D941F) */
    0x02u, 0x68u,                         /* ldr  r2, [r0] */
    0x52u, 0xB9u,                         /* cbnz r2, +0x14 */
    0x01u, 0x60u,                         /* str  r1, [r0] */
    0xBFu, 0xF3u, 0x4Fu, 0x8Fu,           /* dsb  sy */
    0x08u, 0xEEu, 0x17u, 0x2Fu,           /* mcr  p15, 0, r2, c8, c7, 0 (TLBIALL) */
    0x08u, 0xEEu, 0x13u, 0x2Fu,           /* mcr  p15, 0, r2, c8, c3, 0 (TLBIALLIS) */
    0xBFu, 0xF3u, 0x4Fu, 0x8Fu,           /* dsb  sy */
    0xBFu, 0xF3u, 0x6Fu, 0x8Fu,           /* isb  sy */
    0x84u, 0xF3u, 0x00u, 0x81u,           /* msr  cpsr_c, r4 */
    0x1Fu, 0xBDu,                         /* pop  {r0, r1, r2, r3, r4, pc} */
    0x00u, 0xBFu,                         /* nop */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +56: l2_pte_d9_va */
    0x1Fu, 0x94u, 0x1Du, 0x01u,           /* +60: 0x011D941F */
};

/* Thumb-2 CP scratch stub (0x00C12FC0, 48 B): invoke Sony RTOS
 * dcache_clean_inval_range(0x019DF78C, va, len) @ 0x006106B0 twice (L1 + PL310 L2),
 * after chaining orig 0x005D5B90. */
static const uint8_t kFl23DcacheFlushStubTemplate[48] = {
    0x1Fu, 0xB5u,                         /* push {r0, r1, r2, r3, r4, lr} */
    0x45u, 0xF6u, 0x90u, 0x33u,           /* movw r3, #0x5b90 */
    0xC0u, 0xF2u, 0x5Du, 0x03u,           /* movt r3, #0x005d */
    0x98u, 0x47u,                         /* blx  r3 */
    0x04u, 0x4Cu,                         /* ldr  r4, [pc, #0x10] -> +32 (0x006106B0) */
    0x05u, 0x48u,                         /* ldr  r0, [pc, #0x14] -> +36 (0x019DF78C) */
    0x05u, 0x49u,                         /* ldr  r1, [pc, #0x14] -> +40 (va) */
    0x06u, 0x4Au,                         /* ldr  r2, [pc, #0x18] -> +44 (len) */
    0xA0u, 0x47u,                         /* blx  r4 */
    0x03u, 0x48u,                         /* ldr  r0, [pc, #0x0c] -> +36 (0x019DF78C) */
    0x03u, 0x49u,                         /* ldr  r1, [pc, #0x0c] -> +40 (va) */
    0x04u, 0x4Au,                         /* ldr  r2, [pc, #0x10] -> +44 (len) */
    0xA0u, 0x47u,                         /* blx  r4 */
    0x1Fu, 0xBDu,                         /* pop  {r0, r1, r2, r3, r4, pc} */
    0xB0u, 0x06u, 0x61u, 0x00u,           /* +32: 0x006106B0 */
    0x8Cu, 0xF7u, 0x9Du, 0x01u,           /* +36: 0x019DF78C */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +40: va */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +44: len */
};

/* Thumb-2 CP scratch stub (0x00C12FC0, 64 B): atomically under cpsid i write
 * 8 bytes from CP CPU to dst_va (sharing 32B cache line 0x011D82A0..0x011D82BF
 * with Sony .data globals) and flush L1 + PL310 L2 via 0x006106B0. */
static const uint8_t kFl23Write8AndFlushStubTemplate[64] = {
    0x1Fu, 0xB5u,                         /* push {r0, r1, r2, r3, r4, lr} */
    0x45u, 0xF6u, 0x90u, 0x33u,           /* movw r3, #0x5b90 */
    0xC0u, 0xF2u, 0x5Du, 0x03u,           /* movt r3, #0x005d */
    0x98u, 0x47u,                         /* blx  r3 */
    0xEFu, 0xF3u, 0x00u, 0x84u,           /* mrs  r4, cpsr */
    0x72u, 0xB6u,                         /* cpsid i */
    0x06u, 0x48u,                         /* ldr  r0, [pc, #0x18] -> +44 (dst_va) */
    0x06u, 0x49u,                         /* ldr  r1, [pc, #0x18] -> +48 (w0) */
    0x07u, 0x4Au,                         /* ldr  r2, [pc, #0x1c] -> +52 (w1) */
    0x01u, 0x60u,                         /* str  r1, [r0] */
    0x42u, 0x60u,                         /* str  r2, [r0, #4] */
    0x01u, 0x46u,                         /* mov  r1, r0 */
    0x08u, 0x22u,                         /* movs r2, #8 */
    0x05u, 0x48u,                         /* ldr  r0, [pc, #0x14] -> +56 (0x019DF78C) */
    0x06u, 0x4Bu,                         /* ldr  r3, [pc, #0x18] -> +60 (0x006106B0) */
    0x98u, 0x47u,                         /* blx  r3 */
    0x84u, 0xF3u, 0x00u, 0x81u,           /* msr  cpsr_c, r4 */
    0x1Fu, 0xBDu,                         /* pop  {r0, r1, r2, r3, r4, pc} */
    0xB8u, 0x82u, 0x1Du, 0x01u,           /* +44: dst_va (0x011D82B8) */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +48: w0 */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +52: w1 */
    0x8Cu, 0xF7u, 0x9Du, 0x01u,           /* +56: 0x019DF78C */
    0xB0u, 0x06u, 0x61u, 0x00u,           /* +60: 0x006106B0 */
};

static int fl23_run_cp_scratch_stub_locked(const PilotApi *api,
                                          const PilotCpTargetConfig *cfg,
                                          const uint8_t *stub, size_t len)
{
    uint8_t zeros[64];
    if (!api || !api->cp_mem || !api->cp_mem->patch || !cfg || !stub ||
        len == 0u || len > sizeof(zeros) || len > cfg->uipc_scratch_size)
        return 0;

    memset(zeros, 0, len);
    if (api->cp_mem->patch((uint64_t)cfg->uipc_scratch_va, zeros, stub, len) != PILOT_STATUS_OK)
        return 0;

    PilotStatus rc = api->cp_mem->patch((uint64_t)cfg->trigger_site_va,
                                        cfg->trigger_orig_bytes,
                                        cfg->trigger_patch_bytes, 4u);
    if (rc == PILOT_STATUS_OK) {
        (void)api->cp_mem->patch((uint64_t)cfg->trigger_site_va,
                                 cfg->trigger_patch_bytes,
                                 cfg->trigger_orig_bytes, 4u);
    }
    (void)api->cp_mem->patch((uint64_t)cfg->uipc_scratch_va, stub, zeros, len);
    return rc == PILOT_STATUS_OK;
}

static int fl23_ensure_cp_page_mapped(const PilotApi *api, int *mapped_now_out,
                                      char *detail, size_t cap)
{
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    const PilotCpMemApi *cp = api->cp_mem;
    *mapped_now_out = 0;

    int lock_fd = -1;
    if (pilot_cpmem_lock_acquire(&lock_fd) != 0) {
        snprintf(detail, cap, "cp_lock_fail");
        return 0;
    }

    uint8_t l1_raw[4];
    if (cp->read((uint64_t)(cfg->heap_l1_base_va + FL23_CP_L1_IDX_11 * 4u),
                 l1_raw, sizeof(l1_raw)) != PILOT_STATUS_OK) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l1_rd_fail");
        return 0;
    }
    uint32_t l1_desc = pilot_cpmem_rd_le32(l1_raw);
    uint32_t l2_base = l1_desc & 0xFFFFFC00u;
    if ((l1_desc & 3u) != 1u || l2_base < FL23_CP_L2_POOL_MIN || l2_base > FL23_CP_L2_POOL_MAX) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l1_bad=0x%08x", l1_desc);
        return 0;
    }

    uint8_t pte_raw[12];
    uint32_t pte_d8_va = l2_base + FL23_CP_L2_IDX_D8 * 4u;
    uint32_t pte_d9_va = pte_d8_va + 4u;
    if (cp->read((uint64_t)pte_d8_va, pte_raw, sizeof(pte_raw)) != PILOT_STATUS_OK) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l2_rd_fail");
        return 0;
    }
    uint32_t pte_d8 = pilot_cpmem_rd_le32(pte_raw + 0u);
    uint32_t pte_d9 = pilot_cpmem_rd_le32(pte_raw + 4u);
    uint32_t pte_da = pilot_cpmem_rd_le32(pte_raw + 8u);
    if (pte_d8 != FL23_CP_PTE_D8_EXP || pte_da != FL23_CP_PTE_DA_EXP) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l2_adj_bad=0x%08x/0x%08x", pte_d8, pte_da);
        return 0;
    }
    if (pte_d9 == FL23_CP_PTE_D9_NEW) {
        pilot_cpmem_lock_release(lock_fd);
        return 1;
    }
    if (pte_d9 != 0u) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l2_pte_bad=0x%08x", pte_d9);
        return 0;
    }

    uint8_t stub[sizeof(kFl23MapPageStubTemplate)];
    memcpy(stub, kFl23MapPageStubTemplate, sizeof(stub));
    pilot_cpmem_wr_le32(stub + 56u, pte_d9_va);
    if (!fl23_run_cp_scratch_stub_locked(api, cfg, stub, sizeof(stub))) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l2_map_stub_fail");
        return 0;
    }

    uint8_t vraw[4];
    if (cp->read((uint64_t)pte_d9_va, vraw, sizeof(vraw)) != PILOT_STATUS_OK ||
        pilot_cpmem_rd_le32(vraw) != FL23_CP_PTE_D9_NEW) {
        pilot_cpmem_lock_release(lock_fd);
        snprintf(detail, cap, "l2_map_verify_fail");
        return 0;
    }

    *mapped_now_out = 1;
    pilot_cpmem_lock_release(lock_fd);
    return 1;
}

static int fl23_flush_cp_dcache(const PilotApi *api, uint32_t start_va, uint32_t end_va)
{
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    start_va &= ~31u;
    end_va = (end_va + 31u) & ~31u;
    if (start_va >= end_va)
        return 1;

    int lock_fd = -1;
    if (pilot_cpmem_lock_acquire(&lock_fd) != 0)
        return 0;

    uint8_t stub[sizeof(kFl23DcacheFlushStubTemplate)];
    memcpy(stub, kFl23DcacheFlushStubTemplate, sizeof(stub));
    pilot_cpmem_wr_le32(stub + 40u, start_va);
    pilot_cpmem_wr_le32(stub + 44u, end_va - start_va);
    int ok = fl23_run_cp_scratch_stub_locked(api, cfg, stub, sizeof(stub));
    pilot_cpmem_lock_release(lock_fd);
    return ok;
}

static int fl23_cp_write8_and_flush(const PilotApi *api, uint32_t dst_va,
                                    const uint8_t bytes8[FL23_GAMMA_BOUNDARY_LEN])
{
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    if (!bytes8)
        return 0;

    int lock_fd = -1;
    if (pilot_cpmem_lock_acquire(&lock_fd) != 0)
        return 0;

    uint8_t stub[sizeof(kFl23Write8AndFlushStubTemplate)];
    memcpy(stub, kFl23Write8AndFlushStubTemplate, sizeof(stub));
    pilot_cpmem_wr_le32(stub + 44u, dst_va);
    memcpy(stub + 48u, bytes8, FL23_GAMMA_BOUNDARY_LEN);
    int ok = fl23_run_cp_scratch_stub_locked(api, cfg, stub, sizeof(stub));
    pilot_cpmem_lock_release(lock_fd);
    return ok;
}

static size_t fl23_pair_second(size_t idx)
{
    switch (idx) {
    case 10u: case 15u: case 17u: case 19u: case 21u: case 29u:
        return idx + 1u;
    default:
        return 0u;
    }
}

static int fl23_is_pair_second(size_t idx)
{
    switch (idx) {
    case 11u: case 16u: case 18u: case 20u: case 22u: case 30u:
        return 1;
    default:
        return 0;
    }
}

static int patch_cp_code_pair(const PilotCpMemApi *cp, size_t idx_a, size_t idx_b,
                              size_t *cp_patched, size_t *cp_pre,
                              char *detail, size_t cap)
{
    const Fl23CpSpan *sa = &kFl23CpSpans[idx_a];
    const Fl23CpSpan *sb = &kFl23CpSpans[idx_b];
    size_t total_len = (size_t)(sb->va + sb->len - sa->va);
    size_t off_b = (size_t)(sb->va - sa->va);
    uint8_t cur[32], exp[32], rep[32];

    if (total_len > sizeof(cur))
        return 0;
    if (cp->read(sa->va, cur, total_len) != PILOT_STATUS_OK) {
        snprintf(detail, cap, "cp_read_fail idx=%zu", idx_a);
        return 0;
    }

    const uint8_t *sta = kFl23CpStockBlob + sa->offset;
    const uint8_t *paa = kFl23CpPatchBlob + sa->offset;
    const uint8_t *stb = kFl23CpStockBlob + sb->offset;
    const uint8_t *pab = kFl23CpPatchBlob + sb->offset;

    int a_pa = (memcmp(cur, paa, sa->len) == 0);
    int b_pa = (memcmp(cur + off_b, pab, sb->len) == 0);
    if (a_pa && b_pa) {
        *cp_pre += 2u;
        return 1;
    }

    int a_st = (memcmp(cur, sta, sa->len) == 0);
    int b_st = (memcmp(cur + off_b, stb, sb->len) == 0);
    if (!a_st || !b_st) {
        size_t bad_idx = a_st ? idx_b : idx_a;
        uint32_t bad_va = a_st ? sb->va : sa->va;
        snprintf(detail, cap, "cp_mismatch idx=%zu va=0x%08x", bad_idx, bad_va);
        return 0;
    }

    memcpy(exp, cur, total_len);
    memcpy(rep, cur, total_len);
    memcpy(exp, sta, sa->len);
    memcpy(exp + off_b, stb, sb->len);
    memcpy(rep, paa, sa->len);
    memcpy(rep + off_b, pab, sb->len);

    if (cp->patch(sa->va, exp, rep, total_len) != PILOT_STATUS_OK) {
        snprintf(detail, cap, "cp_patch_fail idx=%zu", idx_a);
        return 0;
    }

    g_fl23.cp_owned[idx_a] = 1u;
    g_fl23.cp_owned[idx_b] = 1u;
    *cp_patched += 2u;
    return 1;
}

static void revert_cp_code_owned(const PilotCpMemApi *cp)
{
    for (size_t i = FL23_CP_DATA_SPAN_START; i > 0u; --i) {
        size_t idx = i - 1u;
        if (fl23_is_pair_second(idx) && g_fl23.cp_owned[idx] && g_fl23.cp_owned[idx - 1u]) {
            const Fl23CpSpan *sa = &kFl23CpSpans[idx - 1u];
            const Fl23CpSpan *sb = &kFl23CpSpans[idx];
            size_t total_len = (size_t)(sb->va + sb->len - sa->va);
            size_t off_b = (size_t)(sb->va - sa->va);
            uint8_t cur[32], exp[32], rep[32];
            if (total_len <= sizeof(cur) && cp->read(sa->va, cur, total_len) == PILOT_STATUS_OK) {
                memcpy(exp, cur, total_len);
                memcpy(rep, cur, total_len);
                memcpy(exp, kFl23CpPatchBlob + sa->offset, sa->len);
                memcpy(exp + off_b, kFl23CpPatchBlob + sb->offset, sb->len);
                memcpy(rep, kFl23CpStockBlob + sa->offset, sa->len);
                memcpy(rep + off_b, kFl23CpStockBlob + sb->offset, sb->len);
                (void)cp->patch(sa->va, exp, rep, total_len);
            }
            g_fl23.cp_owned[idx] = 0u;
            g_fl23.cp_owned[idx - 1u] = 0u;
            --i;
            continue;
        }
        if (!g_fl23.cp_owned[idx])
            continue;
        const Fl23CpSpan *sp = &kFl23CpSpans[idx];
        (void)cp->patch(sp->va, kFl23CpPatchBlob + sp->offset,
                        kFl23CpStockBlob + sp->offset, sp->len);
        g_fl23.cp_owned[idx] = 0u;
    }
}

static void revert_cp_data_owned(const PilotApi *api)
{
    const PilotCpMemApi *cp = api->cp_mem;
    for (size_t i = ARRAY_LEN(kFl23CpSpans); i > FL23_CP_DATA_SPAN_START; --i) {
        size_t idx = i - 1u;
        if (!g_fl23.cp_owned[idx])
            continue;
        const Fl23CpSpan *sp = &kFl23CpSpans[idx];
        const uint8_t *pa = kFl23CpPatchBlob + sp->offset;
        const uint8_t *st = kFl23CpStockBlob + sp->offset;
        if (idx == FL23_CP_DATA_SPAN_START) {
            (void)cp->patch(sp->va + FL23_GAMMA_BOUNDARY_LEN,
                            pa + FL23_GAMMA_BOUNDARY_LEN,
                            st + FL23_GAMMA_BOUNDARY_LEN,
                            sp->len - FL23_GAMMA_BOUNDARY_LEN);
            (void)fl23_cp_write8_and_flush(api, FL23_GAMMA_VA, st);
        } else {
            (void)cp->patch(sp->va, pa, st, sp->len);
        }
        g_fl23.cp_owned[idx] = 0u;
    }
}

static void revert_color_owned(const PilotApi *api)
{
    const PilotCpMemApi *cp = api->cp_mem;
    static uint8_t s_cur[FL23_UNIT0D_SIZE];
    if (g_fl23.sd_has_gamma) {
        if (cp_read_buf(cp, FL23_GAMMA_VA, s_cur, FL23_GAMMA_SIZE)) {
            if (memcmp(s_cur + FL23_GAMMA_BOUNDARY_LEN,
                       g_fl23.gamma_saved + FL23_GAMMA_BOUNDARY_LEN,
                       FL23_GAMMA_SIZE - FL23_GAMMA_BOUNDARY_LEN) != 0) {
                (void)cp_patch_diff(cp, FL23_GAMMA_VA + FL23_GAMMA_BOUNDARY_LEN,
                                    s_cur + FL23_GAMMA_BOUNDARY_LEN,
                                    g_fl23.gamma_saved + FL23_GAMMA_BOUNDARY_LEN,
                                    FL23_GAMMA_SIZE - FL23_GAMMA_BOUNDARY_LEN, NULL);
            }
            if (memcmp(s_cur, g_fl23.gamma_saved, FL23_GAMMA_BOUNDARY_LEN) != 0)
                (void)fl23_cp_write8_and_flush(api, FL23_GAMMA_VA, g_fl23.gamma_saved);
        }
        g_fl23.sd_has_gamma = 0;
    }
    if (g_fl23.color_mode == FL23_COLOR_SD_BIN) {
        if (g_fl23.sd_has_u0d) {
            (void)fl23_flush_cp_dcache(api, FL23_UNIT0D_VA, FL23_UNIT0D_VA + FL23_UNIT0D_SIZE);
            if (cp_read_buf(cp, FL23_UNIT0D_VA, s_cur, FL23_UNIT0D_SIZE)) {
                (void)cp_patch_diff(cp, FL23_UNIT0D_VA, s_cur, g_fl23.u0d_saved,
                                    FL23_UNIT0D_SIZE, NULL);
                (void)fl23_flush_cp_dcache(api, FL23_UNIT0D_VA, FL23_UNIT0D_VA + FL23_UNIT0D_SIZE);
            }
        }
        if (g_fl23.sd_has_u01) {
            (void)fl23_flush_cp_dcache(api, FL23_UNIT01_VA, FL23_UNIT01_VA + FL23_UNIT01_SIZE);
            if (cp_read_buf(cp, FL23_UNIT01_VA, s_cur, FL23_UNIT01_SIZE)) {
                (void)cp_patch_diff(cp, FL23_UNIT01_VA, s_cur, g_fl23.u01_saved,
                                    FL23_UNIT01_SIZE, NULL);
                (void)fl23_flush_cp_dcache(api, FL23_UNIT01_VA, FL23_UNIT01_VA + FL23_UNIT01_SIZE);
            }
        }
    } else if (g_fl23.color_mode == FL23_COLOR_BUILTIN) {
        for (size_t i = ARRAY_LEN(kFl23ColorSpans); i > 0; --i) {
            size_t idx = i - 1u;
            if (!g_fl23.color_owned[idx])
                continue;
            const Fl23CpSpan *sp = &kFl23ColorSpans[idx];
            (void)cp->patch(sp->va, kFl23ColorPatchBlob + sp->offset,
                            kFl23ColorStockBlob + sp->offset, sp->len);
            g_fl23.color_owned[idx] = 0u;
        }
    }
    g_fl23.sd_has_u01 = 0;
    g_fl23.sd_has_u0d = 0;
    g_fl23.color_mode = FL23_COLOR_NONE;
}

static size_t load_sd_any(const PilotApi *api, const char *fname, uint8_t *buf, size_t cap)
{
    if (!api || !api->file || !api->file->read_bytes || !fname || !fname[0])
        return 0u;
    size_t got = 0u;
    if (api->file->read_bytes(api->file, fname, buf, cap, &got) != PILOT_STATUS_OK)
        return 0u;
    return got;
}

/* Minimal bounded JSON string extractor within [start, end). */
static int json_get_str(const char *start, const char *end, const char *key,
                        char *out, size_t out_cap)
{
    char pat[48];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0 || (size_t)pn >= sizeof(pat))
        return 0;
    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, pat);
        if (!hit || hit >= end)
            return 0;
        const char *q = hit + pn;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
            ++q;
        if (q < end && *q == ':') {
            ++q;
            while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
                ++q;
            if (q < end && *q == '"') {
                ++q;
                const char *s = q;
                while (q < end && *q != '"')
                    ++q;
                if (q < end && q > s) {
                    size_t len = (size_t)(q - s);
                    if (len >= out_cap)
                        len = out_cap - 1u;
                    memcpy(out, s, len);
                    out[len] = '\0';
                    return 1;
                }
            }
            return 0;
        }
        p = hit + pn;
    }
    return 0;
}

static int json_find_obj(const char *buf, const char *end, const char *key,
                         const char **obj_s, const char **obj_e)
{
    char pat[48];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0 || (size_t)pn >= sizeof(pat))
        return 0;
    const char *hit = strstr(buf, pat);
    if (!hit || hit >= end)
        return 0;
    const char *q = hit + pn;
    while (q < end && *q != '{' && *q != ',')
        ++q;
    if (q >= end || *q != '{')
        return 0;
    int depth = 0;
    const char *s = q;
    while (q < end) {
        if (*q == '{') ++depth;
        else if (*q == '}' && --depth == 0) {
            *obj_s = s;
            *obj_e = q + 1;
            return 1;
        }
        ++q;
    }
    return 0;
}

static void add_preset(const char *name, const char *u01, const char *u0d, const char *gamma)
{
    if (g_preset_count >= FL23_MAX_PRESETS || !name || !name[0])
        return;
    Fl23Preset *p = &g_presets[g_preset_count];
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", name);
    if (u01 && u01[0])
        snprintf(p->unit01, sizeof(p->unit01), "%s", u01);
    if (u0d && u0d[0])
        snprintf(p->unit0d, sizeof(p->unit0d), "%s", u0d);
    if (gamma && gamma[0])
        snprintf(p->gamma, sizeof(p->gamma), "%s", gamma);
    g_preset_labels[g_preset_count] = p->name;
    ++g_preset_count;
}

static void parse_filters_array(const char *buf, const char *end)
{
    const char *hit = strstr(buf, "\"filters\"");
    if (!hit || hit >= end)
        return;
    const char *q = hit + 9;
    while (q < end && *q != '[')
        ++q;
    if (q >= end || *q != '[')
        return;
    ++q;
    while (q < end && g_preset_count < FL23_MAX_PRESETS) {
        while (q < end && *q != '{' && *q != ']')
            ++q;
        if (q >= end || *q == ']')
            break;
        const char *obj_s = q;
        int depth = 0;
        while (q < end) {
            if (*q == '{') ++depth;
            else if (*q == '}' && --depth == 0) {
                ++q;
                break;
            }
            ++q;
        }
        const char *obj_e = q;
        char name[32] = {0}, u01[96] = {0}, u0d[96] = {0}, gamma[96] = {0};
        if (json_get_str(obj_s, obj_e, "name", name, sizeof(name))) {
            (void)json_get_str(obj_s, obj_e, "unit01", u01, sizeof(u01));
            (void)json_get_str(obj_s, obj_e, "unit0d", u0d, sizeof(u0d));
            (void)json_get_str(obj_s, obj_e, "gamma",  gamma, sizeof(gamma));
            if (u01[0] || u0d[0] || gamma[0])
                add_preset(name, u01, u0d, gamma);
        }
    }
}

void fl23_init_presets(const PilotApi *api)
{
    g_preset_count = 0u;
    add_preset("Off", NULL, NULL, NULL);
    add_preset("FL2", NULL, NULL, NULL);
    add_preset("FL3", NULL, NULL, NULL);

    char jbuf[4096];
    size_t got = 0u;
    if (!api || !api->file || !api->file->read_bytes ||
        api->file->read_bytes(api->file, "filters.json", jbuf, sizeof(jbuf) - 1u, &got) != PILOT_STATUS_OK ||
        got == 0u)
        return;
    jbuf[got] = '\0';
    const char *end = jbuf + got;

    size_t before = g_preset_count;
    parse_filters_array(jbuf, end);

    /* Fallback: also support custom5/custom6 objects if filters[] was not used */
    if (g_preset_count == before) {
        const char *c5_s = NULL, *c5_e = NULL;
        const char *c6_s = NULL, *c6_e = NULL;
        if (json_find_obj(jbuf, end, "custom5", &c5_s, &c5_e)) {
            char name[32] = "Custom5", u01[96] = {0}, u0d[96] = {0}, gamma[96] = {0};
            (void)json_get_str(c5_s, c5_e, "name", name, sizeof(name));
            (void)json_get_str(c5_s, c5_e, "unit01", u01, sizeof(u01));
            (void)json_get_str(c5_s, c5_e, "unit0d", u0d, sizeof(u0d));
            (void)json_get_str(c5_s, c5_e, "gamma",  gamma, sizeof(gamma));
            if (u01[0] || u0d[0] || gamma[0])
                add_preset(name, u01, u0d, gamma);
        }
        if (json_find_obj(jbuf, end, "custom6", &c6_s, &c6_e)) {
            char name[32] = "Custom6", u01[96] = {0}, u0d[96] = {0}, gamma[96] = {0};
            (void)json_get_str(c6_s, c6_e, "name", name, sizeof(name));
            (void)json_get_str(c6_s, c6_e, "unit01", u01, sizeof(u01));
            (void)json_get_str(c6_s, c6_e, "unit0d", u0d, sizeof(u0d));
            (void)json_get_str(c6_s, c6_e, "gamma",  gamma, sizeof(gamma));
            if (u01[0] || u0d[0] || gamma[0])
                add_preset(name, u01, u0d, gamma);
        }
    }
}

size_t fl23_get_choice_count(void)
{
    if (g_preset_count == 0u) {
        add_preset("Off", NULL, NULL, NULL);
        add_preset("FL2", NULL, NULL, NULL);
        add_preset("FL3", NULL, NULL, NULL);
    }
    return g_preset_count;
}

const char *const *fl23_get_choice_labels(void)
{
    (void)fl23_get_choice_count();
    return g_preset_labels;
}

static void apply_builtin_u01_slot(uint8_t *dst_u01, const uint8_t *saved_u01,
                                   uint32_t target_slot, int src_is_fl3)
{
    uint8_t tmp[FL23_UNIT01_SIZE];
    memcpy(tmp, saved_u01, FL23_UNIT01_SIZE);
    for (size_t i = 0; i < ARRAY_LEN(kFl23ColorSpans); ++i) {
        const Fl23CpSpan *sp = &kFl23ColorSpans[i];
        if (sp->va >= FL23_UNIT01_VA && sp->va + sp->len <= FL23_UNIT01_VA + FL23_UNIT01_SIZE) {
            memcpy(tmp + (sp->va - FL23_UNIT01_VA), kFl23ColorPatchBlob + sp->offset, sp->len);
        }
    }
    uint32_t src_slot = src_is_fl3 ? FL23_C6_SLOT : FL23_C5_SLOT;
    uint32_t idx_off  = (target_slot == FL23_C5_SLOT) ? FL23_U01_IDX_C5 : FL23_U01_IDX_C6;
    dst_u01[idx_off] = (uint8_t)target_slot;
    memcpy(dst_u01 + FL23_U01_SLOT_BASE + target_slot * FL23_U01_SLOT_SIZE,
           tmp + FL23_U01_SLOT_BASE + src_slot * FL23_U01_SLOT_SIZE,
           FL23_U01_SLOT_SIZE);
}

static void apply_builtin_u0d_slot(uint8_t *dst_u0d, const uint8_t *saved_u0d,
                                   uint32_t target_slot, int src_is_fl3)
{
    uint8_t tmp[FL23_UNIT0D_SIZE];
    memcpy(tmp, saved_u0d, FL23_UNIT0D_SIZE);
    for (size_t i = 0; i < ARRAY_LEN(kFl23ColorSpans); ++i) {
        const Fl23CpSpan *sp = &kFl23ColorSpans[i];
        if (sp->va >= FL23_UNIT0D_VA && sp->va + sp->len <= FL23_UNIT0D_VA + FL23_UNIT0D_SIZE) {
            memcpy(tmp + (sp->va - FL23_UNIT0D_VA), kFl23ColorPatchBlob + sp->offset, sp->len);
        }
    }
    uint32_t src_slot = src_is_fl3 ? FL23_C6_SLOT : FL23_C5_SLOT;
    uint32_t idx_off  = (target_slot == FL23_C5_SLOT) ? FL23_U0D_IDX_C5 : FL23_U0D_IDX_C6;
    dst_u0d[idx_off] = (uint8_t)target_slot;
    memcpy(dst_u0d + FL23_U0D_SLOT_BASE + target_slot * FL23_U0D_SLOT_SIZE,
           tmp + FL23_U0D_SLOT_BASE + src_slot * FL23_U0D_SLOT_SIZE,
           FL23_U0D_SLOT_SIZE);
}

static void apply_sd_u01_slot(const PilotApi *api, uint8_t *dst_u01, const uint8_t *saved_u01,
                              uint32_t target_slot, const char *path)
{
    static uint8_t s_tmp[FL23_UNIT01_SIZE];
    size_t n = load_sd_any(api, path, s_tmp, sizeof(s_tmp));
    uint32_t idx_off = (target_slot == FL23_C5_SLOT) ? FL23_U01_IDX_C5 : FL23_U01_IDX_C6;
    if (n == FL23_UNIT01_SIZE) {
        uint32_t src_slot = target_slot;
        if (target_slot == FL23_C6_SLOT &&
            memcmp(s_tmp + FL23_U01_SLOT_BASE + FL23_C6_SLOT * FL23_U01_SLOT_SIZE,
                   saved_u01 + FL23_U01_SLOT_BASE + FL23_C6_SLOT * FL23_U01_SLOT_SIZE,
                   FL23_U01_SLOT_SIZE) == 0 &&
            memcmp(s_tmp + FL23_U01_SLOT_BASE + FL23_C5_SLOT * FL23_U01_SLOT_SIZE,
                   saved_u01 + FL23_U01_SLOT_BASE + FL23_C5_SLOT * FL23_U01_SLOT_SIZE,
                   FL23_U01_SLOT_SIZE) != 0) {
            src_slot = FL23_C5_SLOT;
        }
        dst_u01[idx_off] = (uint8_t)target_slot;
        memcpy(dst_u01 + FL23_U01_SLOT_BASE + target_slot * FL23_U01_SLOT_SIZE,
               s_tmp + FL23_U01_SLOT_BASE + src_slot * FL23_U01_SLOT_SIZE,
               FL23_U01_SLOT_SIZE);
    } else if (n == FL23_U01_SLOT_SIZE) {
        dst_u01[idx_off] = (uint8_t)target_slot;
        memcpy(dst_u01 + FL23_U01_SLOT_BASE + target_slot * FL23_U01_SLOT_SIZE,
               s_tmp, FL23_U01_SLOT_SIZE);
    }
}

static void apply_sd_u0d_slot(const PilotApi *api, uint8_t *dst_u0d, const uint8_t *saved_u0d,
                              uint32_t target_slot, const char *path)
{
    static uint8_t s_tmp[FL23_UNIT0D_SIZE];
    size_t n = load_sd_any(api, path, s_tmp, sizeof(s_tmp));
    uint32_t idx_off = (target_slot == FL23_C5_SLOT) ? FL23_U0D_IDX_C5 : FL23_U0D_IDX_C6;
    if (n == FL23_UNIT0D_SIZE) {
        uint32_t src_slot = target_slot;
        if (target_slot == FL23_C6_SLOT &&
            memcmp(s_tmp + FL23_U0D_SLOT_BASE + FL23_C6_SLOT * FL23_U0D_SLOT_SIZE,
                   saved_u0d + FL23_U0D_SLOT_BASE + FL23_C6_SLOT * FL23_U0D_SLOT_SIZE,
                   FL23_U0D_SLOT_SIZE) == 0 &&
            memcmp(s_tmp + FL23_U0D_SLOT_BASE + FL23_C5_SLOT * FL23_U0D_SLOT_SIZE,
                   saved_u0d + FL23_U0D_SLOT_BASE + FL23_C5_SLOT * FL23_U0D_SLOT_SIZE,
                   FL23_U0D_SLOT_SIZE) != 0) {
            src_slot = FL23_C5_SLOT;
        }
        dst_u0d[idx_off] = (uint8_t)target_slot;
        memcpy(dst_u0d + FL23_U0D_SLOT_BASE + target_slot * FL23_U0D_SLOT_SIZE,
               s_tmp + FL23_U0D_SLOT_BASE + src_slot * FL23_U0D_SLOT_SIZE,
               FL23_U0D_SLOT_SIZE);
    } else if (n == 576u || n == FL23_U0D_SLOT_SIZE) {
        dst_u0d[idx_off] = (uint8_t)target_slot;
        memcpy(dst_u0d + FL23_U0D_SLOT_BASE + target_slot * FL23_U0D_SLOT_SIZE,
               s_tmp, n);
    }
}

/* CP pointer rows at Gamma + 0xe40 each reference six copies of the
 * first curve and one of the second. Both curves belong to one look. */
#define FL23_CURVE_BYTES 576u
#define FL23_PAIR_BYTES (2u * FL23_CURVE_BYTES)
_Static_assert(FL23_GAMMA_SIZE == 2u * FL23_PAIR_BYTES, "Gamma layout");

static int build_gamma_slot(const PilotApi *api, uint8_t *target, unsigned slot,
                            int idx, const Fl23Preset *preset)
{
    static uint8_t file[FL23_GAMMA_SIZE];
    uint8_t *dst = target + slot * FL23_PAIR_BYTES;
    /* Both pointer rows stay live until the entire CP layer is reverted.
     * The stock blob at this address is empty space, not a neutral LUT. */
    if (idx == FL23_PRESET_OFF || (idx >= FL23_PRESET_SD_START && !preset->gamma[0]))
        return 1;
    if (idx == FL23_PRESET_BUILTIN_FL2 || idx == FL23_PRESET_BUILTIN_FL3) {
        unsigned src = idx == FL23_PRESET_BUILTIN_FL3;
        memcpy(dst, kFl23CpPatchBlob + kFl23CpSpans[31].offset + src * FL23_PAIR_BYTES,
               FL23_PAIR_BYTES);
        return 1;
    }
    size_t n = load_sd_any(api, preset->gamma, file, sizeof(file));
    if (n == FL23_GAMMA_SIZE)
        memcpy(dst, file + slot * FL23_PAIR_BYTES, FL23_PAIR_BYTES);
    else if (n == FL23_PAIR_BYTES)
        memcpy(dst, file, FL23_PAIR_BYTES);
    else if (n == FL23_CURVE_BYTES) {
        memcpy(dst, file, FL23_CURVE_BYTES);
        memcpy(dst + FL23_CURVE_BYTES, file, FL23_CURVE_BYTES);
    } else {
        return 0;
    }
    return 1;
}

static int fl23_l2_d9_is_mapped(const PilotApi *api)
{
    if (!api || !api->cp_mem || !api->cp_mem->read)
        return 0;
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    const PilotCpMemApi *cp = api->cp_mem;

    int lock_fd = -1;
    if (pilot_cpmem_lock_acquire(&lock_fd) != 0)
        return 0;

    int mapped = 0;
    uint8_t l1_raw[4];
    if (cp->read((uint64_t)(cfg->heap_l1_base_va + FL23_CP_L1_IDX_11 * 4u),
                 l1_raw, sizeof(l1_raw)) == PILOT_STATUS_OK) {
        uint32_t l1_desc = pilot_cpmem_rd_le32(l1_raw);
        uint32_t l2_base = l1_desc & 0xFFFFFC00u;
        if ((l1_desc & 3u) == 1u &&
            l2_base >= FL23_CP_L2_POOL_MIN && l2_base <= FL23_CP_L2_POOL_MAX) {
            uint8_t pte_raw[12];
            uint32_t pte_d8_va = l2_base + FL23_CP_L2_IDX_D8 * 4u;
            if (cp->read((uint64_t)pte_d8_va, pte_raw, sizeof(pte_raw)) == PILOT_STATUS_OK) {
                uint32_t pte_d8 = pilot_cpmem_rd_le32(pte_raw + 0u);
                uint32_t pte_d9 = pilot_cpmem_rd_le32(pte_raw + 4u);
                uint32_t pte_da = pilot_cpmem_rd_le32(pte_raw + 8u);
                mapped = (pte_d8 == FL23_CP_PTE_D8_EXP &&
                          pte_da == FL23_CP_PTE_DA_EXP &&
                          pte_d9 == FL23_CP_PTE_D9_NEW);
            }
        }
    }
    pilot_cpmem_lock_release(lock_fd);
    return mapped;
}

/* Returns: 1 = stock, 0 = patched, -1 = read failure or mismatch. */
static int fl23_cp_is_stock(const PilotApi *api)
{
    if (!api || !api->cp_mem || !api->cp_mem->read)
        return -1;
    const Fl23CpSpan *sp = &kFl23CpSpans[0];
    uint8_t buf[FL23_CP_CHUNK];
    if (sp->len > sizeof(buf))
        return -1;
    if (api->cp_mem->read(sp->va, buf, sp->len) != PILOT_STATUS_OK)
        return -1;
    if (memcmp(buf, kFl23CpStockBlob + sp->offset, sp->len) == 0)
        return 1;
    if (memcmp(buf, kFl23CpPatchBlob + sp->offset, sp->len) == 0)
        return 0;
    return -1;
}

static void clear_cp_and_color_tracking(void)
{
    memset(g_fl23.cp_owned, 0, sizeof(g_fl23.cp_owned));
    memset(g_fl23.color_owned, 0, sizeof(g_fl23.color_owned));
    g_fl23.sd_has_gamma = 0;
    g_fl23.sd_has_u01 = 0;
    g_fl23.sd_has_u0d = 0;
    g_fl23.color_mode = FL23_COLOR_NONE;
}

static void fl23_revert_cp_and_color(const PilotApi *api)
{
    if (!api || !api->cp_mem || !api->cp_mem->patch)
        return;

    /* Guard against WBI suspend/resume CP cold-reset: never touch or D-cache flush
     * 0x011D9000..0x011D9280 if CP wiped back to stock or L2[0xD9] is unmapped. */
    int st = fl23_cp_is_stock(api);
    int l2_ok = fl23_l2_d9_is_mapped(api);
    if (st != 0 || !l2_ok) {
        clear_cp_and_color_tracking();
        return;
    }

    const PilotCpMemApi *cp = api->cp_mem;
    int need_dcache_flush = g_fl23.sd_has_gamma;
    for (size_t i = FL23_CP_DATA_SPAN_START; i < ARRAY_LEN(kFl23CpSpans); ++i) {
        if (g_fl23.cp_owned[i]) {
            need_dcache_flush = 1;
            break;
        }
    }
    revert_cp_code_owned(cp);
    revert_color_owned(api);
    revert_cp_data_owned(api);
    if (need_dcache_flush)
        (void)fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END);
}

static int fl23_apply_cp_and_color(const PilotApi *api, int c5_idx, int c6_idx,
                                   size_t *cp_patched_out, size_t *cp_pre_out,
                                   int *l2_mapped_out, int *dc_flushed_out,
                                   size_t *col_bytes_out,
                                   char *detail, size_t cap)
{
    const PilotCpMemApi *cp = api->cp_mem;
    size_t cp_patched = 0u, cp_pre = 0u, col_bytes = 0u;
    int l2_mapped = 0, dc_flushed = 0;
    uint8_t cur_buf[FL23_CP_CHUNK];

    memset(g_fl23.cp_owned, 0, sizeof(g_fl23.cp_owned));
    g_fl23.sd_has_gamma = 0;
    g_fl23.sd_has_u01 = 0;
    g_fl23.sd_has_u0d = 0;
    g_fl23.color_mode = FL23_COLOR_NONE;

    /* 1. Ensure L2[0xD9] (VA 0x011D9000..0x011D9FFF) is mapped before any write. */
    if (!fl23_ensure_cp_page_mapped(api, &l2_mapped, detail, cap))
        return 0;

    /* 2. Pre-flush [0x011D82A0, 0x011D9280) L1 + PL310 L2 before PCIDMA reads/writes. */
    if (!fl23_flush_cp_dcache(api, 0x011D82A0u, FL23_CP_DCACHE_END)) {
        snprintf(detail, cap, "dcache_preclean_fail");
        return 0;
    }

    /* 3. CP data/table spans (31..47) FIRST so tables exist before code points to them. */
    for (size_t i = FL23_CP_DATA_SPAN_START; i < ARRAY_LEN(kFl23CpSpans); ++i) {
        const Fl23CpSpan *sp = &kFl23CpSpans[i];
        const uint8_t *st = kFl23CpStockBlob + sp->offset;
        const uint8_t *pa = kFl23CpPatchBlob + sp->offset;
        if (cp->read(sp->va, cur_buf, sp->len) != PILOT_STATUS_OK) {
            revert_cp_data_owned(api);
            snprintf(detail, cap, "cp_read_fail idx=%zu", i);
            return 0;
        }
        if (memcmp(cur_buf, pa, sp->len) == 0) {
            ++cp_pre;
            continue;
        }
        if (memcmp(cur_buf, st, sp->len) != 0) {
            if (sp->va >= FL23_GAMMA_VA && sp->va + sp->len <= FL23_GAMMA_VA + FL23_GAMMA_SIZE)
                continue;
            revert_cp_data_owned(api);
            snprintf(detail, cap, "cp_mismatch idx=%zu va=0x%08x", i, sp->va);
            return 0;
        }
        if (i == FL23_CP_DATA_SPAN_START) {
            if (cp->patch(sp->va + FL23_GAMMA_BOUNDARY_LEN,
                          st + FL23_GAMMA_BOUNDARY_LEN,
                          pa + FL23_GAMMA_BOUNDARY_LEN,
                          sp->len - FL23_GAMMA_BOUNDARY_LEN) != PILOT_STATUS_OK) {
                revert_cp_data_owned(api);
                snprintf(detail, cap, "cp_patch_fail idx=%zu", i);
                return 0;
            }
            if (!fl23_cp_write8_and_flush(api, FL23_GAMMA_VA, pa)) {
                (void)cp->patch(sp->va + FL23_GAMMA_BOUNDARY_LEN,
                                pa + FL23_GAMMA_BOUNDARY_LEN,
                                st + FL23_GAMMA_BOUNDARY_LEN,
                                sp->len - FL23_GAMMA_BOUNDARY_LEN);
                revert_cp_data_owned(api);
                snprintf(detail, cap, "cp_patch_fail idx=%zu", i);
                return 0;
            }
        } else {
            if (cp->patch(sp->va, st, pa, sp->len) != PILOT_STATUS_OK) {
                revert_cp_data_owned(api);
                snprintf(detail, cap, "cp_patch_fail idx=%zu", i);
                return 0;
            }
        }
        g_fl23.cp_owned[i] = 1u;
        ++cp_patched;
    }

    /* 4. Align per-slot Gamma LUT (0x011D82B8..0x011D8BB8, 4x 576 B). */
    const Fl23Preset *p5 = (c5_idx > 0) ? &g_presets[c5_idx] : NULL;
    const Fl23Preset *p6 = (c6_idx > 0) ? &g_presets[c6_idx] : NULL;

    if (!cp_read_buf(cp, FL23_GAMMA_VA, g_fl23.gamma_saved, FL23_GAMMA_SIZE)) {
        revert_cp_data_owned(api);
        (void)fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END);
        snprintf(detail, cap, "gamma_rd_fail");
        return 0;
    }
    memcpy(g_fl23.gamma_target, g_fl23.gamma_saved, FL23_GAMMA_SIZE);
    const char *gamma_error = NULL;
    static uint8_t actual[FL23_GAMMA_SIZE];
    if (!build_gamma_slot(api, g_fl23.gamma_target, 0, c5_idx, p5))
        gamma_error = "gamma_file_c5";
    else if (!build_gamma_slot(api, g_fl23.gamma_target, 1, c6_idx, p6))
        gamma_error = "gamma_file_c6";
    else if (memcmp(g_fl23.gamma_saved, g_fl23.gamma_target, FL23_GAMMA_SIZE)) {
        g_fl23.sd_has_gamma = 1;
        if (memcmp(g_fl23.gamma_saved + FL23_GAMMA_BOUNDARY_LEN,
                   g_fl23.gamma_target + FL23_GAMMA_BOUNDARY_LEN,
                   FL23_GAMMA_SIZE - FL23_GAMMA_BOUNDARY_LEN) != 0 &&
            !cp_patch_diff(cp, FL23_GAMMA_VA + FL23_GAMMA_BOUNDARY_LEN,
                           g_fl23.gamma_saved + FL23_GAMMA_BOUNDARY_LEN,
                           g_fl23.gamma_target + FL23_GAMMA_BOUNDARY_LEN,
                           FL23_GAMMA_SIZE - FL23_GAMMA_BOUNDARY_LEN, &col_bytes)) {
            gamma_error = "gamma_patch_fail";
        } else if (memcmp(g_fl23.gamma_saved, g_fl23.gamma_target,
                          FL23_GAMMA_BOUNDARY_LEN) != 0) {
            if (!fl23_cp_write8_and_flush(api, FL23_GAMMA_VA, g_fl23.gamma_target))
                gamma_error = "gamma_patch_fail";
            else
                col_bytes += FL23_GAMMA_BOUNDARY_LEN;
        }
    }
    if (gamma_error) {
        revert_color_owned(api);
        revert_cp_data_owned(api);
        (void)fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END);
        snprintf(detail, cap, "%s", gamma_error);
        return 0;
    }

    /* 5. Flush CP L1 + PL310 L2 over [0x011D82C0, 0x011D9280) after data+gamma writes. */
    if (!fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END)) {
        revert_color_owned(api);
        revert_cp_data_owned(api);
        snprintf(detail, cap, "dcache_flush_fail");
        return 0;
    }
    dc_flushed = 1;

    if (!cp_read_buf(cp, FL23_GAMMA_VA, actual, sizeof(actual))) {
        revert_color_owned(api);
        revert_cp_data_owned(api);
        (void)fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END);
        snprintf(detail, cap, "gamma_verify_rd_fail");
        return 0;
    }
    if (memcmp(actual, g_fl23.gamma_target, sizeof(actual)) != 0) {
        size_t bad_off = 0u;
        while (bad_off < sizeof(actual) && actual[bad_off] == g_fl23.gamma_target[bad_off])
            ++bad_off;
        revert_color_owned(api);
        revert_cp_data_owned(api);
        (void)fl23_flush_cp_dcache(api, FL23_CP_DCACHE_START, FL23_CP_DCACHE_END);
        snprintf(detail, cap, "gamma_verify_fail off=%zu got=0x%02x exp=0x%02x",
                 bad_off, actual[bad_off], g_fl23.gamma_target[bad_off]);
        return 0;
    }
    uint32_t y1[4];
    for (size_t i = 0; i < ARRAY_LEN(y1); ++i)
        memcpy(&y1[i], actual + i * FL23_CURVE_BYTES + 4u, sizeof(y1[i]));
    char gamma_log[128];
    snprintf(gamma_log, sizeof(gamma_log),
             "UTILS_fl23 gamma_verified y1_c5=%u,%u y1_c6=%u,%u",
             y1[0], y1[1], y1[2], y1[3]);
    pm_emit_log(api, gamma_log);

    /* 6. CP code spans (0..30), patching movw/movt pairs atomically. */
    for (size_t i = 0; i < FL23_CP_DATA_SPAN_START; ++i) {
        size_t sec = fl23_pair_second(i);
        if (sec != 0u) {
            if (!patch_cp_code_pair(cp, i, sec, &cp_patched, &cp_pre, detail, cap)) {
                fl23_revert_cp_and_color(api);
                return 0;
            }
            i = sec;
            continue;
        }
        const Fl23CpSpan *sp = &kFl23CpSpans[i];
        const uint8_t *st = kFl23CpStockBlob + sp->offset;
        const uint8_t *pa = kFl23CpPatchBlob + sp->offset;
        if (cp->read(sp->va, cur_buf, sp->len) != PILOT_STATUS_OK) {
            fl23_revert_cp_and_color(api);
            snprintf(detail, cap, "cp_read_fail idx=%zu", i);
            return 0;
        }
        if (memcmp(cur_buf, pa, sp->len) == 0) {
            ++cp_pre;
            continue;
        }
        if (memcmp(cur_buf, st, sp->len) != 0) {
            fl23_revert_cp_and_color(api);
            snprintf(detail, cap, "cp_mismatch idx=%zu va=0x%08x", i, sp->va);
            return 0;
        }
        if (cp->patch(sp->va, st, pa, sp->len) != PILOT_STATUS_OK) {
            fl23_revert_cp_and_color(api);
            snprintf(detail, cap, "cp_patch_fail idx=%zu", i);
            return 0;
        }
        g_fl23.cp_owned[i] = 1u;
        ++cp_patched;
    }

    /* 7. Color units (0x016F1094 & 0x016F3594), flushing L1 + PL310 L2 before/after. */
    g_fl23.color_mode = FL23_COLOR_SD_BIN;
    if (!fl23_flush_cp_dcache(api, FL23_UNIT01_VA, FL23_UNIT01_VA + FL23_UNIT01_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u01_flush_fail");
        return 0;
    }
    if (!cp_read_buf(cp, FL23_UNIT01_VA, g_fl23.u01_saved, FL23_UNIT01_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u01_rd_fail");
        return 0;
    }
    memcpy(g_fl23.u01_target, g_fl23.u01_saved, FL23_UNIT01_SIZE);
    if (c5_idx == FL23_PRESET_BUILTIN_FL2 || c5_idx == FL23_PRESET_BUILTIN_FL3)
        apply_builtin_u01_slot(g_fl23.u01_target, g_fl23.u01_saved, FL23_C5_SLOT, c5_idx == FL23_PRESET_BUILTIN_FL3);
    else if (p5 && p5->unit01[0])
        apply_sd_u01_slot(api, g_fl23.u01_target, g_fl23.u01_saved, FL23_C5_SLOT, p5->unit01);
    if (c6_idx == FL23_PRESET_BUILTIN_FL2 || c6_idx == FL23_PRESET_BUILTIN_FL3)
        apply_builtin_u01_slot(g_fl23.u01_target, g_fl23.u01_saved, FL23_C6_SLOT, c6_idx == FL23_PRESET_BUILTIN_FL3);
    else if (p6 && p6->unit01[0])
        apply_sd_u01_slot(api, g_fl23.u01_target, g_fl23.u01_saved, FL23_C6_SLOT, p6->unit01);

    if (!cp_patch_diff(cp, FL23_UNIT01_VA, g_fl23.u01_saved, g_fl23.u01_target,
                       FL23_UNIT01_SIZE, &col_bytes)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u01_patch_fail");
        return 0;
    }
    g_fl23.sd_has_u01 = 1;
    if (!fl23_flush_cp_dcache(api, FL23_UNIT01_VA, FL23_UNIT01_VA + FL23_UNIT01_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u01_flush_fail");
        return 0;
    }

    if (!fl23_flush_cp_dcache(api, FL23_UNIT0D_VA, FL23_UNIT0D_VA + FL23_UNIT0D_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u0d_flush_fail");
        return 0;
    }
    if (!cp_read_buf(cp, FL23_UNIT0D_VA, g_fl23.u0d_saved, FL23_UNIT0D_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u0d_rd_fail");
        return 0;
    }
    memcpy(g_fl23.u0d_target, g_fl23.u0d_saved, FL23_UNIT0D_SIZE);
    if (c5_idx == FL23_PRESET_BUILTIN_FL2 || c5_idx == FL23_PRESET_BUILTIN_FL3)
        apply_builtin_u0d_slot(g_fl23.u0d_target, g_fl23.u0d_saved, FL23_C5_SLOT, c5_idx == FL23_PRESET_BUILTIN_FL3);
    else if (p5 && p5->unit0d[0])
        apply_sd_u0d_slot(api, g_fl23.u0d_target, g_fl23.u0d_saved, FL23_C5_SLOT, p5->unit0d);
    if (c6_idx == FL23_PRESET_BUILTIN_FL2 || c6_idx == FL23_PRESET_BUILTIN_FL3)
        apply_builtin_u0d_slot(g_fl23.u0d_target, g_fl23.u0d_saved, FL23_C6_SLOT, c6_idx == FL23_PRESET_BUILTIN_FL3);
    else if (p6 && p6->unit0d[0])
        apply_sd_u0d_slot(api, g_fl23.u0d_target, g_fl23.u0d_saved, FL23_C6_SLOT, p6->unit0d);

    if (!cp_patch_diff(cp, FL23_UNIT0D_VA, g_fl23.u0d_saved, g_fl23.u0d_target,
                       FL23_UNIT0D_SIZE, &col_bytes)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u0d_patch_fail");
        return 0;
    }
    g_fl23.sd_has_u0d = 1;
    if (!fl23_flush_cp_dcache(api, FL23_UNIT0D_VA, FL23_UNIT0D_VA + FL23_UNIT0D_SIZE)) {
        fl23_revert_cp_and_color(api);
        snprintf(detail, cap, "u0d_flush_fail");
        return 0;
    }

    *cp_patched_out = cp_patched;
    *cp_pre_out = cp_pre;
    *l2_mapped_out = l2_mapped;
    *dc_flushed_out = dc_flushed;
    *col_bytes_out = col_bytes;
    return 1;
}

static int fl23_apply_slots(const PilotApi *api, int c5_idx, int c6_idx, char *detail, size_t cap)
{
    if (g_fl23.active) {
        snprintf(detail, cap, "already_applied");
        return 1;
    }
    size_t cnt = fl23_get_choice_count();
    if (c5_idx < 0 || (size_t)c5_idx >= cnt) c5_idx = 0;
    if (c6_idx < 0 || (size_t)c6_idx >= cnt) c6_idx = 0;
    if (c5_idx == 0 && c6_idx == 0) {
        snprintf(detail, cap, "off");
        return 1;
    }

    uint64_t ap_base = FL23_FIND_APPFW_BASE();
    if (!ap_base) {
        snprintf(detail, cap, "appfw_not_found");
        return 0;
    }
    if (!wait_cp_ready(api)) {
        snprintf(detail, cap, "cp_mem_unavail");
        return 0;
    }

    /* Inspect AP window before touching CP, but patch AP LAST. */
    uint64_t ap_va = ap_base + FL23_AP_OFF;
    const uint8_t *ap_cur = (const uint8_t *)(uintptr_t)ap_va;
    int ap_pre = 0;
    g_fl23.ap_owned = 0;
    g_fl23.ap_parked = 0;
    if (memcmp(ap_cur, kFl23ApPatch, FL23_AP_LEN) == 0) {
        ap_pre = 1;
    } else if (memcmp(ap_cur, kFl23ApStock, FL23_AP_LEN) != 0) {
        snprintf(detail, cap, "ap_conflict");
        return 0;
    }

    size_t cp_patched = 0u, cp_pre = 0u, col_bytes = 0u;
    int l2_mapped = 0, dc_flushed = 0;
    if (!fl23_apply_cp_and_color(api, c5_idx, c6_idx,
                                 &cp_patched, &cp_pre, &l2_mapped, &dc_flushed,
                                 &col_bytes, detail, cap))
        return 0;

    if (!ap_pre) {
        if (!patch_ap_window(ap_va, kFl23ApStock, kFl23ApPatch)) {
            fl23_revert_cp_and_color(api);
            snprintf(detail, cap, "ap_patch_fail");
            return 0;
        }
        g_fl23.ap_owned = 1;
    }

    const Fl23Preset *p5 = (c5_idx > 0) ? &g_presets[c5_idx] : NULL;
    const Fl23Preset *p6 = (c6_idx > 0) ? &g_presets[c6_idx] : NULL;
    int ro_ok = apply_title_overrides(ap_base, p5 ? p5->name : NULL, p6 ? p6->name : NULL);
    snprintf(detail, cap, "c5=%s c6=%s ap=%s cp=%zu/%zu l2=%d dc=%d col=%zu th=%d ro=%d",
             p5 ? p5->name : "Off", p6 ? p6->name : "Off",
             ap_pre ? "perm" : "ram", cp_patched, cp_pre, l2_mapped, dc_flushed,
             col_bytes, g_title_hook_on, ro_ok);
    g_fl23.active = 1;
    return 1;
}

static int fl23_apply(const PilotApi *api, char *detail, size_t cap)
{
    return fl23_apply_slots(api, FL23_PRESET_BUILTIN_FL2, FL23_PRESET_BUILTIN_FL3, detail, cap);
}

static int fl23_revert_inner(const PilotApi *api, char *detail, size_t cap);

static int fl23_set_slots_inner(const PilotApi *api, int c5_idx, int c6_idx, char *detail, size_t cap)
{
    if (g_fl23.active) {
        char rbuf[64] = {0};
        (void)fl23_revert_inner(api, rbuf, sizeof(rbuf));
    }
    if (c5_idx <= 0 && c6_idx <= 0) {
        snprintf(detail, cap, "reverted");
        return 1;
    }
    return fl23_apply_slots(api, c5_idx, c6_idx, detail, cap);
}

int fl23_set_slots(const PilotApi *api, int c5_idx, int c6_idx, char *detail, size_t cap)
{
    __atomic_store_n(&g_fl23_busy, 1, __ATOMIC_RELEASE);
    int ok = fl23_set_slots_inner(api, c5_idx, c6_idx, detail, cap);
    __atomic_store_n(&g_fl23_busy, 0, __ATOMIC_RELEASE);
    return ok;
}

/* Fast (~5 us) AP-only park before model_suspend: zero CP/UIPC I/O, zero locks. */
int fl23_on_suspend_park_ap(void)
{
    if (__atomic_load_n(&g_fl23_busy, __ATOMIC_ACQUIRE))
        return 0;
    if (!g_fl23.active || !g_fl23.ap_owned || g_fl23.ap_parked)
        return 0;
    uint64_t ap_base = FL23_FIND_APPFW_BASE();
    if (!ap_base)
        return 0;
    if (patch_ap_window(ap_base + FL23_AP_OFF, kFl23ApPatch, kFl23ApStock)) {
        g_fl23.ap_parked = 1;
        return 1;
    }
    return 0;
}

int fl23_resume_reapply(const PilotApi *api, int c5_idx, int c6_idx,
                        int already_settled,
                        char *detail, size_t cap)
{
    __atomic_store_n(&g_fl23_busy, 1, __ATOMIC_RELEASE);
    int ok = 0;

    if (c5_idx <= 0 && c6_idx <= 0) {
        if (g_fl23.active) {
            char rbuf[64] = {0};
            (void)fl23_revert_inner(api, rbuf, sizeof(rbuf));
        }
        g_fl23.ap_parked = 0;
        snprintf(detail, cap, "off");
        ok = 1;
        goto out;
    }

    if (!wait_cp_ready(api)) {
        if (g_fl23.active) {
            char rbuf[64] = {0};
            (void)fl23_revert_inner(api, rbuf, sizeof(rbuf));
        }
        snprintf(detail, cap, "cp_mem_unavail");
        goto out;
    }

    int st = fl23_cp_is_stock(api);
    int l2_ok = fl23_l2_d9_is_mapped(api);
    if (st == 0 && l2_ok && g_fl23.active) {
        if (g_fl23.ap_parked) {
            uint64_t ap_base = FL23_FIND_APPFW_BASE();
            if (!ap_base ||
                !patch_ap_window(ap_base + FL23_AP_OFF, kFl23ApStock, kFl23ApPatch)) {
                char rbuf[64] = {0};
                (void)fl23_revert_inner(api, rbuf, sizeof(rbuf));
                snprintf(detail, cap, "ap_unpark_fail");
                goto out;
            }
            g_fl23.ap_parked = 0;
        }
        snprintf(detail, cap, "cp_intact");
        ok = 1;
        goto out;
    }

    /* CP cold-restarted during WBI sleep: let CP post-boot NVRAM settle, then reapply cleanly. */
    if (!already_settled)
        pm_sleep_ms(200u);
    ok = fl23_set_slots_inner(api, c5_idx, c6_idx, detail, cap);

out:
    __atomic_store_n(&g_fl23_busy, 0, __ATOMIC_RELEASE);
    return ok;
}

/* FW 2.00: mirror the normal Creative Look branch at 3310a44.
 * Never write the model or persist the intermediate ST selection. */
static uint32_t color_word(uint64_t base, uint32_t offset)
{
    return *(const volatile uint32_t *)(uintptr_t)(base + offset);
}

static int color_current(uint64_t base, uint32_t mode, uint32_t slot)
{
    return color_word(base, 0x8d2e298) == mode &&
           color_word(base, 0x8d2e2c0) == 0 &&
           color_word(base, 0x8d988c4) != 1 &&
           color_word(base, 0x8d37d30) == slot &&
           color_word(base, 0x8d61704 + slot * 4) == 0;
}

static Fl23Request send_color_inner(Fl23Color *color, int target)
{
    uint64_t base = FL23_FIND_APPFW_BASE();
    if (!base) return FL23_BUSY;
    static const struct { uint32_t offset, word; } anchors[] = {
        {0x328b434, 0xb00876a0}, {0x328ba30, 0xa9bc7bfd},
        {0x2cb7ba8, 0xa9bd7bfd}, {0x34ed634, 0xa9bd7bfd},
        {0x34ed654, 0xb9455813}, {0x349a644, 0xa9be7bfd},
        {0x349a65c, 0x52800f01}, {0x349a66c, 0x94018dff},
        {0x34fde88, 0x528805e2}, {0x34fdeb0, 0x97ff9dd0},
        {0x34fdee0, 0x97ffd120}, {0x34e55f0, 0x7100401f},
        {0x34e55fc, 0x39000040},
    };
    for (size_t i = 0; i < ARRAY_LEN(anchors); ++i)
        if (color_word(base, anchors[i].offset) != anchors[i].word)
            return FL23_FW_MISMATCH;

    uint32_t mode = color_word(base, 0x8d2e298);
    uint32_t slot = color_word(base, 0x8d37d30);
    if (!target) {
        color->mode = mode;
        color->slot = slot;
    }
    if (mode != 2 && mode != 3) return FL23_BUSY;
    if (mode != color->mode || slot != color->slot ||
        !((slot == 14 && color->changed5) || (slot == 15 && color->changed6)))
        return FL23_INACTIVE;
    /* Turning both presets off restores the stock mapping before refresh. */
    const void *mapping = g_fl23.active ? kFl23ApPatch : kFl23ApStock;
    if (memcmp((const void *)(uintptr_t)(base + FL23_AP_OFF), mapping, FL23_AP_LEN))
        return FL23_NO_MAPPING;
    typedef void *(*manager_fn)(void);
    typedef void *(*pending_fn)(void *, uint32_t);
    typedef uint8_t (*queued_fn)(uint32_t);
    typedef uint32_t (*next_fn)(void);
    typedef void (*color_fn)(const uint32_t *, uint32_t *);
    void *mgr = ((manager_fn)(uintptr_t)(base + 0x328b434))();
    pending_fn pending = (pending_fn)(uintptr_t)(base + 0x328ba30);
    queued_fn queued = (queued_fn)(uintptr_t)(base + 0x2cb7ba8);
    next_fn next = (next_fn)(uintptr_t)(base + 0x34ed634);
    color_fn send = (color_fn)(uintptr_t)(base + 0x349a644);
    if (!mgr || pending(mgr, 0x25) || pending(mgr, 0xbb) || queued(0x25))
        return FL23_BUSY;
    if (!color_current(base, mode, slot))
        return FL23_INACTIVE;
    /* 0x402f takes request ID, selected slot and base style. The wrapper
     * clears its output, so sent does not imply ISP acknowledgement. */
    uint32_t req[3] = { next(), target ? slot : 0, 0 }, out = 0;
    color->ids[target] = req[0];
    send(req, &out);
    return FL23_SENT;
}

Fl23Request fl23_send_color(Fl23Color *color, int target)
{
    /* Allow suspend to park the AP mapping between requests. */
    __atomic_store_n(&g_fl23_busy, 1, __ATOMIC_RELEASE);
    Fl23Request result = send_color_inner(color, !!target);
    __atomic_store_n(&g_fl23_busy, 0, __ATOMIC_RELEASE);
    return result;
}

static int run_mode_trans_0x25(uint64_t appfw, uint32_t target_sysmode)
{
    typedef void *(*get_seq_mgr_fn)(void);
    typedef void  (*set_req_sysmode_fn)(uint32_t sysmode, uint32_t option);
    typedef void  (*start_mt_fn)(void *mgr, uint32_t seq_id, const void *done_cond, uint32_t flag);
    typedef void *(*find_pending_seq_fn)(void *mgr, uint32_t seq_id);

    get_seq_mgr_fn      get_mgr      = (get_seq_mgr_fn)(uintptr_t)(appfw + 0x328B434ULL);
    set_req_sysmode_fn  set_sysmode  = (set_req_sysmode_fn)(uintptr_t)(appfw + 0x2D89DD4ULL);
    start_mt_fn         start_mt     = (start_mt_fn)(uintptr_t)(appfw + 0x32E193CULL);
    find_pending_seq_fn find_pending = (find_pending_seq_fn)(uintptr_t)(appfw + 0x328BA30ULL);

    void *mgr = get_mgr();
    if (!mgr)
        return 0;
    set_sysmode(target_sysmode, 0u);
    uint64_t done_cond = 0u;
    start_mt(mgr, 0x25u, &done_cond, 1u);
    pm_sleep_ms(50u);
    for (uint32_t w = 0u; w < 80u && find_pending(mgr, 0x25u); ++w)
        pm_sleep_ms(30u);
    uint32_t cur_sm = 0u;
    memcpy(&cur_sm, (const void *)(uintptr_t)(appfw + 0x8D2E298ULL), sizeof(cur_sm));
    return (find_pending(mgr, 0x25u) == NULL && cur_sm == target_sysmode);
}

void fl23_refresh_lv(const PilotApi *api)
{
    uint64_t appfw = FL23_FIND_APPFW_BASE();
    if (!appfw)
        return;
    uint32_t orig_sm = 0u;
    memcpy(&orig_sm, (const void *)(uintptr_t)(appfw + 0x8D2E298ULL), sizeof(orig_sm));
    if (orig_sm != 2u && orig_sm != 3u)
        return;
    if (run_mode_trans_0x25(appfw, 4u)) {
        pm_sleep_ms(40u);
        (void)run_mode_trans_0x25(appfw, orig_sm);
    }
    pm_emit_log(api, "UTILS_fl23 lv_refresh=1");
}

static int fl23_revert_inner(const PilotApi *api, char *detail, size_t cap)
{
    if (!g_fl23.active) {
        g_fl23.ap_parked = 0;
        snprintf(detail, cap, "not_active");
        return 1;
    }
    uint64_t ap_base = FL23_FIND_APPFW_BASE();
    if (g_fl23.ap_owned) {
        if (!g_fl23.ap_parked && ap_base)
            (void)patch_ap_window(ap_base + FL23_AP_OFF, kFl23ApPatch, kFl23ApStock);
        g_fl23.ap_owned = 0;
    }
    g_fl23.ap_parked = 0;
    fl23_revert_cp_and_color(api);
    (void)apply_title_overrides(ap_base, NULL, NULL);
    g_fl23.active = 0;
    snprintf(detail, cap, "reverted");
    return 1;
}

static int fl23_revert(const PilotApi *api, char *detail, size_t cap)
{
    __atomic_store_n(&g_fl23_busy, 1, __ATOMIC_RELEASE);
    int ok = fl23_revert_inner(api, detail, cap);
    __atomic_store_n(&g_fl23_busy, 0, __ATOMIC_RELEASE);
    return ok;
}

static PilotUtilState fl23_status(const PilotApi *api, char *detail, size_t cap)
{
    (void)api;
    if (g_fl23.active) {
        snprintf(detail, cap, g_fl23.color_mode == FL23_COLOR_SD_BIN ? "sd_bin" : "builtin");
        return PILOT_UTIL_STATE_APPLIED;
    }
    uint64_t ap_base = FL23_FIND_APPFW_BASE();
    if (!ap_base) {
        snprintf(detail, cap, "no_appfw");
        return PILOT_UTIL_STATE_UNAVAIL;
    }
    const uint8_t *ap_cur = (const uint8_t *)(uintptr_t)(ap_base + FL23_AP_OFF);
    int ap_on = (memcmp(ap_cur, kFl23ApPatch, FL23_AP_LEN) == 0);
    int ap_st = (memcmp(ap_cur, kFl23ApStock, FL23_AP_LEN) == 0);
    if (!ap_on && !ap_st) {
        snprintf(detail, cap, "ap_conflict");
        return PILOT_UTIL_STATE_CONFLICT;
    }
    if (ap_on) {
        snprintf(detail, cap, "prepatched");
        return PILOT_UTIL_STATE_PREPATCHED;
    }
    snprintf(detail, cap, "stock");
    return PILOT_UTIL_STATE_ORIGINAL;
}

const PilotUtilTool g_util_fl23 = {
    .id     = "fl23",
    .apply  = fl23_apply,
    .revert = fl23_revert,
    .status = fl23_status,
};
