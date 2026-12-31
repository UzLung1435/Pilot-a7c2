#ifndef SIGMA_TARGET_A6700_FW200_H
#define SIGMA_TARGET_A6700_FW200_H

#define SIGMA_INPUT_WORDS 8u
#define SIGMA_APPFW_MODULE "appFw.so"

/* A6700 FW 2.00 verified appFw.so offsets and OSAL queues */
#define SIGMA_APP_INPUT_RECEIVE_CALL 0x0190C5E0u
#define SIGMA_APP_INPUT_RECEIVE_GOT  0x04F1FB78u
#define SIGMA_GOT_POST_MOUSE_MOVE    0x04F200A8u
#define SIGMA_GOT_POST_MOUSE_PRESS   0x04F208D0u
#define SIGMA_GOT_POST_MOUSE_RELEASE 0x04F1FF70u
#define SIGMA_APP_INPUT_QUEUE        0x005503E0u
#define SIGMA_APP_INTERNAL_SRC       0x00830128u
#define SIGMA_INFRA_WRAPPER_QUEUE    0x80830450u

/* Verified A6700 FW 2.00 physical keys (APP_INPUT_QUEUE words[0]) */
#define SIGMA_KEY_POWER_OFF          0x0002u
#define SIGMA_KEY_UP                 0x0003u
#define SIGMA_KEY_LEFT               0x0015u
#define SIGMA_KEY_DOWN               0x0030u
#define SIGMA_KEY_SYS_004B           0x004Bu
#define SIGMA_KEY_SYS_004D           0x004Du
#define SIGMA_KEY_PLAYBACK           0x01F7u
#define SIGMA_KEY_SHUTTER_FULL       0x00A7u
#define SIGMA_KEY_MENU               0x01ABu
#define SIGMA_KEY_CENTER             0x01ACu
#define SIGMA_KEY_RIGHT              0x01AFu
#define SIGMA_KEY_AEL                0x01F0u
#define SIGMA_KEY_SHUTTER_HALF       0x01F1u
#define SIGMA_KEY_C1                 0x0066u
#define SIGMA_KEY_C2                 0x01F8u
#define SIGMA_KEY_FN                 0x7095u
#define SIGMA_KEY_DELETE             0x70E7u
#define SIGMA_KEY_PLAYBACK_C2        0x70E7u /* playback APP_INPUT event used by Pilot Share */
#define SIGMA_KEY_C3_TRIGGER         SIGMA_KEY_C2 /* shooting-mode custom/delete trigger */
#define SIGMA_KEY_AF_ON              0x0F000004u

/* Verified A6700 FW 2.00 dials & mode dials */
#define SIGMA_DIAL_STILL_MOVIE       0x71C9u
#define SIGMA_DIAL_MODE              0x71CAu
#define SIGMA_DIAL_WHEEL             0x10000013u
#define SIGMA_DIAL_REAR              0x1000001Cu
#define SIGMA_DIAL_FRONT             0x1000001Du

/* Verified A6700 FW 2.00 system & sensor stream codes */
#define SIGMA_SYS_SHUTDOWN           0x0C000003u
#define SIGMA_SYS_ORIENTATION        0x17000001u
#define SIGMA_SYS_TILT_STREAM        0x18000001u

#define SIGMA_MAX_FINGERS       16u

#define SIGMA_RECEIVE_SIGNATURE { 0x12800002u, 0xAA1303E1u, 0x52807C00u, 0x72A00AA0u, 0x97F97BC4u, }

#define SIGMA_SYSTEM_BEGIN 0x04000000u
#define SIGMA_SYSTEM_END   0x08000000u
#define SIGMA_POWER_BEGIN  0x0C000000u
#define SIGMA_POWER_END    0x0D000000u
#define SIGMA_SENSOR_BEGIN 0x13000000u

#define SIGMA_SYM_MSG_SIZE "osal_msg_size"
#define SIGMA_SYM_FREE_MSG "osal_free_msg"
#define SIGMA_SYM_GET_MSG_SRC "osal_get_msg_src"

