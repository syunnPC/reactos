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
