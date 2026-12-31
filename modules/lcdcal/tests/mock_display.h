// SPDX-License-Identifier: GPL-3.0-only
#pragma once
_Alignas(4) static unsigned char memory[0x2300000];
static unsigned missed, seen, stale, fail_publish, fail_event;
static PilotStatus read_cp(uint64_t a, void *b, size_t n)
{
    assert(a+n <= sizeof memory);
    if (missed && a == display_state+offsetof(LcdDisplay,receipt)) {
        memset(b, 0, n);
        --missed;
        return 0;
    }
    memcpy(b, memory+a, n);
    return 0;
}
static PilotStatus write_cp(uint64_t a, const void *b, size_t n)
{
    assert(a+n <= sizeof memory);
    assert(a == REFRESH || (a >= 0x1ac1000 && a+n <= 0x1acd700) ||
           (a >= 0x5965e4 && a+n <= 0x59743c) || ((a == LCD_CALL || a == LCD_EVENT) && n == 4));
    if (fail_event && a == LCD_EVENT) return PILOT_STATUS_IO;
    if (fail_publish && a == display_state) return PILOT_STATUS_IO;
    memcpy(memory+a,b,n);
    if (display_state && a == display_state && *(const uint32_t *)b) {
        LcdDisplay *d = (void *)(memory+display_state);
        d->receipt.generation = d->generation;
        if (!stale) d->receipt.live_generation = d->generation;
        d->receipt.live_status = LCD_MATCH;
        d->receipt.status = LCD_MATCH;

        ++seen;
    }
    return 0;
}
static PilotStatus patch_cp(uint64_t a,const void *old,const void *b,size_t n)
{
    assert(!old || !memcmp(old,memory+a,n));
    return write_cp(a,b,n);
}
