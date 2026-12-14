/* Thumb-2 Still LiveView VFX0+MLUT 3D LUT stub for ILCE-7CM2 FW 2.01
 * Cave:  allocated inside 0x00C644A0..0x00C65F24 right after tz_stub + cc_route
 * Ctrl:  0x00C6448C = lv_mode, 0x00C64490 = lv_lutgen, 0x00C64494 = lv_state_ptr
 * IPC:   0x0165A7E0 = CP 0x4155 ulut_seq (bumped after .cube PCIe DMA completes)
 * State: *LV_STATE_PTR = g_state_va + 0x100 (53 x u32), ch0 = +0x100 (0x330 B)
 */
#include <stdint.h>

#define LV_CTRL_MODE        0x00C6448Cu
#define LV_CTRL_GEN         0x00C64490u
#define LV_STATE_PTR        0x00C64494u
#define LV_MAGIC            0x4C564D4Cu

#define FW_ORIG_START_DST   0x004E59E1u /* Thumb */
#define FW_VDF_UPDATE_YUV   0x006E0DC1u /* Thumb */
#define FW_ORIG_RC_END      0x004BD929u /* Thumb */
#define FW_ORIG_VFX_ACQ     0x0054D169u /* Thumb */
#define FW_LV_VFX_ACQUIRE   0x004E7DD1u /* Thumb */
#define FW_VFX_START_XFER   0x0054D9C9u /* Thumb */
#define FW_MLUT_UPDATE3D    0x0054E399u /* Thumb */
#define FW_VFX_RELEASE      0x00BB2223u /* Thumb */
#define FW_MLUT_PRE         0x00BB2BCBu /* Thumb */
#define FW_MLUT_EN_EIGAIN   0x00BB2FF1u /* Thumb */
#define FW_MLUT_POST        0x00BB30CFu /* Thumb */
#define FW_SNS_CTX          0x005F267Cu /* ARM (even) */
#define FW_DLY_TSK          0x005F4144u /* ARM (even) */
#define FW_ISET_FLG         0x005E9A7Cu /* ARM (even) */

#define LV_RCHV_CONTEXT     0x01A56514u /* Stock RC frame counter */
#define LV_RCHV_FLAG_ID     0x3Cu       /* 0x004BD96E: movs r0, #0x3c */
#define LV_RCHV_DONE        1u

#define CP_SHM_BASE_VA      0x0165A720u
#define CP_VFX_BASE_VA      0x01A7E500u /* +0x38 VFX_CTRL, +0x7C VFX0_BUSY */

typedef uint32_t (*fn_start_t)(uint32_t, uint32_t, uint32_t, uint32_t,
                               uint32_t, uint32_t, uint32_t, uint32_t,
                               uint32_t, uint32_t, uint32_t);
typedef void (*fn_rc_end_t)(uint32_t *);
typedef uint32_t (*fn_vdf_update_t)(uint32_t *, uint32_t);
typedef uint32_t (*fn_vfx_acq_t)(uint32_t, uint32_t, uint32_t);
typedef uint32_t (*fn_lv_acq_t)(uint32_t, uint32_t *, uint32_t *);
typedef uint32_t (*fn_xfer_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (*fn_pre_post_t)(uint32_t *);
typedef uint32_t (*fn_u3d_t)(const void *, const void *, uint32_t, const void *, uint32_t *);
typedef uint32_t (*fn_ei_t)(uint32_t, uint32_t, uint32_t *);
typedef uint32_t (*fn_sns_t)(void);
typedef void (*fn_dly_t)(uint32_t);
typedef int32_t (*fn_set_flag_t)(uint32_t, uint32_t);

struct lv_state {
    volatile uint32_t w[53];
};

static inline void dsb_sy(void) { __asm__ volatile("dsb sy" ::: "memory"); }
static inline void dmb_sy(void) { __asm__ volatile("dmb sy" ::: "memory"); }

static inline struct lv_state *lv_st(void)
{
    return (struct lv_state *)(uintptr_t)*(volatile uint32_t *)LV_STATE_PTR;
}

static inline void dcache_clean_range(const volatile void *addr, uint32_t len)
{
    uintptr_t p = (uintptr_t)addr & ~31u;
    uintptr_t end = (uintptr_t)addr + len;
    while (p < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(p) : "memory");
        p += 32u;
    }
    dsb_sy();
}

