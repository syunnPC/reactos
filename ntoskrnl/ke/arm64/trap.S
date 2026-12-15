/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 exception vectors and return
 */

#include <ksarm64.h>

.text
.global KiArm64InitializeTraps
KiArm64InitializeTraps:
    adr x0, KiArm64Vectors
    msr vbar_el1, x0
    isb
    ret

.macro vector kind
    .balign 128
    sub sp, sp, #Arm64TrapLength
    stp x0, x1, [sp, #TrX0]
    mov w0, #\kind
    b KiArm64SaveTrap
.endm

.balign 2048
.global KiArm64Vectors
KiArm64Vectors:
    .rept 4
    vector 0
    vector 1
    vector 2
    vector 3
    .endr
    .balign 128

KiArm64SaveTrap:
    stp x2, x3, [sp, #(TrX0 + 16)]
    stp x4, x5, [sp, #(TrX0 + 32)]
    stp x6, x7, [sp, #(TrX0 + 48)]
    stp x8, x9, [sp, #(TrX0 + 64)]
    stp x10, x11, [sp, #(TrX0 + 80)]
    stp x12, x13, [sp, #(TrX0 + 96)]
    stp x14, x15, [sp, #(TrX0 + 112)]
    stp x16, x17, [sp, #(TrX0 + 128)]
    stp x18, x30, [sp, #TrX18]
    mrs x18, tpidr_el1
    mrs x3, elr_el1
    stp x29, x3, [sp, #TrFp]
    mrs x3, spsr_el1
    mrs x4, esr_el1
    stp w3, w4, [sp, #TrSpsr]
    mrs x4, far_el1
    str x4, [sp, #TrFaultAddress]
    mrs x4, sp_el0
    add x5, sp, #Arm64TrapLength
    tst x3, #1
    csel x4, x5, x4, ne
    str x4, [sp, #TrSp]
    mov x1, sp
    sub sp, sp, #Arm64ExceptionLength
    mov x2, sp
    str x1, [sp]
    mrs x3, fpcr
    mrs x4, fpsr
    stp w3, w4, [sp, #ExFpcr]
    msr fpcr, xzr
    msr fpsr, xzr
    add x3, sp, #ExV
    str x3, [x1, #TrVfpState]
    stp q0, q1, [x3, #0]
    stp q2, q3, [x3, #32]
    stp q4, q5, [x3, #64]
    stp q6, q7, [x3, #96]
    stp q8, q9, [x3, #128]
    stp q10, q11, [x3, #160]
    stp q12, q13, [x3, #192]
    stp q14, q15, [x3, #224]
    stp q16, q17, [x3, #256]
    stp q18, q19, [x3, #288]
    stp q20, q21, [x3, #320]
    stp q22, q23, [x3, #352]
    stp q24, q25, [x3, #384]
    stp q26, q27, [x3, #416]
    stp q28, q29, [x3, #448]
    stp q30, q31, [x3, #480]
    add x3, sp, #ExX19
    stp x19, x20, [x3]
    stp x21, x22, [x3, #16]
    stp x23, x24, [x3, #32]
    stp x25, x26, [x3, #48]
    stp x27, x28, [x3, #64]
    stp x29, x30, [x3, #80]
    add x29, x3, #80
.seh_proc KiArm64DispatchTrapFrame
KiArm64DispatchTrapFrame:
    .seh_trap_frame
    clrex
    .seh_stackalloc Arm64ExceptionLength
    .seh_endprologue
    bl KiArm64TrapDispatch
    tbz w0, #0, 1f
    /* End the kernel frame chain before switching stacks. The saved
     * user frame pointer must not be followed by KiArm64MoveStack. */
    mov x29, xzr
    bl PsConvertToGuiThread
    b KiArm64ResumeGuiService
1:
    add x0, sp, #Arm64ExceptionLength
    mov x1, sp
    b KiArm64RestoreTrap
.seh_endproc

.global KiArm64RestoreTrap
KiArm64RestoreTrap:
    msr daifset, #0xf
    ldp w3, w4, [x1, #ExFpcr]
    msr fpcr, x3
    msr fpsr, x4
    add x3, x1, #ExV
    ldp q0, q1, [x3, #0]
    ldp q2, q3, [x3, #32]
    ldp q4, q5, [x3, #64]
    ldp q6, q7, [x3, #96]
    ldp q8, q9, [x3, #128]
    ldp q10, q11, [x3, #160]
    ldp q12, q13, [x3, #192]
    ldp q14, q15, [x3, #224]
    ldp q16, q17, [x3, #256]
    ldp q18, q19, [x3, #288]
    ldp q20, q21, [x3, #320]
    ldp q22, q23, [x3, #352]
    ldp q24, q25, [x3, #384]
    ldp q26, q27, [x3, #416]
    ldp q28, q29, [x3, #448]
    ldp q30, q31, [x3, #480]
    add x3, x1, #ExX19
    ldp x19, x20, [x3]
    ldp x21, x22, [x3, #16]
    ldp x23, x24, [x3, #32]
    ldp x25, x26, [x3, #48]
    ldp x27, x28, [x3, #64]

    mov sp, x0
    ldp x29, x3, [sp, #TrFp]
    msr elr_el1, x3
    ldr w3, [sp, #TrSpsr]
    msr spsr_el1, x3
    mov x17, sp
    ldr x16, [sp, #TrSp]
    ldp x18, x30, [sp, #TrX18]
    tbnz x3, #0, 1f
    msr sp_el0, x16
    add x16, sp, #Arm64TrapLength
    b 2f
1:
    /* A suspended kernel thread can resume on another processor. */
    mrs x18, tpidr_el1
2:
    ldp x14, x15, [sp, #(TrX0 + 112)]
    ldp x12, x13, [sp, #(TrX0 + 96)]
    ldp x10, x11, [sp, #(TrX0 + 80)]
    ldp x8, x9, [sp, #(TrX0 + 64)]
    ldp x6, x7, [sp, #(TrX0 + 48)]
    ldp x4, x5, [sp, #(TrX0 + 32)]
    ldp x2, x3, [sp, #(TrX0 + 16)]
    ldp x0, x1, [sp, #TrX0]
    /* NtContinue can select a different EL1 stack. */
    mov sp, x16
    ldp x16, x17, [x17, #(TrX0 + 128)]
    eret

/* x0 = service address, x1 = captured argument array, w2 = stack bytes */
.global KiArm64InvokeService
.seh_proc KiArm64InvokeService
KiArm64InvokeService:
    stp x29, x30, [sp, #-16]!
    .seh_save_fplr_x 16
    mov x29, sp
    .seh_set_fp
    .seh_endprologue
    mov x16, x0
    mov x17, x1
    cbz w2, 2f
    add w3, w2, #15
    and w3, w3, #-16
    sub sp, sp, x3
    add x4, x17, #64
1:
    sub w2, w2, #8
    ldr x5, [x4, x2]
    str x5, [sp, x2]
    cbnz w2, 1b
2:
    ldp x0, x1, [x17]
    ldp x2, x3, [x17, #16]
    ldp x4, x5, [x17, #32]
    ldp x6, x7, [x17, #48]
    blr x16
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
.seh_endproc
