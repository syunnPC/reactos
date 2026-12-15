/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ARM64 firmware and kernel transitions
 */

#include <kxarm64.h>

    TEXTAREA
    IMPORT ExecuteLoaderCleanly
    IMPORT UefiExitBootServices

    LEAF_ENTRY UefiSwitchStack
    mov x1, sp
    mov sp, x0
    mov x0, x1
    b ExecuteLoaderCleanly
    LEAF_END UefiSwitchStack

    NESTED_ENTRY UefiExitOnFirmwareStack
    stp x19, lr, [sp, #-16]!
    mov x19, sp
    mov sp, x0
    bl UefiExitBootServices
    msr daifset, #15
    mov sp, x19
    ldp x19, lr, [sp], #16
    ret
    NESTED_END UefiExitOnFirmwareStack

    /* Clean modified image bytes to the point of unification. */
    LEAF_ENTRY Arm64CleanCode
    mrs x2, ctr_el0
    ubfx x2, x2, #16, #4
    mov x3, #4
    lsl x2, x3, x2
    add x1, x0, x1
LABEL(CleanLine)
    dc cvau, x0
    add x0, x0, x2
    cmp x0, x1
    b.lo CleanLine
    ret
    LEAF_END Arm64CleanCode

    /* x0 = loader block VA, x1 = entry VA, x2 = stack VA, x3 = root PA */
    LEAF_ENTRY Arm64EnterKernel
    msr daifset, #15
    dsb sy
    ic iallu
    dsb sy
    isb

    /* 48-bit VAs, 4 KB granules, inner-shareable WBWA walks. */
    mrs x4, id_aa64mmfr0_el1
    and x4, x4, #15
    mov x5, #5
    cmp x4, x5
    csel x4, x4, x5, lo
    mov x5, #0x3510
    movk x5, #0xb510, lsl #16
    orr x5, x5, x4, lsl #32
    /* MAIR slots 0 = WB, 1 = NC, 3 = Device-nGnRnE. */
    mov x6, #0x44ff
    /* SCTLR_EL1 RES1, I, SA, C, M. */
    mov x7, #0x180d
    movk x7, #0x30d0, lsl #16
    mrs x8, CurrentEL
    cmp x8, #8
    b.ne FromEl1

    /* Establish a non-virtualized AArch64 EL1. */
    mov x9, #0x80000000
    msr hcr_el2, x9
    isb
    mrs x9, midr_el1
    msr vpidr_el2, x9
    mrs x9, mpidr_el1
    msr vmpidr_el2, x9
    mov x9, #0x33ff
    msr cptr_el2, x9
    mov x9, #3
    msr cnthctl_el2, x9
    msr cntvoff_el2, xzr
    /* Allow EL1 to use the GIC system register interface when present. */
    mrs x9, id_aa64pfr0_el1
    ubfx x9, x9, #24, #4
    cbz x9, SetEl1Stack
    mrs x9, icc_sre_el2
    orr x9, x9, #8
    orr x9, x9, #1
    msr icc_sre_el2, x9
    isb
LABEL(SetEl1Stack)
    msr sp_el1, x2
    msr elr_el2, x1
    mov x9, #0x3c5
    msr spsr_el2, x9
    b SetTranslation

LABEL(FromEl1)
    /* UEFI maps this code at its physical address. No stack accesses
     * are allowed until translation has been re-enabled. */
    mrs x9, sctlr_el1
    bic x9, x9, #1
    msr sctlr_el1, x9
    isb
    msr spsel, #1
    mov sp, x2

LABEL(SetTranslation)
    mov x9, #0x300000
    msr cpacr_el1, x9
    msr mair_el1, x6
    msr tcr_el1, x5
    msr ttbr0_el1, x3
    msr ttbr1_el1, x3
    isb
    tlbi vmalle1
    dsb sy
    isb
    msr sctlr_el1, x7
    isb
    mov x29, xzr
    mov x30, xzr
    cmp x8, #8
    b.eq ReturnToEl1
    br x1
LABEL(ReturnToEl1)
    eret
    LEAF_END Arm64EnterKernel

    END
