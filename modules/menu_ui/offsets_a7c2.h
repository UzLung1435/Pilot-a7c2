/*
 * Sony ILCE-7CM2 (A7C II) 2.01 -- verified Menu UI interception points.
 *
 * Re-derived 2026-12-01 from:
 *   - IDA MCP on D:/Code/Sony_Cam_Compare/appFw.so.i64
 *     (binary: oldProjects/FlashDir/backup1/candidate/appFw.so,
 *      sha256 1aaeb8fb...31d7, the FL23 variant accepted by
 *      Himpq-Pilot/modules/menu_ui/a7c2_offsets.json)
 *   - byte-for-byte replay against the ELF image by
 *     modules/menu_ui/verify_a7c2_offsets.py
 *   - a7c2-re/report/2026-11-05-appfw-source-rebuild/{CUSTOM-MENU-ENTRY,
 *     MENU-NATIVE-API}.md and custom-menu-direct-validation.json
 *
 * COORDINATES: these are appFw.so virtual addresses (IDA addresses).  The
 * module adds the dl_iterate_phdr() load base at runtime.  ELF mapping for
 * the offline verifier: PT_LOAD[0] VA == file offset; PT_LOAD[1] VA ==
 * file offset + 0x10000.
 *
 * EVERY constant below is checked by verify_a7c2_offsets.py.  Points that
 * have no static evidence are listed at the bottom as RUNTIME/UNVERIFIED and
 * are never dereferenced by the default build.
 *
 * This file supersedes the pre-2026-12-01 offsets_a7c2.h, which claimed
 * "A7C II has no layout arrays" and "no global current-group getter".
 * Both claims were wrong; see MENU_UI_A7C2_REPORT.md.
 */
#ifndef PILOT_MENU_UI_OFFSETS_A7C2_H
#define PILOT_MENU_UI_OFFSETS_A7C2_H

/* ------------------------------------------------------------------ */
/* 1. GOT / pointer slots -- Himpq-style interception targets          */
/* ------------------------------------------------------------------ */

/* Screen ("page") factory table.  stride 0x60, sid at +0x20. */
#define A7C2_GOT_PAGE_TABLE        0x05B4CFD0ull
#define A7C2_PAGE_TABLE_OFF        0x051F7810ull
#define A7C2_PAGE_ENTRY_SIZE       0x60ull
#define A7C2_PAGE_STOCK_COUNT      0x360ull
#define A7C2_PAGE_PRESENTER_OFF    0x00ull
#define A7C2_PAGE_CONTROLLER_OFF   0x08ull
#define A7C2_PAGE_SID_OFF          0x20ull

/* Menu group table.  8 categories x 0x2B30, 15 group slots x 0x2E0. */
#define A7C2_GOT_MENU_TABLE        0x05B80EC0ull
#define A7C2_MENU_TABLE_OFF        0x051DF8C8ull
#define A7C2_MENU_TABLE_SIZE       0x15480ull
#define A7C2_MENU_CAT_BASE_OFF     0x08ull   /* cat0 header = table + 8      */
#define A7C2_MENU_CAT_SIZE         0x2B30ull
#define A7C2_MENU_CAT_COUNT_OFF    0x08ull   /* group count inside cat hdr   */
#define A7C2_MENU_CAT_GROUPS_OFF   0x10ull   /* first group slot             */
#define A7C2_MENU_GROUP_SIZE       0x2E0ull
#define A7C2_MENU_GROUP_INDEX_OFF  0x00ull
#define A7C2_MENU_GROUP_RID_OFF    0x04ull
#define A7C2_MENU_GROUP_ROWS_OFF   0x08ull
#define A7C2_MENU_GROUP_ENTRY_OFF  0x10ull
#define A7C2_MENU_ROW_SIZE         24u
/* cat0 slot 1 == table + 0x2F8, verified all-zero on the stock image. */
#define A7C2_MENU_PILOT_SLOT_OFF   0x2F8ull
#define A7C2_MENU_PILOT_GROUP_ID   0x0601u
#define A7C2_MENU_PILOT_ROWS       1u

