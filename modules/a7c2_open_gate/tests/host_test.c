/* Host harness for pilot_a7c2_open_gate.c.
 *
 * The camera's CP memory, av-cam.bin and libmpr.so are replaced by plain
 * buffers built from the generated tables, so the module's full run (precheck,
 * five steps, the stored-record pointer chain, idempotence) can be exercised
 * on a PC before it is ever run on an A7 C II.
 *
 * Build and run: tests/run_host_test.sh
 */
#include "pilot.h"
#include "a7c2_open_gate_tables.h"
#include "dsq_menu.h"
#include "dsq_tables.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_REGIONS 640

struct region {
    uint32_t addr;
    uint32_t len;
    uint8_t *data;
};

static struct region g_regions[MAX_REGIONS];
static int g_region_count;

static uint8_t *g_avcam;
static uint32_t g_avcam_size;
static uint8_t *g_libmpr;
static uint32_t g_libmpr_size;
static int g_libmpr_present = 1;
static int g_cp_patch_present = 1;

/* appFw.so is modelled as another set of regions at a fake load base. */
#define APPFW_BASE 0x10000000u
#define APPFW_FIRST_SIZE 0x05000000u
#define UIPC_PROBE_VA 0x00c64260u
#define UIPC_STATUS_VA 0x00c64220u

static int g_cp_writes;
static int g_avcam_writes;
static int g_libmpr_writes;
static int g_appfw_writes;
static int g_failures;
static const char *g_config =
    "{\"mode\":\"4k\",\"family\":\"ntsc\",\"lcd\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
static char g_state_written[256];

/* ------------------------------------------------------------ CP model */

static void regions_reset(void)
{
    int i;

    for (i = 0; i < g_region_count; i++)
        free(g_regions[i].data);
    g_region_count = 0;
}

static void region_new(uint32_t addr, uint32_t len, const uint8_t *init)
{
    struct region *r;

    if (g_region_count >= MAX_REGIONS) {
        fprintf(stderr, "host: too many regions\n");
        exit(2);
    }
    r = &g_regions[g_region_count++];
    r->addr = addr;
    r->len = len;
    r->data = calloc(1, len ? len : 1);
    if (!r->data) {
        fprintf(stderr, "host: out of memory\n");
        exit(2);
    }
    if (init)
        memcpy(r->data, init, len);
}

static struct region *region_find(uint32_t addr, uint32_t len, uint32_t *off)
{
    struct region *best = NULL;
    uint32_t best_len = 0;
    int i;

    for (i = 0; i < g_region_count; i++) {
        struct region *r = &g_regions[i];

        if (addr >= r->addr && (uint64_t)addr + len <= (uint64_t)r->addr + r->len) {
            if (!best || r->len < best_len) {
                best = r;
                best_len = r->len;
            }
        }
    }
    if (!best) {
        fprintf(stderr, "host: no region for 0x%08x+%u\n", addr, len);
        return NULL;
    }
    *off = addr - best->addr;
    return best;
}

static struct region *region_peek(uint32_t addr, uint32_t len, uint32_t *off)
{
    int i;

    for (i = 0; i < g_region_count; i++) {
        struct region *r = &g_regions[i];

        if (addr >= r->addr && (uint64_t)addr + len <= (uint64_t)r->addr + r->len) {
            *off = addr - r->addr;
            return r;
        }
    }
    return NULL;
}

static PilotStatus host_cp_read(uint64_t addr, void *out, size_t len)
{
    uint32_t off = 0;
    struct region *r;

    if (addr > UINT32_MAX || len == 0 || len > 4096)
        return PILOT_STATUS_INVALID_ARGUMENT;
    r = region_find((uint32_t)addr, (uint32_t)len, &off);
    if (!r)
        return PILOT_STATUS_RANGE;
    memcpy(out, r->data + off, len);
    return PILOT_STATUS_OK;
}

static PilotStatus cp_commit(uint64_t addr, const void *expected, const void *replacement, size_t len)
{
    uint32_t off = 0;
    struct region *r;

    if (addr > UINT32_MAX || len == 0 || len > 4096)
        return PILOT_STATUS_INVALID_ARGUMENT;
    r = region_find((uint32_t)addr, (uint32_t)len, &off);
    if (!r)
        return PILOT_STATUS_RANGE;
    if (expected && memcmp(r->data + off, expected, len) != 0)
        return PILOT_STATUS_CONFLICT;
    if (memcmp(r->data + off, replacement, len) != 0) {
        memcpy(r->data + off, replacement, len);
        /* The CP handler stamps the status page on the first v4 write.  The
         * probe flip/restore is a channel gesture, not an open-gate write. */
        if (addr == UIPC_PROBE_VA) {
            uint32_t st_off = 0;
            struct region *st = region_find(UIPC_STATUS_VA, 4, &st_off);

            if (st)
                {
                    static const uint8_t ptch[4] = { 0x48, 0x43, 0x54, 0x50 }; /* LE32 0x50544348 */

                    memcpy(st->data + st_off, ptch, 4);
                }
        } else {
            g_cp_writes++;
        }
    }
    return PILOT_STATUS_OK;
}

