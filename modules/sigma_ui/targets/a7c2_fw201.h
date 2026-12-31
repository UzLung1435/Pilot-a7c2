#ifndef SIGMA_TARGET_A7C2_FW201_H
#define SIGMA_TARGET_A7C2_FW201_H

/*
 * Sony ILCE-7CM2 (A7C II, FW 2.01) SigmaUI target profile (WIP / draft).
 *
 * Verified sources (2026-12-19):
 *  - Offline static analysis of F:/Temp/Downloads/a7c2/lib_appFw.so (99,960,744 B)
 *  - Live on-camera read-only probe: pilot_a7c2_input_probe.so (module (12).log)
 *
 * Known remaining items before enabling in targets/target.h & build.sh:
 *  1. Add optional entry-stride / fixed-count support in sigma_lv_hide.c
 *     (A7C2 stores view widgets at view+0x3EC8 with stride 0x08 and fixed
 *     count 565, vs A6700's view+0xA05E00 with stride 0x08 and count at
 *     view+0x5DD0; 0x10 is the stride of view+LV_MODEL entries).
 *  2. Wire PILOT_MODEL_A7C2 + SIGMA_FW_201 in targets/target.h & build.sh
 *     and export pilot_module_model_a7c2.
 *  3. Touch GOT lazy-binding fix is already applied in sigma_input_hook.c.
 */

#define SIGMA_INPUT_WORDS 8u
#define SIGMA_APPFW_MODULE "appFw.so"

/* A7C2 FW 2.01 verified appFw.so offsets and OSAL queues */
#define SIGMA_APP_INPUT_RECEIVE_CALL 0x01799A34u /* bl osal_rcv_msg_tmo@plt at 0x01799A44 */
#define SIGMA_APP_INPUT_RECEIVE_GOT  0x05BC1CA8u
#define SIGMA_GOT_POST_MOUSE_MOVE    0x05BC21F8u /* lazy-bound at boot: resolve next via dlsym */
#define SIGMA_GOT_POST_MOUSE_PRESS   0x05BC2AC8u /* lazy-bound at boot: resolve next via dlsym */
#define SIGMA_GOT_POST_MOUSE_RELEASE 0x05BC20B8u /* lazy-bound at boot: resolve next via dlsym */
#define SIGMA_APP_INPUT_QUEUE        0x005503E0u
#define SIGMA_APP_INTERNAL_SRC       0x00830128u /* checked at 0x01799790 */
#define SIGMA_INFRA_WRAPPER_QUEUE    0x80830450u

/* Verified A7C2 FW 2.01 physical keys (APP_INPUT_QUEUE words[0]) */
#define SIGMA_KEY_POWER_OFF          0x0002u /* live verified */
#define SIGMA_KEY_UP                 0x0003u /* live verified */
#define SIGMA_KEY_LEFT               0x0015u /* live verified */
#define SIGMA_KEY_DOWN               0x0030u /* live verified */
#define SIGMA_KEY_SYS_004B           0x004Bu /* in InfraInput table 0x03709238 */
#define SIGMA_KEY_SYS_004D           0x004Du /* in InfraInput table 0x03709238 */
#define SIGMA_KEY_PLAYBACK           0x01F7u /* live verified */
#define SIGMA_KEY_SHUTTER_FULL       0x00A7u /* live verified (w4=1) */
#define SIGMA_KEY_MENU               0x01ABu /* live verified */
#define SIGMA_KEY_CENTER             0x01ACu /* live verified */
#define SIGMA_KEY_RIGHT              0x01AFu /* live verified */
#define SIGMA_KEY_AEL                0x01F0u /* live verified */
#define SIGMA_KEY_SHUTTER_HALF       0x01F1u /* live verified (w4=1) */
#define SIGMA_KEY_C1                 0x0066u /* live verified */
#define SIGMA_KEY_C2                 0x01F8u /* live verified */
#define SIGMA_KEY_FN                 0x7095u /* live verified */
#define SIGMA_KEY_DELETE             0x70E7u /* in InfraInput table 0x03709238; pending live tap */
#define SIGMA_KEY_PLAYBACK_C2        0x70E7u /* playback APP_INPUT event */
#define SIGMA_KEY_C3_TRIGGER         SIGMA_KEY_DELETE /* shooting-mode custom/delete trigger */
#define SIGMA_KEY_AF_ON              0x0F000004u /* live verified */

/* Verified A7C2 FW 2.01 dials & mode dials (live verified) */
#define SIGMA_DIAL_STILL_MOVIE       0x71C9u     /* w2 = 1/2/3, w4 = 0x102 */
#define SIGMA_DIAL_MODE              0x71CAu     /* w2 = 1..8, w4 = 0x10A */
#define SIGMA_DIAL_WHEEL             0x10000013u /* rear LCD control wheel, w2 = +/-0x359 */
#define SIGMA_DIAL_REAR              0x10000016u /* top dial next to C1, w2 = +/-0x1E */
#define SIGMA_DIAL_FRONT             0x1000001Cu /* dial under power/shutter switch, w2 = +/-0x16 */
/* Note: 0x1000001D is in InfraInput table 0x03709238 (A6700 front dial); not yet seen live on A7C2. */

