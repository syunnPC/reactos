/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 interruption vectors and software translation cache refill
 */

    .text
    .align 8192
    .global KiIa64VectorTable
KiIa64VectorTable:
.Livt:
    .macro vector offset, target=.Linterrupt
    .org .Livt + \offset
    mov r16 = \offset
    br.sptk.many \target
    .endm

    vector 0
    vector 0x0400, .Lmiss
    vector 0x0800, .Lmiss
    vector 0x0c00, .Lmiss
    vector 0x1000, .Lmiss
    vector 0x1400
    vector 0x1800
    vector 0x1c00
    vector 0x2000
    vector 0x2400
    vector 0x2800
    vector 0x2c00
    vector 0x3000

    /* Only bank zero and predicates are available before cover. The walker
     * reads physical PTEs, so its own loads cannot recursively miss. */
    .align 32
.Lmiss:
    mov r31 = pr
    mov r17 = cr.ifa
    mov r18 = ar.k6
    movl r19 = 0x0003ffffffffe000
    ;;
    extr.u r20 = r17, 50, 11
    extr.u r21 = r17, 61, 3
    extr.u r22 = r17, 43, 7
    ;;
    cmp.ne p6, p0 = r0, r20
    cmp.eq p7, p0 = 5, r21
    cmp.eq p8, p0 = 6, r21
    dep r22 = r21, r22, 7, 3
    ;;
(p6) br.cond.spnt .Lfault
(p7) br.cond.sptk .Luncached
(p8) br.cond.sptk .Lcached
    ;;
    rsm psr.dt
    ;;
    srlz.d
    ;;

    .macro walk shift
    shladd r23 = r22, 3, r18
    ;;
    ld8.acq r24 = [r23]
    extr.u r22 = r17, \shift, 10
    ;;
    tbit.z p6, p0 = r24, 0
    and r18 = r24, r19
    ;;
(p6) br.cond.spnt .Linvalid
    .endm
    walk 33
    walk 23
    walk 13
    shladd r23 = r22, 3, r18
    ;;
    ld8.acq r24 = [r23]
    ;;
    tbit.z p6, p0 = r24, 0
    ssm psr.dt
    ;;
    srlz.d
    ;;
(p6) br.cond.spnt .Lfault
    br.sptk .Linsert

.Luncached:
    and r24 = r17, r19
    ;;
    add r24 = 0x471, r24
    br.sptk .Linsert
.Lcached:
    and r24 = r17, r19
    ;;
    add r24 = 0x461, r24
    ;;
.Linsert:
    mov r25 = 13 << 2
    tbit.nz p6, p7 = r16, 10
    ;;
    mov cr.itir = r25
    ;;
(p6) itc.i r24
(p7) itc.d r24
    ;;
    mov pr = r31, -1
    rfi
    ;;
.Linvalid:
    ssm psr.dt
    ;;
    srlz.d
    ;;
.Lfault:
    mov pr = r31, -1
    ;;
    br.sptk .Linterrupt

    /* The IVT and scratch mappings are pinned. Stage the state here until
     * psr.ic can be set and ordinary kernel stack accesses can miss. */
    .org .Livt + 0x3800
.Linterrupt:
    mov r31 = pr
    mov r30 = cr.ipsr
    mov r29 = ar.unat
    movl r28 = 0x8000000000008000
    ;;
    cover
    ;;
    add r27 = 416, r28
    add r26 = 24, r28
    ;;
    add r25 = 240, r27
    ;;
    .irp reg, 1, 2, 3
    st8.spill [r25] = r\reg, 8
    ;;
    .endr
    .irp reg, 4, 5, 6, 7
    st8.spill [r26] = r\reg, 8
    ;;
    .endr
    st8 [r25] = r29, 8
    mov r24 = ar.ccv
    ;;
    st8 [r25] = r24, 8
    mov r24 = ar.csd
    ;;
    st8 [r25] = r24, 8
    ;;
    st8 [r25] = r31, 8
    ;;
    .irp reg, 8, 9, 10, 11, 12, 13, 14, 15
    st8.spill [r25] = r\reg, 8
    ;;
    .endr

    .macro save reg
    mov r24 = \reg
    ;;
    st8 [r25] = r24, 8
    ;;
    .endm

    add r25 = 496, r27
    ;;
    save b0
    save b6
    save b7
    save ar.rsc
    save ar.bsp
    add r25 = 16, r25
    ;;
    save ar.pfs
    st8 [r25] = r30, 8
    ;;
    save cr.iip
    save cr.ifs
    save ar.fpsr
    save cr.isr
    save cr.ifa
    save cr.iipa
    save cr.iim
    save cr.iha
    mov r25 = r28
    ;;
    save ar.ec
    save ar.lc
    add r25 = 56, r28
    ;;
    .irp reg, 1, 2, 3, 4, 5
    save b\reg
    .endr

    extr.u r23 = r30, 32, 2
    mov r3 = r16
    add r2 = 360, r27
    ;;
    cmp.ne p6, p0 = r0, r23
    ;;