__attribute__((noinline))
static uint32_t lv_busy(uint32_t include_pend)
{
    struct lv_state *st = lv_st();
    __asm__ volatile("" : "+r"(st));
    /* TZ_STATE = LV_STATE - 0x100; +0x0C = tz.w[3] (acq), +0x70 = tz.w[28] (inxfer) */
    return ((include_pend ? st->w[35] : 0u) |
            st->w[17] | st->w[18] |
            *(volatile uint32_t *)((uintptr_t)st - 0x100u + 0x0Cu) |
            *(volatile uint32_t *)((uintptr_t)st - 0x100u + 0x70u));
}

__attribute__((noinline))
static void lv_mlut_clk_en(void)
{
    *(volatile uint32_t *)0xF40010FCu = 0x1111u;
    dsb_sy();
}

__attribute__((noinline))
static void lv_wait_idle(uint32_t flags, uint32_t max_ms)
{
    struct lv_state *const st = lv_st();
    if (((fn_sns_t)FW_SNS_CTX)() != 0u)
        return;
    while (max_ms--) {
        uint32_t b = st->w[17] | (uint32_t)(st->w[35] == 1u);
        if (flags & 1u)
            b |= st->w[16];
        if (flags & 2u)
            b |= lv_busy(0u) | *(volatile uint32_t *)(CP_VFX_BASE_VA + 0x7Cu);
        if (!b)
            break;
        ((fn_dly_t)FW_DLY_TSK)(1u);
    }
    dmb_sy();
}

__attribute__((noinline))
static void lv_do_release(uint32_t flags)
{
    struct lv_state *const st = lv_st();
    uint32_t acq = st->w[10];
    if (!acq)
        return;
    uint32_t had_mlut = st->w[11];
    st->w[10] = 0u;
    st->w[11] = 0u;
    dsb_sy();
    if ((flags & 1u) || had_mlut != 0u) {
        lv_mlut_clk_en();
        st->w[27] = ((fn_pre_post_t)FW_MLUT_POST)(&acq);
    }
    st->w[28] = ((fn_pre_post_t)FW_VFX_RELEASE)(&acq);
}

static void lv_release_acq(void)
{
    struct lv_state *const st = lv_st();
    if (!st->w[10])
        return;
    st->w[16] = 1u;
    dsb_sy();
    if (!st->w[18])
        lv_wait_idle(0u, 60u);
    if (!(st->w[18] | st->w[17]) && st->w[35] != 1u)
        lv_do_release(0u);
    st->w[16] = 0u;
    dsb_sy();
}

static void lv_mlut_cb(uint32_t rc) __attribute__((used));
static void lv_mlut_cb(uint32_t rc)
{
    struct lv_state *const st = lv_st();
    st->w[20] = rc;
    dmb_sy();
    st->w[19] = 1u;
    dsb_sy();
}

static void lv_vfx_done_cb(uint32_t rc) __attribute__((used));
static void lv_vfx_done_cb(uint32_t rc)
{
    struct lv_state *const st = lv_st();
    st->w[6]++;
    st->w[21] = rc;
    uint32_t *arg = (uint32_t *)st->w[42];
    st->w[42] = 0u;
    if (arg) {
        if (rc != 0u)
            st->w[47] = st->w[45];
        st->w[46] = st->w[45];
        if (((fn_sns_t)FW_SNS_CTX)() == 0u) {
            ((fn_rc_end_t)FW_ORIG_RC_END)(arg);
        } else {
            if (arg[2] != 0u && --arg[2] == 0u)
                st->w[34] = 0x80000000u | (uint32_t)((fn_set_flag_t)FW_ISET_FLG)(LV_RCHV_FLAG_ID, LV_RCHV_DONE);
        }
    }
    dmb_sy();
    st->w[17] = 0u;
    dcache_clean_range(st, sizeof(*st));
}

