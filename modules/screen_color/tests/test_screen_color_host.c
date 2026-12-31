/*
 * Host-side integration test for modules/screen_color (no camera involved).
 *
 * Builds the real module source against a fake PilotApi whose CP memory is a
 * byte array loaded from an A7C II 2.01 CP image, and fake MenuUI / SigmaUI
 * service symbols resolved through RTLD_DEFAULT.  Exercises installation of
 * the relocated CP live engine, selection transport, exact stock restore and
 * the pinned-context conflict guard.  The AP->CP BB call cannot run on the
 * host (no appFw.so mapping), which is expected and logged.
 */
#define _GNU_SOURCE
#include "pilot.h"
#include "pilot_ui.h"
#include "pilot_sigma_ui.h"
#include "screen_color_tables.h"

#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CP_SIZE     0x03000000u
#define CP_BASE     0x00108000u
#define CFG_VA      0x00C2F474u
#define CAVE_VA     0x00C2F3E0u
#define CAVE_SIZE   176u
#define CFG_SIZE    28u
#define LIVE_VA     0x00C2F500u
#define LIVE_SIZE   1044u
#define STATE_VA    0x02880F00u
#define ACTIVE_VA   0x0226A0BCu

static uint8_t *g_cp;
static char g_config_text[512];
static int  g_config_present;
static PilotUiOption *g_options;
static size_t g_option_count;
static char g_last_desc[256];
static int  g_sigma_registered;
static int  g_redraw_calls;
static char g_logs[65536];

