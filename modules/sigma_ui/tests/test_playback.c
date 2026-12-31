/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 */
#define _GNU_SOURCE
#include <assert.h>
#include "../sigma_input_hook.c"
#include "pilot_appfw_state.h"
#include "pilot_ux_layer.h"
#include "../sigma_i18n.h"
static unsigned photo = 17;
static int playing = 1, presents, hides, fail_hide;
#define pilot_appfw_is_playback_sysmode(a,b) (playing)
#define pilot_appfw_is_shooting_sysmode(a,b) (!playing)
#define pilot_appfw_read_playback_unique_id(a,b,c,d) (photo)
#define pilot_ux_overlay_init(a,b) 0
#define pilot_ux_overlay_present_argb8888(...) (++presents, 0)
#define pilot_ux_overlay_present_rgba4444(...) (++presents, 0)
#define pilot_ux_overlay_hide(a) (++hides, fail_hide ? -10 : 0)
static const char *test_language = "en";
const char *pilot_ui_get_language_code_v1(void) { return test_language; }
#include "../sigma_playback.c"
#include "../../pilot_share/share_ui.h"

int sigma_ui_get_dial_role(int id) { (void)id; return SIGMA_DIAL_ROLE_NAV; }
static void fill(const SigmaUiDrawCtx *c, int x, int y, int w, int h, uint32_t rgb)
{
    (void)rgb;
    assert(x >= 0 && y >= 0 && x + w <= c->fb_w && y + h <= c->fb_h);
}
static void line(const SigmaUiDrawCtx *c,int x,int y,int w,uint32_t col)
{ fill(c,x,y,w,1,col); }
static void rect(const SigmaUiDrawCtx *c,int x,int y,int w,int h,int t,uint32_t col)
{ (void)t; fill(c,x,y,w,h,col); }
static int measure(const char *s,int f) { (void)f; return (int)strlen(s)*10; }
static void text(const SigmaUiDrawCtx *c,int x,int y,const char *s,int f,uint32_t col)
{ fill(c,x,y,measure(s,f),1,col); }
const SigmaUiDrawOps *sigma_ui_draw_ops_v1(void)
{
    static const SigmaUiDrawOps ops = {sizeof(ops),fill,rect,line,text,measure};
    return &ops;
}
static int entered, left, chosen = -1;
static void enter(uint32_t id) { assert(id == photo); ++entered; }
static void leave(void) { ++left; }
static void select_row(int row) { chosen = row; }
static int snapshot(SigmaPbView *v, int reload, int zh)
{
    (void)zh;
    if (!reload) return 0;
    v->kind = SIGMA_PB_LIST;
    v->count = 8;
    strcpy(v->rows[7].label, "Last");
    return 1;
}
static const SigmaPbTool tool = {sizeof(tool),"one","One",enter,leave,snapshot,select_row};
static const SigmaPbTool other = {sizeof(other),"two","Two",enter,leave,snapshot,select_row};
static uint32_t press[SIGMA_INPUT_WORDS] = {SIGMA_KEY_PLAYBACK_C2,0,1};
static uint32_t release[SIGMA_INPUT_WORDS] = {SIGMA_KEY_PLAYBACK_C2};
static void *pending;
static int receive(unsigned q, void **msg, long t)
{
    (void)q; (void)t;
    *msg = pending;
    pending = NULL;
    return *msg ? 0 : -1;
}
static unsigned size_of_msg(void *m) { (void)m; return sizeof(press); }
static int discard(unsigned q,void *m) { (void)m; (void)q; return 0; }
static void *feed(void *msg)
{
    pending = msg;
    void *result = NULL;
    sigma_receive_hook(SIGMA_APP_INPUT_QUEUE,&result,0);
    return result;
}
static void key(uint32_t code)
{
    SigmaInputEvent e = {.source=SIGMA_SRC_APP_INPUT,.words={code,0,1}};
    sigma_pb_event(&e);
    sigma_pb_tick();
}
static void tap(int row)
{
    SigmaInputEvent e = {.source=SIGMA_SRC_TOUCH,.words={SIGMA_TOUCH_DOWN,260,120+64*row}};
    sigma_pb_event(&e);
    e.words[0]=SIGMA_TOUCH_UP;
    sigma_pb_event(&e);
    sigma_pb_tick();
}
/* Emulate the two firmware samples independently, including paired writes. */
static uint32_t fg[2][(SIGMA_FG_MENU_OPEN_OFF - SIGMA_FG_LAYOUT_OFF)/4 + 2];
static unsigned fg_seq;
static int fg_fail;
static PilotStatus fg_read(uintptr_t addr, void *out, size_t bytes)
{
    assert(addr == 1u + SIGMA_FG_LAYOUT_OFF && bytes == sizeof(fg[0]));
    if (fg_fail) return (PilotStatus)-1;
    memcpy(out, fg[(fg_seq++) & 1u], bytes);
    return PILOT_STATUS_OK;
}
static const PilotApi fg_api = {.memory_read=fg_read};
static void settled(unsigned lay, unsigned detail, unsigned exc, unsigned menu_open)
{
    unsigned off[4]={0, (SIGMA_FG_DETAIL_OFF-SIGMA_FG_LAYOUT_OFF)/4,
        (SIGMA_FG_EXCLUSION_OFF-SIGMA_FG_LAYOUT_OFF)/4,(SIGMA_FG_MENU_OPEN_OFF-SIGMA_FG_LAYOUT_OFF)/4};
    unsigned val[4]={lay,detail,exc,menu_open};
    for (int j=0;j<2;j++) for(int k=0;k<4;k++)
        fg[j][off[k]]=fg[j][off[k]+1]=val[k];
    fg_seq=0;
    /* Advance past only the 100 ms transition guard; no key or LV callback. */
    g_stock_transition_until=0;
}
int main(void)
{
    const SigmaPbHost *h = sigma_playback_v1();
    sigma_pb_init(&fg_api,1); settled(0,4,0,0);
    sigma_input_set_mode(SIGMA_MODE_MENU);
    g_next_receive = receive;
    g_message_size = size_of_msg;
    g_free_msg = discard;
    assert(feed(press)==press);
    assert(!h->add(&tool) && h->add(&tool) && !h->add(&other));
    playing=0;
    assert(!strcmp(sigma_key_name(SIGMA_KEY_DELETE, SIGMA_SRC_APP_INPUT), "DEL_C3"));
    assert(feed(press)==press);
    playing=1;
    assert(SIGMA_KEY_PLAYBACK_C2 == 0x70E7u);
    assert(!strcmp(sigma_key_name(press[0], SIGMA_SRC_APP_INPUT), "PB_C2"));
    assert(!feed(press) && feed(release)==press && feed(NULL)==release);
    assert(!feed(press));
    g_hold_start_ms=now_ms()-400;
    assert(sigma_input_poll_hold_trigger()==2);
    sigma_pb_open();
    sigma_pb_tick();
    assert(!feed(release) && opened && !active && presents==1);
    key(SIGMA_DIAL_WHEEL);
    key(SIGMA_KEY_CENTER);
    assert(active==&other && entered==1);
    key(SIGMA_KEY_UP);
    assert(panel.selected==7 && first_row()==3);
    tap(4);
    assert(chosen == -1 && panel.selected == 7);
    key(SIGMA_KEY_RIGHT);
    assert(chosen == -1 && panel.selected == 7);
    key(SIGMA_KEY_CENTER);
    assert(chosen == 7);
    key(SIGMA_KEY_MENU);
    assert(!active && opened && left==1);
    tap(0);
    assert(active==&tool);
    h->remove(&tool);
    sigma_pb_tick();
    assert(!opened && left==2 && hides==1);
    assert(!h->toggle(&other));
    sigma_pb_tick();
    ++photo;
    sigma_pb_tick();
    assert(!opened && left==3);
    sigma_pb_open();
    sigma_pb_tick();
    playing=0;
    sigma_pb_tick();
    assert(!opened && !sigma_input_is_menu_open());
    playing = 1;
    sigma_pb_open();
    sigma_pb_tick();
    fail_hide = 1;
    sigma_pb_request_close();
    sigma_pb_tick();
    assert(!opened && hide && !sigma_input_is_menu_open());
    fail_hide = 0;
    sigma_pb_tick();
    assert(!hide);
    uint32_t exit_keys[] = {SIGMA_KEY_PLAYBACK, SIGMA_KEY_SHUTTER_HALF, SIGMA_KEY_SHUTTER_FULL};
    for (int i = 0; i < 3; ++i) {
        sigma_pb_open();
        sigma_pb_tick();
        uint32_t msg[SIGMA_INPUT_WORDS] = {exit_keys[i], 0, 1};
        assert(feed(msg) == msg);
        SigmaInputEvent ev;
        assert(sigma_input_pop(&ev));
        sigma_pb_event(&ev);
        sigma_pb_tick();
        assert(!opened && !hide && !sigma_input_is_menu_open());
    }
    uint32_t buttons[] = {SIGMA_KEY_FN, SIGMA_KEY_C1, SIGMA_KEY_AEL, SIGMA_KEY_AF_ON,
                          SIGMA_KEY_C2, SIGMA_KEY_PLAYBACK_C2};
    for (int i = 0; i < 6; ++i) {
        sigma_pb_open();
        sigma_pb_tick();
        uint32_t msg[SIGMA_INPUT_WORDS] = {buttons[i], 0, 1};
        assert(!feed(msg));
        SigmaInputEvent e;
        assert(sigma_input_pop(&e));
        sigma_pb_event(&e);
        sigma_pb_tick();
        assert(!opened && !feed(msg));
        msg[2] = 0;
        assert(!feed(msg) && !sigma_input_pop(&e));
        if (buttons[i] == SIGMA_KEY_AEL) {
            msg[2] = 1;
            assert(feed(msg) == msg);
        }
    }
    sigma_pb_open();
    sigma_pb_tick();
    key(SIGMA_KEY_RIGHT);
    assert(active == &other);
    key(SIGMA_KEY_LEFT);
    assert(opened && !active);
    key(SIGMA_KEY_LEFT);
    assert(!opened);
    sigma_pb_open();
    sigma_pb_tick();
    key(SIGMA_KEY_RIGHT);
    SigmaInputEvent t = {.source=SIGMA_SRC_TOUCH,.words={SIGMA_TOUCH_DOWN,260,32}};
    sigma_pb_event(&t);
    t.words[0] = SIGMA_TOUCH_UP;
    sigma_pb_event(&t);
    sigma_pb_tick();
    assert(opened && !active);
    t.words[0] = SIGMA_TOUCH_DOWN;
    t.words[1] = 60;
    sigma_pb_event(&t);
    t.words[0] = SIGMA_TOUCH_UP;
    sigma_pb_event(&t);
    sigma_pb_tick();
    assert(!opened);
    h->remove(&other);
    assert(!count && feed(press)==press);
    playing = 1;
    assert(!h->add(&ps_tool));
    sigma_pb_open();
    sigma_pb_tick();
    key(SIGMA_KEY_CENTER);
    assert(share.job == PS_SCAN && view.kind == SIGMA_PB_BUSY);
    share.job = 0;
    share.kind = SIGMA_PB_LIST;
    share.peers.count = 8;
    share.peers.peers[7].rssi = -128;
    strcpy(share.peers.peers[7].name, "Test device");
    force = 1;
    sigma_pb_tick();
    assert(!strcmp(view.rows[7].value, "-128 dBm"));
    tap(3);
    assert(panel.selected == 3 && !share.job);
    key(SIGMA_KEY_RIGHT);
    assert(panel.selected == 3 && !share.job);
    tap(0);
    key(SIGMA_KEY_UP);
    assert(panel.selected == 7 && !share.job);
    key(SIGMA_KEY_CENTER);
    key(SIGMA_KEY_CENTER);
    assert(share.job == PS_SEND && !strcmp(share.target.name, "Test device"));
    assert(view.kind == SIGMA_PB_PROGRESS);
    key(SIGMA_KEY_MENU);
    assert(!share.visible && share.job == PS_SEND);
    key(SIGMA_KEY_CENTER);
    assert(share.job == PS_SEND && view.kind == SIGMA_PB_PROGRESS);
    share.job = 0;
    share.kind = SIGMA_PB_DONE;
    share.changed = 1;
    next_frame = 0;
    sigma_pb_tick();
    assert(opened && share.visible && view.kind == SIGMA_PB_DONE);
    assert(!view.hint[0]);
    key(SIGMA_KEY_LEFT); assert(opened && !active);
    /* Restart from the list. Drive the press through the real receive hook
     * so every consumed key and native shutter/playback pair are exercised. */
    const uint32_t done_keys[] = {SIGMA_KEY_CENTER, SIGMA_KEY_RIGHT, SIGMA_KEY_UP,
        SIGMA_KEY_DOWN, SIGMA_KEY_MENU, SIGMA_KEY_FN, SIGMA_KEY_C1, SIGMA_KEY_C2,
        SIGMA_KEY_PLAYBACK_C2, SIGMA_KEY_AF_ON, SIGMA_KEY_AEL, SIGMA_KEY_SHUTTER_HALF,
        SIGMA_KEY_SHUTTER_FULL, SIGMA_KEY_PLAYBACK};
    for (size_t i=0; i<sizeof(done_keys)/sizeof(done_keys[0]); ++i) {
        if (!opened) { sigma_pb_open(); sigma_pb_tick(); }
        key(SIGMA_KEY_CENTER); assert(share.job == PS_SCAN);
        share.job=0; share.kind=SIGMA_PB_DONE; share.changed=1; next_frame=0;
        sigma_pb_tick(); assert(view.kind == SIGMA_PB_DONE && !view.hint[0]);
        dirty=1; sigma_pb_tick(); assert(!view.hint[0]);
        SigmaInputEvent quiet={.source=SIGMA_SRC_APP_INPUT,.words={SIGMA_KEY_CENTER,0,0}};
        sigma_pb_event(&quiet); assert(opened);
        quiet.words[0]=SIGMA_DIAL_WHEEL; quiet.words[2]=1;
        sigma_pb_event(&quiet); assert(opened);
        uint32_t code=done_keys[i], msg[SIGMA_INPUT_WORDS]={code,0,1};
        int native=code==SIGMA_KEY_SHUTTER_HALF || code==SIGMA_KEY_SHUTTER_FULL || code==SIGMA_KEY_PLAYBACK;
        assert(feed(msg) == (native ? msg : NULL));
        SigmaInputEvent ev; assert(sigma_input_pop(&ev));
        sigma_pb_event(&ev); sigma_pb_tick();
        assert(!opened && !share.visible && !share.job && !sigma_input_is_menu_open() && !hide);
        msg[2]=0; assert(feed(msg) == (native ? msg : NULL));
    }
    /* Real tool registration -> root -> result snapshot -> button hit/key routing. */
    for (int n = 0; n < 6; ++n) {
        test_language = (const char *[]){"en", "zh", "de"}[n % 3];
        sigma_pb_open(); sigma_pb_tick(); key(SIGMA_KEY_CENTER);
        assert(share.job == PS_SCAN);
        share.job = 0; share.peers.count = 0; share.changed = 1;
        share.kind = (n < 2) ? SIGMA_PB_LIST : SIGMA_PB_ERROR;
        share.failure = (n == 3) ? PS_FAIL_SEND : PS_FAIL_DISCOVERY;
        next_frame = 0; sigma_pb_tick();
        assert(view.kind == (n == 3 ? SIGMA_PB_ERROR : SIGMA_PB_RETRY));
        if (n != 3) {
            const int x = PB_UI_X + PB_ACTION_X, y = PB_UI_Y + PB_ACTION_Y;
            assert(!view.hint[0] && pb_rows() == 1);
            assert(hit(x,y)==-4 && hit(x+PB_ACTION_W-1,y+PB_ACTION_H-1)==-4);
            assert(hit(x-1,y)!=-4 && hit(x+PB_ACTION_W,y)!=-4 &&
                   hit(x,y-1)!=-4 && hit(x,y+PB_ACTION_H)!=-4);
            for (int f=0; f<2; ++f) {
                unsigned ink=0;
                for(int j=3;j<PB_ACTION_H-3;++j)
                    for(int i=3;i<PB_ACTION_W-3;++i)
                        ink += (panel.fb[(PB_ACTION_Y+j)*PB_UI_W+PB_ACTION_X+i] & 255u) > 60u;
                assert(ink > 45);
                if (!f) { memset(panel.fb,0,sizeof(panel.fb)); dirty=1; sigma_pb_tick(); }
            }
        }
        if (n == 0) {
            /* Changing languages while the retry page is visible forces a redraw.
             * The existing third-party snapshot ABI remains strictly EN/ZH. */
            assert(language == SIGMA_LANG_EN);
            test_language = "zh"; sigma_pb_tick();
            assert(language == SIGMA_LANG_ZH);
            assert(strcmp(view.headline, "未找到设备") == 0);
            test_language = "de"; sigma_pb_tick();
            assert(language == SIGMA_LANG_DE);
            assert(strcmp(view.headline, "No device found") == 0);
            test_language = "en"; sigma_pb_tick();
            assert(language == SIGMA_LANG_EN);
            SigmaInputEvent click = {.source=SIGMA_SRC_TOUCH,.words={SIGMA_TOUCH_DOWN,
                PB_UI_X + PB_ACTION_X + 12, PB_UI_Y + PB_ACTION_Y + 19, 0}};
            sigma_pb_event(&click);
            click.words[0] = SIGMA_TOUCH_UP; sigma_pb_event(&click); sigma_pb_tick();
            assert(share.job == PS_SCAN && view.kind == SIGMA_PB_BUSY);
            key(SIGMA_KEY_RIGHT); assert(share.job == PS_SCAN);
        } else if (n == 1) {
            key(SIGMA_KEY_RIGHT); assert(share.job == PS_SCAN);
        } else if (n == 2) {
            key(SIGMA_KEY_CENTER); assert(opened && share.job == PS_SCAN);
        } else if (n == 3 || n == 4) {
            key(SIGMA_KEY_DOWN); assert(active == &ps_tool && !share.job);
            if (n == 3) { key(SIGMA_KEY_CENTER); assert(active == &ps_tool && !share.job); }
            key(SIGMA_KEY_LEFT); assert(opened && !active && !share.job);
            key(SIGMA_KEY_LEFT); assert(!opened);
        } else {
            key(SIGMA_KEY_PLAYBACK); assert(!opened && !share.job);
        }
        if (opened) { sigma_pb_request_close(); sigma_pb_tick(); }
    }
    /* Stock MENU on shooting sysmode must NOT arm the normal trigger. */
    playing = 0; settled(1,4,0,0); assert(sigma_input_regular_allowed()); /* EVF */
    settled(0,4,0,0); assert(sigma_input_regular_allowed());
    fg[1][0]=fg[1][1]=1; assert(!sigma_input_regular_allowed()); /* moving LCD/EVF */
    settled(0,4,0,0); fg[1][0]=1; assert(!sigma_input_regular_allowed()); /* torn mirror */
    settled(0,3,0,2); assert(!sigma_input_regular_allowed()); /* Fn over LV */
    settled(0,4,1,2); assert(!sigma_input_regular_allowed()); /* settings overlay */
    settled(2,4,0,0); assert(!sigma_input_regular_allowed());
    settled(0,4,0,0xffffffffu); assert(!sigma_input_regular_allowed());
    settled(0,4,0,0); fg_fail=1; assert(!sigma_input_regular_allowed()); fg_fail=0;
    uint32_t fn[SIGMA_INPUT_WORDS] = {SIGMA_KEY_FN,0,1};
    uint32_t menu[SIGMA_INPUT_WORDS] = {SIGMA_KEY_MENU,0,1};
    uint32_t half[SIGMA_INPUT_WORDS] = {SIGMA_KEY_SHUTTER_HALF,0,1};
    uint32_t fnup[SIGMA_INPUT_WORDS] = {SIGMA_KEY_FN};
    sigma_input_set_trigger(SIGMA_TRIG_FN_TAP);
    assert(feed(menu) == menu && !sigma_input_regular_allowed());
    settled(3,4,1,2); /* Stock MENU remains in foreground past the transition guard. */
    assert(feed(fn) == fn && !sigma_input_is_menu_open());
    assert(feed(fnup) == fnup); /* finish the native-owned tap */
    settled(0,4,0,0); assert(sigma_input_regular_allowed()); /* menu closed, no half press */
    assert(!feed(fn) && sigma_input_is_menu_open());
    sigma_input_set_menu_open(0, SIGMA_KEY_FN);
    fn[2]=0; assert(!feed(fn)); fn[2]=1;
    playing = 1;
    assert(feed(fn) == fn && !sigma_input_is_menu_open());
    sigma_input_set_trigger(SIGMA_TRIG_FN_HOLD);
    assert(feed(fn) == fn && !sigma_input_poll_hold_trigger());
    playing = 0; settled(0,4,0,0); assert(feed(half) == half);
    assert(feed(fn) == fn); /* native repeat after re-arm */
    assert(feed(fnup) == fnup);
    assert(!feed(fn)); /* beginning a hold in live view does not grant it forever */
    playing = 1; g_hold_start_ms = now_ms() - 400;
    assert(!sigma_input_poll_hold_trigger() && !sigma_input_is_menu_open());
    assert(feed(fnup)==fn && feed(NULL)==fnup);
    /* A shooting Fn tap invokes stock; a rejected subsequent hold must preserve
     * the real native DOWN/REPEAT/UP. Mid-gesture re-arm does not steal it. */
    playing = 0; settled(0,4,0,0); assert(feed(half) == half);
    assert(!feed(fn) && feed(fnup) == fn && feed(NULL) == fnup);
    assert(!sigma_input_regular_allowed());
    settled(0,3,0,2); assert(feed(fn) == fn); /* native Fn panel visible */
    uint32_t rpt[SIGMA_INPUT_WORDS] = {SIGMA_KEY_FN,0,2};
    assert(feed(rpt) == rpt && feed(fn) == fn);
    settled(0,4,0,0); assert(sigma_input_regular_allowed()); /* Fn dismissed, no half press */
    assert(feed(fn) == fn && feed(rpt) == rpt && feed(fnup) == fnup);
    assert(!sigma_input_poll_hold_trigger() && !sigma_input_is_menu_open());
    assert(feed(fnup) == fnup); /* unowned release stays native */
    assert(!feed(fn)); /* the NEW physical hold is eligible */
    g_hold_start_ms = now_ms() - 400;
    assert(sigma_input_poll_hold_trigger() == 1);
    assert(!feed(fnup)); sigma_input_set_menu_open(0,0);
    /* Real physical APP_INPUT codes, not symbolic values that could be reversed. */
    _Static_assert(SIGMA_KEY_C1 == 0x66u, "physical C1");
    _Static_assert(SIGMA_KEY_PLAYBACK == 0x1f7u, "physical playback");
    _Static_assert(SIGMA_KEY_PLAYBACK_C2 == 0x70e7u, "photo playback C2");
    SigmaInputEvent drained;
    while (sigma_input_pop(&drained)) {}
    uint32_t physical_c1[SIGMA_INPUT_WORDS] = {0x66u,0,1};
    uint32_t physical_play[SIGMA_INPUT_WORDS] = {0x1f7u,0,1};
    uint32_t physical_playup[SIGMA_INPUT_WORDS] = {0x1f7u};
    uint32_t physical_c2[SIGMA_INPUT_WORDS] = {0x70e7u,0,1};
    uint32_t physical_c2up[SIGMA_INPUT_WORDS] = {0x70e7u};
    playing = 0;
    sigma_input_set_trigger(SIGMA_TRIG_AFON_HOLD);
    assert(feed(half) == half && sigma_input_regular_allowed());
    assert(feed(physical_c1) == physical_c1 && sigma_input_regular_allowed());
    assert(feed(physical_play) == physical_play && !sigma_input_regular_allowed());
    assert(feed(physical_playup)==physical_playup);
    playing = 1;
    assert(feed(physical_c1) == physical_c1 && !sigma_input_is_menu_open());
    assert(!feed(physical_c2));
    g_hold_start_ms = now_ms() - 400;
    assert(sigma_input_poll_hold_trigger() == 2);
    sigma_pb_open(); sigma_pb_tick();
    assert(opened && !feed(physical_c2up));
    assert(feed(physical_play)==physical_play);
    while (sigma_input_pop(&drained)) sigma_pb_event(&drained);
    sigma_pb_tick();
    assert(!opened && !sigma_input_is_menu_open());
    assert(feed(physical_playup)==physical_playup);
    playing = 0; settled(0,4,0,0);
    sigma_input_set_trigger(SIGMA_TRIG_C1_TAP);
    assert(feed(half)==half && sigma_input_regular_allowed());
    assert(!feed(physical_c1) && sigma_input_is_menu_open());
    sigma_input_set_menu_open(0,0x66u);
    physical_c1[2]=0;
    assert(!feed(physical_c1));
    while (sigma_input_pop(&drained)) {}
    /* Same physical trash/custom key has different shooting vs playback codes. */
    _Static_assert(SIGMA_KEY_C3_TRIGGER == 0x1f8u, "shooting C3");
    sigma_input_set_trigger(SIGMA_TRIG_C3_HOLD);
    uint32_t c3lv[SIGMA_INPUT_WORDS] = {0x1f8u,0,1};
    uint32_t c3lvup[SIGMA_INPUT_WORDS] = {0x1f8u,0,0};
    assert(feed(half)==half && sigma_input_regular_allowed());
    assert(!feed(c3lv) && feed(c3lvup)==c3lv && feed(NULL)==c3lvup);
    assert(!feed(c3lv)); g_hold_start_ms=now_ms()-400;
    assert(sigma_input_poll_hold_trigger()==1);
    assert(!feed(c3lvup)); sigma_input_set_menu_open(0,0);
    /* Holding either tap trigger produces one edge, not an open/close loop. */
    const int tap_modes[] = {SIGMA_TRIG_FN_TAP, SIGMA_TRIG_C1_TAP};
    const uint32_t tap_codes[] = {SIGMA_KEY_FN, 0x66u};
    for (int tm = 0; tm < 2; ++tm) {
        sigma_input_set_trigger(tap_modes[tm]);
        assert(feed(half) == half && sigma_input_regular_allowed());
        uint32_t down[SIGMA_INPUT_WORDS] = {tap_codes[tm],0,1};
        uint32_t up[SIGMA_INPUT_WORDS] = {tap_codes[tm],0,0};
        while(sigma_input_pop(&drained)) {}
        assert(!feed(down) && sigma_input_pop(&drained) && sigma_input_is_menu_open());
        for(int n=0;n<12;++n) assert(!feed(down) && !sigma_input_pop(&drained));
        assert(!feed(up) && !sigma_input_pop(&drained));
        assert(!feed(down) && sigma_input_pop(&drained)); /* next press closes */
        for(int n=0;n<12;++n) assert(!feed(down) && !sigma_input_pop(&drained));
        assert(!feed(up) && !sigma_input_pop(&drained));
        sigma_input_set_menu_open(0,tap_codes[tm]); /* delayed worker close */
        assert(!feed(down) && sigma_input_pop(&drained) && sigma_input_is_menu_open());
        sigma_input_set_menu_open(0,tap_codes[tm]); /* immediate close */
        for(int n=0;n<12;++n) assert(!feed(down) && !sigma_input_pop(&drained));
        assert(!feed(up));
        assert(!sigma_input_is_menu_open());
    }
    h->remove(&ps_tool);
    sigma_pb_tick();
    assert(!opened && !share.visible);
    puts("Playback input, registry, navigation, touch and teardown passed");
}