__attribute__((noinline))
static uint32_t lv_launch_vfx(uint32_t src_lo, uint32_t src_hi)
{
    struct lv_state *st = lv_st();
    __asm__ volatile("" : "+r"(st));
    volatile uint32_t *ch = (volatile uint32_t *)((uintptr_t)st + 0x100u);
    for (uint32_t i = 0u; i < (0x330u / 4u); ++i)
        ch[i] = 0u;

    uint32_t p_wh = st->w[40];
    uint32_t p_sf = st->w[41];
    uint32_t w = p_wh >> 16;
    uint32_t h = p_wh & 0xFFFFu;
    uint32_t stride = p_sf >> 16;

    volatile uint32_t *p = ch;
    uint32_t lo = src_lo, hi = src_hi, k = 2u;
    do {
        __asm__ volatile("" : "+r"(k));
        p[0x08u / 4u] = 0x10000u;
        p[0x10u / 4u] = lo;
        p[0x14u / 4u] = hi;
        p[0x18u / 4u] = stride;
        p[0x1Cu / 4u] = h;
        p[0x28u / 4u] = w;
        p[0x2Cu / 4u] = h;
        p[0x38u / 4u] = w;
        p[0x3Cu / 4u] = h;
        p += 0x150u / 4u;
        lo = st->w[36];
        hi = st->w[37];
    } while (--k);
    ch[0x1A0u / 4u] = p_sf & 0xFFFFu;
    ch[0x1C4u / 4u] = 1u;
    ch[0x318u / 4u] = 2u;

    uint32_t bypass = (*(volatile uint32_t *)LV_CTRL_MODE == 2u) ? 1u : 0u;
    volatile uint32_t *a0_buf = ch + (0x320u / 4u);
    a0_buf[0] = bypass;
    a0_buf[2] = bypass;

    ch[0x31Cu / 4u] = (uint32_t)lv_vfx_done_cb;

    st->w[17] = 1u;
    dsb_sy();
    st->w[35] = 0u;
    dsb_sy();
    lv_mlut_clk_en();
    uint32_t acq = st->w[10];
    uint32_t xfer_rc = ((fn_xfer_t)FW_VFX_START_XFER)((uint32_t)a0_buf, (uint32_t)ch, 0u, 0u, 0u, (uint32_t)&acq);
    st->w[26] = xfer_rc;
    st->w[16] = 0u;
    if (xfer_rc == 0u) {
        st->w[5]++;
    } else {
        st->w[42] = 0u;
        st->w[17] = 0u;
        st->w[9] |= 0x400u;
    }
    dcache_clean_range(st, sizeof(*st));
    return xfer_rc;
}

__attribute__((noinline))
static uint32_t lv_ulut_snap(uint32_t *d6)
{
    volatile uint32_t *shm = (volatile uint32_t *)CP_SHM_BASE_VA;
    __asm__ volatile("" : "+r"(shm));
    if ((shm[0xAF8u / 4u] ^ 10u) | shm[0xAFCu / 4u] | !*(volatile uint32_t *)LV_CTRL_MODE)
        return 0u;
    uint32_t seq1 = shm[0xC0u / 4u];
    dmb_sy();
    /* +0x68..+0x7C = {l3d_lo, l3d_hi, reg_lo, reg_hi, l3d_sz, reg_sz} */
    uint32_t l0 = shm[0x68u / 4u], l1 = shm[0x6Cu / 4u], l2 = shm[0x78u / 4u];
    uint32_t r0 = shm[0x70u / 4u], r1 = shm[0x74u / 4u], r2 = shm[0x7Cu / 4u];
    dmb_sy();
    if (((l1 ^ 8u) | (r1 ^ 8u)) || !seq1 || seq1 != shm[0xC0u / 4u] || !l0 || !l2 || !r0 || !r2)
        return d6 ? 0u : 0x10000u;
    if (d6) {
        d6[0] = l0; d6[1] = l1; d6[2] = l2;
        d6[3] = r0; d6[4] = r1; d6[5] = r2;
    }
    return seq1;
}

