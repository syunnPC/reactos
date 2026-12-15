/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Call a service through its IA-64 procedure descriptor
 */

    .text
    .align 16
    .global KiIa64InvokeService
    .proc KiIa64InvokeService
KiIa64InvokeService:
    .prologue
    .save ar.pfs, r35
    alloc loc0 = ar.pfs, 3, 3, 8, 0
    .save rp, r36
    mov loc1 = b0
    mov loc2 = gp
    /* A byte count in the SSPT permits 31 arguments, eight in registers. */
    .fframe 208
    add sp = -208, sp
    ;;
    .body
    ld8 r14 = [in0], 8
    add r15 = 16, sp
    ;;
    ld8 gp = [in0]
    mov b6 = r14
    .irp reg, 0, 1, 2, 3, 4, 5, 6, 7
    ld8 out\reg = [in1], 8
    ;;
    .endr
    cmp.geu p6, p0 = 8, in2
    ;;
(p6) br.cond.sptk .Lcall
.Lcopy:
    ld8 r14 = [in1], 8
    add in2 = -1, in2
    ;;
    cmp.ltu p6, p0 = 8, in2
    st8 [r15] = r14, 8
(p6) br.cond.sptk .Lcopy
    ;;
.Lcall:
    br.call.sptk.many b0 = b6
    ;;
    mov gp = loc2
    mov b0 = loc1
    mov ar.pfs = loc0
    .restore sp
    add sp = 208, sp
    br.ret.sptk.many b0
    .endp KiIa64InvokeService
