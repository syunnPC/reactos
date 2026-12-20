/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 thread and DPC stack transitions
 */

    .text
    .align 32
    .global KiIa64SaveStack
    .proc KiIa64SaveStack
KiIa64SaveStack:
    .prologue
    .save ar.pfs, r14
    alloc r14 = ar.pfs, 2, 0, 0, 0
    .fframe 2032
    add sp = -2032, sp
    ;;
    .body
    mov r10 = in0
    mov r8 = in1
    mov r9 = r0
    mov r15 = sp
    br.sptk .LsaveStack
    ;;
    .endp KiIa64SaveStack

    .global KiIa64ResumeStack
    .proc KiIa64ResumeStack
KiIa64ResumeStack:
    alloc r14 = ar.pfs, 2, 0, 0, 0
    ;;
    mov r9 = in0
    mov r8 = in1
    ;;
    alloc r14 = ar.pfs, 0, 0, 0, 0
    mov ar.rsc = r0
    ;;
    loadrs
    ;;
    br.sptk .LloadStack
    ;;
    .endp KiIa64ResumeStack

    .global KiIa64SwitchStack
    .proc KiIa64SwitchStack
KiIa64SwitchStack:
    .prologue
    .save ar.pfs, r14
    alloc r14 = ar.pfs, 3, 0, 0, 0
    .fframe 2032
    add sp = -2032, sp
    ;;
    .body
    mov r8 = in2
    st8 [in0] = sp
    ld8 r9 = [in1]
    mov r15 = sp
    ;;
.LsaveStack:
    alloc r16 = ar.pfs, 0, 0, 0, 0
    st8 [r15] = r14, 8
    mov r17 = b0
    ;;
    st8 [r15] = r17, 8
    mov r18 = ar.rsc
    ;;
    st8 [r15] = gp, 8
    ;;
    flushrs
    ;;
    mov ar.rsc = r0
    ;;
    .macro push reg
    mov r16 = \reg
    ;;
    st8 [r15] = r16, 8
    ;;
    .endm
    push ar.bspstore
    push ar.rnat
    st8 [r15] = r18, 8
    ;;
    push ar.unat
    push ar.lc
    push pr
    push ar.fpsr
    st8 [r15] = r13, 16
    ;;
    .irp n, 4, 5, 6, 7
    st8.spill [r15] = r\n, 8
    ;;
    .endr
    mov r16 = ar.unat
    add r17 = 88, sp
    ;;
    st8 [r17] = r16
    .irp n, 1, 2, 3, 4, 5
    push b\n
    .endr
    push ar.k2
    .macro savefp n
    stf.spill [r15] = f\n, 16
    ;;
    .endm
    .irp n, 2, 3, 4, 5
    savefp \n
    .endr
    .altmacro
    fpnum = 16
    .rept 112
    savefp %fpnum
    fpnum = fpnum + 1
    .endr
    .noaltmacro

    cmp.eq p6, p0 = r9, r0
    ;;
(p6) br.cond.spnt .Lcontinuation
    ;;
.LloadStack:
    /* Advanced loads belong to the outgoing thread, even within one process. */
    invala
    ;;
    mov sp = r9
    mov r15 = r9
    ;;
    .macro pop reg
    ld8 r16 = [r15], 8
    ;;
    mov \reg = r16
    ;;
    .endm
    pop ar.pfs
    pop b0
    ld8 gp = [r15], 8
    ;;
    pop ar.bspstore
    pop ar.rnat
    pop ar.rsc
    ld8 r18 = [r15], 8
    ;;
    pop ar.lc
    ld8 r19 = [r15], 8
    ;;
    pop ar.fpsr
    ld8 r13 = [r15], 8
    ;;
    pop ar.unat
    .irp n, 4, 5, 6, 7
    ld8.fill r\n = [r15], 8
    ;;
    .endr
    mov ar.unat = r18
    .irp n, 1, 2, 3, 4, 5
    pop b\n
    .endr
    pop ar.k2
    .macro loadfp n
    ldf.fill f\n = [r15], 16
    ;;
    .endm
    .irp n, 2, 3, 4, 5
    loadfp \n
    .endr
    .altmacro
    fpnum = 16
    .rept 112
    loadfp %fpnum
    fpnum = fpnum + 1
    .endr
    .noaltmacro
    mov pr = r19, -1
    .restore sp
    add sp = 2032, sp
    br.ret.sptk.many b0
    .endp KiIa64SwitchStack

    /* Call the continuation with the whole caller frame materialized. */