(p6) mov sp = ar.k3
    ;;
    bsw.1
    ;;
    .irp reg, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    st8.spill [r2] = r\reg, 8
    ;;
    .endr

    /* The UNAT index is the spill address modulo 512, in eight-byte
     * units. Normalize it to the register number in each NT frame. */
    mov r16 = ar.unat
    movl r17 = 0x8000000000008000
    ;;
    shr.u r18 = r16, 17
    shl r19 = r16, 1
    add r20 = 16, r17
    ;;
    dep r18 = r0, r18, 4, 4
    extr.u r19 = r19, 4, 4
    ;;
    zxt4 r18 = r18
    shl r19 = r19, 4
    ;;
    st8 [r20] = r19
    ;;
    dep r18 = r0, r18, 0, 1
    ;;
    st8 [r2] = r18

    add r20 = 96, r17
    ;;
    .irp reg, 2, 3, 4, 5, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    stf.spill [r20] = f\reg, 16
    ;;
    .endr
    add r20 = 496, r17
    ;;
    .irp reg, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    stf.spill [r20] = f\reg, 16
    ;;
    .endr

    ssm psr.ic
    ;;
    srlz.i
    ;;
    flushrs
    ;;
    mov ar.rsc = r0
    ;;
    mov r21 = ar.bspstore
    mov r22 = ar.rnat
    add r20 = 952, r17
    ;;
    st8 [r20] = r21, 8
    ;;
    st8 [r20] = r22
(p6) mov r23 = ar.k2
    ;;
(p6) mov ar.bspstore = r23
    ;;
(p6) mov ar.rnat = r0
    ;;
    mov ar.rsc = 3
    alloc r14 = ar.pfs, 0, 0, 3, 0
    add sp = -1264, sp
    mov r18 = 155
    ;;
    mov ar.lc = r18
    add r19 = 16, sp
    ;;
.Lsave:
    ld8 r20 = [r17], 8
    ;;
    st8 [r19] = r20, 8
    br.cloop.sptk .Lsave
    ;;
    mov gp = ar.k4
    mov r14 = ar.k5
    mov r32 = r3
    add r33 = 432, sp
    add r34 = 16, sp
    ;;
    mov b6 = r14
    br.call.sptk.many b0 = b6
    ;;
    add r32 = 16, sp
    ;;
    br.sptk .LrestorePinned
    ;;
    .global KiIa64RestoreTrap
    .proc KiIa64RestoreTrap
KiIa64RestoreTrap:
    /* The kernel alias can take an ITLB miss after psr.ic is cleared. */
    movl r14 = 0x8000000000000000 + (.LrestorePinned - .Livt)
    ;;
    mov b6 = r14
    ;;
    br.sptk.many b6
    ;;
.LrestorePinned:
    mov r19 = r32
    rsm psr.i
    ;;
    srlz.d
    ;;
    alloc r14 = ar.pfs, 0, 0, 0, 0
    movl r17 = 0x8000000000008000
    mov r18 = 155
    ;;
    mov ar.lc = r18
    ;;
.Lrestore:
    ld8 r20 = [r19], 8
    ;;
    st8 [r17] = r20, 8
    br.cloop.sptk .Lrestore
    ;;
    movl r17 = 0x8000000000008000
    ;;
    add r20 = 96, r17
    ;;
    .irp reg, 2, 3, 4, 5, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    ldf.fill f\reg = [r20], 16
    ;;
    .endr
    add r20 = 496, r17
    ;;
    .irp reg, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    ldf.fill f\reg = [r20], 16
    ;;
    .endr
    add r20 = 16, r17
    add r21 = 904, r17
    ;;
    ld8 r22 = [r20]
    ld8 r23 = [r21]
    ;;
    shr.u r22 = r22, 1
    shl r23 = r23, 17
    ;;
    or r24 = r22, r23
    add r2 = 776, r17
    ;;
    mov ar.unat = r24
    ;;
    .irp reg, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    ld8.fill r\reg = [r2], 8
    ;;
    .endr
    rsm psr.ic
    ;;
    srlz.i
    ;;
    bsw.0
    ;;
    movl r28 = 0x8000000000008000
    ;;
    add r27 = 416, r28
    mov r25 = r28
    ;;
    .macro restore reg
    ld8 r24 = [r25], 8
    ;;
    mov \reg = r24
    ;;
    .endm
    restore ar.ec
    restore ar.lc
    add r25 = 24, r28
    ;;
    .irp reg, 4, 5, 6, 7
    ld8.fill r\reg = [r25], 8
    ;;
    .endr
    .irp reg, 1, 2, 3, 4, 5
    restore b\reg
    .endr
    add r25 = 240, r27
    ;;
    .irp reg, 1, 2, 3
    ld8.fill r\reg = [r25], 8
    ;;
    .endr
    ld8 r29 = [r25], 8
    ;;
    restore ar.ccv
    restore ar.csd
    ;;
    ld8 r31 = [r25], 8
    ;;
    .irp reg, 8, 9, 10, 11, 12, 13, 14, 15
    ld8.fill r\reg = [r25], 8
    ;;
    .endr
    mov ar.unat = r29
    add r25 = 496, r27
    ;;
    restore b0
    restore b6
    restore b7
    ld8 r26 = [r25], 16
    mov ar.rsc = r0
    ;;
    loadrs
    ;;
    restore ar.bspstore
    restore ar.rnat
    restore ar.pfs
    restore cr.ipsr
    restore cr.iip
    restore cr.ifs
    restore ar.fpsr
    mov ar.rsc = r26
    mov pr = r31, -1
    ;;
    rfi
    ;;

    .endp KiIa64RestoreTrap
    .irp offset, 0x5000, 0x5100, 0x5200, 0x5300, 0x5400, 0x5500, 0x5600, 0x5700, 0x5800, 0x5900, 0x5a00, 0x5b00, 0x5c00, 0x5d00, 0x5e00, 0x5f00, 0x6000, 0x6100, 0x6900, 0x6a00, 0x6b00
    vector \offset
    .endr

    .org .Livt + 0x8000