static PilotStatus host_cp_write(uint64_t addr, const void *input, size_t len)
{
    return cp_commit(addr, NULL, input, len);
}

PilotStatus host_cp_patch(uint64_t addr, const void *expected,
                          const void *replacement, size_t len)
{
    return cp_commit(addr, expected, replacement, len);
}

/* ----------------------------------------------------------- appFw model */

int aog_host_appfw_layout(uint64_t *base, uint64_t *first_size)
{
    if (!base || !first_size)
        return -1;
    *base = APPFW_BASE;
    *first_size = APPFW_FIRST_SIZE;
    return 0;
}

int aog_host_appfw_mapped(uint64_t va, uint32_t len, uint32_t want_foff)
{
    uint32_t off = 0;

    if (va > UINT32_MAX || !region_find(APPFW_BASE + (uint32_t)va, len, &off))
        return 0;
    /* Every generated data/pointer entry uses VA = file offset + 0x10000. */
    return want_foff == va - 0x10000u;
}

/* Regions are keyed by the fake absolute address (APPFW_BASE + VA), the same
 * way Pilot hands c->base + va to memory_read/memory_patch on the camera. */
static PilotStatus host_appfw_read(uintptr_t address, void *output, size_t length)
{
    if (address < APPFW_BASE || length == 0 || length > 4096)
        return PILOT_STATUS_RANGE;
    return host_cp_read((uint64_t)address, output, length);
}

static PilotStatus host_appfw_patch(uintptr_t address, const void *expected,
                                    const void *replacement, size_t length)
{
    PilotStatus rc;

    if (address < APPFW_BASE || length == 0 || length > 64)
        return PILOT_STATUS_RANGE;
    {
        int cp_before = g_cp_writes;

        rc = cp_commit((uint64_t)address, expected, replacement, length);
        g_cp_writes = cp_before; /* appFw writes are counted separately */
    }
    if (rc == PILOT_STATUS_OK)
        g_appfw_writes++;
    return rc;
}

static uint64_t region_u64(uint32_t addr)
{
    uint32_t off = 0;
    struct region *r = region_find(addr, 8, &off);
    uint64_t v = 0;

    if (r)
        memcpy(&v, r->data + off, 8);
    return v;
}

static void region_set_u64(uint32_t addr, uint64_t v)
{
    uint32_t off = 0;
    struct region *r = region_find(addr, 8, &off);

    if (r)
        memcpy(r->data + off, &v, 8);
}

static uint32_t appfw_node_next = 0x04600000u;
static uint64_t g_app_nodes[PB_N_TREE];

static uint32_t appfw_u32(uint64_t addr)
{
    uint8_t raw[4];

    if (host_appfw_read((uintptr_t)addr, raw, 4) != PILOT_STATUS_OK)
        return 0;
    return (uint32_t)raw[0] | ((uint32_t)raw[1] << 8) |
           ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24);
}

static uint32_t appfw_new_node(uint32_t key, uint32_t value)
{
    uint8_t node[0x28];
    uint32_t va = appfw_node_next;

    appfw_node_next += 0x40u;
    memset(node, 0, sizeof(node));
    memcpy(node + 0x20, &key, 4);
    memcpy(node + 0x24, &value, 4);
    region_new(APPFW_BASE + va, sizeof(node), node);
    return APPFW_BASE + va;
}

static void build_appfw(void)
{
    uint32_t i;

    appfw_node_next = 0x04600000u;
    memset(g_app_nodes, 0, sizeof(g_app_nodes));
    for (i = 0; i < PB_N_S0; i++)
        region_new(APPFW_BASE + pb_s0[i].off, pb_s0[i].len, pb_s0[i].stock);
    for (i = 0; i < PB_N_DS; i++)
        region_new(APPFW_BASE + pb_ds[i].off, pb_ds[i].len, pb_ds[i].stock);
    for (i = 0; i < PB_N_PTR; i++) {
        uint64_t v = APPFW_BASE + (uint64_t)pb_ptr[i].old_target;

        region_new(APPFW_BASE + pb_ptr[i].va, 8, (const uint8_t *)&v);
    }
    for (i = 0; i < PB_N_TREE; i++) {
        const volatile struct pb_treev *t = &pb_trees[i];
        uint32_t root_va = APPFW_BASE + t->va + 0x10u;
        uint32_t ignored = 0;
        uint64_t root;
        uint64_t at;

        if (!region_peek(root_va, 8, &ignored))
            region_new(root_va, 8, NULL);
        root = region_u64(root_va);
        if (!root) {
            root = appfw_new_node((uint32_t)t->key, (uint32_t)t->old);
            g_app_nodes[i] = root;
            region_set_u64(root_va, root);
            continue;
        }
        at = root;
        for (;;) {
            uint8_t keybuf[4];
            uint32_t key = 0;
            uint64_t child;

            host_appfw_read((uintptr_t)at + 0x20u, keybuf, 4);
            memcpy(&key, keybuf, 4);
            if (key == (uint32_t)t->key) {
                g_app_nodes[i] = at;
                break;
            }
            at += (t->key < (int)key) ? 0x10u : 0x18u;
            child = region_u64((uint32_t)at);
            if (!child) {
                child = appfw_new_node((uint32_t)t->key, (uint32_t)t->old);
                g_app_nodes[i] = child;
                region_set_u64((uint32_t)at, child);
                break;
            }
            at = child;
        }
    }
}

