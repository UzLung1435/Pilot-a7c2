/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#ifndef PILOT_PATCH_TARGET_A7C2_FW201_H
#define PILOT_PATCH_TARGET_A7C2_FW201_H

/* A7C II (ILCE-7CM2) FW 2.01 verified appFw.so input GOT offsets for boot
 * safe-mode key.  Call site is App::recv_event_i (000_main/app.cpp); the
 * first four signature words match A6700 2.00 verbatim, only the BL encoding
 * differs.  osal_rcv_msg_tmo / Fsys_Mount / Fsys_Unmount GOT slots are the
 * R_AARCH64_JUMP_SLOT r_offsets in .got.plt, which sits outside GNU_RELRO
 * (RELRO ends at 0x5BC1000), so the pages stay writable at runtime. */
#define PILOT_HAS_SAFE_MODE_KEY    1
#define PILOT_SM_RECEIVE_CALL_OFF  0x01799A34u
#define PILOT_SM_RECEIVE_GOT_OFF   0x05BC1CA8u
#define PILOT_SM_APP_INPUT_QUEUE   0x005503E0u
#define PILOT_SM_KEY_DOWN          0x00000030u
#define PILOT_SM_HOLD_THRESHOLD    1u
#define PILOT_SM_RECEIVE_SIGNATURE \
    { 0x12800002u, 0xAA1303E1u, 0x52807C00u, 0x72A00AA0u, 0x97FB13BFu }

/* A7C II FW 2.01 verified appFw.so Fsys_Mount / Fsys_Unmount GOT offsets.
 * The guarded call site is the sole bl Fsys_Mount@plt in appFw.so; the
 * caller checks the 0x80000021 "already mounted" status right after, same
 * flow as A6700.  PILOT_SM_KEY_DOWN reuses the A6700 2.00 on-machine value;
 * re-verify once with patch/tests/pilot_early_key_probe.c on first hardware
 * run if safe mode ever fails to trigger. */
#define PILOT_HAS_FSYS_MOUNT_HOOK    1
#define PILOT_FSYS_MOUNT_CALL_OFF    0x0355195Cu
#define PILOT_FSYS_MOUNT_CALL_INSN   0x978436C9u /* bl 0x165f480 <Fsys_Mount@plt> */
#define PILOT_FSYS_MOUNT_GOT_OFF     0x05BC2248u
#define PILOT_FSYS_UNMOUNT_GOT_OFF   0x05BC2210u

#endif
