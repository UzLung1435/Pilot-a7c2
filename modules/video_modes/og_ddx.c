/* A6700 FW 2.00. DDX source records are relative to their own crop.
 * See FireHydrant research/cpdex/DDX_OPENGATE_2026-12-16.md. */
#define _GNU_SOURCE
#include "video_mode_patches.h"
#include "og_ddx.h"
#include "cp_targets/cp_target_a6700_fw200.h"
#include <stdio.h>
#include <stdlib.h>

#define END_POINT 0x3ffeffe0u
#define MAX_BYTES 65536u
#define TAG_DDX 0x44445831u
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))

struct Geometry {
    uint16_t flags, x, y, w, h, mode;
};
struct Span { uint32_t offset, bytes; };
struct Table { struct Span span; struct Geometry geom; };
struct Change { struct Table stock, og; };
struct Plan {
    uint32_t base[2], buffer, bytes;
    struct Change slot[4];
};
struct Workspace {
    uint32_t raw[MAX_BYTES/4], points[2*MAX_BYTES], count;
    uint32_t packed[4][MAX_BYTES/4];
};
static const uint32_t banks[] = {0x017bdca4, 0x017bfd94};
static int ddx_geom_valid(const struct Geometry *g) {
    return g->w > 0u && g->h > 0u &&
           (uint32_t)g->x + (uint32_t)g->w <= 8192u &&
           (uint32_t)g->y + (uint32_t)g->h <= 8192u;
}
static struct Plan plan;