static int appfw_is(uint32_t va, const uint8_t *bytes, uint32_t len)
{
    uint8_t buf[32];

    if (len > sizeof(buf) || host_appfw_read(APPFW_BASE + va, buf, len) != PILOT_STATUS_OK)
        return 0;
    return memcmp(buf, bytes, len) == 0;
}

/* --------------------------------------------------- av-cam / libmpr model */

static int host_avcam_range(uint32_t off, uint32_t len)
{
    return (uint64_t)off + len <= g_avcam_size;
}

int aog_host_avcam_open(void)
{
    return 0;
}

int aog_host_avcam_read(uint32_t off, void *out, uint32_t len)
{
    if (!g_avcam || !host_avcam_range(off, len))
        return -1;
    memcpy(out, g_avcam + off, len);
    return 0;
}

int aog_host_avcam_write(uint32_t off, const uint8_t *bytes, uint32_t len)
{
    if (!g_avcam || !host_avcam_range(off, len))
        return -1;
    memcpy(g_avcam + off, bytes, len);
    g_avcam_writes++;
    return 0;
}

uint64_t aog_host_libmpr_base(const char *soname)
{
    if (!g_libmpr_present)
        return 0;
    if (strcmp(soname, "libmpr.so") != 0)
        return 0;
    return (uint64_t)(uintptr_t)g_libmpr;
}

/* ------------------------------------------------------------- test data */

static void build_cp(const struct aog_state *st, uint32_t record_mode)
{
    uint32_t i;
    uint8_t imager[4];
    uint8_t ctrl[4];
    uint8_t obj[0x18];
    uint8_t ids[4];
    uint8_t record[0x170];
    const uint32_t ctrl_addr = 0x02000000u;
    const uint32_t obj_addr = 0x02000100u;
    const uint32_t ids_addr = 0x02000200u;
    const uint32_t rec_addr = 0x02001000u;

    regions_reset();

    if (g_cp_patch_present) {
        uint32_t w;

        for (w = 0; w < AOG_CP_WINDOW_COUNT; w++) {
            /* The status page starts at zero on a real camera: only a real
             * UIPC v4 write stamps it with 'PTCH'. */
            if (strcmp(aog_cp_windows[w].id, "uipc-v4-status") == 0)
                region_new(aog_cp_windows[w].va, aog_cp_windows[w].len, NULL);
            else
                region_new(aog_cp_windows[w].va, aog_cp_windows[w].len, aog_cp_windows[w].sig);
        }
        /* Cave-tail scratch word used to kick the v4 channel. */
        region_new(UIPC_PROBE_VA, 4, NULL);
    }

    /* pointer chain: imager -> ctrl -> obj -> (count, ids, base) */
    imager[0] = (uint8_t)ctrl_addr;
    imager[1] = (uint8_t)(ctrl_addr >> 8);
    imager[2] = (uint8_t)(ctrl_addr >> 16);
    imager[3] = (uint8_t)(ctrl_addr >> 24);
    region_new(AOG_REC_IMAGER, 4, imager);
    ctrl[0] = (uint8_t)obj_addr;
    ctrl[1] = (uint8_t)(obj_addr >> 8);
    ctrl[2] = (uint8_t)(obj_addr >> 16);
    ctrl[3] = (uint8_t)(obj_addr >> 24);
    region_new(ctrl_addr + AOG_REC_CTRL_DRVPARAM, 4, ctrl);
    memset(obj, 0, sizeof(obj));
    obj[4] = 1; /* count */
    obj[8] = (uint8_t)ids_addr;
    obj[9] = (uint8_t)(ids_addr >> 8);
    obj[10] = (uint8_t)(ids_addr >> 16);
    obj[11] = (uint8_t)(ids_addr >> 24);
    obj[0x10] = (uint8_t)rec_addr;
    obj[0x11] = (uint8_t)(rec_addr >> 8);
    obj[0x12] = (uint8_t)(rec_addr >> 16);
    obj[0x13] = (uint8_t)(rec_addr >> 24);
    region_new(obj_addr, sizeof(obj), obj);
    ids[0] = (uint8_t)record_mode;
    ids[1] = (uint8_t)(record_mode >> 8);
    ids[2] = (uint8_t)(record_mode >> 16);
    ids[3] = (uint8_t)(record_mode >> 24);
    region_new(ids_addr, 4, ids);

    memset(record, 0, sizeof(record));
    for (i = 0; i < st->sensor->record->off_count; i++) {
        const uint16_t *offs = (const uint16_t *)(const void *)((const uint8_t *)aog_offs + st->sensor->record->offs_off);
        record[offs[i]] = aog_stock[st->sensor->record->stock_off + i];
    }
    region_new(rec_addr, sizeof(record), record);

    /* the design sites and guards, at their stock bytes */
    for (i = 0; i < st->dmm->site_count; i++)
        region_new(st->dmm->sites[i].addr, 4, aog_stock + st->dmm->sites[i].stock_off);
    for (i = 0; i < st->dmm->record_count; i++)
        region_new(st->dmm->records[i].addr, 20, st->dmm->records[i].file);
    for (i = 0; i < st->dmm->parent_count; i++)
        region_new(st->dmm->parents[i].addr, 20, st->dmm->parents[i].file);
    for (i = 0; i < st->sensor->site_count; i++) {
        const struct aog_patch *p = &st->sensor->sites[i];

        region_new(p->addr, p->len, aog_stock + p->stock_off);
    }
    for (i = 0; i < st->output->guard_count; i++)
        region_new(st->output->guards[i].addr, st->output->guards[i].len,
                   aog_patch + st->output->guards[i].bytes_off);
    for (i = 0; i < st->output->site_count; i++)
        region_new(st->output->sites[i].addr, 4, aog_stock + st->output->sites[i].stock_off);
    if (st->lcd) {
        for (i = 0; i < st->lcd->guard_count; i++)
            region_new(st->lcd->guards[i].addr, st->lcd->guards[i].len,
                       aog_patch + st->lcd->guards[i].bytes_off);
        for (i = 0; i < st->lcd->site_count; i++)
            region_new(st->lcd->sites[i].addr, 4, aog_stock + st->lcd->sites[i].stock_off);
    }
}

