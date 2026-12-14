/*
 * Host-side test for the re-ported A7C II Menu UI backend.
 *
 * It includes pilot_menu_ui_a7c2.c directly so the install phases can be
 * driven against a synthetic appFw memory image.  No camera, no IDA and no
 * AArch64 toolchain are needed:
 *
 *   cc -std=c11 -Wall -Wextra -Werror -DPILOT_MODEL_A7C2 \
 *      -I ../../patch -I .. -o test_a7c2_backend test_a7c2_backend.c
 *   ./test_a7c2_backend
 *
 * What is asserted:
 *   1. the default build preflights every point and performs ZERO writes;
 *   2. dependency services report honest capabilities (no hook => no bit);
 *   3. services without a backing hook return PILOT_STATUS_DISABLED;
 *   4. a single corrupted GOT slot aborts the install with zero writes;
 *   5. the capability/model query is exported for dependent modules.
 */
#include "../pilot_menu_ui_a7c2.c"

#include <assert.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* Sparse synthetic appFw image                                       */
/* ------------------------------------------------------------------ */
#define REGION_MAX 40

typedef struct {
    uintptr_t base;
    size_t size;
    uint8_t *data;
} Region;

static Region g_regions[REGION_MAX];
static size_t g_region_count;
static int g_patch_calls;
static int g_log_calls;
static uintptr_t g_fake_base = 0x700000000000ull;

static uint8_t *region_alloc(uintptr_t base, size_t size)
{
    assert(g_region_count < REGION_MAX);
    Region *r = &g_regions[g_region_count++];
    r->base = base;
    r->size = size;
    r->data = (uint8_t *)calloc(1, size);
    assert(r->data);
    return r->data;
}

static uint8_t *region_find(uintptr_t addr, size_t len)
{
    for (size_t i = 0; i < g_region_count; ++i) {
        Region *r = &g_regions[i];
        if (addr >= r->base && addr + len <= r->base + r->size)
            return r->data + (addr - r->base);
    }
    return NULL;
}

static void put_u32(uintptr_t addr, uint32_t value)
{
    uint8_t *p = region_find(addr, 4);
    assert(p);
    memcpy(p, &value, sizeof(value));
}

static void put_u64(uintptr_t addr, uint64_t value)
{
    uint8_t *p = region_find(addr, 8);
    assert(p);
    memcpy(p, &value, sizeof(value));
}

