#ifndef SIGMA_UI_H
#define SIGMA_UI_H

#include "../../patch/pilot.h"
#include "targets/target.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIGMA_TOUCH_DOWN             1u
#define SIGMA_TOUCH_MOVE             2u
#define SIGMA_TOUCH_UP               3u

typedef enum {
    SIGMA_MODE_OFF   = 0,
    SIGMA_MODE_MENU  = 1,
    SIGMA_MODE_SNIFF = 2
} SigmaInputMode;

typedef enum {
    SIGMA_DIAL_ID_FRONT = 0,
    SIGMA_DIAL_ID_REAR  = 1,
    SIGMA_DIAL_ID_WHEEL = 2,
    SIGMA_DIAL_ID_COUNT = 3
} SigmaDialId;

typedef enum {
    SIGMA_DIAL_ROLE_NAV   = 0, /* 调整选中 */
    SIGMA_DIAL_ROLE_VALUE = 1, /* 切换值 / 展开选项 */
    SIGMA_DIAL_ROLE_NONE  = 2, /* 无 */
    SIGMA_DIAL_ROLE_COUNT = 3
} SigmaDialRole;

typedef enum {
    SIGMA_TRIG_FN_HOLD   = 0, /* Hold Fn >= 350ms; short press replays stock Fn */
    SIGMA_TRIG_MENU_HOLD = 1, /* Hold MENU >= 350ms; short press replays stock MENU */
    SIGMA_TRIG_C1_TAP    = 2, /* Single press C1 */
    SIGMA_TRIG_C3_HOLD   = 3, /* Hold Delete/C3 >= 350ms; short press replays stock Delete */
    SIGMA_TRIG_FN_TAP    = 4, /* Single press Fn (legacy) */
    SIGMA_TRIG_AFON_HOLD = 5, /* Hold AF-ON >= 350ms; short press replays stock AF-ON */
    SIGMA_TRIG_COUNT     = 6
} SigmaTriggerMode;

typedef enum {
    SIGMA_SRC_APP_INPUT     = 0,
    SIGMA_SRC_INFRA_WRAPPER = 1,
    SIGMA_SRC_TOUCH         = 2
} SigmaEventSource;

typedef struct {
    uint64_t ts_ms;
    uint32_t queue;
    uint32_t msg_src;
    uint32_t msg_size;
    uint32_t words[SIGMA_INPUT_WORDS];
    uint8_t  source;
    uint8_t  swallowed;
} SigmaInputEvent;

/* sigma_input_hook.c */
int         sigma_input_install(const PilotApi *api, uintptr_t *next_fn_out);
void        sigma_input_set_mode(int mode);
int         sigma_input_get_mode(void);
void        sigma_input_set_trigger(int trigger_mode);
int         sigma_input_get_trigger(void);
int         sigma_input_regular_allowed(void);
int         sigma_regular_foreground(void);
int         sigma_input_poll_hold_trigger(void);
void        sigma_input_set_watch_dial(int enabled);
void        sigma_input_set_menu_open(int open, uint32_t swallow_release_key);
int         sigma_input_is_menu_open(void);
int         sigma_input_pop(SigmaInputEvent *out);
void        sigma_input_wait(unsigned ms);
uint64_t    sigma_input_dropped_count(void);
const char *sigma_key_name(uint32_t code, uint8_t source);

/* pilot_sigma_ui.c */
int         sigma_ui_get_trigger_setting(void);
void        sigma_ui_set_trigger_setting(int trigger_mode);
int         sigma_ui_get_dial_role(int dial_id);
void        sigma_ui_set_dial_role(int dial_id, int role);
int         sigma_ui_get_osd_setting(void);

/* sigma_menu.c */
void        sigma_menu_set_api(const PilotApi *api);
void        sigma_menu_init(void);
void        sigma_menu_open(void);
void        sigma_menu_close(void);
void        sigma_menu_tick(void);
void        sigma_menu_render_if_dirty(void);
int         sigma_menu_is_open(void);
int         sigma_menu_handle_event(const SigmaInputEvent *ev, uint32_t *close_key_out);
int         sigma_menu_get_sniffer_log(void);
void        sigma_menu_set_sniffer_log(int enabled);

/* sigma_lv_hide.c */
int         sigma_lv_hide_install(const PilotApi *api);
int         sigma_lv_hide_is_installed(void);
void        sigma_lv_set_hidden_deferred(int hidden);
void        sigma_lv_sync_ui(void);
void        sigma_lv_set_hidden(int hidden);

/* sigma_playback.c */
void sigma_pb_init(const PilotApi *api, uintptr_t base);
int sigma_pb_in_playback(void);
int sigma_pb_in_shooting(void);
int sigma_pb_available(void);
int sigma_pb_opened(void);
int sigma_pb_exit_key(uint32_t code);
void sigma_pb_open(void);
void sigma_pb_event(const SigmaInputEvent *event);
void sigma_pb_tick(void);
void sigma_pb_request_close(void);

/* sigma_cam.c */
void        sigma_cam_init(void);
int         sigma_cam_sony_get_idx(uint32_t get_off, const uint32_t *enum_vals, int count);
void        sigma_cam_sony_apply(uint32_t apply_off, uint32_t item_key);
int         sigma_cam_pilot_opt_get(const char *mod_name, size_t opt_idx);
int         sigma_cam_pilot_opt_set(const char *mod_name, size_t opt_idx, int value);
int         sigma_cam_get_region(void);
int         sigma_cam_get_movie_fmt(void);
int         sigma_cam_get_movie_fps_enum(int fmt);
void        sigma_cam_set_movie_fps_enum(uint32_t rate_enum);

/* sigma_ui_overlay.c */
void        sigma_overlay_init(void);
void        sigma_overlay_set_enabled(int enabled);
void        sigma_overlay_on_mode_change(int mode);
void        sigma_overlay_on_event(const SigmaInputEvent *ev, int mode);
void        sigma_overlay_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* SIGMA_UI_H */
