/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     IA-64 memory and register stack transitions
 */

    .text

    /* Neither transition returns. Keep the arguments in static registers
     * while replacing the register backing store and its NaT collection. */
    .macro SwitchStacks
    /* Do not spill the caller's arguments into the new backing store. */
    alloc r2 = ar.pfs, 0, 0, 1, 0
    ;;
    flushrs
    ;;
    mov ar.rsc = r0
    ;;
    mov ar.bspstore = r15
    ;;
    mov ar.rnat = r0
    adds sp = -16, r14
    ;;
    mov ar.rsc = 3
    ;;
    .endm

    .align 16
    .global UefiSwitchStack
    .proc UefiSwitchStack
UefiSwitchStack:
    alloc r2 = ar.pfs, 2, 0, 1, 0
    mov r14 = in0
    mov r15 = in1
    mov r16 = sp
    ;;
    SwitchStacks
    mov out0 = r16
    br.call.sptk.many b0 = ExecuteLoaderCleanly
    .endp UefiSwitchStack

    .align 16
    .global Ia64EnterKernel
    .proc Ia64EnterKernel
Ia64EnterKernel:
    alloc r2 = ar.pfs, 4, 0, 1, 0
    rsm psr.i
    ;;
    srlz.d
    mov r14 = in2
    mov r15 = in3
    mov r16 = in0
    ld8 r17 = [in1], 8
    ;;
    ld8 gp = [in1]
    mov b6 = r17
    ;;
    SwitchStacks
    mov out0 = r16
    br.call.sptk.many b0 = b6
    .endp Ia64EnterKernel
