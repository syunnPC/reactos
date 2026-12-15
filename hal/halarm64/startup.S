/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PSCI calls and physical entry for secondary processors
 */

.text
.global HalpPsciCall
HalpPsciCall:
    cbz w4, 1f
    hvc #0
    ret
1:
    smc #0
    ret

/* Keep the MMU-off path within one physically contiguous page. */
.balign 256
.global HalpApStartup
HalpApStartup:
    msr daifset, #15
    msr spsel, #1
    mrs x9, CurrentEL
    cmp x9, #8
    b.ne 1f

    mov x10, #0x80000000
    msr hcr_el2, x10
    isb
    mrs x10, midr_el1
    msr vpidr_el2, x10
    mrs x10, mpidr_el1
    msr vmpidr_el2, x10
    mov x10, #0x33ff
    msr cptr_el2, x10
    mov x10, #3
    msr cnthctl_el2, x10
    msr cntvoff_el2, xzr
    mrs x10, id_aa64pfr0_el1
    ubfx x10, x10, #24, #4
    cbz x10, 1f
    mrs x10, icc_sre_el2
    orr x10, x10, #8
    orr x10, x10, #1
    msr icc_sre_el2, x10
    isb
1:
    ldp x1, x2, [x0]
    ldp x3, x4, [x0, #16]
    ldp x5, x6, [x0, #32]
    ldp x7, x0, [x0, #48]
    msr ttbr0_el1, x1
    msr ttbr1_el1, x2
    msr tcr_el1, x3
    msr mair_el1, x4
    isb
    tlbi vmalle1
    ic iallu
    dsb sy
    isb
    msr sctlr_el1, x5
    isb
    cmp x9, #8
    b.ne 2f
    msr elr_el2, x6
    mov x10, #0x3c5
    msr spsr_el2, x10
    eret
2:
    br x6

.global HalpApVirtual
HalpApVirtual:
    msr ttbr0_el1, x2
    isb
    tlbi vmalle1
    dsb sy
    isb
    br x7
