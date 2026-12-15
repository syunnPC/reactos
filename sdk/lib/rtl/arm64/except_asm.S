/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 context and exception handler transitions
 */

#include <ksarm64.h>

    TEXTAREA

    LEAF_ENTRY RtlCaptureContext
    stp xzr, x1, [x0, #CxX0]
    stp x2, x3, [x0, #CxX2]
    stp x4, x5, [x0, #CxX4]
    stp x6, x7, [x0, #CxX6]
    stp x8, x9, [x0, #CxX8]
    stp x10, x11, [x0, #CxX10]
    stp x12, x13, [x0, #CxX12]
    stp x14, x15, [x0, #CxX14]
    stp x16, x17, [x0, #CxX16]
    stp x18, x19, [x0, #CxX18]
    stp x20, x21, [x0, #CxX20]
    stp x22, x23, [x0, #CxX22]
    stp x24, x25, [x0, #CxX24]
    stp x26, x27, [x0, #CxX26]
    stp x28, x29, [x0, #CxX28]
    mov x1, sp
    stp xzr, x1, [x0, #CxLr]
    str x30, [x0, #CxPc]
    mov w1, #(CONTEXT_FULL & 0xffff)
    movk w1, #(CONTEXT_FULL >> 16), lsl #16
    mrs x2, nzcv
    /* Only the kernel mapping can read the privileged PSTATE fields. */
    adr x3, RtlCaptureContext
    tbz x3, #63, 1f
    mrs x3, daif
    orr x2, x2, x3
    mrs x3, CurrentEL
    orr x2, x2, x3
    mrs x3, SPSel
    orr x2, x2, x3
1:
    stp w1, w2, [x0, #CxContextFlags]
    mrs x1, fpcr
    mrs x2, fpsr
    str w1, [x0, #CxFpcr]
    str w2, [x0, #CxFpsr]
    stp q0, q1, [x0, #CxV + 0]
    stp q2, q3, [x0, #CxV + 32]
    stp q4, q5, [x0, #CxV + 64]
    stp q6, q7, [x0, #CxV + 96]
    stp q8, q9, [x0, #CxV + 128]
    stp q10, q11, [x0, #CxV + 160]
    stp q12, q13, [x0, #CxV + 192]
    stp q14, q15, [x0, #CxV + 224]
    stp q16, q17, [x0, #CxV + 256]
    stp q18, q19, [x0, #CxV + 288]
    stp q20, q21, [x0, #CxV + 320]
    stp q22, q23, [x0, #CxV + 352]
    stp q24, q25, [x0, #CxV + 384]
    stp q26, q27, [x0, #CxV + 416]
    stp q28, q29, [x0, #CxV + 448]
    stp q30, q31, [x0, #CxV + 480]
    ret
    LEAF_END RtlCaptureContext

    LEAF_ENTRY RtlpRestoreContext
    ldr w1, [x0, #CxCpsr]
    msr nzcv, x1
    ldr w1, [x0, #CxFpcr]
    ldr w2, [x0, #CxFpsr]
    msr fpcr, x1
    msr fpsr, x2
    ldp q0, q1, [x0, #CxV + 0]
    ldp q2, q3, [x0, #CxV + 32]
    ldp q4, q5, [x0, #CxV + 64]
    ldp q6, q7, [x0, #CxV + 96]
    ldp q8, q9, [x0, #CxV + 128]
    ldp q10, q11, [x0, #CxV + 160]
    ldp q12, q13, [x0, #CxV + 192]
    ldp q14, q15, [x0, #CxV + 224]
    ldp q16, q17, [x0, #CxV + 256]
    ldp q18, q19, [x0, #CxV + 288]
    ldp q20, q21, [x0, #CxV + 320]
    ldp q22, q23, [x0, #CxV + 352]
    ldp q24, q25, [x0, #CxV + 384]
    ldp q26, q27, [x0, #CxV + 416]
    ldp q28, q29, [x0, #CxV + 448]
    ldp q30, q31, [x0, #CxV + 480]
    ldp x2, x3, [x0, #CxX2]
    ldp x4, x5, [x0, #CxX4]
    ldp x6, x7, [x0, #CxX6]
    ldp x8, x9, [x0, #CxX8]
    ldp x10, x11, [x0, #CxX10]
    ldp x12, x13, [x0, #CxX12]
    ldp x14, x15, [x0, #CxX14]
    /* Keep the current TEB or PCR in x18. IP0 holds the branch target. */
    ldr x17, [x0, #CxX17]
    ldp x19, x20, [x0, #CxX19]
    ldp x21, x22, [x0, #CxX21]
    ldp x23, x24, [x0, #CxX23]
    ldp x25, x26, [x0, #CxX25]
    ldp x27, x28, [x0, #CxX27]
    ldp x29, x30, [x0, #CxFp]
    ldp x1, x16, [x0, #CxSp]
    mov sp, x1
    ldp x0, x1, [x0, #CxX0]
    br x16
    LEAF_END RtlpRestoreContext

    LEAF_ENTRY RtlpStripPac
    mov x1, x30
    mov x30, x0
    xpaclri
    mov x0, x30
    ret x1
    LEAF_END RtlpStripPac

    NESTED_ENTRY RtlRaiseException
    .seh_proc RtlRaiseException
    sub sp, sp, #CONTEXT_FRAME_LENGTH + 16
    .seh_stackalloc CONTEXT_FRAME_LENGTH + 16
    stp x0, x30, [sp]
    .seh_save_reg x30, 8
    .seh_endprologue
    add x0, sp, #16
    bl RtlCaptureContext
    mov x1, x0
    ldp x0, x2, [sp]
    add x3, sp, #CONTEXT_FRAME_LENGTH + 16
    str x0, [x1, #CxX0]
    stp x2, x3, [x1, #CxLr]
    str x2, [x1, #CxPc]
    str x2, [x0, #ErExceptionAddress]
    bl RtlpRaiseException
    .seh_endproc
    NESTED_END RtlRaiseException

    NESTED_ENTRY RtlpExecuteHandler
    .seh_proc RtlpExecuteHandler
    stp x29, x30, [sp, #-32]!
    .seh_save_fplr_x 32
    .seh_endprologue
    ldr w8, [x0, #ErExceptionFlags]
    stp x3, x8, [sp, #16]
    ldr x8, [x3, #DcLanguageHandler]
    blr x8
    .seh_startepilogue
    ldp x29, x30, [sp], #32
    .seh_save_fplr_x 32
    .seh_endepilogue
    ret
    .seh_handler RtlpHandlerException, @except, @unwind
    .seh_handlerdata
    .long 0
    .text
    .seh_endproc
    NESTED_END RtlpExecuteHandler

    /* Filters and termination handlers run with their parent's registers. */
    NESTED_ENTRY RtlpCallFilter
    .seh_proc RtlpCallFilter
    stp x29, x30, [sp, #-160]!
    .seh_save_fplr_x 160
    stp x19, x20, [sp, #16]
    .seh_save_regp x19, 16
    stp x21, x22, [sp, #32]
    .seh_save_regp x21, 32
    stp x23, x24, [sp, #48]
    .seh_save_regp x23, 48
    stp x25, x26, [sp, #64]
    .seh_save_regp x25, 64
    stp x27, x28, [sp, #80]
    .seh_save_regp x27, 80
    stp d8, d9, [sp, #96]
    .seh_save_fregp d8, 96
    stp d10, d11, [sp, #112]
    .seh_save_fregp d10, 112
    stp d12, d13, [sp, #128]
    .seh_save_fregp d12, 128
    stp d14, d15, [sp, #144]
    .seh_save_fregp d14, 144
    .seh_endprologue
    ldp x19, x20, [x1, #0]
    ldp x21, x22, [x1, #16]
    ldp x23, x24, [x1, #32]
    ldp x25, x26, [x1, #48]
    ldp x27, x28, [x1, #64]
    ldp d8, d9, [x1, #88]
    ldp d10, d11, [x1, #104]
    ldp d12, d13, [x1, #120]
    ldp d14, d15, [x1, #136]
    ldr x29, [x1, #80]
    mov x1, x29
    blr x2
    .seh_startepilogue
    ldp d14, d15, [sp, #144]
    .seh_save_fregp d14, 144
    ldp d12, d13, [sp, #128]
    .seh_save_fregp d12, 128
    ldp d10, d11, [sp, #112]
    .seh_save_fregp d10, 112
    ldp d8, d9, [sp, #96]
    .seh_save_fregp d8, 96
    ldp x27, x28, [sp, #80]
    .seh_save_regp x27, 80
    ldp x25, x26, [sp, #64]
    .seh_save_regp x25, 64
    ldp x23, x24, [sp, #48]
    .seh_save_regp x23, 48
    ldp x21, x22, [sp, #32]
    .seh_save_regp x21, 32
    ldp x19, x20, [sp, #16]
    .seh_save_regp x19, 16
    ldp x29, x30, [sp], #160
    .seh_save_fplr_x 160
    .seh_endepilogue
    ret
    .seh_endproc
    NESTED_END RtlpCallFilter

    /* Expose the target context if the consolidation callback unwinds. */
    NESTED_ENTRY RtlpCallConsolidate
    .seh_proc RtlpCallConsolidate
    stp x29, x30, [sp, #-16]!
    .seh_save_fplr_x 16
    sub sp, sp, #CONTEXT_FRAME_LENGTH
    .seh_stackalloc CONTEXT_FRAME_LENGTH
    .seh_endprologue
    mov x3, sp
    mov x4, #CONTEXT_FRAME_LENGTH
LABEL(CopyContext)
    ldp x5, x6, [x1], #16
    stp x5, x6, [x3], #16
    subs x4, x4, #16
    b.ne CopyContext
    .seh_endproc
    NESTED_END RtlpCallConsolidate

    NESTED_ENTRY RtlpConsolidateCallback
    .seh_proc RtlpConsolidateCallback
    .seh_context
    .seh_endprologue
    blr x2
    add sp, sp, #CONTEXT_FRAME_LENGTH
    ldp x29, x30, [sp], #16
    ret
    .seh_endproc
    NESTED_END RtlpConsolidateCallback

    END