static uint32_t max_offset(const struct aog_enc *enc, int target)
{
    uint32_t max = 0;
    uint32_t i;

    for (i = 0; i < enc->site_count; i++) {
        const struct aog_patch *p = &enc->sites[i];

        if (p->target == target && p->addr + p->len > max)
            max = p->addr + p->len;
    }
    for (i = 0; i < enc->guard_count; i++) {
        const struct aog_guard *g = &enc->guards[i];

        if (g->target == target && g->addr + g->len > max)
            max = g->addr + g->len;
    }
    return max;
}

static void build_enc(const struct aog_enc *enc)
{
    uint32_t i;

    free(g_avcam);
    free(g_libmpr);
    g_avcam_size = max_offset(enc, AOG_TGT_AVCAM) + 0x1000;
    g_libmpr_size = max_offset(enc, AOG_TGT_LIBMPR) + 0x1000;
    g_avcam = calloc(1, g_avcam_size);
    g_libmpr = calloc(1, g_libmpr_size);
    if (!g_avcam || !g_libmpr) {
        fprintf(stderr, "host: out of memory\n");
        exit(2);
    }
    for (i = 0; i < enc->site_count; i++) {
        const struct aog_patch *p = &enc->sites[i];

        if (p->target == AOG_TGT_AVCAM)
            memcpy(g_avcam + p->addr, aog_stock + p->stock_off, p->len);
        else if (p->target == AOG_TGT_LIBMPR)
            memcpy(g_libmpr + p->addr, aog_stock + p->stock_off, p->len);
    }
    for (i = 0; i < enc->guard_count; i++) {
        const struct aog_guard *g = &enc->guards[i];

        if (g->target == AOG_TGT_AVCAM)
            memcpy(g_avcam + g->addr, aog_patch + g->bytes_off, g->len);
        else if (g->target == AOG_TGT_LIBMPR)
            memcpy(g_libmpr + g->addr, aog_patch + g->bytes_off, g->len);
    }
}

/* ---------------------------------------------------------------- checks */

