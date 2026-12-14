/*
 * Provider-side definition of the Menu UI capability query.
 *
 * Include this from exactly ONE translation unit of pilot_menu_ui.so.
 * Define either:
 *   PILOT_UI_CAPABILITY_MASK  -- constant bitmap (A6700 backend), or
 *   PILOT_UI_CAPABILITY_VALUE -- an expression / runtime variable (A7C II,
 *                               where capabilities are computed from the
 *                               interception phases that actually installed)
 * and PILOT_UI_CAPABILITY_MODEL ("a6700" / "a7c2").
 *
 * Keeping this in an .inc (rather than a separately linked object) lets the
 * two backends carry completely different bitmaps with no shared global.
 */
#ifndef PILOT_UI_CAPABILITY_MODEL
#error "define PILOT_UI_CAPABILITY_MODEL before including pilot_ui_capabilities_provider.inc"
#endif
#ifndef PILOT_UI_CAPABILITY_VALUE
# ifndef PILOT_UI_CAPABILITY_MASK
#  error "define PILOT_UI_CAPABILITY_VALUE or PILOT_UI_CAPABILITY_MASK"
# endif
# define PILOT_UI_CAPABILITY_VALUE ((uint32_t)PILOT_UI_CAPABILITY_MASK)
#endif

__attribute__((visibility("default")))
uint32_t pilot_ui_get_capabilities_v1(void)
{
    return (uint32_t)PILOT_UI_CAPABILITY_VALUE;
}

__attribute__((visibility("default")))
const char *pilot_ui_get_model_v1(void)
{
    return PILOT_UI_CAPABILITY_MODEL;
}
