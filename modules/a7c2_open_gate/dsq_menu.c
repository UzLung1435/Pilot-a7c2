/* A7 C II De-Squeeze Display menu (dsqmenu_c2_v1) inside the Pilot open-gate
 * module.
 *
 * This is the Pilot-injection port of a7cii-open-gate-test's level 36/37/38
 * libraries.  The numbers come from dsq_tables.h, generated unchanged from
 * the kit's expected_pb_dsqmenu_c2_v1.h.  Instead of a USB service process
 * writing through /proc/self/mem, this file uses PilotApi.memory_read and
 * PilotApi.memory_patch: the same appFw.so mappings, the same guarded writes,
 * the same read-back and the same undo order as the kit's level 37/38.
 *
 * The 6136-byte code block is mapped anonymously (RX) with one RW data page,
 * exactly as the kit's pb_make_block does.  No firmware file and no flash is
 * written; a cold boot drops everything.
 */
#define _GNU_SOURCE
#include "dsq_menu.h"
#include "dsq_tables.h"

#include "pilot.h"

#include <dlfcn.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

enum {
    PB_STOCK = 0,
    PB_TARGET = 1,
    PB_OTHER = 2,
    PB_UNREAD = 3
};

struct pb_ctx {
    const PilotApi *api;
    uint64_t base;
    uint64_t first_size;
    uint8_t st_s0[PB_MAX];
    uint8_t st_ds[PB_MAX];
    uint8_t st_p[PB_MAX];
    uint8_t st_t[PB_MAX];
    uint8_t got_s0[PB_MAX][16];
    uint8_t tmp_ds[16];
    uint64_t node[PB_MAX];
    uint8_t done_s0[PB_MAX];
    uint8_t done_ds[PB_MAX];
    uint8_t done_p[PB_MAX];
    uint8_t done_t[PB_MAX];
    uint64_t block_at;
    void *code;
    size_t code_len;
    void *data_page;
    int n_stock;
    int n_target;
    int n_label_runtime;
    int n_label_file;
    char *err;
    size_t err_len;
};

static void pb_err(struct pb_ctx *c, const char *fmt, ...)
{
    va_list ap;

    if (!c || !c->err || !c->err_len)
        return;
    va_start(ap, fmt);
    (void)vsnprintf(c->err, c->err_len, fmt, ap);
    va_end(ap);
}

/* --------------------------------------------------------- appFw mappings */

struct pb_layout_q {
    uint64_t at;
    uint64_t len;
    uint32_t want_foff;
    uint32_t foff;
    uint64_t base;
    uint64_t first_size;
    int found;
};

#ifndef AOG_HOST_TEST
static int pb_phdr_cb(struct dl_phdr_info *info, size_t info_size, void *opaque)
{
    struct pb_layout_q *q = opaque;

    (void)info_size;
    if (!info->dlpi_name || strstr(info->dlpi_name, "appFw.so") == NULL)
        return 0;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        uint64_t start;
        uint64_t end;

        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_R))
            continue;
        start = (uint64_t)info->dlpi_addr + (uint64_t)ph->p_vaddr;
        end = start + (uint64_t)ph->p_memsz;
        if (q->at == 0) { /* the first mapping, with file offset 0 */
            if (ph->p_offset != 0 || q->found)
                continue;
            q->base = (uint64_t)info->dlpi_addr;
            q->first_size = (uint64_t)ph->p_memsz;
            q->found = 1;
            return 1;
        }
        if (q->at < start || q->len > end - start)
            continue;
        q->foff = (uint32_t)((uint64_t)ph->p_offset + (q->at - start));
        q->found = 1;
        return 1;
    }
    return 0;
}
#endif

/* base = the load address of appFw.so's offset-0 mapping; first_size is the
 * size of that mapping, which is what the kit's seg0 guard checks against. */
static int pb_layout(struct pb_ctx *c)
{
#ifdef AOG_HOST_TEST
    return aog_host_appfw_layout(&c->base, &c->first_size);
#else
    struct pb_layout_q q;

    memset(&q, 0, sizeof(q));
    (void)dl_iterate_phdr(pb_phdr_cb, &q);
    if (!q.found) {
        pb_err(c, "appFw.so has no readable mapping with file offset 0");
        return -1;
    }
    c->base = q.base;
    c->first_size = q.first_size;
    return 0;
#endif
}

