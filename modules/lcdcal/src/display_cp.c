// SPDX-License-Identifier: GPL-3.0-only
// ILCE-6700 2.00 VPH: the selector's matrix and curve are already
// brightness-specific. Never change Sony's source tables or the EVF.
#include "display.h"
typedef uint16_t u16;
typedef uint32_t u32;
typedef void (*Writer)(const u16 *, u32);
#define GAMMA ((Writer)0xbcb3a3u)
#define MATRIX ((Writer)0xbcb2a3u)
#define READ(a) (*(const volatile u32 *)(a))

// At the final curve call r4 is the logical display. Preserve the caller's
// frame, including the original 49x3 samples and the adjacent matrix.
__attribute__((naked,used,section(".text.lcd")))
void lcd_curve(const u16 *curve, u32 output)
{
    __asm__("mov r2, r4\n"
            "ldr r3, lcd_display_state\n"
            "b.n lcd_render\n"
            ".balign 4\n"
            "lcd_display_state: .word 0\n");
}

// Stock display service calls the original per-screen handler on every
// dispatch, including when there is no pending Sony calibration refresh.
__attribute__((naked,used,section(".text.lcd")))
void lcd_event(u32 logical)
{
    __asm__("ldr r1, lcd_display_state\n"
            "b.n lcd_service\n");
}

#define LCD_FN __attribute__((used,section(".text.lcd")))
static void lcd_render(const u16 *, u32, u32, volatile LcdDisplay *);

LCD_FN static void lcd_service(u32 logical, volatile LcdDisplay *display)
{
    ((void (*)(u32))0xbc64ffu)(logical);
    if (logical || !display) return;
    volatile LcdReceipt *r = &display->receipt;
    ++r->events;
    u32 seq = display->generation;
    r->observed = seq;
    if (!seq || seq == r->live_generation) return;
    // A new AP command uses the current Sony profile, independently of
    // whether the stock handler above needed to write a curve.
    lcd_render(0, 1, 0, display);
}

LCD_FN static void lcd_render(const u16 *curve, u32 output, u32 logical, volatile LcdDisplay *display)
{
    if (logical || output != 1 || !display) {
        GAMMA(curve, output);
        return;
    }
    int live = !curve;
    volatile LcdReceipt *r = &display->receipt;
    if (!live) ++r->reloads;
    u32 seq = display->generation;
    if (!seq) { if (!live) GAMMA(curve, output); return; }
    __asm__ volatile("dmb sy" ::: "memory");
    const volatile LcdTransform *t = &display->slot[seq & 1].value;
    const u16 *base;
    unsigned stride = 49;
    _Alignas(4) u16 m[9], y[147];
    u32 status = LCD_INACTIVE;
    if (READ(0x19ca308) != 1 || READ(0x229a7ec) != 1 || READ(0x229a9bc) != 0) goto stock;
    status = LCD_UNSUPPORTED;
    if (display->slot[seq & 1].generation != seq) goto stock;
    if (live) {
        u32 mode = READ(0x229a7f8);
        if (mode >= 1 && mode <= 20) {
            unsigned i = mode-1 + (mode > 4 || (mode == 4 && READ(0x229ac6c) == 5));
            base = (const u16 *)(0x226e6d8u + i*0x82);
            curve = (const u16 *)(0x226f156u + i*0x160);
        } else if (!mode) {
            u32 flags = READ(0x227124c);
            if (!(flags & 255) || !(flags & 0xff00) || !(READ(0x226e384) & 0xff0000) ||
                (READ(0x2271258) & 0xff00) == 0x100) goto stock;
            base = (const u16 *)0x226e474u;
            curve = (const u16 *)0x226e4cau;
        } else goto stock;
        stride = 0x70/2;
    } else {
        base = curve + (0x154 - 0x14)/2;
    }
    for (unsigned col = 0; col < 3; ++col) {
        for (unsigned row = 0; row < 3; ++row) {
            int acc = 0;
            for (unsigned k = 0; k < 3; ++k) {
                int q = ((base[3*col+k] & 2047) ^ 1024) - 1024;
                acc += t->mix[3*k+row] * q;
            }
            int v = (acc + 8192 - (acc < 0)) >> 14;
            if (v < -1024 || v > 1023) goto stock;
            m[3*col+row] = v & 2047;
        }
        unsigned start = col*49;
        const u16 *channel = curve + col*stride;
        if (channel[0] || channel[48] != 1280) goto stock;
        for (unsigned i = start; i < start+49; ++i) {
            unsigned v = channel[i-start];
            if (v > 1280) goto stock;
            y[i] = t->tone[v];
            if (y[i] > 1280 || (i > start && y[i] < y[i-1])) goto stock;
        }
    }
    __asm__ volatile("dmb sy" ::: "memory");
    if (display->generation != seq || READ(0x229a7ec) != 1 || READ(0x229a9bc) ||
        READ(0x19ca308) != 1) {
        if (!live) GAMMA(curve, output);
        return;
    }
    MATRIX(m, output);
    ++r->matrix_writes;
    GAMMA(y, output);
    ++r->gamma_writes;
    if (live) ++r->commits;
    __asm__ volatile("dsb sy" ::: "memory");
    status = LCD_MATCH;
    for (unsigned i = 0; i < 9; ++i) {
        unsigned shift = (i < 8 && !(i & 1)) ? 16 : 0;
        if (((READ(0xf42a7300u + 4*(i/2)) >> shift) & 2047) != m[i]) status = LCD_MISMATCH;
    }
    for (unsigned c = 0; c < 3; ++c) {
        u32 addr = c == 0 ? 0xf42a7400u : c == 1 ? 0xf42a7480u : 0xf42a7c00u;
        for (unsigned i = 0; i < 49; ++i)
            if (((READ(addr+4*(i/2)) >> (16*(i&1))) & 2047) != y[c*49+i])
                status = LCD_MISMATCH;
    }
    display->receipt.red = READ(0xf42a7300) >> 16;
    display->receipt.mid = READ(0xf42a7430) & 2047;
    display->receipt.control = READ(0xf42a7314);
    display->receipt.width = READ(0xf42a732c);
    if (!(display->receipt.control & 1)) status = LCD_MISMATCH;
    goto done;
stock:
    if (!live) GAMMA(curve, output);
done:
    display->receipt.status = status;
    __asm__ volatile("dmb sy" ::: "memory");
    display->receipt.generation = seq;
    if (live) {
        r->live_status = status;
        __asm__ volatile("dmb sy" ::: "memory");
        r->live_generation = seq;
    }
}
