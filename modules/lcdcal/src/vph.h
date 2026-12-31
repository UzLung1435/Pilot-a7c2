// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pilot_compat.h"
#include "calibration.h"

// CP 2.00: 0x1f76b4 maps LCD to output 2, 0xbc5812 subtracts 2.
// Only use slot zero when it points to the populated hardware dispatch table.
enum {
    ROUTE = 0x019ca308, SOURCE = 0x02268fa0, MODE = 0x0229a7f8,
    KIND = 0x0229ac6c, REFRESH = 0x0229a890
};

typedef struct {
    uint32_t matrix, curve;
} Layout;
typedef struct {
    int active, recovery;
} Session;

static int word(const PilotCpMemApi *cp, uint32_t addr, uint32_t *out)
{
    return cp->read(addr, out, 4) == PILOT_STATUS_OK;
}

static int identify(const PilotCpMemApi *cp, Layout *layout)
{
    static const uint8_t entry[] = {0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0,0x0b,
                                    0xda,0xb0,0x4a,0xf2,0xd0,0x78,0x04,0x46};
    uint8_t bytes[16];
    uint32_t mode, kind, route, flags;
    if (!PM_CP_HAS(cp, read) ||
        cp->read(0x54cac8, bytes, sizeof bytes) || memcmp(bytes, entry, sizeof entry) ||
        !word(cp, ROUTE, &route) || route != 1 ||
        !word(cp, MODE, &mode) || !word(cp, KIND, &kind)) return 0;
    // CP 0x54cafe selects 21 source pairs including two versions of mode 4.
    if (mode >= 1 && mode <= 20) {
        unsigned i = mode - 1 + (mode > 4 || (mode == 4 && kind == 5));
        layout->matrix = SOURCE + 0x5738 + 0x82*i;
        layout->curve = SOURCE + 0x61b6 + 0x160*i;
    } else if (mode == 0) {
        // Default: bypassed, synthesized and R/B override paths are excluded.
        if (!word(cp, SOURCE+0x82ac, &flags) || !(flags & 255) || !(flags & 0xff00) ||
            !word(cp, SOURCE+0x53e4, &flags) || !(flags & 0xff0000) ||
            !word(cp, SOURCE+0x82b8, &flags) || (flags & 0xff00) == 256) return 0;
        layout->matrix = SOURCE + 0x54d4;
        layout->curve = SOURCE + 0x552a;
    } else return 0;
    return 1;
}

static inline int same_layout(Layout a, Layout b)
{
    return a.matrix == b.matrix && a.curve == b.curve;
}

// Pilot DMA requires aligned reads, including the adjacent halfword.
static inline int read_calibration(const PilotCpMemApi *cp, Layout l, Calibration *out)
{
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t addr = i ? l.curve + (i-1)*0x70 : l.matrix;
        size_t off = addr & 3;
        size_t size = i ? sizeof out->curve[0] : sizeof out->matrix;
        uint8_t buf[100];
        if (cp->read(addr-off, buf, size+2)) return 0;
        memcpy(i ? out->curve[i-1] : out->matrix, buf+off, size);
    }
    return 1;
}

// CP may consume the flag before patch() verifies its write.
static inline int request_refresh(const PilotCpMemApi *cp)
{
    uint32_t busy, flag = 1;
    return PM_CP_HAS(cp, write) && word(cp, REFRESH, &busy) && !busy &&
           cp->write(REFRESH, &flag, sizeof flag) == PILOT_STATUS_OK;
}
