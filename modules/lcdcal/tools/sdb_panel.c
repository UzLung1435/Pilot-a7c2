// SPDX-License-Identifier: GPL-3.0-only
// Read-only diagnostic. No menu registration, hooks or background work.
#include "sdb_debug_mod.h"
#include "../src/vph.h"
#include <stdio.h>

__attribute__((visibility("default")))
int sdb_mod_call(const PilotApi *api, const char *arg, char *out, size_t cap)
{
    if (arg && *arg && strcmp(arg, "status")) return -1;
    if (!pm_api_compatible(api, offsetof(PilotApi, cp_mem) + sizeof(api->cp_mem)) ||
        !PM_CP_HAS(api->cp_mem, read)) return -1;
    const PilotCpMemApi *cp = api->cp_mem;
    uint32_t mode, route, kind, busy, flags;
    if (!word(cp, MODE, &mode) || !word(cp, ROUTE, &route) ||
        !word(cp, KIND, &kind) || !word(cp, REFRESH, &busy) ||
        !word(cp, SOURCE + 0x82ac, &flags)) return -1;
    Layout l, check;
    Calibration c;
    if (busy || !identify(cp, &l) || !read_calibration(cp, l, &c) ||
        !identify(cp, &check) || !same_layout(l, check)) {
        snprintf(out, cap, "route=%u mode=%u kind=%u refresh=%u flags=%x table=unavailable",
                 route, mode, kind, busy, flags);
        return 0;
    }
    snprintf(out, cap, "route=%u mode=%u kind=%u refresh=%u flags=%x valid=%d "
             "diagonal=%d,%d,%d gamma24=%u,%u,%u",
             route, mode, kind, busy, flags, valid_base(&c),
             coefficient(c.matrix[0]), coefficient(c.matrix[4]), coefficient(c.matrix[8]),
             c.curve[0][24], c.curve[1][24], c.curve[2][24]);
    return 0;
}