static PilotStatus fake_read(uintptr_t address, void *output, size_t length)
{
    uint8_t *src = region_find(address, length);
    if (!src)
        return PILOT_STATUS_RANGE;
    memcpy(output, src, length);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_patch(uintptr_t address, const void *expected,
                              const void *replacement, size_t length)
{
    uint8_t *dst = region_find(address, length);
    if (!dst)
        return PILOT_STATUS_RANGE;
    if (memcmp(dst, expected, length) != 0)
        return PILOT_STATUS_CONFLICT;
    memcpy(dst, replacement, length);
    ++g_patch_calls;
    return PILOT_STATUS_OK;
}

static PilotStatus fake_log(const char *message)
{
    ++g_log_calls;
    if (getenv("HOST_TEST_VERBOSE"))
        fprintf(stderr, "  [log] %s\n", message);
    return PILOT_STATUS_OK;
}

static const Point *point_by_name(const char *name)
{
    for (size_t i = 0; i < sizeof(k_points) / sizeof(k_points[0]); ++i)
        if (strcmp(k_points[i].name, name) == 0)
            return &k_points[i];
    return NULL;
}

static void build_image(void)
{
    /* One window per point slot. */
    for (size_t i = 0; i < sizeof(k_points) / sizeof(k_points[0]); ++i) {
        const Point *p = &k_points[i];
        (void)region_alloc(g_fake_base + p->slot, 8);
        uint64_t value = p->runtime_value ? 0x1000ull
                                          : g_fake_base + p->expected;
        /* region_alloc returned the data pointer; write through the model. */
        uint8_t *dst = region_find(g_fake_base + p->slot, 8);
        assert(dst);
        memcpy(dst, &value, sizeof(value));
    }

    /* Layout arrays: 12 items x 0x34 with the marker pair. */
    uint8_t *la = region_alloc(g_fake_base + A7C2_LAYOUT_A_OFF,
                               A7C2_LAYOUT_ITEM_SIZE * A7C2_LAYOUT_ITEM_COUNT);
    uint8_t *lb = region_alloc(g_fake_base + A7C2_LAYOUT_B_OFF,
                               A7C2_LAYOUT_ITEM_SIZE * A7C2_LAYOUT_ITEM_COUNT);
    for (uint32_t i = 0; i < A7C2_LAYOUT_ITEM_COUNT; ++i) {
        uint32_t m1 = A7C2_LAYOUT_MARK1, m2 = A7C2_LAYOUT_MARK2;
        memcpy(la + (size_t)i * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_MARK1_OFF, &m1, sizeof(m1));
        memcpy(la + (size_t)i * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_MARK2_OFF, &m2, sizeof(m2));
        memcpy(lb + (size_t)i * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_MARK1_OFF, &m1, sizeof(m1));
        memcpy(lb + (size_t)i * A7C2_LAYOUT_ITEM_SIZE +
               A7C2_LAYOUT_MARK2_OFF, &m2, sizeof(m2));
    }

    /* Widget name table. */
    (void)region_alloc(g_fake_base + A7C2_NAME_TABLE_OFF, 0x140);

    /* Menu table: 8 categories, cat0 has 1 group, pilot slot stays empty. */
    (void)region_alloc(g_fake_base + A7C2_MENU_TABLE_OFF,
                       A7C2_MENU_TABLE_SIZE);
    put_u32(g_fake_base + A7C2_MENU_TABLE_OFF, 8u);
    put_u32(g_fake_base + A7C2_MENU_TABLE_OFF + A7C2_MENU_CAT_BASE_OFF +
            A7C2_MENU_CAT_COUNT_OFF, 1u);

    /* Page table: 0x2CB carries its own sid. */
    (void)region_alloc(g_fake_base + A7C2_PAGE_TABLE_OFF,
                       A7C2_PAGE_STOCK_COUNT * A7C2_PAGE_ENTRY_SIZE);
    put_u32(g_fake_base + A7C2_SLOT_LIST_P_FACTORY + A7C2_PAGE_SID_OFF,
            A7C2_SCREEN_ITEM_LIST);

    /* view_string::draw prologue. */
    static const uint8_t k_prologue[16] = {
        0xfd, 0x7b, 0xad, 0xa9, 0xfd, 0x03, 0x00, 0x91,
        0x01, 0x10, 0x48, 0x39, 0xf3, 0x53, 0x01, 0xa9
    };
    uint8_t *vs = region_alloc(g_fake_base + A7C2_VIEW_STRING_DRAW_OFF, 16);
    memcpy(vs, k_prologue, sizeof(k_prologue));
}

static void reset_backend(void)
{
    g_api = NULL;
    g_appfw_base = 0;
    g_installed = 0;
    g_installed_caps = 0;
    g_phase_mask = 0;
    g_publication_count = 0;
    g_opt_registry_count = 0;
    g_desc_registry_count = 0;
    g_mod_count = 0;
    g_patch_calls = 0;
    memset(g_rid_overrides, 0, sizeof(g_rid_overrides));
}

int main(void)
{
    static PilotLogApi log_api = { fake_log };
    static PilotApi api;
    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION;
    api.struct_size = sizeof(PilotApi);
    api.version_string = "host-test";
    api.memory_read = fake_read;
    api.memory_patch = fake_patch;
    api.log = &log_api;

    build_image();

    /* --- 1. default install: preflight only, zero writes --------------- */
    reset_backend();
    g_api = &api;
    g_appfw_base = g_fake_base;
    PilotStatus st = install_menu_ui();
    assert(st == PILOT_STATUS_OK);
    assert(g_phase_mask & (1u << 0));   /* preflight */
    assert(g_phase_mask & (1u << 1));   /* clone     */
    assert(g_phase_mask & (1u << 3));   /* publish   */
#ifdef PILOT_A7C2_TABLE_CORRECTION
    assert(g_patch_calls == 4);         /* 4 GOT-reachable tables published */
#else
    assert(g_patch_calls == 0);         /* safe default */
#endif
#ifdef PILOT_A7C2_TABLE_CORRECTION
    printf("PASS: table correction published 4 GOT-reachable cloned tables\n");
#else
    printf("PASS: default install performs zero firmware writes\n");
#endif

    /* --- 2. honest capabilities --------------------------------------- */
    uint32_t caps = pilot_ui_get_capabilities_v1();
    assert(caps & PILOT_UI_CAP_OPTIONS);
    assert(caps & PILOT_UI_CAP_MODULE_DESC);
    assert(caps & PILOT_UI_CAP_LANGUAGE);
    assert(!(caps & PILOT_UI_CAP_RID_OVERRIDE)); /* no TextSprite on host */
#ifdef PILOT_A7C2_TABLE_CORRECTION
    assert(caps & PILOT_UI_CAP_LAYOUT_BIND);
    /* Identity clones: no layout RID rewriting without the explicit bind
     * switch, otherwise native detail-page rows lose their text. */
    assert(!(g_phase_mask & (1u << 2)));
#endif
    /* No menu entry, no visible detail page and no module list: those bits
     * must stay clear until a qemu run proves the page is presented. */
    assert(!(caps & PILOT_UI_CAP_MENU_ENTRY));
    assert(!(caps & PILOT_UI_CAP_DETAIL_PAGE));
    assert(!(caps & PILOT_UI_CAP_MODULE_LIST));
    assert(!(caps & PILOT_UI_CAP_LV_TEXT));
    assert(strcmp(pilot_ui_get_model_v1(), "a7c2") == 0);
    printf("PASS: capability bitmap 0x%08x is honest\n", caps);

    /* --- 3. unbacked services fail honestly --------------------------- */
    assert(pilot_ui_set_rid_override_v1(0x02FE0010u, "Pilot") ==
           PILOT_STATUS_DISABLED);
    assert(pilot_ui_text_show_v1("hello", 1000u) == PILOT_STATUS_DISABLED);
    assert(pilot_ui_text_clear_v1() == PILOT_STATUS_DISABLED);
    assert(pilot_ui_show_busy_v1("busy") == PILOT_STATUS_DISABLED);
    assert(pilot_ui_hide_busy_v1() == PILOT_STATUS_DISABLED);
    assert(pilot_ui_get_language_v1() == 0);
    printf("PASS: unbacked services return PILOT_STATUS_DISABLED\n");

    /* --- 4. option / desc registry works without firmware hooks -------- */
    static PilotUiOption opts[1];
    memset(opts, 0, sizeof(opts));
    opts[0].label = "Enable";
    opts[0].kind = PILOT_UI_OPT_BOOL;
    assert(pilot_ui_register_options_v1("canvas.so", opts, 1) ==
           PILOT_STATUS_OK);
    assert(g_opt_registry_count == 1);
    assert(pilot_ui_register_options_v1("canvas.so", opts, 1) ==
           PILOT_STATUS_OK);
    assert(g_opt_registry_count == 1); /* replaced, not duplicated */
    assert(pilot_ui_set_module_desc_v1("canvas.so", "canvas module") ==
           PILOT_STATUS_OK);
    assert(pilot_ui_set_module_desc_v1("canvas.so", NULL) ==
           PILOT_STATUS_OK);
    printf("PASS: option / description registry\n");

    /* --- 5. one corrupted GOT slot aborts with zero writes ------------ */
    reset_backend();
    const Point *page = point_by_name("page table GOT");
    assert(page);
    put_u64(g_fake_base + page->slot, 0xdeadbeefull);
    g_api = &api;
    g_appfw_base = g_fake_base;
    st = install_menu_ui();
    assert(st == PILOT_STATUS_CONFLICT);
    assert(g_patch_calls == 0);
    assert(g_phase_mask == 0);
    printf("PASS: corrupted GOT slot aborts install with zero writes\n");

    /* restore for a clean second run */
    put_u64(g_fake_base + page->slot, g_fake_base + page->expected);

    printf("ALL A7C2 BACKEND HOST CHECKS PASSED\n");
    for (size_t i = 0; i < g_region_count; ++i)
        free(g_regions[i].data);
    return 0;
}