/* scr7001_1004_presenter (screen 0x2CB) builds 12 widgets from a layout
 * array.  ctor sub_1D1DFCC loads the array pointer from these GOT slots:
 *   ADRP X2,#off_5BA3A08@PAGE ; LDR X2,[X2,#...]
 *   CSEL X2,X2,X1,EQ          (orientation A / B)
 *   STR  X2,[X19,#0x10]       -> presenter+0x10 = layout array
 *   BL   sub_1AC51C8(..., layout, 12)
 *   BL   sub_1B57FB8(..., layout, 12)
 *
 * The array is 12 items x 0x34 bytes.  Each item carries a text RID at
 * +0x04 and the marker triple (0x82/0x2E, 0xB81, 0x250E) at +0x18/1C/20.
 * This IS the A7C II equivalent of Himpq's APPFW_GOT_LAYOUT_1C3 / _293.
 */
#define A7C2_GOT_LAYOUT_A          0x05BA3A08ull
#define A7C2_LAYOUT_A_OFF          0x04034A30ull
#define A7C2_GOT_LAYOUT_B          0x05B541F0ull
#define A7C2_LAYOUT_B_OFF          0x04034788ull
#define A7C2_LAYOUT_ITEM_SIZE      0x34ull
#define A7C2_LAYOUT_ITEM_COUNT     12u
#define A7C2_LAYOUT_RID_OFF        0x04ull
#define A7C2_LAYOUT_MARK1_OFF      0x1Cull   /* 0xB81  */
#define A7C2_LAYOUT_MARK2_OFF      0x20ull   /* 0x250E */
#define A7C2_LAYOUT_MARK1          0x0B81u
#define A7C2_LAYOUT_MARK2          0x250Eu

/* 12-name widget table consumed by the same ctor (argument X7). */
#define A7C2_GOT_NAME_TABLE        0x05B82BB8ull
#define A7C2_NAME_TABLE_OFF        0x04034CD8ull
#define A7C2_NAME_TABLE_COUNT      12u
/* single widget name "No8_Backgroundforfunctionnameandsettingvalue" */
#define A7C2_GOT_NAME_STRING       0x05B6D508ull
#define A7C2_NAME_STRING_OFF       0x04034D08ull

/* presenter / controller vtables (GOT slots, not code). */
#define A7C2_GOT_PRESENTER_VTABLE  0x05B8C5E0ull
#define A7C2_PRESENTER_VTABLE_OFF  0x05AFAE90ull
#define A7C2_GOT_CONTROLLER_VTABLE 0x05B513F8ull
#define A7C2_CONTROLLER_VTABLE_OFF 0x05B135D0ull
#define A7C2_GOT_LIST_C_VTABLE     0x05B135E0ull
#define A7C2_LIST_C_VTABLE_OFF     0x021824B4ull
#define A7C2_GOT_LIST_P_VTABLE     0x05AFAEA0ull
#define A7C2_LIST_P_VTABLE_OFF     0x01C335D0ull

/* TextSprite string setters.  Static .got.plt values equal the PLT stub
 * 0x165CFD0; at runtime they resolve into libObj.so.  Himpq patches exactly
 * these slots for RID text override. */
#define A7C2_GOT_SET_STRING_RID    0x05BC1FE8ull
#define A7C2_GOT_SET_STRING_CSTR   0x05BC1010ull
#define A7C2_SET_STRING_PLT_STUB   0x0165CFD0ull
#define A7C2_PLT_SET_STRING_RID    0x0165EFC0ull
#define A7C2_PLT_SET_STRING_CSTR   0x0165D010ull
#define A7C2_PLT_PREFETCH_TEXT     0x0165EE20ull
/* one call site each for the three PLTs, all inside view_string::draw */
#define A7C2_VIEW_STRING_DRAW_OFF  0x01827F8Cull
#define A7C2_VS_RID_OFF            0x208u
#define A7C2_VS_CSTR_OFF           0x210u

