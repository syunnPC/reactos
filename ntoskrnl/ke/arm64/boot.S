/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     EL1 kernel entry
 */

#include <ksarm64.h>

.section INIT, "xr"
.p2align 2
.global KiSystemStartup
KiSystemStartup:
    msr daifset, #0xf
    msr spsel, #1
    ldr x1, [x0, #Arm64KernelStack]
    mov sp, x1
    mrs x1, cpacr_el1
    orr x1, x1, #(3 << 20)
    msr cpacr_el1, x1
    isb
    msr fpcr, xzr
    msr fpsr, xzr

    adrp x1, KeNumberProcessors
    ldrb w1, [x1, :lo12:KeNumberProcessors]
    cbnz w1, 1f
    adrp x18, KiInitialPcr
    add x18, x18, :lo12:KiInitialPcr
    adrp x2, KiBootStack
    add x2, x2, :lo12:KiBootStack
    ldr x2, [x2]
    str x2, [x0, #Arm64KernelStack]
    mov sp, x2
    b 2f
1:
    ldr x18, [x0, #LpbPrcb]
    sub x18, x18, #Arm64Prcb
2:
    msr tpidr_el1, x18
    mov x29, xzr
    mov x30, xzr
    b KiArm64StartProcessor

.text
.global KiRetireDpcListInDpcStack
KiRetireDpcListInDpcStack:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov sp, x1
    bl KiRetireDpcList
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