static PilotStatus fake_read(uint64_t addr, void *out, size_t len)
{
    if (!out || !len || addr > CP_SIZE || len > CP_SIZE - addr)
        return PILOT_STATUS_RANGE;
    memcpy(out, g_cp + addr, len);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_write(uint64_t addr, const void *in, size_t len)
{
    if (!in || !len || addr > CP_SIZE || len > CP_SIZE - addr)
        return PILOT_STATUS_RANGE;
    memcpy(g_cp + addr, in, len);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_patch(uint64_t addr, const void *expected,
                              const void *replacement, size_t len)
{
    uint8_t cur[4096];
    if (!replacement || !len || len > sizeof(cur))
        return PILOT_STATUS_INVALID_ARGUMENT;
    PilotStatus st = fake_read(addr, cur, len);
    if (st != PILOT_STATUS_OK)
        return st;
    if (expected && memcmp(cur, expected, len) != 0)
        return PILOT_STATUS_CONFLICT;
    return fake_write(addr, replacement, len);
}

static PilotCpMemApi k_cp_mem = {
    .struct_size = sizeof(PilotCpMemApi),
    .read = fake_read,
    .write = fake_write,
    .patch = fake_patch,
};

static PilotStatus fake_file_read(const PilotFileApi *self, const char *name,
                                  char *buf, size_t cap)
{
    (void)self;
    if (strcmp(name, "config.txt") != 0 || !g_config_present)
        return PILOT_STATUS_NOT_FOUND;
    size_t n = strlen(g_config_text);
    if (n >= cap)
        return PILOT_STATUS_RANGE;
    memcpy(buf, g_config_text, n + 1);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_file_write(const PilotFileApi *self, const char *name,
                                   const char *text)
{
    (void)self;
    if (strcmp(name, "config.txt") != 0)
        return PILOT_STATUS_NOT_FOUND;
    snprintf(g_config_text, sizeof(g_config_text), "%s", text);
    g_config_present = 1;
    return PILOT_STATUS_OK;
}

static PilotFileApi k_file = {
    .struct_size = sizeof(PilotFileApi),
    .read = fake_file_read,
    .write = fake_file_write,
};

static void capture_log(const char *msg)
{
    size_t used = strlen(g_logs);
    size_t room = sizeof(g_logs) - used - 1u;
    size_t n = strlen(msg);
    if (n + 1u > room) {
        /* keep the tail (latest diagnostics matter most) */
        memmove(g_logs, g_logs + used / 2u, used - used / 2u);
        used = strlen(g_logs);
        room = sizeof(g_logs) - used - 1u;
    }
    if (n + 1u <= room) {
        memcpy(g_logs + used, msg, n);
        used += n;
        g_logs[used++] = '\n';
        g_logs[used] = '\0';
    }
}

static PilotStatus fake_log(const char *msg) { capture_log(msg); return PILOT_STATUS_OK; }
static PilotLogApi k_log = { .print = fake_log };

static PilotStatus fake_mlog(const PilotModuleLogApi *self, const char *msg)
{
    (void)self; (void)msg;
    return PILOT_STATUS_OK;
}
static PilotModuleLogApi k_mlog = { .print = fake_mlog };

static PilotApi k_api = {
    .abi_version = PILOT_ABI_VERSION,
    .struct_size = sizeof(PilotApi),
    .feature_flags = PILOT_FEATURE_LOG | PILOT_FEATURE_CP_MEMORY |
                     PILOT_FEATURE_MODULE_FILES,
    .file = &k_file,
    .log = &k_log,
    .mlog = &k_mlog,
    .cp_mem = &k_cp_mem,
    .version_string = "host-test",
};

__attribute__((visibility("default")))
PilotStatus pilot_ui_register_menu_v2(const char *name, const PilotUiMenuSpec *spec)
{
    if (strcmp(name, "pilot_screen_color.so") != 0 || !spec)
        return PILOT_STATUS_INVALID_ARGUMENT;
    g_options = spec->options;
    g_option_count = spec->option_count;
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_module_desc_v1(const char *name, const char *desc)
{
    (void)name;
    snprintf(g_last_desc, sizeof(g_last_desc), "%s", desc);
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
int pilot_ui_get_language_v1(void) { return 0; }

__attribute__((visibility("default")))
const char *pilot_ui_get_language_code_v1(void) { return "en"; }

__attribute__((visibility("default")))
uint32_t sigma_ui_sdk_version_v1(void) { return PILOT_SIGMA_UI_SDK_VERSION; }

__attribute__((visibility("default")))
int sigma_ui_register_page_v2(const SigmaUiPageV2 *page)
{
    if (!page || !page->on_render || strcmp(page->id, "screen_color") != 0)
        return 0;
    g_sigma_registered = 1;
    return 1;
}

__attribute__((visibility("default")))
void sigma_ui_request_redraw_v1(const char *id)
{
    if (id && strcmp(id, "screen_color") == 0)
        ++g_redraw_calls;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api);

static void wait_sync(uint32_t ms) { usleep((useconds_t)ms * 1000u); }

static uint32_t le32(uint32_t va)
{
    uint32_t v;
    memcpy(&v, g_cp + va, 4);
    return v;
}

/* Seven live-layout hook sites: stock BL words from the 2.01 CP image. */
static const struct { uint32_t va; uint32_t stock; } k_hooks[7] = {
    { 0x005594CAu, 0xF3A4F275u }, { 0x00BE1900u, 0xF989F7EDu },
    { 0x00BE19AEu, 0xF932F7EDu }, { 0x00BE2006u, 0xFE06F7ECu },
    { 0x00559390u, 0xF561F28Du }, { 0x001C45CAu, 0xF855F00Au },
    { 0x00BE28A0u, 0xFB16F000u },
};

static int region_nonzero(uint32_t va, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (g_cp[va + i])
            return 1;
    return 0;
}

static void assert_stock(void)
{
    assert(!region_nonzero(CAVE_VA, CAVE_SIZE));
    assert(!region_nonzero(LIVE_VA, LIVE_SIZE));
    assert(!region_nonzero(SC_EXT_VA, SC_EXT_SIZE));
    for (int i = 0; i < 7; ++i)
        assert(le32(k_hooks[i].va) == k_hooks[i].stock);
}

static void assert_installed(void)
{
    assert(region_nonzero(CAVE_VA, CAVE_SIZE));
    assert(region_nonzero(LIVE_VA, LIVE_SIZE));
    for (int i = 0; i < 7; ++i)
        assert(le32(k_hooks[i].va) != k_hooks[i].stock);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <a7c2-2.01-cpapp-b.bin>\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("cp image"); return 2; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_cp = calloc(CP_SIZE, 1u);
    assert(g_cp && size > 0 && (size_t)size + CP_BASE < CP_SIZE);
    assert(fread(g_cp + CP_BASE, 1u, (size_t)size, f) == (size_t)size);
    fclose(f);

    uint32_t active = 1u;
    assert(fake_write(ACTIVE_VA, &active, 4) == PILOT_STATUS_OK);
    assert_stock();
    /* Stage 2 explicitly: the shipped default is read-only stage 0. */
    snprintf(g_config_text, sizeof(g_config_text),
             "enabled=0\ntemp=%d\nprofile=%d\nstage=2\n", SC_TEMP_DEFAULT, SC_PROFILE_DEFAULT);
    g_config_present = 1;

    assert(pilot_module_init(&k_api) == PILOT_STATUS_OK);
    assert(g_options && g_option_count == 7u);
    assert(g_options[1].choice_count == 7u);   /* temp */
    assert(g_options[2].choice_count == 11u);  /* safe colour profiles */
    assert(g_options[3].choice_count == 5u);   /* tint */
    assert(g_options[4].choice_count == 3u);   /* contrast */
    assert(g_options[5].choice_count == 3u);   /* midtones */
    assert(g_options[6].kind == PILOT_UI_OPT_ACTION);
    wait_sync(2800u);
    assert(g_sigma_registered == 1);
    assert_stock();  /* disabled by default: zero CP writes */
    assert(strstr(g_last_desc, "OFF") != NULL);
    assert(strstr(g_config_text, "enabled=0") != NULL);

    /* Enable: engine + remote LUT stub + cave + 7 hooks. */
    g_options[0].value = 1;
    g_options[0].on_change(&g_options[0], g_options[0].user);
    wait_sync(600u);
    assert_installed();
    assert(region_nonzero(SC_EXT_VA, SC_EXT_DATA_OFF));
    assert(g_cp[SC_EXT_ENABLE_VA] == 0u);      /* LUT override ships disabled */
    uint8_t cfg[CFG_SIZE];
    assert(fake_read(CFG_VA, cfg, sizeof(cfg)) == PILOT_STATUS_OK);
    assert((cfg[3] & 0xF0u) == 0xB0u);

    /* Ping-pong selection transport: two identical-value fine updates must
     * write DIFFERENT prof_tbl slots with exact expected bytes.  (On the host
     * appFw.so is unmapped, so the tag BB call logs SC_AP_ERR instead; the
     * slot writes themselves go through fake UIPC and must succeed.) */
    unsigned prev_slot = 99u;
    for (int step = 0; step < 4; ++step) {
        g_options[3].value = step % 5; /* cycle tint */
        g_options[3].on_change(&g_options[3], g_options[3].user);
        wait_sync(600u);
        /* find last SC_APPLY line's slot and entry */
        const char *p = NULL, *q = g_logs;
        while ((q = strstr(q, "SC_APPLY ")) != NULL) { p = q; q += 9; }
        assert(p != NULL);
        unsigned slot = 99u; char entry_hex[16] = {0};
        const char *sp = strstr(p, "slot=");
        const char *ep = strstr(p, "entry=");
        assert(sp && ep);
        assert(sscanf(sp, "slot=%u", &slot) == 1);
        assert(sscanf(ep, "entry=%15s", entry_hex) == 1);
        assert(slot != prev_slot && slot < 16u);
        prev_slot = slot;
        char expected_entry[32];
        snprintf(expected_entry, sizeof(expected_entry), "0x%08Xu",
                 (unsigned)(SC_PROFILE_TABLE_VA + slot * CFG_SIZE));
        (void)expected_entry;
        uint32_t va = SC_PROFILE_TABLE_VA + slot * CFG_SIZE;
        assert(entry_hex[0] == '0' && entry_hex[1] == 'x');
        unsigned parsed_va = 0;
        assert(sscanf(entry_hex, "0x%x", &parsed_va) == 1 && parsed_va == va);

        struct { int p, t, c, g; } want = { SC_PROFILE_DEFAULT, step % 5, 1, 1 };
        /* tint index 0 may be on absolute only if profile is absolute; default
         * (Firmware Preset) is not absolute. */
        size_t idx = SC_FINE_INDEX((size_t)want.p, (size_t)want.t,
                                   (size_t)want.c, (size_t)want.g);
        uint8_t got[CFG_SIZE];
        assert(fake_read(va, got, sizeof(got)) == PILOT_STATUS_OK);
        assert(memcmp(got, k_sc_fine_cfg[idx], CFG_SIZE) == 0);
        assert((got[3] & 3u) == 1u);  /* never leaves Matrix2 through mode */
    }

    /* Contrast & midtone fine controls also update the slot safely. */
    g_options[4].value = 0; /* contrast -1 */
    g_options[4].on_change(&g_options[4], g_options[4].user);
    wait_sync(500u);
    g_options[5].value = 2; /* brighter midtones */
    g_options[5].on_change(&g_options[5], g_options[5].user);
    wait_sync(500u);
    assert(strstr(g_config_text, "contrast=0") != NULL);
    assert(strstr(g_config_text, "mid=2") != NULL);
    assert_installed();

    /* ACTION row re-applies cleanly. */
    g_options[6].value += 1;
    g_options[6].on_change(&g_options[6], g_options[6].user);
    wait_sync(500u);
    assert_installed();

    /* Disable: exact stock restoration including ext stub and state page. */
    g_options[0].value = 0;
    g_options[0].on_change(&g_options[0], g_options[0].user);
    wait_sync(600u);
    assert_stock();
    assert(!region_nonzero(SC_EXT_VA, SC_EXT_SIZE));
    assert(!region_nonzero(SC_LIVE_STATE_VA, SC_LIVE_STATE_BYTES));
    assert(strstr(g_last_desc, "OFF") != NULL);

    /* Conflict guard: a foreign byte in pinned context stops all writes. */
    g_cp[0x001C45C2u] ^= 0x01u;
    g_options[0].value = 1;
    g_options[0].on_change(&g_options[0], g_options[0].user);
    wait_sync(600u);
    assert_stock();

    printf("screen_color host tests: PASS\n");
    free(g_cp);
    return 0;
}
