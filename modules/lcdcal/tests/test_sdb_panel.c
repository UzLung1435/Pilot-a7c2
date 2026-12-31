// SPDX-License-Identifier: GPL-3.0-only
#include "../tools/sdb_panel.c"
#include <assert.h>
static uint32_t busy;
static PilotStatus read_sample(uint64_t addr, void *buf, size_t n)
{
    memset(buf, 0, n);
    if (addr == REFRESH) memcpy(buf, &busy, 4);
    if (addr == ROUTE || addr == MODE) *(uint8_t *)buf = 1;
    if (addr == 0x54cac8)
        memcpy(buf, "\xf0\xb5\x03\xaf\x2d\xe9\x00\x0b\xda\xb0\x4a\xf2\xd0\x78\x04\x46", 16);
    if (addr == SOURCE + 0x5738) {
        uint16_t matrix[] = {512,0,0,0,512,0,0,0,512};
        memcpy(buf, matrix, sizeof matrix);
    }
    if (n == 100) {
        for (int i = 0; i < 49; ++i) {
            uint16_t v = i * 24;
            memcpy((char *)buf + 2 + i * 2, &v, 2);
        }
    }
    return 0;
}
int main(void)
{
    PilotCpMemApi cp = {.struct_size=sizeof cp,.read=read_sample};
    PilotApi api = {.struct_size=sizeof api,.abi_version=PILOT_ABI_VERSION,.cp_mem=&cp};
    char out[256];
    assert(sdb_mod_call(NULL, "", out, sizeof out) < 0);
    assert(sdb_mod_call(&api, "write", out, sizeof out) < 0);
    assert(!sdb_mod_call(&api, "status", out, sizeof out));
    assert(strstr(out, "valid=1 diagonal=512,512,512 gamma24=576,576,576"));
    busy = 1;
    assert(!sdb_mod_call(&api, "", out, sizeof out));
    assert(strstr(out, "table=unavailable"));
}
