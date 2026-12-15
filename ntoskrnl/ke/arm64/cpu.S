/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 translation and cache maintenance
 */

.text

.global KeArm64FlushTbEntry
KeArm64FlushTbEntry:
    ubfx x0, x0, #12, #44
    dsb ishst
    tlbi vaae1is, x0
    dsb ish
    isb
    ret

.global KeArm64FlushTbAll
KeArm64FlushTbAll:
    dsb ishst
    tlbi vmalle1is
    dsb ish
    isb
    ret

.global KiArm64SwitchAddressSpace
KiArm64SwitchAddressSpace:
    dsb ish
    msr ttbr0_el1, x0
    msr ttbr1_el1, x0
    isb
    /* All processes use ASID zero. Invalidate local translations on reuse. */
.global KeFlushCurrentTb
KeFlushCurrentTb:
    dsb nshst
    tlbi vmalle1
    dsb nsh
    isb
    ret

/* CTR_EL0 gives the log2 of the number of words in a cache line. */
.macro sweep operation, field
    ubfx x3, x2, #\field, #4
    mov x4, #4
    lsl x4, x4, x3
    sub x3, x4, #1
    bic x5, x0, x3
1:
    \operation, x5
    adds x5, x5, x4
    b.cs 2f
    cmp x5, x1
    b.ls 1b
2:
    dsb ish
.endm

.global KeArm64SweepDcacheRange
KeArm64SweepDcacheRange:
    cbz x1, 3f
    sub x1, x1, #1
    add x1, x0, x1
    mrs x2, ctr_el0
    sweep "dc civac", 16
3:
    ret

.global KeArm64SweepIcacheRange
KeArm64SweepIcacheRange:
    cbz x1, 3f
    sub x1, x1, #1
    add x1, x0, x1
    mrs x2, ctr_el0
    sweep "dc cvau", 16
    sweep "ic ivau", 0
    isb
3:
    ret

.global KeArm64WaitForInterrupt
KeArm64WaitForInterrupt:
    dsb sy
    wfi
    ret
