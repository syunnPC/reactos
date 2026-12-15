/* SPDX-License-Identifier: GPL-2.0-or-later */

    .text
    .align 16
    .proc .Lresolve
.Lresolve:
    .prologue
    .save ar.pfs, r40
    alloc loc0 = ar.pfs, 8, 3, 2, 0
    .save rp, r41
    mov loc1 = b0
    mov loc2 = r8
    .fframe 144
    adds sp = -144, sp
    .body
    mov out0 = r14
    mov out1 = r15
    adds r16 = 16, sp
    .irp reg, 8, 9, 10, 11, 12, 13, 14, 15
    stf.spill [r16] = f\reg, 16
    .endr
    br.call.sptk.many b0 = __delayLoadHelper2
    adds r16 = 16, sp
    .irp reg, 8, 9, 10, 11, 12, 13, 14, 15
    ldf.fill f\reg = [r16], 16
    .endr

    /* Tail-call the plabel with the original arguments and result buffer. */
    ld8 r14 = [r8], 8
    ld8 gp = [r8]
    mov b6 = r14
    mov r8 = loc2
    mov b0 = loc1
    mov ar.pfs = loc0
    .restore sp
    adds sp = 144, sp
    alloc r14 = ar.pfs, 0, 0, 8, 0
    br.sptk.many b6
    .endp .Lresolve
