/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Invoke EFI on a private stack and preserve the kernel PCR
 */

.text
.global HalpInvokeFirmware
HalpInvokeFirmware:
    stp x18, x30, [sp, #-16]!
    stp x19, x20, [sp, #-16]!
    mov x19, sp
    mov sp, x1
    mov x8, x0
    mov x0, x2
    mov x1, x3
    mov x2, x4
    mov x3, x5
    mov x4, x6
    blr x8
    mov sp, x19
    ldp x19, x20, [sp], #16
    ldp x18, x30, [sp], #16
    ret
