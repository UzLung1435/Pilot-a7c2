#ifndef PPLUT_CP_MLUT_LOOK_H
#define PPLUT_CP_MLUT_LOOK_H

#include <stdint.h>

#define CP_TZ_LAST_LOOK 25u
#define CP_LV_LAST_LOOK 33u

/* FW 2.00 GetVfxMlutLookname (0x4DCB42), base look 10, shooting mode 0.
 * Both hooks require a register payload (ICART). CC supplies S-Gamut3.Cine.
 * BasePicture[2] selects LUT input, [4] selects CUSTOM709 or CUSTOM2020.
 * The separate shooting color gamut at [3] only applies in Cine EI here. */
static inline uint32_t cp_mlut_look(const volatile uint32_t *bp)
{
    uint32_t input = bp[2];
    uint32_t target = bp[4];
    if (input == 1u)
        return target ? 5u : 6u;
    return target ? 8u : 9u; /* Convert Cine to S-Gamut3 before the LUT. */
}

#endif