__attribute__((noinline))
static uint32_t lv_ensure_mlut(uint32_t eff_gen)
{
    struct lv_state *const st = lv_st();
    volatile uint32_t *const vfx = (volatile uint32_t *)CP_VFX_BASE_VA;
    uint32_t acq = st->w[10];
    uint32_t cur_gen = st->w[14];
    uint32_t seq_lo = eff_gen & 0xFFFFu;

    uint32_t reuse = acq && st->w[11] == acq &&
                     (vfx[0x38u / 4u] & 0x200000u) &&
                     ((cur_gen ^ eff_gen) >> 16) == 0u;
    if (reuse && (cur_gen == eff_gen || !seq_lo))
        return 0u;
    if (!seq_lo)
        return 2u;

    uint32_t d[6];
    uint32_t seq1 = lv_ulut_snap(d);
    if (!seq1)
        return reuse ? 0u : 2u;

    if (!reuse) {
        if (acq) {
            lv_do_release(0u);
            st->w[52]++;
            acq = 0u;
        }

        if (vfx[0x7Cu / 4u] != 0u)
            return 0x40u;
        uint32_t tmp_flag = 0xFFu;
        st->w[15] = 1u;
        dsb_sy();
        uint32_t acq_rc = ((fn_lv_acq_t)FW_LV_VFX_ACQUIRE)(0u, &acq, &tmp_flag);
        st->w[15] = 0u;
        dsb_sy();
        if (acq_rc != 0u || acq == 0u) {
            if (acq != 0u && tmp_flag != 0u)
                ((fn_pre_post_t)FW_VFX_RELEASE)(&acq);
            return 0x80u;
        }
        st->w[10] = acq;
    }

    lv_mlut_clk_en();
    if (reuse) {
        uint32_t post_rc = ((fn_pre_post_t)FW_MLUT_POST)(&acq);
        st->w[27] = post_rc;
        if (post_rc != 0u)
            return 0x100u;
        st->w[11] = 0u;
    }

    uint32_t pre_rc = ((fn_pre_post_t)FW_MLUT_PRE)(&acq);
    st->w[23] = pre_rc;
    if (pre_rc != 0u) {
        lv_do_release(0u);
        return 0x100u;
    }

    st->w[19] = 0u;
    st->w[20] = 0xFFFFFFFFu;
    dsb_sy();

    uint32_t u3d_rc = ((fn_u3d_t)FW_MLUT_UPDATE3D)(&d[0], &d[3], 6u,
                                                   (const void *)lv_mlut_cb, &acq);
    st->w[24] = u3d_rc;
    if (u3d_rc != 0u)
        goto update_failed;

    uint32_t mw = 0u;
    while (st->w[19] == 0u && mw < 100u) {
        ((fn_dly_t)FW_DLY_TSK)(1u);
        mw++;
    }
    dmb_sy();
    st->w[29] = mw;
    if (st->w[19] == 0u || st->w[20] != 0u)
        goto update_failed;

    st->w[25] = ((fn_ei_t)FW_MLUT_EN_EIGAIN)(100u, 100u, &acq);
    st->w[11] = acq;
    if (reuse)
        st->w[48]++;
    st->w[14] = (eff_gen & 0xFFFF0000u) | (seq1 & 0xFFFFu);
    return 0u;

update_failed:
    lv_do_release(1u);
    return 0x100u;
}