static int compare_point(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* Each low nibble is a four-pixel mask. Split lanes overlap by 16 pixels. */
static int unpack(struct Workspace *ws, const struct Table *t) {
    unsigned words = t->span.bytes/4;
    for (unsigned i=0; i<words; ++i) {
        uint32_t v = ws->raw[i];
        if (v == END_POINT)
            return words-i <= 2 && ws->raw[words-1] == END_POINT;
        unsigned y = v >> 16, x = (v >> 2) & 0x3ffc;
        if (!(v & 15) || y >= t->geom.h) return 0;
        for (unsigned j=0; j<4; ++j) {
            if (!(v & (1u<<j))) continue;
            if (x+j >= t->geom.w || ws->count == COUNT(ws->points)) return 0;
            ws->points[ws->count++] = ((y+t->geom.y)<<16) | (x+j+t->geom.x);
        }
    }
    return 0;
}

static unsigned pack(const struct Workspace *ws, struct Geometry g, uint32_t *out) {
    unsigned n=0;
    for (unsigned i=0; i<ws->count; ++i) {
        unsigned x=(ws->points[i]&65535u)-g.x, y=(ws->points[i]>>16)-g.y;
        if (x>=g.w || y>=g.h) continue;
        uint32_t group=(y<<16) | ((x>>2)<<4);
        if (!n || (out[n-1]&~15u)!=group) {
            if (n>=MAX_BYTES/4-1) return 0;
            out[n++]=group;
        }
        out[n-1] |= 1u<<(x&3);
    }
    out[n++]=END_POINT;
    if (n&1) out[n++]=END_POINT;
    return n*4;
}

static uint32_t span_addr(unsigned bank, unsigned idx) {
    return banks[bank]+0x978+8*idx;
}
static uint32_t geom_addr(unsigned bank, unsigned idx) {
    return banks[bank]+0x12d8+12*idx;
}

static int fetch(const PilotCpMemApi *cp, unsigned bank, unsigned idx, struct Table *t) {
    return cp->read(span_addr(bank,idx), &t->span, 8)==PILOT_STATUS_OK &&
           cp->read(geom_addr(bank,idx), &t->geom, 12)==PILOT_STATUS_OK;
}

static int transfer(const PilotCpMemApi *cp, uint32_t addr, uint32_t *data,
                    unsigned n, int write) {
    while (n) {
        unsigned len=n>4096 ? 4096 : n;
        PilotStatus rc=write ? cp->write(addr,data,len) : cp->read(addr,data,len);
        if (rc!=PILOT_STATUS_OK) return 0;
        addr+=len;
        data+=len/4;
        n-=len;
    }
    return 1;
}

static int failure(const PilotApi *api, const char *stage, unsigned slot) {
    char line[96];
    snprintf(line,sizeof(line),"VMOD_DDX_FAIL stage=%s slot=%u",stage,slot);
    pm_emit_log(api,line);
    return 0;
}

static int failure_source(const PilotApi *api, unsigned bank, unsigned slot,
                          const char *reason, const struct Table *t) {
    char line[192];
    snprintf(line,sizeof(line),
             "VMOD_DDX_FAIL stage=source bank=%u slot=%u reason=%s off=0x%x bytes=%u geom=%u,%u,%u,%u,%u,%u",
             bank,slot,reason,t->span.offset,t->span.bytes,
             t->geom.flags,t->geom.x,t->geom.y,t->geom.w,t->geom.h,t->geom.mode);
    pm_emit_log(api,line);
    return 0;
}

static int build_bank(const PilotApi *api, struct Workspace *ws, unsigned b) {
    const PilotCpMemApi *cp=api->cp_mem;
    uint32_t head[3];
    if (cp->read(banks[b]+8,head,sizeof(head))!=PILOT_STATUS_OK ||
        head[2]!=25 || head[0]<0x1000000 || head[0]>=0x7f000000 || (head[0]&15))
        return failure(api,"bank",b);
    plan.base[b]=head[0];
    ws->count=0;
    const unsigned ids[]={18,20,5,6};
    for (unsigned j=0; j<4; ++j) {
        unsigned id=ids[j], lane=j&1, slot=2*b+lane;
        struct Table t = {{0,0},{0,0,0,0,0,0}};
        if (!fetch(cp,b,id,&t))
            return failure_source(api,b,id,"fetch",&t);
        if (!ddx_geom_valid(&t.geom))
            return failure_source(api,b,id,"geom",&t);
        if ((t.span.offset&3u)!=0u)
            return failure_source(api,b,id,"offset_align",&t);
        if (t.span.bytes<4u || t.span.bytes>MAX_BYTES || (t.span.bytes&3u)!=0u)
            return failure_source(api,b,id,"bytes",&t);
        uint64_t src_addr=(uint64_t)head[0]+(uint64_t)t.span.offset;
        if (src_addr<0x01000000ULL || src_addr+(uint64_t)t.span.bytes>0x7f000000ULL)
            return failure_source(api,b,id,"addr",&t);
        if (!transfer(cp,(uint32_t)src_addr,ws->raw,t.span.bytes,0))
            return failure_source(api,b,id,"read",&t);
        if (j<2) {
            if (!unpack(ws,&t)) return failure(api,"decode",id);
            if (j==1) qsort(ws->points,ws->count,4,compare_point);
            continue;
        }
        uint32_t *dst=ws->packed[slot];
        if (pack(ws,t.geom,dst)!=t.span.bytes || memcmp(dst,ws->raw,t.span.bytes))
            return failure(api,"stock_compare",slot);
        struct Change *c=&plan.slot[slot];
        c->stock=t;
        c->og.geom=t.geom;
        c->og.geom.y=214;
        c->og.geom.h=3884;
        c->og.span.bytes=pack(ws,c->og.geom,dst);
        if (!c->og.span.bytes) return failure(api,"capacity",slot);
    }
    return 1;
}

static int prepare(const PilotApi *api, struct Workspace *ws) {
    if (!build_bank(api,ws,0) || !build_bank(api,ws,1)) return 0;
    unsigned size=0;
    for (unsigned i=0; i<4; ++i)
        size+=(plan.slot[i].og.span.bytes+15u)&~15u;
    uint32_t addr=0;
    if (pilot_cpmem_alloc_state(api,&kPilotCpTarget_a6700_fw200,TAG_DDX,size,&addr)
        !=PILOT_STATUS_OK) return failure(api,"allocate",size);
    plan.buffer=addr;
    plan.bytes=size;
    (void)vmod_cp_dcache_flush_range(api,plan.buffer,plan.buffer+plan.bytes);
    for (unsigned i=0; i<4; ++i) {
        struct Span *s=&plan.slot[i].og.span;
        /* FW 0x8c8416 adds this byte offset to the bank base modulo 2^32. */
        s->offset=addr-plan.base[i/2];
        if (!transfer(api->cp_mem,addr,ws->packed[i],s->bytes,1) ||
            !transfer(api->cp_mem,addr,ws->raw,s->bytes,0) ||
            memcmp(ws->packed[i],ws->raw,s->bytes)) {
            pilot_cpmem_free(api,plan.buffer,TAG_DDX);
            plan.buffer=0;
            return failure(api,"readback",i);
        }
        addr+=(s->bytes+15u)&~15u;
    }
    if (!vmod_cp_dcache_flush_range(api,plan.buffer,plan.buffer+plan.bytes)) {
        pilot_cpmem_free(api,plan.buffer,TAG_DDX);
        plan.buffer=0;
        return failure(api,"dcache_flush",plan.bytes);
    }
    return 1;
}

/* Called inside the same journal as the sensor records. Both OG modes share
 * the plan. Keep original spans until rollback is no longer possible. */
int vmod_ddx_apply(const PilotApi *api, int enable) {
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write ||
        !api->cp_mem->patch) return failure(api,"cp_api",0);
    if (enable && plan.buffer) {
        /* A wake can reset CP RAM independently of the module worker. */
        uint32_t hdr[4];
        if (api->cp_mem->read(plan.buffer-16,hdr,16)!=PILOT_STATUS_OK)
            return failure(api,"owner_read",0);
        if (hdr[0]!=PILOT_CPMEM_ALLOC_MAGIC || hdr[1]<plan.bytes+16 ||
            hdr[2]!=TAG_DDX || hdr[3]!=PILOT_CPMEM_STATE_IN_USE) {
            for (unsigned i=0; i<4; ++i) {
                struct Table live;
                if (!fetch(api->cp_mem,i/2,5+(i&1),&live) ||
                    memcmp(&live,&plan.slot[i].stock,sizeof(live)))
                    return failure(api,"owner_changed",i);
            }
            plan.buffer=0;
        }
    }
    if (!plan.buffer) {
        if (!enable) return 1;
        struct Workspace *ws=calloc(1,sizeof(*ws));
        if (!ws) return failure(api,"workspace",0);
        int ok=prepare(api,ws);
        free(ws);
        if (!ok) return 0;
    }
    const VmodCpSpan ddx_spans[4] = {
        { span_addr(0, 5), span_addr(0, 7) },
        { geom_addr(0, 5), geom_addr(0, 7) },
        { span_addr(1, 5), span_addr(1, 7) },
        { geom_addr(1, 5), geom_addr(1, 7) },
    };
    (void)vmod_cp_dcache_flush_spans(api, ddx_spans, 4u);
    for (unsigned i=0; i<4; ++i) {
        unsigned b=i/2, id=5+(i&1);
        const struct Change *c=&plan.slot[i];
        const struct Table *from=enable ? &c->stock : &c->og;
        const struct Table *to=enable ? &c->og : &c->stock;
        uint32_t base;
        if (api->cp_mem->read(banks[b]+8,&base,4)!=PILOT_STATUS_OK || base!=plan.base[b])
            return failure(api,"base_changed",i);
        if (vmod_patch_cp(span_addr(b,id),(const uint8_t *)&from->span,
                          (const uint8_t *)&to->span,8,0,NULL,NULL)!=PILOT_STATUS_OK ||
            vmod_patch_cp(geom_addr(b,id),(const uint8_t *)&from->geom,
                          (const uint8_t *)&to->geom,12,0,NULL,NULL)!=PILOT_STATUS_OK)
            return failure(api,"publish",i);
    }
    char line[128];
    snprintf(line,sizeof(line),"VMOD_DDX en=%d og_bytes=%u/%u/%u/%u",enable,
             plan.slot[0].og.span.bytes,plan.slot[1].og.span.bytes,
             plan.slot[2].og.span.bytes,plan.slot[3].og.span.bytes);
    pm_emit_log(api,line);
    return 1;
}

void vmod_ddx_finish(const PilotApi *api) {
    if (!plan.buffer) return;
    for (unsigned i=0; i<4; ++i) {
        struct Table live;
        if (!fetch(api->cp_mem,i/2,5+(i&1),&live) ||
            memcmp(&live,&plan.slot[i].stock,sizeof(live))) return;
    }
    if (pilot_cpmem_free(api,plan.buffer,TAG_DDX)==PILOT_STATUS_OK)
        plan.buffer=0;
    else
        failure(api,"release",0);
}