/* set_screen_type writes each 32-bit value and its adjacent mirror. */
#define SIGMA_FG_LAYOUT_OFF      0x08d22fb0u
#define SIGMA_FG_DETAIL_OFF      0x08d22fc4u
#define SIGMA_FG_EXCLUSION_OFF   0x08d2300cu
#define SIGMA_FG_MENU_OPEN_OFF   0x08d2303cu

/* A6700 FW 2.00 scr0132_0001_presenter (LiveView LCD) & WidgetSystem offsets */
#define APPFW_LV_LCD_VTABLE_UPDATE_OFF 0x4C6DBF8ull
#define APPFW_GOT_UPDATE_FRAME         0x4F20060ull
#define APPFW_VIEW_WIDGET_COUNT_OFF    0x5DD0ull
#define APPFW_VIEW_WIDGETS_OFF         0xA05E00ull
#define APPFW_LV_LCD_TEXT_IDX          391u
#define SIGMA_LV_MAX_WIDGETS           999u

/* CP-rendered OSD widgets (view_mp_widget_base subclasses, vtables 0x4A03BF8..0x4A05140) */
#define APPFW_MP_VT_LO_OFF             0x4A00000ull
#define APPFW_MP_VT_HI_OFF             0x4A10000ull
#define APPFW_MP_VT_SLOT_SYNC          (0x158u / 8u)
#define APPFW_MP_SLOT_SYNC_FN_OFF      0x199E0F0ull
#define APPFW_MP_SYNC_FN_OFF           0x199DFE0ull
#define APPFW_MP_CACHED_VIS_OFF        526u
#define SIGMA_WIDGET_MODE_HIDE         3

#define APPFW_PRESENTER_VIEW_OFF 8u

#define SIGMA_SYM_SET_ALPHA "_ZN2ux6wgtsys6Widget14setFilterAlphaEh"
#define SIGMA_SYM_GET_ALPHA "_ZNK2ux6wgtsys6Widget14getFilterAlphaEv"
#define SIGMA_SYM_SET_MODE "_ZN2ux6wgtsys6Widget7setModeENS1_10WidgetModeE"
#define SIGMA_SYM_GET_MODE "_ZNK2ux6wgtsys6Widget7getModeEv"
#define SIGMA_SYM_WIDGET_SYSTEM "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv"
#define SIGMA_SYM_NOTIFY_DRAW "_ZN2ux6wgtsys12WidgetSystem10notifyDrawEv"

/* TextRM, 720x480 physical LCD with 640x480 logical OSD. */
#define SIGMA_TEXT_X_NUM 8
#define SIGMA_TEXT_X_DEN 9
#define SIGMA_TEXT_ATTR_MASK 0x77u
#define SIGMA_FONT_LATIN "FONT_UNIVERS"
#define SIGMA_FONT_CJK "FONT_S_CHINESE"

#define SIGMA_SYM_LOAD_FONT "TextRM_loadFont"
#define SIGMA_SYM_CREATE_TEXT "TextRM_createText"
#define SIGMA_SYM_DELETE_TEXT "TextRM_deleteText"
#define SIGMA_SYM_TEXT_BOUNDS "TextRM_getBounds"
#define SIGMA_SYM_DRAW_TEXT "TextRM_drawText"

/* Optional sigma_cam.c helpers, excluded from the menu build. */
#define APPFW_REGION_PTR_FN_OFF 0x2F82E50u
#define APPFW_GET_MOVIE_FMT_OFF 0x22F81A0u
#define APPFW_SET_MOVIE_FPS_OFF 0x23706BCu

#define SIGMA_MOVIE_FPS_GETTERS { \
        0x22F9514u, /* HS 4K */ \
        0x22F958Cu, /* S 4K */ \
        0x22F9604u, /* S HD */ \
        0x22F967Cu, /* S-I 4K */ \
        0x22F96F4u, /* S-I HD */ \
    }

#define SIGMA_GID26_KEYS { \
        0x0092u, /* 0: 60p */ \
        0x0093u, /* 1: 50p */ \
        0x0094u, /* 2: 30p */ \
        0x0095u, /* 3: 25p */ \
        0x0096u, /* 4: 24p */ \
        0x0097u, /* 5: 120p */ \
        0x0098u, /* 6: 100p */ \
    }

#endif
