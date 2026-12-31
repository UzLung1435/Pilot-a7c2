// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "display.h"
#include "calibration.h"

static int make_transform(const int p[PARAMS], LcdTransform *t)
{
    double mix[9];
    for (int i = 0; i < PARAMS; ++i) if (p[i] < -7 || p[i] > 7) return 0;
    color_mix(p, mix);
    for (int i = 0; i < 9; ++i) {
        int q = (int)round(mix[i]*16384);
        if (q < -32768 || q > 32767) return 0;
        t->mix[i] = q;
    }
    double exponent = exp2(-.05*p[GAMMA]);
    for (unsigned i = 0; i <= 1280; ++i)
        t->tone[i] = (uint16_t)round(1280*tone_value(i/1280., exponent, p[CONTRAST]));
    return 1;
}
