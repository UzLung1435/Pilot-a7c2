// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "localization.h"
#include "pilot_a6700_playback_keys.h"

enum { CLOSED, ARMED, EDITING, CONFIRM, CANCEL, BROWSE };
typedef struct {
    int phase, focus, compare;
    LcdLanguage language;
    int chart, photo, opening_c2;
    int unconfirmed, retry;
    int values[PARAMS];
    unsigned revision;
    unsigned c2_down, c2_up, resets, c3_down;
} Editor;

enum {
    KEY_C1 = 0x66, KEY_PLAY = 0x1f7,
    KEY_UP = 3,
    KEY_LEFT = 0x15,
    KEY_DOWN = 0x30,
    KEY_RIGHT = 0x1af,
    KEY_OK = 0x1ac,
    KEY_MENU = 0x1ab,
    // Logical input codes from the ILCE-6700 AppFw table at 0x3633190.
    KEY_DELETE = 0x1f8,
    KEY_COMPARE = PILOT_A6700_PLAYBACK_C2,
    KEY_HALF = 0x1f1,
    KEY_FULL = 0xa7,
    KEY_POWER = 2,
    DIAL_WHEEL = 0x10000013,
    DIAL_REAR = 0x1000001c,
    DIAL_FRONT = 0x1000001d
};

static int photo_entry(uint32_t key, int value, int available)
{
    return available && key == KEY_COMPARE && value == 1;
}

static void begin_photo(Editor *e)
{
    e->photo = 1;
    e->phase = EDITING;
    e->opening_c2 = 1;
    ++e->revision;
}

static int editor_step(Editor *e, uint32_t key, int value)
{
    if (e->phase == BROWSE) {
        if (photo_entry(key, value, e->photo)) {
            begin_photo(e);
            return 1;
        }
        if (key == KEY_DELETE) return 1;
        if (value && (key == KEY_MENU || key == KEY_HALF || key == KEY_POWER))
            e->phase = CANCEL;
        return 0;
    }
    if (e->phase != EDITING) return 0;
    int delta = 0;
    switch (key) {
    case KEY_MENU:
        if (value == 1) e->phase = CANCEL;
        break;
    case KEY_OK:
        if (value == 1) {
            if (e->unconfirmed) e->retry = 1;
            else e->phase = CONFIRM;
        }
        break;
    case KEY_COMPARE:
        // Only a new press after the opening tap can start a comparison.
        if (e->opening_c2) {
            if (!value) e->opening_c2 = 0;
            return 1;
        }
        if (e->unconfirmed) return 1;
        if (value && !e->compare) ++e->c2_down;
        if (!value && e->compare) ++e->c2_up;
        e->compare = value != 0;
        break;
    case KEY_DELETE:
        if (value == 1) {
            ++e->resets;
            memset(e->values, 0, sizeof e->values);
        }
        break;
    case KEY_LEFT:
    case KEY_RIGHT:
        if (value) e->focus = (e->focus + (key == KEY_RIGHT ? 1 : PARAMS - 1)) % PARAMS;
        break;
    case KEY_UP:
    case KEY_DOWN:
        if (value) delta = key == KEY_UP ? 1 : -1;
        break;
    case DIAL_WHEEL:
    case DIAL_REAR:
    case DIAL_FRONT:
    case 0x10000016: delta = (value > 0) - (value < 0); break;
    case KEY_HALF:
    case KEY_FULL:
    case KEY_POWER:
    case 0x71c9:
    case 0x71ca:
        if (value) e->phase = CANCEL;
        return 0;
    case KEY_PLAY:
        if (value == 1 && !e->photo) {
            e->phase = BROWSE;
            e->chart = e->compare = 0;
            return 0;
        }
        return e->photo;
    case 0x70ec:
        if (value == 1) ++e->c3_down;
        return 1;
    case KEY_C1:
    // Custom shooting commands can open a native dialog above the
    // editor and leave navigation keys routed to the wrong controller.
    case 0x0f000004: // AF-ON
    case 0x7095:
    case 0x1f0: return 1;
    default: return 0;
    }
    int n = e->values[e->focus] + delta;
    if (n >= -7 && n <= 7) e->values[e->focus] = n;
    ++e->revision;
    return 1;
}