.Lcontinuation:
    mov ar.rsc = 3
    ld8 r14 = [r10], 8
    alloc r16 = ar.pfs, 0, 0, 2, 0
    ;;
    ld8 gp = [r10]
    mov b6 = r14
    mov r32 = sp
    mov r33 = r8
    add sp = -16, sp
    ;;
    br.call.sptk.many b0 = b6
    ;;

    .align 16
    .global KiIa64ThreadEntry
    .proc KiIa64ThreadEntry
KiIa64ThreadEntry:
    alloc r14 = ar.pfs, 0, 0, 2, 0
    ;;
    mov r32 = r8
    mov r33 = sp
    add sp = -16, sp
    br.call.sptk.many b0 = KiIa64ThreadStartup
    .endp KiIa64ThreadEntry

    .align 16
    .section .text.KiIa64RetireDpcList, "ax", @progbits
    .global KiIa64RetireDpcList
    .proc KiIa64RetireDpcList
KiIa64RetireDpcList:
    .prologue
    .save ar.pfs, r14
    alloc r14 = ar.pfs, 3, 0, 0, 0
    ;;
    .body
    mov r18 = in0
    mov r19 = in2
    add r15 = -64, in1
    ;;
    alloc r16 = ar.pfs, 0, 0, 0, 0
    st8 [r15] = r14, 8
    ;;
    push b0
    st8 [r15] = sp, 8
    ;;
    st8 [r15] = gp, 8
    ;;
    push ar.rsc
    flushrs
    ;;
    mov ar.rsc = r0
    ;;
    push ar.bspstore
    push ar.rnat
    mov ar.bspstore = r19
    ;;
    mov ar.rnat = r0
    add sp = -72, r15
    ;;
    mov ar.rsc = 3
    alloc r14 = ar.pfs, 0, 0, 1, 0
    ;;
    mov r32 = r18
    br.call.sptk.many b0 = KiRetireDpcList
    ;;
    add r15 = 16, sp
    alloc r14 = ar.pfs, 0, 0, 0, 0
    mov ar.rsc = r0
    ;;
    loadrs
    ;;
    pop ar.pfs
    pop b0
    ld8 sp = [r15], 8
    ;;
    ld8 gp = [r15], 8
    ;;
    ld8 r18 = [r15], 8
    ;;
    pop ar.bspstore
    pop ar.rnat
    mov ar.rsc = r18
    ;;
    br.ret.sptk.many b0
    .endp KiIa64RetireDpcList

    .text
    .align 16
    .global KiIa64SaveHighFloat
    .proc KiIa64SaveHighFloat
KiIa64SaveHighFloat:
    mov r15 = r32
    ;;
    .altmacro
    fpnum = 32
    .rept 96
    savefp %fpnum
    fpnum = fpnum + 1
    .endr
    .noaltmacro
    br.ret.sptk.many b0
    .endp KiIa64SaveHighFloat

    .align 16
    .global KiIa64RestoreHighFloat
    .proc KiIa64RestoreHighFloat
KiIa64RestoreHighFloat:
    mov r15 = r32
    ;;
    .altmacro
    fpnum = 32
    .rept 96
    loadfp %fpnum
    fpnum = fpnum + 1
    .endr
    .noaltmacro
    br.ret.sptk.many b0
    .endp KiIa64RestoreHighFloat