/* A data-segment entry may only be used inside a readable appFw.so mapping
 * whose file offset is the design's.  Without this, an unrelated mapping at
 * the same address would look like the firmware table. */
static int pb_mapped(struct pb_ctx *c, uint64_t va, uint32_t len, uint32_t want_foff)
{
#ifdef AOG_HOST_TEST
    (void)c;
    return aog_host_appfw_mapped(va, len, want_foff);
#else
    struct pb_layout_q q;

    if (!c->base || c->base > UINT64_MAX - va)
        return 0;
    memset(&q, 0, sizeof(q));
    q.at = c->base + va;
    q.len = len;
    q.want_foff = want_foff;
    (void)dl_iterate_phdr(pb_phdr_cb, &q);
    return q.found && q.foff == q.want_foff;
#endif
}

/* --------------------------------------------------------------- raw I/O */

static int pb_rd(struct pb_ctx *c, uint64_t at, void *out, uint32_t len)
{
    if (!len || !c->api->memory_read)
        return -1;
    return c->api->memory_read((uintptr_t)at, out, len) == PILOT_STATUS_OK;
}

/* One guarded write: read the current bytes, hand them to Pilot as the
 * expected value, then read back.  This is the kit's pb_put with the CP/AP
 * patch guard the framework already enforces. */
static int pb_put(struct pb_ctx *c, uint64_t at, const void *bytes, uint32_t len)
{
    uint8_t cur[16];

    if (!len || len > sizeof(cur) || !c->api->memory_patch)
        return 0;
    if (!pb_rd(c, at, cur, len))
        return 0;
    if (memcmp(cur, bytes, len) == 0)
        return 1;
    if (c->api->memory_patch((uintptr_t)at, cur, bytes, len) != PILOT_STATUS_OK)
        return 0;
    if (!pb_rd(c, at, cur, len) || memcmp(cur, bytes, len) != 0)
        return 0;
    return 1;
}

/* The code block is anonymous, so Pilot's appFw-only memory_read cannot touch
 * it.  Verify the mapping in /proc/self/maps first, then read directly; an
 * unrelated address therefore fails instead of crashing the camera. */
static int pb_range_readable(uint64_t at, uint64_t len)
{
    FILE *maps;
    char line[512];
    int found = 0;

    if (!len || at > UINT64_MAX - len)
        return 0;
    maps = fopen("/proc/self/maps", "r");
    if (!maps)
        return 0;
    while (!found && fgets(line, sizeof(line), maps)) {
        uint64_t lo = 0;
        uint64_t hi = 0;
        const char *p = line;

        while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
               (*p >= 'A' && *p <= 'F')) {
            uint64_t d = (*p >= '0' && *p <= '9') ? (uint64_t)(*p - '0') :
                        (*p >= 'a' && *p <= 'f') ? (uint64_t)(*p - 'a' + 10) :
                                                   (uint64_t)(*p - 'A' + 10);
            lo = (lo << 4) | d;
            p++;
        }
        if (*p++ != '-')
            continue;
        while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
               (*p >= 'A' && *p <= 'F')) {
            uint64_t d = (*p >= '0' && *p <= '9') ? (uint64_t)(*p - '0') :
                        (*p >= 'a' && *p <= 'f') ? (uint64_t)(*p - 'a' + 10) :
                                                   (uint64_t)(*p - 'A' + 10);
            hi = (hi << 4) | d;
            p++;
        }
        while (*p == ' ')
            p++;
        if (*p != 'r')
            continue;
        if (at >= lo && at + len <= hi)
            found = 1;
    }
    fclose(maps);
    return found;
}

static int pb_direct_rd(struct pb_ctx *c, uint64_t at, void *out, uint32_t len)
{
    if (!pb_range_readable(at, len)) {
        pb_err(c, "block address 0x%llx is not in a readable mapping", (unsigned long long)at);
        return -1;
    }
    memcpy(out, (const void *)(uintptr_t)at, len);
    return 0;
}

/* A block at b is ours when every byte but the two words we write is the
 * design's, its base word is this process's appFw load base and its data page
 * can be read.  This is the kit's pb_block_ok, with /proc/self/maps guarding
 * the direct reads instead of /proc/self/mem. */
