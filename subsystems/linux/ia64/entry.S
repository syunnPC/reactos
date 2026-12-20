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

    .global LxCallHandler
    .proc LxCallHandler
LxCallHandler:
    .prologue
    .save ar.pfs, r35
    alloc loc0 = ar.pfs, 3, 4, 1, 0
    .save rp, r36
    mov loc1 = rp
    .body
    mov loc2 = gp
    mov loc3 = r13
    ld8 r14 = [in0], 8
    mov out0 = in1
    mov r13 = in2
    ld8 gp = [in0]
    mov b6 = r14
    br.call.sptk.many rp = b6
    mov r13 = loc3
    mov gp = loc2
    mov rp = loc1
    mov ar.pfs = loc0
    br.ret.sptk.many rp
    .endp LxCallHandler