static void fail(const char *fmt, ...)
{
    va_list ap;

    g_failures++;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static int mem_is(int target, uint32_t addr, const uint8_t *bytes, uint32_t len)
{
    static uint8_t buf[4096];

    if (len > sizeof(buf))
        return 0;
    if (target == AOG_TGT_CP) {
        if (host_cp_read(addr, buf, len) != PILOT_STATUS_OK)
            return 0;
    } else if (target == AOG_TGT_AVCAM) {
        if (!g_avcam || !host_avcam_range(addr, len))
            return 0;
        memcpy(buf, g_avcam + addr, len);
    } else {
        if (!g_libmpr || (uint64_t)addr + len > g_libmpr_size)
            return 0;
        memcpy(buf, g_libmpr + addr, len);
    }
    return memcmp(buf, bytes, len) == 0;
}

static void check_patch_set(const struct aog_state *st, int expect_applied)
{
    uint32_t i;

    for (i = 0; i < st->dmm->site_count; i++) {
        const struct aog_dmm_word *w = &st->dmm->sites[i];

        if (!mem_is(AOG_TGT_CP, w->addr, aog_patch + w->patch_off, 4))
            fail("dmm word 0x%08x not patched", w->addr);
    }
    for (i = 0; i < st->sensor->site_count; i++) {
        const struct aog_patch *p = &st->sensor->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_patch + p->patch_off, p->len))
            fail("sensor site 0x%08x not patched", p->addr);
    }
    for (i = 0; i < st->sensor->record->off_count; i++) {
        const uint16_t *offs = (const uint16_t *)(const void *)((const uint8_t *)aog_offs + st->sensor->record->offs_off);
        uint8_t buf[1];

        if (host_cp_read(0x02001000u + offs[i], buf, 1) != PILOT_STATUS_OK ||
            buf[0] != aog_patch[st->sensor->record->patch_off + i])
            fail("stored record byte +0x%x not patched", offs[i]);
    }
    for (i = 0; i < st->output->site_count; i++) {
        const struct aog_patch *p = &st->output->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_patch + p->patch_off, p->len))
            fail("output site 0x%08x not patched", p->addr);
    }
    for (i = 0; i < st->encoder->site_count; i++) {
        const struct aog_patch *p = &st->encoder->sites[i];

        if (!mem_is(p->target, p->addr, aog_patch + p->patch_off, p->len))
            fail("encoder site %u:0x%x not patched", p->target, p->addr);
    }
    if (expect_applied && st->lcd) {
        for (i = 0; i < st->lcd->site_count; i++) {
            const struct aog_patch *p = &st->lcd->sites[i];

            if (!mem_is(AOG_TGT_CP, p->addr, aog_patch + p->patch_off, p->len))
                fail("lcd site 0x%08x not patched", p->addr);
        }
    }
}

static void check_stock(const struct aog_state *st)
{
    uint32_t i;

    for (i = 0; i < st->dmm->site_count; i++) {
        const struct aog_dmm_word *w = &st->dmm->sites[i];

        if (!mem_is(AOG_TGT_CP, w->addr, aog_stock + w->stock_off, 4))
            fail("dmm word 0x%08x changed", w->addr);
    }
    for (i = 0; i < st->sensor->site_count; i++) {
        const struct aog_patch *p = &st->sensor->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_stock + p->stock_off, p->len))
            fail("sensor site 0x%08x changed", p->addr);
    }
    for (i = 0; i < st->output->site_count; i++) {
        const struct aog_patch *p = &st->output->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_stock + p->stock_off, p->len))
            fail("output site 0x%08x changed", p->addr);
    }
    for (i = 0; i < st->encoder->site_count; i++) {
        const struct aog_patch *p = &st->encoder->sites[i];

        if (!mem_is(p->target, p->addr, aog_stock + p->stock_off, p->len))
            fail("encoder site %u:0x%x changed", p->target, p->addr);
    }
    for (i = 0; i < st->lcd->site_count; i++) {
        const struct aog_patch *p = &st->lcd->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_stock + p->stock_off, p->len))
            fail("lcd site 0x%08x changed", p->addr);
    }
}

/* ------------------------------------------------------------------ API */

static PilotStatus test_log_print(const char *message)
{
    printf("  [log] %s\n", message);
    return PILOT_STATUS_OK;
}

static PilotStatus test_mlog_print(const PilotModuleLogApi *log, const char *message)
{
    (void)log;
    (void)message;
    return PILOT_STATUS_OK;
}

static PilotStatus test_file_read(const PilotFileApi *file, const char *name, char *buffer, size_t cap)
{
    (void)file;
    (void)name;
    if (!cap)
        return PILOT_STATUS_INVALID_ARGUMENT;
    snprintf(buffer, cap, "%s", g_config);
    return PILOT_STATUS_OK;
}

static PilotStatus test_file_write(const PilotFileApi *file, const char *name, const char *text)
{
    (void)file;
    if (strcmp(name, "state.txt") == 0)
        snprintf(g_state_written, sizeof(g_state_written), "%s", text);
    return PILOT_STATUS_OK;
}

static PilotStatus test_time_utc(char *buffer, size_t cap)
{
    snprintf(buffer, cap, "host");
    return PILOT_STATUS_OK;
}

PilotStatus pilot_module_init(const PilotApi *api);

static const PilotFileApi g_file_api = {
    sizeof(PilotFileApi), NULL, test_file_read, test_file_write, NULL, NULL, NULL, NULL
};
static const PilotLogApi g_log_api = { test_log_print };
static const PilotModuleLogApi g_mlog_api = { NULL, test_mlog_print };
static const PilotCpMemApi g_cp_api = {
    sizeof(PilotCpMemApi), 0, host_cp_read, host_cp_write, host_cp_patch, NULL, NULL
};

