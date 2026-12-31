// SPDX-License-Identifier: GPL-3.0-only
#define PILOT_CPMEM_LOCK_PATH "build/lcdcal-tests/alloc.lock"
#include "../src/vph.h"
#include <assert.h>
#include <stdio.h>
static Session session;
static const PilotApi *pilot;
static int refresh_idle(const PilotCpMemApi *cp) { (void)cp; return 1; }
static void pm_emit_log(const PilotApi *a, const char *s) { (void)a; (void)s; }
static unsigned waits;
static void pm_sleep_ms(int ms) { assert(ms==40); ++waits; }
static int sync_panel(const PilotCpMemApi *cp, uint32_t start, uint32_t end)
{
    assert(cp && start >= 0x1ac1000 && end <= 0x1acd700 && start < end);
    return 1;
}
#include "../src/display_ap.h"

#include "mock_display.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *fw = fopen(argv[1], "rb");
    assert(fw && fread(memory+0x108000,1,0xac0000,fw)==0xac0000);
    fclose(fw);
    memset(memory+0x5965e4,0,3672);
    PilotCpMemApi cp = {.struct_size=sizeof cp,.read=read_cp,.write=write_cp,.patch=patch_cp};
    PilotApi api = {.struct_size=sizeof api,.cp_mem=&cp};
    pilot = &api;
    memory[ROUTE]=memory[LCD_ON]=memory[SOURCE+0x82ac]=memory[SOURCE+0x82ad]=memory[SOURCE+0x53e6]=1;
    int p[PARAMS]={0};
    memory[EVF_ON]=1;
    assert(!display_preview(&cp,p) && !display_state);
    memory[EVF_ON]=0;
    memory[LCD_CALL]^=1;
    assert(!display_preview(&cp,p) && !display_state);
    memory[LCD_CALL]^=1;
    uint8_t original[4];
    memcpy(original, memory+LCD_CALL, sizeof original);
    memory[LCD_EVENT]^=1;
    assert(!display_preview(&cp,p) && !display_state);
    memory[LCD_EVENT]^=1;
    fail_event=1;
    assert(!display_preview(&cp,p) && !display_state);
    assert(!memcmp(original, memory+LCD_CALL, sizeof original));
    fail_event=0;
    for (int i=0; i<6; ++i) {
        p[TEMP]=(i==0 || i==2) ? 7 : 0;
        p[GAMMA]=(i==3 || i==5) ? 7 : 0;
        assert(display_preview(&cp,p));
        if (!i) {
            uint32_t event_offset = LCD_EVENT_OFFSET;
            fwrite(&event_offset,1,4,stdout);
            fwrite(memory+LCD_EVENT,1,4,stdout);
            fwrite(memory+LCD_CALL,1,4,stdout);
            fwrite(memory+0x5965e4,1,3672,stdout);
            fwrite(&display_state,1,4,stdout);
        }
        fwrite(memory+display_state,1,offsetof(LcdDisplay,receipt),stdout);
    }
    assert(seen==6 && memory[REFRESH]==0);
    missed=2;
    assert(display_preview(&cp,p) && waits==2 && seen==7);
    LcdDisplay *d = (void *)(memory+display_state);
    LcdTransform active = d->slot[d->generation&1].value;
    fail_publish=1;
    assert(!display_preview(&cp,NULL) && session.recovery);
    assert(!memcmp(&active, &d->slot[d->generation&1].value, sizeof active));
    fail_publish=0;
    stale=1;
    assert(!display_preview(&cp,NULL) && session.recovery);
    assert(!memcmp(&active, &d->slot[1].value, sizeof active));
    stale=0;
    assert(display_preview(&cp,NULL) && !session.recovery && !session.active);
    disable_display(&cp);
    assert(!session.active && !session.recovery);
}
