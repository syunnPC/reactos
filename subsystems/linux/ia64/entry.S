/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 Linux system call and signal dispatch
 */

    .text
    .auto
    .global LxEntry
    .proc LxEntry
LxEntry:
    alloc r2 = ar.pfs, 0, 0, 1, 0
    mov out0 = r14
    br.sptk.many LxIa64Dispatch
    .endp LxEntry

    .global LxIa64SwitchStore
    .proc LxIa64SwitchStore
LxIa64SwitchStore:
    alloc r2 = ar.pfs, 2, 0, 0, 0
    mov r14 = in0
    mov r15 = in1
    alloc r2 = ar.pfs, 0, 0, 0, 0
    flushrs
    mov r18 = ar.rsc
    and r19 = 28, r18
    mov ar.rsc = r19
    mov ar.bspstore = r15
    mov ar.rnat = r0
    loadrs
    invala
    mov ar.rsc = r18
    alloc r2 = ar.pfs, 0, 0, 1, 0
    mov out0 = r14
    br.sptk.many LxIa64Invoke
    .endp LxIa64SwitchStore

    .global LxRestorer
    .proc LxRestorer
LxRestorer:
    /* Allocate the handler's register frame after switching out of the dispatcher. */
    alloc r2 = ar.pfs, 0, 0, 3, 0
    mov out0 = r14
    mov out1 = r15
    mov out2 = r16
    br.call.sptk.many b0 = b6
    mov r15 = 1181
    break.i 0x100000
    .endp LxRestorer
