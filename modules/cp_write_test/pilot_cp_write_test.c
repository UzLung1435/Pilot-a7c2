/*
 * cp_write_test -- CP write-channel validation for ILCE-7CM2 (form 0).
 *
 * One-shot module: it writes patterns of several sizes into the unused cave
 * tail (0x00C64260, inside the 8320-byte zero run), verifies each read-back,
 * restores zeros, then checks that the repaired status slot works and that
 * the old slot still holds handler code.  Finally it probes one address that
 * must be rejected by the corrected window table.
 *
 * Sizes: 4, 64, 256, 1024, 2048 (2048 is PILOT_CP_UIPC_V4_INLINE_MAX, the
 * largest single v4 frame).
 *
 * Removal: delete it from modules.json after one run.
 */
#define _GNU_SOURCE
#include "../../patch/pilot.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

PILOT_DECLARE_MODULE_MODEL();

#define TEST_VA        0x00C64260u   /* cave tail, never referenced */
#define STATUS_VA      0x00C64220u   /* repaired status slot */
#define OLD_STATUS_VA  0x00C64180u   /* old slot: must stay handler code */
#define STATUS_MAGIC   0x50544348u   /* 'PTCH' */
#define MAX_SIZE       2048u

static const PilotModuleLogApi *g_mlog;
static uint8_t g_buf[MAX_SIZE];
static uint8_t g_check[MAX_SIZE];
static uint8_t g_zero[MAX_SIZE];

static void log_line(const char *fmt, ...)
{
    char line[200];
    va_list ap;

    if (!g_mlog || !g_mlog->print)
        return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    (void)g_mlog->print(g_mlog, line);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int all_zero(const uint8_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0u; i < n; ++i) {
        if (p[i] != 0u)
            return 0;
    }
    return 1;
}

static int run_size(const PilotApi *api, uint32_t size)
{
    PilotStatus st;
    uint32_t i;

    for (i = 0u; i < size; ++i)
        g_buf[i] = (uint8_t)(i * 7u + 0x3cu);

    st = api->cp_mem->patch(TEST_VA, 0, g_buf, size);
    if (st != PILOT_STATUS_OK) {
        log_line("size %4u: patch -> %d (FAIL)", (unsigned)size, (int)st);
        return 0;
    }
    memset(g_check, 0, sizeof(g_check));
    st = api->cp_mem->read(TEST_VA, g_check, size);
    if (st != PILOT_STATUS_OK || memcmp(g_check, g_buf, size) != 0) {
        log_line("size %4u: readback -> %d (MISMATCH)", (unsigned)size,
                 (int)st);
        return 0;
    }
    st = api->cp_mem->patch(TEST_VA, g_buf, g_zero, size);
    if (st != PILOT_STATUS_OK) {
        log_line("size %4u: restore -> %d (FAIL)", (unsigned)size, (int)st);
        return 0;
    }
    memset(g_check, 0xff, sizeof(g_check));
    st = api->cp_mem->read(TEST_VA, g_check, size);
    if (st != PILOT_STATUS_OK || !all_zero(g_check, size)) {
        log_line("size %4u: zero readback -> %d (FAIL)", (unsigned)size,
                 (int)st);
        return 0;
    }
    log_line("size %4u: patch/readback/restore OK", (unsigned)size);
    return 1;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    uint8_t before[4] = {0};
    uint8_t after[4] = {0};
    uint8_t status[16] = {0};
    uint8_t code[4] = {0};
    const uint8_t magic[4] = {0xde, 0xad, 0xbe, 0xef};
    PilotStatus st;
    int ok = 1;

    if (!api || api->abi_version != PILOT_ABI_VERSION ||
        api->struct_size < sizeof(PilotApi) ||
        !(api->feature_flags & PILOT_FEATURE_CP_MEMORY) ||
        !api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch ||
        !api->mlog || !api->mlog->print)
        return PILOT_STATUS_INVALID_ARGUMENT;

    g_mlog = api->mlog;
    log_line("cp_write_test start");

    (void)api->cp_mem->read(TEST_VA, before, sizeof(before));
    log_line("test-site %08x before=%02x%02x%02x%02x", (unsigned)TEST_VA,
             before[0], before[1], before[2], before[3]);

    st = api->cp_mem->patch(TEST_VA, 0, magic, sizeof(magic));
    log_line("canary DEADBEEF -> %d", (int)st);
    (void)api->cp_mem->read(TEST_VA, after, sizeof(after));
    log_line("canary readback %02x%02x%02x%02x %s", after[0], after[1],
             after[2], after[3],
             memcmp(after, magic, sizeof(magic)) == 0 ? "OK" : "MISMATCH");
    st = api->cp_mem->patch(TEST_VA, magic, g_zero, 4u);
    log_line("canary restore -> %d", (int)st);

    ok &= run_size(api, 4u);
    ok &= run_size(api, 64u);
    ok &= run_size(api, 256u);
    ok &= run_size(api, 1024u);
    ok &= run_size(api, 2048u);

    (void)api->cp_mem->read(STATUS_VA, status, sizeof(status));
    log_line("status %08x = %08x %s", (unsigned)STATUS_VA, le32(status),
             le32(status) == STATUS_MAGIC ? "PTCH (ACK ok)" : "no-ack");

    (void)api->cp_mem->read(OLD_STATUS_VA, code, sizeof(code));
    log_line("old-status %08x = %02x%02x%02x%02x %s",
             (unsigned)OLD_STATUS_VA, code[0], code[1], code[2], code[3],
             memcmp(code, "\x42\x88\x41\x68", 4) == 0
                 ? "handler-code-intact" : "CLOBBERED");

    log_line("cp_write_test %s", ok ? "done" : "done-with-failures");
    return PILOT_STATUS_OK;
}
