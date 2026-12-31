/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
/*
 * FX30 appFw DT_INIT return hook body.
 * Linked at 0x3d13930 with link.ld.
 * Replaces appFw+0x1591ccc: ldp x29, x30, [sp], #16.
 *
 * Run-time policy:
 *   - query a process-global marker and dlopen the starter module once
 *     at the end of appFw DT_INIT;
 *   - restore all caller/system state, replay the original initialization epilogue,
 *     and resume at appFw+0x1591cd0.
 */
.section .text, "ax", %progbits
.extern pilot_dlsym_plt
.extern pilot_dlopen_plt
.extern pilot_resume
.global pilot_mount_hook
.type pilot_mount_hook, %function
pilot_mount_hook:
    sub     sp, sp, #0x300
    str     x19, [sp, #0x2c0]
    str     x20, [sp, #0x2c8]
    str     x21, [sp, #0x2d0]

    stp     x0, x1, [sp, #0x00]
    stp     x2, x3, [sp, #0x10]
    stp     x4, x5, [sp, #0x20]
    stp     x6, x7, [sp, #0x30]
    stp     x8, x9, [sp, #0x40]
    stp     x10, x11, [sp, #0x50]
    stp     x12, x13, [sp, #0x60]
    stp     x14, x15, [sp, #0x70]
    stp     x16, x17, [sp, #0x80]
    stp     x18, x30, [sp, #0x90]

    mrs     x18, nzcv
    str     x18, [sp, #0xa0]
    mrs     x18, fpcr
    str     x18, [sp, #0xa8]
    mrs     x18, fpsr
    str     x18, [sp, #0xb0]

    stp     q0, q1, [sp, #0xc0]
    stp     q2, q3, [sp, #0xe0]
    stp     q4, q5, [sp, #0x100]
    stp     q6, q7, [sp, #0x120]
    stp     q8, q9, [sp, #0x140]
    stp     q10, q11, [sp, #0x160]
    stp     q12, q13, [sp, #0x180]
    stp     q14, q15, [sp, #0x1a0]
    stp     q16, q17, [sp, #0x1c0]
    stp     q18, q19, [sp, #0x1e0]
    stp     q20, q21, [sp, #0x200]
    stp     q22, q23, [sp, #0x220]
    stp     q24, q25, [sp, #0x240]
    stp     q26, q27, [sp, #0x260]
    stp     q28, q29, [sp, #0x280]
    stp     q30, q31, [sp, #0x2a0]

    /* Exclusive creation bounds this boot receipt to one attempt. */
    mov     x0, #-100
    adr     x1, .Ltrace
    mov     x2, #0xc1
    mov     x3, #0600
    mov     x8, #56
    svc     #0
    mov     x19, x0
    mov     x20, x0
    mov     w9, #1
    bl      .Lrecord

    mov     x0, #0
    adr     x1, .Lmarker
    bl      pilot_dlsym_plt
    mov     x20, x0
    mov     w9, #2
    bl      .Lrecord
    cbnz    x20, .Lclose

    mov     x0, #0
    adr     x1, .Ldlerror
    bl      pilot_dlsym_plt
    mov     x21, x0

    adr     x0, .Lpath
    mov     w1, #0x102
    bl      pilot_dlopen_plt
    mov     x20, x0
    mov     w9, #3
    bl      .Lrecord
    cbnz    x20, .Lclose
    cbz     x21, .Lclose
    blr     x21
    cbz     x0, .Lclose
    tbnz    x19, #63, .Lclose
    mov     x1, x0
    mov     x2, #0
.Lerror_length:
    ldrb    w9, [x1, x2]
    cbz     w9, .Lerror_write
    add     x2, x2, #1
    cmp     x2, #192
    b.lo    .Lerror_length
.Lerror_write:
    mov     x0, x19
    mov     x8, #64
    svc     #0
.Lclose:
    tbnz    x19, #63, .Lrestore
    mov     x0, x19
    mov     x8, #57
    svc     #0

.Lrestore:
    ldp     q0, q1, [sp, #0xc0]
    ldp     q2, q3, [sp, #0xe0]
    ldp     q4, q5, [sp, #0x100]
    ldp     q6, q7, [sp, #0x120]
    ldp     q8, q9, [sp, #0x140]
    ldp     q10, q11, [sp, #0x160]
    ldp     q12, q13, [sp, #0x180]
    ldp     q14, q15, [sp, #0x1a0]
    ldp     q16, q17, [sp, #0x1c0]
    ldp     q18, q19, [sp, #0x1e0]
    ldp     q20, q21, [sp, #0x200]
    ldp     q22, q23, [sp, #0x220]
    ldp     q24, q25, [sp, #0x240]
    ldp     q26, q27, [sp, #0x260]
    ldp     q28, q29, [sp, #0x280]
    ldp     q30, q31, [sp, #0x2a0]

    ldr     x18, [sp, #0xb0]
    msr     fpsr, x18
    ldr     x18, [sp, #0xa8]
    msr     fpcr, x18
    ldr     x18, [sp, #0xa0]
    msr     nzcv, x18

    ldp     x18, x30, [sp, #0x90]
    ldp     x16, x17, [sp, #0x80]
    ldp     x14, x15, [sp, #0x70]
    ldp     x12, x13, [sp, #0x60]
    ldp     x10, x11, [sp, #0x50]
    ldp     x8, x9, [sp, #0x40]
    ldp     x6, x7, [sp, #0x30]
    ldp     x4, x5, [sp, #0x20]
    ldp     x2, x3, [sp, #0x10]
    ldp     x0, x1, [sp, #0x00]
    ldr     x19, [sp, #0x2c0]
    ldr     x20, [sp, #0x2c8]
    ldr     x21, [sp, #0x2d0]
    add     sp, sp, #0x300

.Lresume:
    ldp     x29, x30, [sp], #16
    b       pilot_resume

/* PBT1, stage (1=entered/open result, 2=marker, 3=dlopen), value. */
.Lrecord:
    tbnz    x19, #63, .Lrecord_return
    mov     w10, #0x4250
    movk    w10, #0x3154, lsl #16
    str     w10, [sp, #0x2e0]
    str     w9, [sp, #0x2e4]
    str     x20, [sp, #0x2e8]
    mov     x0, x19
    add     x1, sp, #0x2e0
    mov     x2, #16
    mov     x8, #64
    svc     #0
.Lrecord_return:
    ret

    .org    0x2c0
.Lpath:
    .asciz  "/usr/lib/pilot_fx30.so"
    .org    0x2e0
.Lmarker:
    .asciz  "pilot_fx30_v1_marker"
    .org    0x300
.Lcallback:
    .asciz  "pilot_fx30_v1_on_mount"
    .org    0x320
.Ltrace:
    .asciz  "/tmp_wbshd/pilot-fx30-boot.bin"
    .org    0x350
.Ldlerror:
    .asciz  "dlerror"
    .org    0x380
.size pilot_mount_hook, .-pilot_mount_hook