/* Menu navigation / dispatch pointer slots (a7c2-re validated set). */
#define A7C2_GOT_MEMBER_DISPATCH   0x05921EF0ull
#define A7C2_MEMBER_DISPATCH_OFF   0x018E56B8ull
#define A7C2_GOT_ROOT_ENTER        0x05B13598ull
#define A7C2_ROOT_ENTER_OFF        0x0217CBD8ull
#define A7C2_GOT_OPEN_SCREEN       0x05B0C498ull
#define A7C2_OPEN_SCREEN_OFF       0x01E77DD8ull
#define A7C2_GOT_ALIAS             0x0597DCA8ull
#define A7C2_ALIAS_OFF             0x01B66D8Cull
#define A7C2_GOT_NORMAL            0x0597D590ull
#define A7C2_NORMAL_OFF            0x01B6EA38ull
#define A7C2_GOT_REVERSE           0x0597DCB0ull
#define A7C2_REVERSE_OFF           0x01B66FD8ull
#define A7C2_GOT_BUILDER           0x0597DD28ull
#define A7C2_BUILDER_OFF           0x01B5AC70ull
#define A7C2_LIST_DISPATCH_OFF     0x01934974ull
#define A7C2_HANDLER_TABLE_OFF     0x05928090ull
#define A7C2_CATEGORY_FN_OFF       0x01AC2700ull

/* Factory / getter slots inside the page table (not GOT, but pointer slots
 * that a cloned page table can replace). */
#define A7C2_SLOT_PRIMARY_FACTORY  0x05204410ull  /* -> 0x1E0F6E4 */
#define A7C2_PRIMARY_FACTORY_OFF   0x01E0F6E4ull
#define A7C2_SLOT_LIST_P_FACTORY  0x05208430ull  /* -> 0x1D1E1D8 (0x2CB) */
#define A7C2_LIST_P_FACTORY_OFF    0x01D1E1D8ull
#define A7C2_SLOT_LIST_C_FACTORY  0x05208438ull  /* -> 0x1CF7840 (0x2CB) */
#define A7C2_LIST_C_FACTORY_OFF    0x01CF7840ull
#define A7C2_OUTER_P_FACTORY_OFF   0x01D1D3D0ull  /* 0x2CA */
#define A7C2_OUTER_C_FACTORY_OFF   0x01CF7668ull  /* 0x2CA */
#define A7C2_LIST_CTOR_OFF         0x021824B4ull
#define A7C2_LIST_P_CTOR_OFF       0x01D1DFCCull

/* Screen ids. */
#define A7C2_SCREEN_OUTER_LIST     0x2CAu   /* scr7001_1003 */
#define A7C2_SCREEN_ITEM_LIST      0x2CBu   /* scr7001_1004 */
#define A7C2_SCREEN_INFO           0x220u
#define A7C2_SCREEN_SETTING        0x0D4u   /* scr7036_0009 */
#define A7C2_SCREEN_NONE           0x4B7u
#define A7C2_TRANSPORT_ROOT        0x601u

/* Key records: 6 triples {count-ish, on, repeat, off} ... verified words. */
#define A7C2_KEY_RECORDS_OFF       0x05BC2B60ull
#define A7C2_KEY_ENTER_ON          0x0201000Cu
#define A7C2_KEY_ENTER_OFF         0x0201000Du
#define A7C2_KEY_MENU_ON           0x0201000Fu
#define A7C2_KEY_MENU_OFF          0x02010010u

/* Native non-setting row template (0x5A21D80). */
#define A7C2_DESC_TEMPLATE_OFF     0x05A21D80ull
#define A7C2_DESC_SIZE             0x60ull
#define A7C2_DESC_LABEL_RID_OFF    0x00ull
#define A7C2_DESC_SCREEN_ID_OFF    0x0Cull
#define A7C2_DESC_VISIBILITY_OFF   0x20ull
#define A7C2_VISIBILITY_OK_OFF     0x01BF20E0ull  /* mov w0,#1; ret */

/* ------------------------------------------------------------------ */
/* 2. RUNTIME points (no static bytes; verified from a7c2-re reports)  */
/* ------------------------------------------------------------------ */
/* Three independent caches must see the same row set.  All are zero-filled
 * .bss at load time and are populated by the firmware at runtime. */
