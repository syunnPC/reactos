/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Switch the debugger memory and register stacks
 */

    .text
    .align 32
    .global KdbpStackSwitchAndCall
    .proc KdbpStackSwitchAndCall
KdbpStackSwitchAndCall:
    .prologue
    .save ar.pfs, r14
    alloc r14 = ar.pfs, 3, 0, 0, 0
    ;;
    .body
    add r15 = -64, in0
    mov r18 = in1
    mov r19 = in2
    ;;
    alloc r16 = ar.pfs, 0, 0, 0, 0
    st8 [r15] = r14, 8
    ;;
    .macro push reg
    mov r16 = \reg
    ;;
    st8 [r15] = r16, 8
    ;;
    .endm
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
    ld8 r17 = [r18], 8
    ;;
    mov ar.rnat = r0
    add sp = -72, r15
    ld8 gp = [r18]
    mov b6 = r17
    ;;
    mov ar.rsc = 3
    ;;
    br.call.sptk.many b0 = b6
    ;;
    add r15 = 16, sp
    alloc r14 = ar.pfs, 0, 0, 0, 0
    mov ar.rsc = r0
    ;;
    loadrs
    ;;
    .macro pop reg
    ld8 r16 = [r15], 8
    ;;
    mov \reg = r16
    ;;
    .endm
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
    .endp KdbpStackSwitchAndCall
