/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#ifndef PILOT_PATCH_TARGET_A6700_FW200_H
#define PILOT_PATCH_TARGET_A6700_FW200_H

/* A6700 FW 2.00 verified appFw.so input GOT offsets for boot safe-mode key. */
#define PILOT_HAS_SAFE_MODE_KEY    1
#define PILOT_SM_RECEIVE_CALL_OFF  0x0190C5E0u
#define PILOT_SM_RECEIVE_GOT_OFF   0x04F1FB78u
#define PILOT_SM_APP_INPUT_QUEUE   0x005503E0u
#define PILOT_SM_KEY_DOWN          0x00000030u
#define PILOT_SM_HOLD_THRESHOLD    1u
#define PILOT_SM_RECEIVE_SIGNATURE \
    { 0x12800002u, 0xAA1303E1u, 0x52807C00u, 0x72A00AA0u, 0x97F97BC4u }

/* A6700 FW 2.00 verified appFw.so Fsys_Mount / Fsys_Unmount GOT offsets. */
#define PILOT_HAS_FSYS_MOUNT_HOOK    1
#define PILOT_FSYS_MOUNT_CALL_OFF    0x0350CAC0u
#define PILOT_FSYS_MOUNT_CALL_INSN   0x97897D50u /* bl 0x176c000 <Fsys_Mount@plt> */
#define PILOT_FSYS_MOUNT_GOT_OFF     0x04F200F8u
#define PILOT_FSYS_UNMOUNT_GOT_OFF   0x04F200C0u

#endif