#define A7C2_CACHE_PRIMARY_OFF     0x07CF5D68ull
#define A7C2_CACHE_PRESENTER_OFF   0x07CEE700ull
#define A7C2_CACHE_ITEM_P_OFF      0x07CFD510ull
#define A7C2_CACHE_CURRENT_ITEM    0x07E68AA8ull
#define A7C2_CACHE_ORIGINAL_VALUE  0x07E82E70ull
#define A7C2_PRESENTER_POOL_OFF    0x07603168ull
#define A7C2_CONTROLLER_POOL_OFF   0x07603190ull
/* Each cache has 7 native rows + a reserved 8th slot (20 slots per page,
 * 7 rows per screen).  The a7c2-re direct-entry run inserted 0x601 there. */
#define A7C2_CACHE_NATIVE_ROWS     7u
#define A7C2_CACHE_SLOTS           20u
#define A7C2_LIST_ROWS_PER_SCREEN  7u

/* ------------------------------------------------------------------ */
/* 3. Pilot-owned ID ranges (never collide with native RIDs / item ids) */
/* ------------------------------------------------------------------ */
#define A7C2_PILOT_RID_BASE        0x02FE0000u
#define A7C2_PILOT_RID_MENU_TITLE  0x02FE0000u
#define A7C2_PILOT_RID_ROW_BASE    0x02FE0010u
#define A7C2_PILOT_RID_COUNT       64u
#define A7C2_PILOT_TEXT_MAX        63u
#define A7C2_PILOT_MODULES_MAX     16u
#define A7C2_PILOT_OPTIONS_MAX     16u

/* ------------------------------------------------------------------ */
/* 4. Backward-compatible names for the legacy backend                 */
/*                                                                     */
/* pilot_menu_ui_a7c2_legacy.c (pre-2026-12) still speaks the old
 * APPFW_* vocabulary.  These aliases keep PILOT_A7C2_BACKEND=legacy
 * buildable without duplicating a second, drifting offset header.       */
/* ------------------------------------------------------------------ */
#define A7C2_VS_DRAW_OFF             A7C2_VIEW_STRING_DRAW_OFF
#define APPFW_GOT_MENU_TABLE         A7C2_GOT_MENU_TABLE
#define APPFW_MENU_TABLE_OFF         A7C2_MENU_TABLE_OFF
#define APPFW_MENU_TABLE_SIZE        A7C2_MENU_TABLE_SIZE
#define APPFW_MENU_CAT_BASE_OFF      A7C2_MENU_CAT_BASE_OFF
#define APPFW_MENU_CAT_GROUP_OFF     A7C2_MENU_CAT_GROUPS_OFF
#define APPFW_MENU_GROUP_SIZE        A7C2_MENU_GROUP_SIZE
#define APPFW_MENU_GROUP_INDEX_OFF   A7C2_MENU_GROUP_INDEX_OFF
#define APPFW_MENU_GROUP_RID_OFF     A7C2_MENU_GROUP_RID_OFF
#define APPFW_MENU_GROUP_ROWS_OFF    A7C2_MENU_GROUP_ROWS_OFF
#define APPFW_MENU_GROUP_ENTRY_OFF   A7C2_MENU_GROUP_ENTRY_OFF
#define APPFW_MENU_ROW_SIZE          A7C2_MENU_ROW_SIZE
#define APPFW_MENU_MAX_ROWS          30u
#define APPFW_GOT_SET_STRING_RID     A7C2_GOT_SET_STRING_RID
#define APPFW_GOT_SET_STRING_CSTR    A7C2_GOT_SET_STRING_CSTR
#define APPFW_ITEM_SCREEN_ID         A7C2_SCREEN_ITEM_LIST
#define APPFW_DESC_SIZE              A7C2_DESC_SIZE
#define APPFW_DESC_LABEL_RID_OFF     A7C2_DESC_LABEL_RID_OFF
#define APPFW_DESC_SCREEN_ID_OFF     A7C2_DESC_SCREEN_ID_OFF
#define APPFW_DESC_VISIBILITY_OFF    A7C2_DESC_VISIBILITY_OFF
#define APPFW_VISIBILITY_OK_OFF      A7C2_VISIBILITY_OK_OFF

#endif /* PILOT_MENU_UI_OFFSETS_A7C2_H */