__attribute__((section(".text.entry"), used))
uint32_t lv_start_dst_hook(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                           uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7,
                           uint32_t a8, uint32_t a9, uint32_t a10)
{
    struct lv_state *const st = lv_st();
    volatile uint32_t *ctrl = (volatile uint32_t *)LV_CTRL_MODE;
    __asm__ volatile("" : "+r"(ctrl));
    uint32_t mode = ctrl[0];
    uint32_t ulut_seq = lv_ulut_snap(0);
    uint32_t eff_gen = (ulut_seq & 0xFFFFu) | (ctrl[1] << 16);

    st->w[0] = LV_MAGIC;
    st->w[1] = mode;
    st->w[2] = eff_gen;
    st->w[3]++;

    uint32_t w = 0u, h = 0u, fmt = 0u;
    if (a4) {
        const volatile uint32_t *fp32 = (const volatile uint32_t *)a4;
        uint32_t wh = fp32[0];
        w = wh & 0xFFFFu;
        h = wh >> 16;
        fmt = fp32[2];
        st->w[30] = (w << 16) | h;
        st->w[31] = (fp32[1] & 0xFFFFu) | (fmt << 16);
    }

    uint32_t patched = 0u;
    volatile uint32_t *dst_desc = (volatile uint32_t *)a1;
    uint32_t sv78 = 0u, sv7c = 0u;
    uint32_t dst_lo = 0u, dst_hi = 0u, buf_sz = 0u;
    uint32_t fail_bit = 0u;

    if (!ulut_seq) {
        fail_bit = mode ? 2u : 1u;
        lv_release_acq();
        goto pass_stock;
    }

    if (!dst_desc || dst_desc[0x98u / 4u] != 1u ||
        w < 64u || h < 64u || (w & 3u) != 0u || (fmt - 1u) > 3u) {
        fail_bit = 8u;
    pass_stock:
        st->w[9] |= fail_bit;
        st->w[8]++;
        goto call_orig;
    }

    st->w[43] = *(volatile uint32_t *)(a1 - (0xBE8u - 0x1C8u));
    dst_lo = dst_desc[0xA0u / 4u];
    dst_hi = dst_desc[0xA4u / 4u];
    buf_sz = dst_desc[0xA8u / 4u];
    st->w[32] = buf_sz;

    uint32_t stride = (w + 63u) & ~63u;
    uint32_t pix = stride * h;
    uint32_t uncomp = pix << 1;
    uint32_t comp = uncomp;
    uint32_t vfx_fmt = 0u;
    if (fmt != 4u) {
        comp = pix + (fmt - 1u) * (pix >> 2);
        vfx_fmt = fmt + 2u;
    }

    if (!dst_lo || (uncomp + comp) > buf_sz) {
        fail_bit = 0x10u;
        goto pass_stock;
    }

    uint32_t cur_acq = st->w[10];
    lv_wait_idle(cur_acq ? 0u : 2u, cur_acq ? 25u : 45u);
    st->w[16] = 1u;
    dsb_sy();
    if (lv_busy(1u) != 0u) {
    busy_pass:
        fail_bit = 0x20u;
    clear_start_and_pass:
        st->w[16] = 0u;
        dsb_sy();
        goto pass_stock;
    }

    fail_bit = lv_ensure_mlut(eff_gen);
    if (fail_bit != 0u)
        goto clear_start_and_pass;

    if (lv_busy(1u) != 0u)
        goto busy_pass;

    uint32_t tail_off = (buf_sz - uncomp) & ~63u;
    uint32_t tmp_lo = dst_lo + tail_off;
    uint32_t tmp_hi = dst_hi + ((tmp_lo < dst_lo) ? 1u : 0u);
    st->w[36] = dst_lo;
    st->w[37] = dst_hi;
    st->w[38] = tmp_lo;
    st->w[39] = tmp_hi;
    st->w[40] = (w << 16) | h;
    st->w[41] = (stride << 16) | vfx_fmt;
    st->w[44] = st->w[3];
    st->w[35] = 1u;
    dsb_sy();
    st->w[16] = 0u;
    dsb_sy();

    sv78 = dst_desc[0x78u / 4u];
    sv7c = dst_desc[0x7Cu / 4u];
    st->w[12] = sv78;
    st->w[13] = sv7c;

    dst_desc[0x78u / 4u] = 0u;
    dst_desc[0x7Cu / 4u] = 0u;
    dst_desc[0xA0u / 4u] = tmp_lo;
    dst_desc[0xA4u / 4u] = tmp_hi;
    dst_desc[0xA8u / 4u] = uncomp;
    patched = 1u;

call_orig:;
    dcache_clean_range(st, sizeof(*st));
    uint32_t ret = ((fn_start_t)FW_ORIG_START_DST)(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
    if (!patched)
        return ret;

    dst_desc[0x78u / 4u] = sv78;
    dst_desc[0x7Cu / 4u] = sv7c;
    dst_desc[0xA0u / 4u] = dst_lo;
    dst_desc[0xA4u / 4u] = dst_hi;
    dst_desc[0xA8u / 4u] = buf_sz;

    if (ret != 1u) {
        st->w[35] = 0u;
        st->w[47] = st->w[44];
        st->w[9] |= 0x200u;
        dcache_clean_range(st, sizeof(*st));
    }
    return ret;
}

__attribute__((used))
void lv_rc_end_hook(uint32_t *arg)
{
    struct lv_state *const st = lv_st();
    st->w[4]++;
    if ((uintptr_t)arg != LV_RCHV_CONTEXT || arg[2] != 1u || !st->w[35])
        goto orig_end;

    st->w[16] = 1u;
    st->w[45] = st->w[44];
    st->w[42] = (uint32_t)arg;
    dsb_sy();

    if (lv_launch_vfx(st->w[38], st->w[39]) == 0u)
        return;
    st->w[47] = st->w[45];
    dcache_clean_range(st, sizeof(*st));
orig_end:
    ((fn_rc_end_t)FW_ORIG_RC_END)(arg);
}

__attribute__((used))
uint32_t lv_vfx_acq_guard(uint32_t a0, uint32_t a1, uint32_t a2)
{
    struct lv_state *const st = lv_st();
    if ((st->w[10] | st->w[16]) != 0u && st->w[15] == 0u) {
        st->w[18] = 1u;
        dsb_sy();
        lv_wait_idle(1u, 100u);
        if (st->w[10] != 0u && (st->w[17] | st->w[16]) == 0u && st->w[35] != 1u) {
            lv_do_release(0u);
            st->w[7]++;
        }
        st->w[18] = 0u;
        dcache_clean_range(st, sizeof(*st));
    }
    return ((fn_vfx_acq_t)FW_ORIG_VFX_ACQ)(a0, a1, a2);
}

__attribute__((used))
uint32_t lv_vdf_update_hook(uint32_t *desc, uint32_t log)
{
    struct lv_state *const st = lv_st();
    uint32_t frame = st->w[44];
    uint32_t hi = desc[1];

    st->w[49]++;
    if (frame && desc[0] == st->w[36] &&
        (hi == st->w[37] || (hi == 0u && st->w[37] == 8u)) &&
        ((st->w[35] | st->w[17]) ||
         (st->w[47] == frame && *(volatile uint32_t *)LV_CTRL_MODE))) {
        st->w[50]++;
        st->w[33] = (hi & 0xFFu) | ((desc[0x68u / 4u] & 0xFFu) << 8) | ((st->w[37] & 0xFFu) << 16);
        return 1u;
    }
    st->w[51] = desc[0];
    st->w[33] = (hi & 0xFFu) | ((desc[0x68u / 4u] & 0xFFu) << 8) | ((st->w[37] & 0xFFu) << 16);
    return ((fn_vdf_update_t)FW_VDF_UPDATE_YUV)(desc, log);
}

__attribute__((used))
uint32_t lv_pool_sel_hook(void)
{
    uint32_t dfs = *(volatile uint32_t *)0x0110F73Cu;
    volatile uint8_t *const p7780 = (volatile uint8_t *)0x01B1DF9Au;
    volatile uint32_t *const base2b04 = (volatile uint32_t *)0x01A52B04u;
    volatile uint8_t *const sys_33a4 = (volatile uint8_t *)0x01A533A4u;
    if ((*(volatile uint32_t *)LV_CTRL_MODE != 0u && dfs == 2u) ||
        p7780[4] == 0u || p7780[6] == 0u ||
        (base2b04[1] == 0u && (dfs == 2u || base2b04[2] == 0u)) ||
        (sys_33a4[5] & 0x10u) != 0u)
        return 1u;
    return 2u;
}
