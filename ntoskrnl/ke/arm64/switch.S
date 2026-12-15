/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 kernel stack switch
 */

.text

/* x0 and x1 point to the outgoing and incoming KTHREAD.KernelStack.
 * Return the outgoing thread in x0 on the incoming stack. */
.global KiArm64SwitchStack
KiArm64SwitchStack:
    sub sp, sp, #176
    mrs x3, tpidr_el0
    str x3, [sp]
    mrs x4, fpcr
    mrs x5, fpsr
    stp w4, w5, [sp, #8]
    stp d8, d9, [sp, #16]
    stp d10, d11, [sp, #32]
    stp d12, d13, [sp, #48]
    stp d14, d15, [sp, #64]
    stp x19, x20, [sp, #80]
    stp x21, x22, [sp, #96]
    stp x23, x24, [sp, #112]
    stp x25, x26, [sp, #128]
    stp x27, x28, [sp, #144]
    stp x29, x30, [sp, #160]
    mov x3, sp
    str x3, [x0]
    ldr x3, [x1]
    mov sp, x3
    mov x0, x2
    ldr x3, [sp]
    msr tpidr_el0, x3
    ldp w4, w5, [sp, #8]
    msr fpcr, x4
    msr fpsr, x5
    ldp d8, d9, [sp, #16]
    ldp d10, d11, [sp, #32]
    ldp d12, d13, [sp, #48]
    ldp d14, d15, [sp, #64]
    ldp x19, x20, [sp, #80]
    ldp x21, x22, [sp, #96]
    ldp x23, x24, [sp, #112]
    ldp x25, x26, [sp, #128]
    ldp x27, x28, [sp, #144]
    ldp x29, x30, [sp, #160]
    add sp, sp, #176
    ret
