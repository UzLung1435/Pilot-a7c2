// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

// AP publishes a complete transform before changing generation. The CP
// owns the receipt. Separate cache lines prevent false sharing.
typedef struct {
    int16_t mix[9];                 // column-major Q14
    uint16_t tone[1281];            // measured 2.00 LCD range, endpoints fixed
} LcdTransform;

typedef struct {
    uint32_t generation, status, red, mid, control, width;
    uint32_t events, reloads, commits, observed, matrix_writes, gamma_writes;
    uint32_t live_generation, live_status;
} LcdReceipt;

_Static_assert(sizeof(LcdReceipt) <= 64, "single receipt cache line");

enum { LCD_MATCH = 1, LCD_MISMATCH, LCD_UNSUPPORTED, LCD_INACTIVE };
typedef struct {
    uint32_t generation;
    uint32_t reserved[15];
    struct { LcdTransform value; uint32_t generation, pad[10]; } slot[2];
    LcdReceipt receipt;
} LcdDisplay;
_Static_assert(sizeof(LcdTransform) == 2580, "display ABI");
_Static_assert(__builtin_offsetof(LcdDisplay, receipt) % 64 == 0, "cache lines");
