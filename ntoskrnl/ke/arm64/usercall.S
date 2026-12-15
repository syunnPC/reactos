/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 callback and expanded kernel stack transitions
 */

#include <ksarm64.h>

.text
.global KiCallUserMode
KiCallUserMode:
    sub sp, sp, #208
    stp x29, x30, [sp]
    stp x0, x1, [sp, #40]
    stp x19, x20, [sp, #64]
    stp x21, x22, [sp, #80]
    stp x23, x24, [sp, #96]
    stp x25, x26, [sp, #112]
    stp x27, x28, [sp, #128]
    stp d8, d9, [sp, #144]
    stp d10, d11, [sp, #160]
    stp d12, d13, [sp, #176]
    stp d14, d15, [sp, #192]
    mov x29, sp
    mov x0, sp
    sub sp, sp, #(Arm64TrapLength + Arm64ExceptionLength)
    bl KiArm64StartCallback
    mov w1, w0
    mov x0, x29

.global KiArm64CallbackReturn
KiArm64CallbackReturn:
    mov sp, x0
    mov w0, w1
    ldp x29, x30, [sp]
    ldp x19, x20, [sp, #64]
    ldp x21, x22, [sp, #80]
    ldp x23, x24, [sp, #96]
    ldp x25, x26, [sp, #112]
    ldp x27, x28, [sp, #128]
    ldp d8, d9, [sp, #144]
    ldp d10, d11, [sp, #160]
    ldp d12, d13, [sp, #176]
    ldp d14, d15, [sp, #192]
    add sp, sp, #208
    msr daifclr, #2
    ret

.global KeSwitchKernelStack
KeSwitchKernelStack:
    mrs x3, daif
    msr daifset, #2
    stp x29, x30, [sp, #-32]!
    stp x0, x3, [sp, #16]
    mov x2, sp
    bl KiArm64MoveStack
    ldp x2, x3, [sp, #16]
    sub x2, x2, x0
    add sp, sp, x2
    ldp x29, x30, [sp], #32
    msr daif, x3
    ret