static PilotApi make_api(void)
{
    PilotApi api;

    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION;
    api.struct_size = sizeof(PilotApi);
    api.feature_flags = PILOT_FEATURE_LOG | PILOT_FEATURE_CP_MEMORY | PILOT_FEATURE_APPFW_MEMORY;
    api.time_utc = test_time_utc;
    api.memory_read = host_appfw_read;
    api.memory_patch = host_appfw_patch;
    api.file = &g_file_api;
    api.log = &g_log_api;
    api.mlog = &g_mlog_api;
    api.cp_mem = &g_cp_api;
    api.version_string = "host";
    return api;
}

extern void aog_host_reset(void);

static void run_module(const struct aog_state *st, uint32_t record_mode)
{
    PilotApi api;

    build_cp(st, record_mode);
    build_enc(st->encoder);
    build_appfw();
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    api = make_api();
    (void)pilot_module_init(&api);
}

/* --------------------------------------------------------------- tests */

static void test_apply(const char *name, int mode, int family, const char *config, int lcd)
{
    const struct aog_state *st = &aog_states[mode][family];
    uint32_t mode_id = st->sensor->record->mode_id;

    printf("== %s\n", name);
    g_config = config;
    g_libmpr_present = 1;
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    run_module(st, mode_id);
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes == 0 || g_avcam_writes == 0)
        fail("%s: expected writes", name);
    check_patch_set(st, lcd);
    if (!lcd) {
        uint32_t i;

        for (i = 0; i < st->lcd->site_count; i++) {
            const struct aog_patch *p = &st->lcd->sites[i];

            if (!mem_is(AOG_TGT_CP, p->addr, aog_stock + p->stock_off, p->len))
                fail("%s: lcd site 0x%08x changed although lcd=false", name, p->addr);
        }
    }
    if (strlen(g_state_written) == 0 || !strstr(g_state_written, "result=applied"))
        fail("%s: state.txt not written as applied", name);
}

static void test_idempotent(const char *name, int mode, int family)
{
    const struct aog_state *st = &aog_states[mode][family];
    PilotApi api;

    printf("== %s\n", name);
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    aog_host_reset();
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("%s: second run wrote again", name);
    check_patch_set(st, 1);
    if (!strstr(g_state_written, "result=applied"))
        fail("%s: state.txt not applied", name);
}

static void test_fail_closed(const char *name, int mode, int family, const char *config,
                             void (*tamper)(const struct aog_state *))
{
    const struct aog_state *st = &aog_states[mode][family];
    uint32_t mode_id = st->sensor->record->mode_id;

    printf("== %s\n", name);
    g_config = config;
    g_libmpr_present = 1;
    build_cp(st, mode_id);
    build_enc(st->encoder);
    if (tamper)
        tamper(st);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("%s: wrote although the precheck should have stopped", name);
    if (!tamper)
        check_stock(st);
    if (!strstr(g_state_written, "result=failed"))
        fail("%s: state.txt not failed", name);
}

static void tamper_sensor(const struct aog_state *st)
{
    const struct aog_patch *p = &st->sensor->sites[0];
    uint32_t off = 0;
    struct region *r = region_find(p->addr, p->len, &off);

    if (r)
        r->data[off + 1] ^= 0x5a;
}

static void tamper_dmm_record(const struct aog_state *st)
{
    const struct aog_dmm_rec *rec = &st->dmm->records[0];
    uint32_t off = 0;
    struct region *r = region_find(rec->addr, 20, &off);

    if (r)
        r->data[off + 0] ^= 0x01;
}

static void tamper_encoder_guard(const struct aog_state *st)
{
    const struct aog_guard *g = NULL;
    uint32_t i;

    for (i = 0; i < st->encoder->guard_count; i++) {
        if (st->encoder->guards[i].target == AOG_TGT_AVCAM) {
            g = &st->encoder->guards[i];
            break;
        }
    }
    if (!g)
        return;
    g_avcam[g->addr] ^= 0x01;
}

static void test_auto(const char *name, int mode, const char *mode_text, int mem_family,
                      int expect_family)
{
    const struct aog_state *st = &aog_states[mode][mem_family];
    char config[160];

    printf("== %s\n", name);
    snprintf(config, sizeof(config),
             "{\"mode\":\"%s\",\"family\":\"auto\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}",
             mode_text);
    g_config = config;
    g_libmpr_present = 1;
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    run_module(st, st->sensor->record->mode_id);
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes == 0 || g_avcam_writes == 0)
        fail("%s: expected writes", name);
    check_patch_set(st, 1);
    if (!strstr(g_state_written, expect_family ? "family=pal" : "family=ntsc"))
        fail("%s: detected family wrong: %s", name, g_state_written);
    if (!strstr(g_state_written, "result=applied"))
        fail("%s: state.txt not applied", name);
}

