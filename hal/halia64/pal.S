/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Static register PAL calling convention
 */

    .text
    .align 16
    .global HalpCallPal
    .proc HalpCallPal
HalpCallPal:
    .prologue
    .save ar.pfs, r36
    alloc loc0 = ar.pfs, 4, 4, 0, 0
    .save rp, loc1
    mov loc1 = b0
    mov loc2 = ar.rsc
    mov loc3 = psr
    ;;
    .body
    rsm psr.i
    mov ar.rsc = r0
    mov b6 = in0
    mov r28 = in1
    mov r29 = in2
    mov r30 = in3
    mov r31 = r0
    ;;
    /* PAL branches back through b0 without changing the register frame. */
1:  mov r14 = ip
    ;;
    adds r14 = 2f-1b, r14
    ;;
    mov b0 = r14
    br.sptk.many b6
    ;;
2:  mov ar.rsc = loc2
    mov psr.l = loc3
    mov b0 = loc1
    mov ar.pfs = loc0
    ;;
    srlz.d
    br.ret.sptk.many b0
    .endp HalpCallPal
