/*
 * PROJECT:     ReactOS System Libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 fiber context switch
 */

#include <ksarm64.h>

    TEXTAREA

    LEAF_ENTRY BasepSwitchFiberContext
    stp x19, x20, [x0, #CxX19]
    stp x21, x22, [x0, #CxX21]
    stp x23, x24, [x0, #CxX23]
    stp x25, x26, [x0, #CxX25]
    stp x27, x28, [x0, #CxX27]
    stp fp, lr, [x0, #CxFp]
    mov x2, sp
    stp x2, lr, [x0, #CxSp]
    mrs x2, fpcr
    mrs x3, fpsr
    str w2, [x0, #CxFpcr]
    str w3, [x0, #CxFpsr]
    stp q8, q9, [x0, #CxV + 128]
    stp q10, q11, [x0, #CxV + 160]
    stp q12, q13, [x0, #CxV + 192]
    stp q14, q15, [x0, #CxV + 224]

    ldp q8, q9, [x1, #CxV + 128]
    ldp q10, q11, [x1, #CxV + 160]
    ldp q12, q13, [x1, #CxV + 192]
    ldp q14, q15, [x1, #CxV + 224]
    ldr w2, [x1, #CxFpcr]
    ldr w3, [x1, #CxFpsr]
    msr fpcr, x2
    msr fpsr, x3
    ldp x19, x20, [x1, #CxX19]
    ldp x21, x22, [x1, #CxX21]
    ldp x23, x24, [x1, #CxX23]
    ldp x25, x26, [x1, #CxX25]
    ldp x27, x28, [x1, #CxX27]
    ldp fp, lr, [x1, #CxFp]
    ldp x2, x16, [x1, #CxSp]
    mov sp, x2
    /* A new fiber enters BaseThreadStartup with its two arguments. */
    ldp x0, x1, [x1, #CxX0]
    br x16
    LEAF_END BasepSwitchFiberContext