static void test_auto_ambiguous(void)
{
    const struct aog_state *st = &aog_states[0][0];

    printf("== family=auto with neither stock\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"auto\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    tamper_sensor(st);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("ambiguous auto: wrote anyway");
    if (!strstr(g_state_written, "result=failed"))
        fail("ambiguous auto: state.txt not failed");
}

static void test_missing_cp_patch(void)
{
    const struct aog_state *st = &aog_states[0][0];

    printf("== CP UIPC patch missing stops before any write\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"auto\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 1;
    g_cp_patch_present = 0;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    g_cp_patch_present = 1;
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("missing CP patch: wrote anyway");
    if (!strstr(g_state_written, "result=failed"))
        fail("missing CP patch: state.txt not failed");
}

static void test_only_lcd(void)
{
    const struct aog_state *st = &aog_states[0][0];
    uint32_t i;

    printf("== only=lcd writes the rear-screen words and nothing else\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"ntsc\",\"only\":\"lcd\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 1;
    g_cp_patch_present = 1;
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    run_module(st, st->sensor->record->mode_id);
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes == 0 || g_avcam_writes != 0)
        fail("only=lcd: unexpected writes");
    for (i = 0; i < st->lcd->site_count; i++) {
        const struct aog_patch *p = &st->lcd->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_patch + p->patch_off, p->len))
            fail("only=lcd: lcd site 0x%08x not patched", p->addr);
    }
    for (i = 0; i < st->sensor->site_count; i++) {
        const struct aog_patch *p = &st->sensor->sites[i];

        if (!mem_is(AOG_TGT_CP, p->addr, aog_stock + p->stock_off, p->len))
            fail("only=lcd: sensor site 0x%08x changed", p->addr);
    }
    if (!strstr(g_state_written, "result=applied"))
        fail("only=lcd: state.txt not applied");
}

