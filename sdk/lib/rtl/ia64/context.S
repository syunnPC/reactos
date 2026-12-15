/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 call boundary contexts
 */

    .text
    .auto
    .align 16
    .global RtlCaptureContext
    .proc RtlCaptureContext
RtlCaptureContext:
    .prologue
    .save ar.pfs, r33
    alloc r33 = ar.pfs, 1, 4, 0, 0
    .body
    mov r34 = ar.unat
    adds r35 = 2168, r32
    mov r36 = pr
    .irp n,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    st8.spill [r35] = r\n, 8
    .endr

    /* Rotate the spill collection so bit N describes rN. */
    mov r14 = ar.unat
    mov ar.unat = r34
    adds r15 = 2160, r32
    extr.u r15 = r15, 3, 6
    sub r16 = r0, r15
    shr.u r17 = r14, r15
    and r16 = 63, r16
    shl r14 = r14, r16
    or r17 = r17, r14
    extr.u r17 = r17, 1, 31
    shl r17 = r17, 1
    st8 [r35] = r17, 8
    st8 [r35] = r36, 8
    .irp n,0,1,2,3,4,5,6,7
    mov r14 = b\n
    st8 [r35] = r14, 8
    .endr
    st8 [r35] = r34, 8
    mov r14 = ar.lc
    st8 [r35] = r14, 8
    extr.u r14 = r33, 52, 6
    st8 [r35] = r14, 8
    mov r14 = ar.ccv
    st8 [r35] = r14, 16
    st8 [r35] = r33, 8

    /* ar.bsp points past the caller's locals. Skip every RNAT slot. */
    flushrs
    mov r14 = ar.bsp
    extr.u r15 = r33, 7, 7
.Lprev:
    cmp.eq p6, p7 = 0, r15
(p6) br.cond.sptk .Lbase
    adds r14 = -8, r14
    extr.u r16 = r14, 3, 6
    cmp.eq p6, p7 = 63, r16
(p7) adds r15 = -1, r15
    br.sptk .Lprev
.Lbase:
    st8 [r35] = r14, 8
    mov r14 = ar.rsc
    and r15 = 28, r14
    mov ar.rsc = r15
    mov r16 = ar.bspstore
    mov r17 = ar.rnat
    mov ar.rsc = r14
    st8 [r35] = r16, 8
    st8 [r35] = r14, 8
    st8 [r35] = r17, 8
    mov r14 = psr.um
    st8 [r35] = r14, 8
    mov r14 = b0
    st8 [r35] = r14, 8
    extr.u r14 = r33, 0, 38
    dep r14 = -1, r14, 63, 1
    st8 [r35] = r14

    adds r35 = 144, r32
    .irp n,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    stf.spill [r35] = f\n, 16
    .endr
    mov r14 = ar.fpsr
    adds r35 = 2160, r32
    st8 [r35] = r14
    mov r14 = 0x8000b
    st4 [r32] = r14
    mov pr = r36, -1
    mov ar.pfs = r33
    br.ret.sptk.many b0
    .endp RtlCaptureContext

    .align 16
    .global RtlpResumeFrame
    .proc RtlpResumeFrame
RtlpResumeFrame:
    /* r32 = context, r33 = end of locals, r34 = CFM with saved EC. */
    mov r14 = r32
    mov r15 = r33
    mov r16 = r34
    adds r17 = 144, r14
    .irp n,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ldf.fill f\n = [r17], 16
    .endr
    adds r17 = 2160, r14
    ld8 r18 = [r17], 8
    mov ar.fpsr = r18
    ld8 gp = [r17], 24

    /* Reconstitute the collection for ld8.fill at the context's address. */
    adds r18 = 2416, r14
    ld8 r19 = [r18], 8
    adds r20 = 2160, r14
    extr.u r20 = r20, 3, 6
    sub r21 = r0, r20
    and r21 = 63, r21
    shl r22 = r19, r20
    shr.u r19 = r19, r21
    or r19 = r19, r22
    mov ar.unat = r19
    .irp n,4,5,6,7
    ld8.fill r\n = [r17], 8
    .endr
    ld8 r8 = [r17], 32
    ld8 sp = [r17], 8
    ld8 r13 = [r17]
    ld8 r23 = [r18], 16
    .irp n,1,2,3,4,5
    ld8 r19 = [r18], 8
    mov b\n = r19
    .endr
    adds r18 = 2496, r14
    ld8 r19 = [r18], 8
    mov ar.unat = r19
    ld8 r19 = [r18]
    mov ar.lc = r19
    adds r18 = 2584, r14
    ld8 r19 = [r18]
    mov b0 = r19
    alloc r18 = ar.pfs, 0, 0, 0, 0
    flushrs
    mov r18 = ar.rsc
    and r19 = 28, r18
    mov ar.rsc = r19
    mov r20 = ar.bspstore
    mov r21 = ar.rnat
    dep r22 = -1, r15, 3, 6
    cmp.ltu p6, p7 = r22, r20
(p6) ld8 r21 = [r22]
    mov ar.bspstore = r15
    mov ar.rnat = r21
    loadrs
    invala
    mov ar.rsc = r18
    mov ar.pfs = r16
    mov pr = r23, -1
    br.ret.sptk.many b0
    .endp RtlpResumeFrame

    /* Keep the dispatcher and flags in the first two stacked registers
     * until the handler returns, even across a nested exception. */
    .align 16
    .global RtlpExecuteHandler
    .proc RtlpExecuteHandler
RtlpExecuteHandler:
    .prologue 12, r37
    .save ar.pfs, r38
    alloc r38 = ar.pfs, 5, 3, 6, 0
    .save rp, r37
    mov r37 = b0
    mov r39 = gp
    .body
    .personality RtlpHandlerException
    adds r14 = 24, r32
    ld8 r15 = [r36], 8
    mov r40 = r34
    ld8 r41 = [r14], 8
    ld8 r42 = [r14]
    mov r43 = r35
    mov r44 = r32
    ld8 r45 = [r36]
    mov b6 = r15
    mov gp = r45
    br.call.sptk.many b0 = b6
    mov gp = r39
    mov b0 = r37
    mov ar.pfs = r38
    br.ret.sptk.many b0
    .endp RtlpExecuteHandler