/* Verified A7C2 FW 2.01 system & sensor stream codes */
#define SIGMA_SYS_SHUTDOWN           0x0C000003u /* live verified */
#define SIGMA_SYS_SENSOR_1300        0x13000001u /* live verified on shutdown */
#define SIGMA_SYS_ORIENTATION        0x17000001u /* live verified */
#define SIGMA_SYS_TILT_STREAM        0x18000001u /* silently filtered in probe */

#define SIGMA_MAX_FINGERS            16u

#define SIGMA_RECEIVE_SIGNATURE { \
    0x12800002u, /* mov  w2, #-1 */ \
    0xAA1303E1u, /* mov  x1, x19 */ \
    0x52807C00u, /* mov  w0, #0x3e0 */ \
    0x72A00AA0u, /* movk w0, #0x55, lsl #16 */ \
    0x97FB13BFu, /* bl   osal_rcv_msg_tmo@plt (0x0165E940) */ \
}

#define SIGMA_SYSTEM_BEGIN 0x04000000u
#define SIGMA_SYSTEM_END   0x08000000u
#define SIGMA_POWER_BEGIN  0x0C000000u
#define SIGMA_POWER_END    0x0D000000u
#define SIGMA_SENSOR_BEGIN 0x13000000u

/* All verified HIT via dlsym(RTLD_DEFAULT, ...) on live A7C2 */
#define SIGMA_SYM_MSG_SIZE    "osal_msg_size"
#define SIGMA_SYM_FREE_MSG    "osal_free_msg"
#define SIGMA_SYM_GET_MSG_SRC "osal_get_msg_src"

/* A7C2 FW 2.01 scr0132_0001_presenter (LiveView LCD) & WidgetSystem offsets.
 * Presenter/view/widget-array offsets cross-verified with pilot_canvas/targets/a7c2_fw201.h. */
#define APPFW_LV_LCD_VTABLE_UPDATE_OFF 0x05AFBC18ull /* vt 0x05AFBC08 + 0x10 -> 0x01D2F3D4 */
#define APPFW_GOT_UPDATE_FRAME         0x05BC21B0ull /* WidgetSystem::updateFrame() */
#define APPFW_GOT_CREATE_LAYER         0x05BC1540ull /* WidgetSystem::createLayer() */
#define APPFW_GOT_GEN_ID               0x05BC1AF0ull /* ux::core::ID::genID(const char*) */
#define APPFW_LV_LCD_WIDGET_COUNT      565u          /* lv_bindings[0].count */
#define APPFW_VIEW_WIDGET_STRIDE       0x08u         /* view+LV_WIDGETS is void*[count] (0x10 is LV_MODEL entry stride) */
#define APPFW_VIEW_WIDGETS_OFF         0x3EC8ull     /* LV_WIDGETS */
#define APPFW_LV_LCD_TEXT_IDX          43u           /* lv_bindings[0].host_index */
#define SIGMA_LV_MAX_WIDGETS           999u

/* CP-rendered OSD widgets (12 view_mp_widget_base subclasses, vtables 0x058E62F8..0x058E79F0) */
#define APPFW_MP_VT_LO_OFF             0x058E6000ull
#define APPFW_MP_VT_HI_OFF             0x058E8000ull
#define APPFW_MP_VT_SLOT_SYNC          (0x158u / 8u)
#define APPFW_MP_SLOT_SYNC_FN_OFF      0x0181E014ull
#define APPFW_MP_SYNC_FN_OFF           0x0181DF00ull
#define APPFW_MP_CACHED_VIS_OFF        526u
#define SIGMA_WIDGET_MODE_HIDE         3

#define APPFW_PRESENTER_VIEW_OFF 0x250u /* lv_bindings[0].view */

/* All verified HIT via dlsym(RTLD_DEFAULT, ...) on live A7C2 */
#define SIGMA_SYM_SET_ALPHA     "_ZN2ux6wgtsys6Widget14setFilterAlphaEh"
#define SIGMA_SYM_GET_ALPHA     "_ZNK2ux6wgtsys6Widget14getFilterAlphaEv"
#define SIGMA_SYM_SET_MODE      "_ZN2ux6wgtsys6Widget7setModeENS1_10WidgetModeE"
#define SIGMA_SYM_GET_MODE      "_ZNK2ux6wgtsys6Widget7getModeEv"
#define SIGMA_SYM_WIDGET_SYSTEM "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv"
#define SIGMA_SYM_NOTIFY_DRAW   "_ZN2ux6wgtsys12WidgetSystem10notifyDrawEv"

/* TextRM symbols: all verified HIT via dlsym(RTLD_DEFAULT, ...) on live A7C2 */
#define SIGMA_TEXT_X_NUM 8
#define SIGMA_TEXT_X_DEN 9
#define SIGMA_TEXT_ATTR_MASK 0x77u
#define SIGMA_FONT_LATIN "FONT_UNIVERS"
#define SIGMA_FONT_CJK "FONT_S_CHINESE"

#define SIGMA_SYM_LOAD_FONT   "TextRM_loadFont"
#define SIGMA_SYM_CREATE_TEXT "TextRM_createText"
#define SIGMA_SYM_DELETE_TEXT "TextRM_deleteText"
#define SIGMA_SYM_TEXT_BOUNDS "TextRM_getBounds"
#define SIGMA_SYM_DRAW_TEXT   "TextRM_drawText"

#endif /* SIGMA_TARGET_A7C2_FW201_H */
