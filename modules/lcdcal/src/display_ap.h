// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cp_target_a6700_fw200.h"
#include "transform.h"
#include "display_object.h"

static uint32_t display_state, display_seq;
static uint8_t curve_call[4], event_call[4];
enum { LCD_CALL = 0x54d344, LCD_EVENT = 0xba78f6, LCD_ON = 0x229a7ec, EVF_ON = LCD_ON + 2*0xe8 };

static int lcd_active(const PilotCpMemApi *cp)
{
    uint32_t lcd, evf, route;
    return word(cp, ROUTE, &route) && route == 1 &&
           word(cp, LCD_ON, &lcd) && lcd == 1 && word(cp, EVF_ON, &evf) && !evf;
}

static int prepare_display(const PilotCpMemApi *cp)
{
    // Both stack offsets and the original matrix/curve writers must match.
    static const uint8_t stock[] = {
        0x55,0xa8,0x49,0x46,0x7d,0xf2,0xb5,0xf7,0x4f,0xa8,0x49,0x46,
        0x7d,0xf2,0xd7,0xf3,0x05,0xa8,0x49,0x46,0x7e,0xf2,0x2d,0xf0
    };
    static const uint8_t dispatch[] = {
        0x20,0x46,0x1e,0xf0,0x02,0xfe,0x01,0x34,0x05,0x2c,0xf5,0xd1
    };
    uint8_t actual[sizeof stock], event[sizeof dispatch];
    if (cp->read(LCD_CALL-20, actual, sizeof actual) ||
        cp->read(LCD_EVENT-2, event, sizeof event) ||
        memcmp(actual, stock, 20) || memcmp(event, dispatch, 2) ||
        memcmp(event+6, dispatch+6, 6)) return 0;
    if (display_state)
        return !memcmp(actual+20, curve_call, 4) && !memcmp(event+2, event_call, 4);
    if (memcmp(actual+20, stock+20, 4) || memcmp(event+2, dispatch+2, 4)) return 0;
    PilotCpTargetConfig target = kPilotCpTarget_a6700_fw200;
    target.code_cave_count = 1; // Only the ordinary Pilot module pool.
    uint32_t state, code;
    if (pilot_cpmem_alloc_state(pilot, &target, 0x4c434431, sizeof(LcdDisplay)+63, &state) ||
        pilot_cpmem_alloc_code(pilot, &target, 0x4c434432, sizeof lcd_curve_code, &code)) return 0;
    state = (state+63u) & ~63u;
    uint8_t body[sizeof lcd_curve_code];
    memcpy(body, lcd_curve_code, sizeof body);
    memcpy(body+LCD_STATE_OFFSET, &state, 4);
    const uint32_t off = 0;
    LcdReceipt empty = {0};
    if (pilot_cpmem_encode_thumb2_branch(LCD_CALL, code, 1, curve_call) ||
        pilot_cpmem_encode_thumb2_branch(LCD_EVENT, code+LCD_EVENT_OFFSET, 1, event_call) ||
        cp->write(state, &off, 4) ||
        cp->write(state+offsetof(LcdDisplay, receipt), &empty, sizeof empty) ||
        pilot_cpmem_write_blob(pilot, code, body, sizeof body) ||
        cp->patch(LCD_CALL, stock+20, curve_call, 4)) return 0;
    if (cp->patch(LCD_EVENT, dispatch+2, event_call, 4)) {
        if (cp->patch(LCD_CALL, curve_call, stock+20, 4))
            pm_emit_log(pilot, "LCD callback rollback unconfirmed");
        return 0;
    }
    display_state = state;
    return 1;
}

static int display_preview(const PilotCpMemApi *cp, const int *values)
{
    const int zero[PARAMS] = {0};
    if (!values) values = zero;
    struct { LcdTransform value; uint32_t generation; } next;
    Layout l;
    if (!PM_CP_HAS(cp, write) || !identify(cp, &l)) {
        pm_emit_log(pilot, "LCD source profile unavailable");
        return 0;
    }
    if (!lcd_active(cp)) {
        pm_emit_log(pilot, "LCD route inactive");
        return 0;
    }
    if (!make_transform(values, &next.value) || !prepare_display(cp)) {
        pm_emit_log(pilot, "LCD display setup failed");
        return 0;
    }
    uint32_t active;
    if (!word(cp, display_state, &active)) return 0;
    // Even a failed generation write may have reached RAM. Always stage
    // the retry in the slot opposite the one actually published.
    uint32_t seq = display_seq+1;
    if ((seq&1) == (active&1)) ++seq;
    if (!seq) seq = 2;
    next.generation = seq;
    uint32_t dest = display_state + offsetof(LcdDisplay, slot) +
                    (seq&1)*sizeof(((LcdDisplay *)0)->slot[0]);
    if (cp->patch(dest, NULL, &next, sizeof next) ||
        !sync_panel(cp, dest, dest + sizeof next) || !lcd_active(cp)) return 0;
    session.recovery = 1;
    display_seq = seq;
    if (cp->write(display_state, &seq, 4) ||
        !sync_panel(cp, display_state, display_state + 4) ||
        !lcd_active(cp)) {
        pm_emit_log(pilot, "LCD VPH publish failed");
        return 0;
    }
    LcdReceipt r;
    const uint32_t receipt = display_state + offsetof(LcdDisplay, receipt);
    // Native reloads cannot acknowledge a live command. Poll for this
    // generation only while an edit is pending, never during standby.
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (attempt) pm_sleep_ms(40);
        if (!sync_panel(cp, receipt, receipt + sizeof r) ||
            cp->read(receipt, &r, sizeof r)) return 0;
        if (r.live_generation == seq) break;
    }
    char msg[160];
    snprintf(msg, sizeof msg, "LCD VPH seq=%u ack=%u status=%u m0=%u gamma24=%u ctrl=%x width=%u",
             seq, r.generation, r.status, r.red, r.mid, r.control, r.width);
    pm_emit_log(pilot, msg);
    snprintf(msg, sizeof msg, "LCD live ack=%u status=%u events=%u observed=%u commits=%u reloads=%u matrix=%u gamma=%u",
             r.live_generation, r.live_status, r.events, r.observed, r.commits, r.reloads,
             r.matrix_writes, r.gamma_writes);
    pm_emit_log(pilot, msg);
    if (r.live_generation != seq || r.live_status != LCD_MATCH ||
        r.generation != seq || r.status != LCD_MATCH || !lcd_active(cp)) return 0;
    session.recovery = 0;
    session.active = memcmp(values, zero, sizeof zero) != 0;
    return 1;
}

static void disable_display(const PilotCpMemApi *cp)
{
    if (!display_state) return;
    const uint32_t off = 0;
    uint32_t check;
    if (cp->write(display_state, &off, 4) ||
        !sync_panel(cp, display_state, display_state + 4) ||
        !word(cp, display_state, &check) || check) {
        pm_emit_log(pilot, "LCD disable unconfirmed");
        return;
    }
    if (lcd_active(cp) && refresh_idle(cp) && request_refresh(cp)) {
        if (refresh_idle(cp)) pm_emit_log(pilot, "LCD stock refresh requested");
        else pm_emit_log(pilot, "LCD stock refresh still pending");
    }
    session.active = session.recovery = 0;
}