static void test_only_none(void)
{
    const struct aog_state *st = &aog_states[0][0];

    printf("== only=none checks but writes nothing\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"ntsc\",\"only\":\"none\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 1;
    g_cp_patch_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("only=none: wrote anyway");
    check_stock(st);
    if (!strstr(g_state_written, "result=applied"))
        fail("only=none: state.txt not applied");
}

static void test_off(void)
{
    const struct aog_state *st = &aog_states[0][0];

    printf("== mode=off writes nothing\n");
    g_config = "{\"mode\":\"off\"}";
    g_libmpr_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("mode=off wrote to the camera model");
    if (!strstr(g_state_written, "result=off"))
        fail("mode=off: state.txt not off");
}

static void test_missing_libmpr(void)
{
    const struct aog_state *st = &aog_states[0][0];

    printf("== libmpr.so missing stops before any write\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"ntsc\",\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 0;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    {
        PilotApi api = make_api();

        (void)pilot_module_init(&api);
    }
    printf("  writes: cp=%d avcam=%d libmpr=%d\n", g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("libmpr missing: wrote anyway");
    check_stock(st);
}

/* ------------------------------------------------------------ DSQ menu */

static const char *g_cfg_dsq =
    "{\"mode\":\"4k\",\"family\":\"ntsc\",\"dsq\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";

static void dsq_check_state(int applied)
{
    uint32_t i;

    for (i = 0; i < PB_N_S0; i++) {
        if (pb_s0[i].kind != 1)
            continue;
        if (!appfw_is(pb_s0[i].off, applied ? pb_s0[i].changed : pb_s0[i].stock, pb_s0[i].len))
            fail("DSQ seg0 site 0x%x is not %s", pb_s0[i].off, applied ? "applied" : "stock");
    }
    for (i = 0; i < PB_N_DS; i++) {
        if (!pb_ds[i].kind)
            continue;
        if (!appfw_is(pb_ds[i].off, applied ? pb_ds[i].changed : pb_ds[i].stock, pb_ds[i].len))
            fail("DSQ data site 0x%x is not %s", pb_ds[i].off, applied ? "applied" : "stock");
    }
    for (i = 0; i < PB_N_PTR; i++) {
        uint64_t v = region_u64(APPFW_BASE + pb_ptr[i].va);

        if (applied ? (v == APPFW_BASE + (uint64_t)pb_ptr[i].old_target) :
                      (v != APPFW_BASE + (uint64_t)pb_ptr[i].old_target))
            fail("DSQ pointer 0x%x is not %s", pb_ptr[i].va, applied ? "applied" : "stock");
    }
    for (i = 0; i < PB_N_TREE; i++) {
        uint32_t v = appfw_u32(g_app_nodes[i] + 0x24u);
        uint32_t want = applied ? (uint32_t)pb_trees[i].new : (uint32_t)pb_trees[i].old;

        if (v != want)
            fail("DSQ tree %u is 0x%x, expected 0x%x", i, v, want);
    }
}

static void test_dsq_apply_putback(void)
{
    const struct aog_state *st = &aog_states[0][0];
    PilotApi api;

    printf("== DSQ menu apply, second run and put back\n");
    g_config = g_cfg_dsq;
    g_libmpr_present = 1;
    g_cp_patch_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    build_appfw();
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_appfw_writes = g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  appfw writes: %d\n", g_appfw_writes);
    if (g_appfw_writes == 0)
        fail("dsq apply: no appFw write");
    dsq_check_state(1);
    if (strstr(g_state_written, "dsq=1") == NULL ||
        strstr(g_state_written, "result=applied") == NULL)
        fail("dsq apply: state.txt not applied");

    g_appfw_writes = 0;
    aog_host_reset();
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  appfw writes on second run: %d\n", g_appfw_writes);
    if (g_appfw_writes != 0)
        fail("dsq apply: second run wrote again");
    dsq_check_state(1);

    g_config = "{\"mode\":\"4k\",\"dsq\":\"putback\",\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_appfw_writes = 0;
    aog_host_reset();
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  appfw writes on put back: %d\n", g_appfw_writes);
    if (g_appfw_writes == 0)
        fail("dsq putback: no appFw write");
    dsq_check_state(0);
    if (strstr(g_state_written, "result=off") == NULL)
        fail("dsq putback: state.txt not off");
}

static void test_dsq_only(void)
{
    const struct aog_state *st = &aog_states[0][0];
    PilotApi api;

    printf("== DSQ menu with only=dsq (no open-gate step)\n");
    g_config = "{\"mode\":\"4k\",\"family\":\"ntsc\",\"dsq\":true,\"only\":\"dsq\","
               "\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    g_libmpr_present = 1;
    g_cp_patch_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    build_appfw();
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_appfw_writes = g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  writes: appfw=%d cp=%d avcam=%d libmpr=%d\n", g_appfw_writes,
           g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_appfw_writes == 0 || g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("only=dsq: unexpected writes");
    dsq_check_state(1);
    if (strstr(g_state_written, "result=applied") == NULL)
        fail("only=dsq: state.txt not applied");
}

static void test_dsq_fail_closed(void)
{
    const struct aog_state *st = &aog_states[0][0];
    const struct pb_site *e = &pb_s0[1];
    uint32_t off = 0;
    struct region *r;
    PilotApi api;

    printf("== tampered DSQ guard stops before any write\n");
    g_config = g_cfg_dsq;
    g_libmpr_present = 1;
    g_cp_patch_present = 1;
    build_cp(st, st->sensor->record->mode_id);
    build_enc(st->encoder);
    build_appfw();
    r = region_find(APPFW_BASE + e->off, e->len, &off);
    if (r)
        r->data[off] ^= 0x5a;
    aog_host_reset();
    memset(g_state_written, 0, sizeof(g_state_written));
    g_appfw_writes = g_cp_writes = g_avcam_writes = g_libmpr_writes = 0;
    api = make_api();
    (void)pilot_module_init(&api);
    printf("  writes: appfw=%d cp=%d avcam=%d libmpr=%d\n", g_appfw_writes,
           g_cp_writes, g_avcam_writes, g_libmpr_writes);
    if (g_appfw_writes || g_cp_writes || g_avcam_writes || g_libmpr_writes)
        fail("dsq fail-closed: wrote anyway");
    if (strstr(g_state_written, "result=failed") == NULL)
        fail("dsq fail-closed: state.txt not failed");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *cfg4k =
        "{\"mode\":\"4k\",\"family\":\"ntsc\",\"lcd\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    const char *cfg4kpal =
        "{\"mode\":\"4k\",\"family\":\"pal\",\"lcd\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    const char *cfg57k =
        "{\"mode\":\"57k\",\"family\":\"ntsc\",\"lcd\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    const char *cfg57kpal =
        "{\"mode\":\"57k\",\"family\":\"pal\",\"lcd\":true,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";
    const char *cfg4knolcd =
        "{\"mode\":\"4k\",\"family\":\"ntsc\",\"lcd\":false,\"settle_ms\":0,\"retries\":1,\"retry_ms\":1}";

    test_apply("4K NTSC", 0, 0, cfg4k, 1);
    test_idempotent("4K NTSC second run", 0, 0);
    test_apply("4K PAL", 0, 1, cfg4kpal, 1);
    test_apply("5.7K NTSC", 1, 0, cfg57k, 1);
    test_apply("5.7K PAL", 1, 1, cfg57kpal, 1);
    test_apply("4K NTSC without the rear-screen step", 0, 0, cfg4knolcd, 0);
    test_auto("4K NTSC memory, family=auto", 0, "4k", 0, 0);
    test_auto("4K PAL memory, family=auto", 0, "4k", 1, 1);
    test_auto("5.7K PAL memory, family=auto", 1, "57k", 1, 1);
    test_auto_ambiguous();
    test_missing_cp_patch();
    test_only_none();
    test_only_lcd();
    test_off();
    test_missing_libmpr();
    test_fail_closed("PAL config on NTSC memory (record mode differs)", 0, 0, cfg4kpal, NULL);
    test_fail_closed("tampered sensor stock byte", 0, 0, cfg4k, tamper_sensor);
    test_fail_closed("used DMM record (extra byte differs)", 0, 0, cfg4k, tamper_dmm_record);
    test_fail_closed("tampered av-cam guard", 0, 0, cfg4k, tamper_encoder_guard);
    test_dsq_apply_putback();
    test_dsq_only();
    test_dsq_fail_closed();

    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("ALL HOST CHECKS PASSED\n");
    return 0;
}
