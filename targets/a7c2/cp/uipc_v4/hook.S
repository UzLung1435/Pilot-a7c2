/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
/*
 * ILCE-7CM2 2.01 (A7 C II) CP receiver hook.
 *
 * Entered by a 4 byte b.w that replaces the original
 *   ldrb r0, [r6] / cbz r0, <zero command>
 * at 0x004B3B0A.  r6 is the incoming OSAL message (its first byte is the
 * command / uipc payload), r5 is the caller's context.
 *
 * Like the A6700 hook: osal_msg_size() supplies the real frame length so the
 * 20-byte size=0 probe reaches classify_range(dst,0) and ACKs BAD_WIDTH(7),
 * which lets the host detect v4. The "not for us" targets are this firmware's
 * own addresses.
 */
.syntax unified
.cpu cortex-a9
.thumb
.section .hook,"ax",%progbits
.align 2
.global cp_receiver_hook
.type cp_receiver_hook,%function
.thumb_func
cp_receiver_hook:
    ldrb    r0, [r6]
    cmp     r0, #0x7e
    beq     .Lpatch
    cbz     r0, .Lzero_command
    b.w     orig_nonzero_cmd
.Lzero_command:
    b.w     orig_zero_cmd
.Lpatch:
    mov     r0, r6
    /* Call Thumb osal_msg_size() at 0x00BEC28E via blx r3 with the Thumb bit
     * set (0x00BEC28F). A linker-generated `bl <absolute symbol>` would emit
     * `blx 0xBEC28C` instead (ARM state, bit 0 cleared) and crash the CP. */
    movw    r3, #0xc28f
    movt    r3, #0x00be
    blx     r3
    mov     r1, r0
    mov     r0, r6
    bl      cp_patch_apply
    b.w     orig_free_msg
.size cp_receiver_hook, .-cp_receiver_hook