static int pb_block_ok(struct pb_ctx *c, uint64_t b)
{
    uint8_t got[256];
    uint64_t words[2] = { 0, 0 };
    uint32_t w = 0;
    uint64_t nb = PB_BLOCK_BYTES;
    uint64_t o;

    if (!b || (b & 0xfff) || nb < 32)
        return 0;
    for (o = 0; o < nb; o += sizeof(got)) {
        uint32_t n = (nb - o < sizeof(got)) ? (uint32_t)(nb - o) : (uint32_t)sizeof(got);
        uint32_t i;

        if (pb_direct_rd(c, b + o, got, n) != 0) {
            pb_err(c, "block read failed at +0x%llx", (unsigned long long)o);
            return 0;
        }
        for (i = 0; i < n; i++) {
            if ((o + i < 8 || o + i >= 24) && got[i] != pb_block[o + i]) {
                pb_err(c, "block byte +0x%llx is 0x%02x, expected 0x%02x",
                       (unsigned long long)(o + i), got[i], pb_block[o + i]);
                return 0;
            }
        }
    }
    if (pb_direct_rd(c, b + 8, words, 16) != 0 || words[0] != c->base) {
        pb_err(c, "block base word is 0x%llx, expected 0x%llx",
               (unsigned long long)words[0], (unsigned long long)c->base);
        return 0;
    }
    if (pb_direct_rd(c, (uint64_t)words[1], &w, 4) != 0) {
        pb_err(c, "block data page 0x%llx is not readable", (unsigned long long)words[1]);
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------- site checking */

static int pb_site(struct pb_ctx *c, const struct pb_site *e, uint64_t va,
                   int mapped, uint8_t *got)
{
    uint8_t local[16];
    int st;

    if (!mapped) {
        pb_err(c, "site 0x%x is not in a readable appFw.so mapping at its file offset", e->off);
        return PB_UNREAD;
    }
    if (e->len > sizeof(local) || !pb_rd(c, c->base + va, local, e->len)) {
        pb_err(c, "site 0x%x is not readable", e->off);
        return PB_UNREAD;
    }
    memcpy(got, local, e->len);
    if (e->kind == 2) /* a label slot: the file's id or a runtime text id */
        st = memcmp(local, e->stock, e->len) == 0 ? PB_STOCK :
             (e->len == 4 && local[3] == 1) ? PB_TARGET : PB_OTHER;
    else
        st = memcmp(local, e->stock, e->len) == 0 ? PB_STOCK :
             (e->kind && memcmp(local, e->changed, e->len) == 0) ? PB_TARGET : PB_OTHER;
    return st;
}

static int pb_ptr_state(struct pb_ctx *c, const struct pb_ptr *p)
{
    uint8_t raw[8];
    uint64_t v;
    uint64_t b;

    if (!pb_mapped(c, p->va, 8, p->foff)) {
        pb_err(c, "pointer 0x%x is not in a readable appFw.so mapping at its file offset", p->va);
        return PB_UNREAD;
    }
    if (!pb_rd(c, c->base + p->va, raw, sizeof(raw))) {
        pb_err(c, "pointer 0x%x is not readable", p->va);
        return PB_UNREAD;
    }
    memcpy(&v, raw, sizeof(v));
    if (v == c->base + p->old_target)
        return PB_STOCK;
    b = v - p->new_off;
    if ((c->block_at && b == c->block_at) || (!c->block_at && pb_block_ok(c, b))) {
        c->block_at = b;
        return PB_TARGET;
    }
    return PB_OTHER;
}

/* Walk the std::map container the way appFw's own lookup does; every node is
 * read through Pilot's guarded appFw memory API. */
static int pb_tree(struct pb_ctx *c, uint32_t i)
{
    const volatile struct pb_treev *t = &pb_trees[i];
    uint8_t raw[8];
    uint64_t n = 0;
    uint32_t k = 0;
    uint32_t v = 0;
    uint32_t steps;

    if (!pb_rd(c, c->base + t->va + 0x10, raw, 8)) {
        pb_err(c, "tree 0x%x has no readable root", t->va);
        return PB_UNREAD;
    }
    memcpy(&n, raw, sizeof(n));
    for (steps = 0; n && steps < 64; steps++) {
        if (!pb_rd(c, n + 0x20, raw, 4)) {
            pb_err(c, "tree 0x%x has an unreadable node", t->va);
            return PB_UNREAD;
        }
        memcpy(&k, raw, sizeof(k));
        if (k == (uint32_t)t->key) {
            if (!pb_rd(c, n + 0x24, raw, 4)) {
                pb_err(c, "tree 0x%x has an unreadable value", t->va);
                return PB_UNREAD;
            }
            memcpy(&v, raw, sizeof(v));
            c->node[i] = n;
            return v == (uint32_t)t->old ? PB_STOCK :
                   v == (uint32_t)t->new ? PB_TARGET : PB_OTHER;
        }
        if (!pb_rd(c, n + (t->key < (int)k ? 0x10u : 0x18u), raw, 8)) {
            pb_err(c, "tree 0x%x has an unreadable child", t->va);
            return PB_UNREAD;
        }
        memcpy(&n, raw, sizeof(n));
    }
    pb_err(c, "tree 0x%x has no node for key %d", t->va, t->key);
    return PB_UNREAD;
}

static int pb_check(struct pb_ctx *c)
{
    uint32_t i;
    int bad = 0;

    for (i = 0; i < PB_N_S0; i++) {
        const struct pb_site *e = &pb_s0[i];

        c->st_s0[i] = (uint8_t)pb_site(c, e, e->off,
                        (uint64_t)e->off < c->first_size &&
                        (uint64_t)e->len <= c->first_size - (uint64_t)e->off,
                        c->got_s0[i]);
        if (c->st_s0[i] >= PB_OTHER)
            bad = 1;
    }
    for (i = 0; i < PB_N_DS; i++) {
        const struct pb_site *e = &pb_ds[i];

        c->st_ds[i] = (uint8_t)pb_site(c, e, e->off,
                        pb_mapped(c, e->off, e->len, pb_ds_foff[i]), c->tmp_ds);
        if (c->st_ds[i] >= PB_OTHER)
            bad = 1;
    }
    for (i = 0; i < PB_N_PTR; i++) {
        c->st_p[i] = (uint8_t)pb_ptr_state(c, &pb_ptr[i]);
        if (c->st_p[i] >= PB_OTHER)
            bad = 1;
    }
    for (i = 0; i < PB_N_TREE; i++) {
        c->st_t[i] = (uint8_t)pb_tree(c, i);
        if (c->st_t[i] >= PB_OTHER)
            bad = 1;
    }
    if (bad) {
        if (!c->err || !c->err[0])
            pb_err(c, "a DSQ menu site is neither the A7 C II 2.01 stock bytes nor the design's");
        return -1;
    }
    for (i = 0; i < PB_N_S0; i++) {
        if (pb_s0[i].kind == 2) {
            if (c->st_s0[i] == PB_STOCK)
                c->n_label_file++;
            else
                c->n_label_runtime++;
        } else if (pb_s0[i].kind) {
            if (c->st_s0[i] == PB_STOCK)
                c->n_stock++;
            else
                c->n_target++;
        }
    }
    for (i = 0; i < PB_N_DS; i++) {
        if (pb_ds[i].kind == 2) {
            if (c->st_ds[i] == PB_STOCK)
                c->n_label_file++;
            else
                c->n_label_runtime++;
        } else if (pb_ds[i].kind) {
            if (c->st_ds[i] == PB_STOCK)
                c->n_stock++;
            else
                c->n_target++;
        }
    }
    for (i = 0; i < PB_N_PTR; i++) {
        if (c->st_p[i] == PB_STOCK)
            c->n_stock++;
        else
            c->n_target++;
    }
    for (i = 0; i < PB_N_TREE; i++) {
        if (c->st_t[i] == PB_STOCK)
            c->n_stock++;
        else
            c->n_target++;
    }
    return 0;
}

/* -------------------------------------------------------------- the block */

static int pb_make_block(struct pb_ctx *c)
{
    size_t len = (PB_BLOCK_BYTES + 0xfffUL) & ~(size_t)0xfffUL;
    void *code = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *data = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t words[2];

    if (code == MAP_FAILED || data == MAP_FAILED) {
        pb_err(c, "cannot map the DSQ menu code/data pages");
        if (code != MAP_FAILED)
            (void)munmap(code, len);
        if (data != MAP_FAILED)
            (void)munmap(data, 0x1000);
        return -1;
    }
    memcpy(code, pb_block, PB_BLOCK_BYTES);
    words[0] = c->base;
    words[1] = (uint64_t)(uintptr_t)data;
    memcpy((uint8_t *)code + 8, words, 16);
    if (mprotect(code, len, PROT_READ | PROT_EXEC) != 0) {
        pb_err(c, "cannot make the DSQ menu code page executable");
        (void)munmap(code, len);
        (void)munmap(data, 0x1000);
        return -1;
    }
    __builtin___clear_cache((char *)code, (char *)code + PB_BLOCK_BYTES);
    c->code = code;
    c->code_len = len;
    c->data_page = data;
    c->block_at = (uint64_t)(uintptr_t)code;
    if (!pb_block_ok(c, c->block_at) || !c->block_at) {
        if (!c->err || !c->err[0])
            pb_err(c, "the DSQ menu code block did not read back as the design's");
        (void)munmap(code, len);
        (void)munmap(data, 0x1000);
        c->code = c->data_page = NULL;
        c->code_len = 0;
        c->block_at = 0;
        return -1;
    }
    return 0;
}

/* ----------------------------------------------------------- apply / undo */

static int pb_do_apply(struct pb_ctx *c)
{
    uint32_t i;
    int failed = 0;
    int p_stock = 0;

    if (!c->n_stock) {
        if (c->err)
            c->err[0] = '\0';
        return 0;
    }
    for (i = 0; i < PB_N_S0 && !failed; i++) {
        if (pb_s0[i].kind == 1 && c->st_s0[i] == PB_STOCK) {
            c->done_s0[i] = 1;
            failed = !pb_put(c, c->base + pb_s0[i].off, pb_s0[i].changed, pb_s0[i].len);
        }
    }
    for (i = 0; i < PB_N_TREE && !failed; i++) {
        if (c->st_t[i] == PB_STOCK) {
            uint32_t tv = (uint32_t)pb_trees[i].new;

            c->done_t[i] = 1;
            failed = !pb_put(c, c->node[i] + 0x24, &tv, 4);
        }
    }
    for (i = 0; i < PB_N_PTR; i++) {
        if (c->st_p[i] == PB_STOCK)
            p_stock++;
    }
    if (!failed && p_stock && !c->block_at)
        failed = pb_make_block(c) != 0;
    for (i = 0; i < PB_N_PTR && !failed; i++) {
        if (c->st_p[i] == PB_STOCK) {
            uint64_t v = c->block_at + pb_ptr[i].new_off;

            c->done_p[i] = 1;
            failed = !pb_put(c, c->base + pb_ptr[i].va, &v, 8);
        }
    }
    for (i = 0; i < PB_N_DS && !failed; i++) {
        if (pb_ds[i].kind && c->st_ds[i] == PB_STOCK) {
            c->done_ds[i] = 1;
            failed = !pb_put(c, c->base + pb_ds[i].off, pb_ds[i].changed, pb_ds[i].len);
        }
    }
    if (!failed) {
        if (c->err)
            c->err[0] = '\0';
        return 0;
    }
    if (!c->err || !c->err[0])
        pb_err(c, "a DSQ menu write did not hold");
    for (i = 0; i < PB_N_DS; i++)
        if (c->done_ds[i])
            (void)pb_put(c, c->base + pb_ds[i].off, pb_ds[i].stock, pb_ds[i].len);
    for (i = PB_N_PTR; i-- > 0; )
        if (c->done_p[i]) {
            uint64_t v = c->base + pb_ptr[i].old_target;

            (void)pb_put(c, c->base + pb_ptr[i].va, &v, 8);
        }
    for (i = PB_N_TREE; i-- > 0; )
        if (c->done_t[i]) {
            uint32_t tv = (uint32_t)pb_trees[i].old;

            (void)pb_put(c, c->node[i] + 0x24, &tv, 4);
        }
    for (i = PB_N_S0; i-- > 0; )
        if (c->done_s0[i])
            (void)pb_put(c, c->base + pb_s0[i].off, pb_s0[i].stock, pb_s0[i].len);
    return -1;
}

static int pb_do_putback(struct pb_ctx *c)
{
    uint32_t i;
    int failed = 0;

    if (!c->n_target && !c->n_label_runtime) {
        if (c->err)
            c->err[0] = '\0';
        return 0;
    }
    for (i = 0; i < PB_N_DS && !failed; i++) {
        if (pb_ds[i].kind && c->st_ds[i] == PB_TARGET) {
            c->done_ds[i] = 1;
            failed = !pb_put(c, c->base + pb_ds[i].off, pb_ds[i].stock, pb_ds[i].len);
        }
    }
    for (i = PB_N_PTR; i-- > 0 && !failed; ) {
        if (c->st_p[i] == PB_TARGET) {
            uint64_t v = c->base + pb_ptr[i].old_target;

            c->done_p[i] = 1;
            failed = !pb_put(c, c->base + pb_ptr[i].va, &v, 8);
        }
    }
    for (i = PB_N_TREE; i-- > 0 && !failed; ) {
        if (c->st_t[i] == PB_TARGET) {
            uint32_t tv = (uint32_t)pb_trees[i].old;

            c->done_t[i] = 1;
            failed = !pb_put(c, c->node[i] + 0x24, &tv, 4);
        }
    }
    for (i = PB_N_S0; i-- > 0 && !failed; ) {
        if (pb_s0[i].kind && c->st_s0[i] == PB_TARGET) {
            const uint8_t *back = pb_s0[i].kind == 2 ? c->got_s0[i] : pb_s0[i].stock;

            c->done_s0[i] = 1;
            failed = !pb_put(c, c->base + pb_s0[i].off, back, pb_s0[i].len);
        }
    }
    if (!failed) {
        if (c->err)
            c->err[0] = '\0';
        return 0;
    }
    if (!c->err || !c->err[0])
        pb_err(c, "a DSQ menu put-back write did not hold");
    for (i = 0; i < PB_N_S0; i++)
        if (c->done_s0[i]) {
            const uint8_t *back = pb_s0[i].kind == 2 ? c->got_s0[i] : pb_s0[i].changed;

            (void)pb_put(c, c->base + pb_s0[i].off, back, pb_s0[i].len);
        }
    for (i = 0; i < PB_N_TREE; i++)
        if (c->done_t[i]) {
            uint32_t tv = (uint32_t)pb_trees[i].new;

            (void)pb_put(c, c->node[i] + 0x24, &tv, 4);
        }
    for (i = 0; i < PB_N_PTR; i++)
        if (c->done_p[i]) {
            uint64_t v = c->block_at + pb_ptr[i].new_off;

            (void)pb_put(c, c->base + pb_ptr[i].va, &v, 8);
        }
    for (i = 0; i < PB_N_DS; i++)
        if (c->done_ds[i])
            (void)pb_put(c, c->base + pb_ds[i].off, pb_ds[i].changed, pb_ds[i].len);
    return -1;
}

/* ------------------------------------------------------------------ entry */

int aog_dsq_run(const struct PilotApi *api, int putback, int dry,
                char *err, size_t err_len, struct aog_dsq_counts *counts)
{
    struct pb_ctx c;

    if (counts) {
        counts->applied = 0;
        counts->skipped = 0;
    }
    if (err && err_len)
        err[0] = '\0';
    if (!api || !(api->feature_flags & PILOT_FEATURE_APPFW_MEMORY) ||
        !api->memory_read || !api->memory_patch) {
        if (err && err_len)
            (void)snprintf(err, err_len, "DSQ menu needs Pilot's appFw memory API");
        return -1;
    }
    memset(&c, 0, sizeof(c));
    c.api = api;
    c.err = err;
    c.err_len = err_len ? err_len : 1;
    if (pb_layout(&c) != 0)
        return -1;
    if (pb_check(&c) != 0)
        return -1;
    if (err && err_len) /* probing for an existing block may have left a note */
        err[0] = '\0';
    if (counts) {
        counts->applied = putback ? (uint32_t)c.n_target : (uint32_t)c.n_stock;
        counts->skipped = putback ? (uint32_t)c.n_stock :
                          (uint32_t)(c.n_target + c.n_label_runtime + c.n_label_file);
    }
    if (dry)
        return 0;
    return putback ? pb_do_putback(&c) : pb_do_apply(&c);
}
