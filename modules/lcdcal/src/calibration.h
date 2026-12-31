// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { TEMP, TINT, SAT, CONTRAST, GAMMA, RED, GREEN, BLUE, PARAMS };
typedef struct {
    uint16_t matrix[9], curve[3][49];
} Calibration;

// Q9 unity is loaded by CP 0xbb366e. The output functions mask to 11 bits.
// RGB order and column-major layout are provisional until measured on LCD.
static inline int coefficient(uint16_t raw)
{
    return ((raw & 2047) ^ 1024) - 1024;
}

static inline int valid_base(const Calibration *base)
{
    for (int i = 0; i < 9; i++) {
        int n = coefficient(base->matrix[i]);
        if (base->matrix[i] > 2047 && base->matrix[i] != (uint16_t)n) return 0;
        if (i % 4 == 0 && n < 128) return 0;
    }
    for (int c = 0; c < 3; c++) {
        const uint16_t *v = base->curve[c];
        if (v[0] > 512 || v[48] < 768 || v[48] > 2047) return 0;
        for (int i = 1; i < 49; i++) if (v[i] < v[i-1]) return 0;
    }
    return 1;
}

static inline void color_mix(const int p[PARAMS], double mix[9])
{
    const double y[] = {.299, .587, .114};
    double gain[] = {1 + .020*p[TEMP] + .01*p[TINT],
                     1 - .020*p[TINT], 1 - .020*p[TEMP] + .01*p[TINT]};
    double norm = gain[0]*y[0] + gain[1]*y[1] + gain[2]*y[2];
    double sat = 1 + .05*p[SAT];
    for (int r = 0; r < 3; r++) {
        gain[r] *= (1 + .020*p[RED+r]) / norm;
        for (int k = 0; k < 3; ++k)
            mix[3*k+r] = gain[r] * ((k == r ? sat : 0) + (1-sat)*y[k]);
    }
}

static inline double tone_value(double normalized, double exponent, int contrast)
{
    double x = pow(normalized, exponent);
    return x + .12*contrast*(x-.5)*x*(1-x);
}
