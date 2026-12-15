/*
 * PROJECT:     ReactOS NT Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 user-mode dispatchers
 */

    .text
    .auto

    .global LdrInitializeThunk
    .proc LdrInitializeThunk
LdrInitializeThunk:
    /* The fourth APC argument is the interrupted context. */
    mov r32 = r35
    br.sptk.many LdrpInit
    .endp LdrInitializeThunk

/* KE passes arguments in static registers so entry does not depend on
 * the interrupted frame's stacked registers or NaT collection. */
.macro DISPATCH Name, Count
    .global KiUser\Name\()Dispatcher
    .proc KiUser\Name\()Dispatcher
KiUser\Name\()Dispatcher:
    alloc r2 = ar.pfs, 0, 0, \Count, 0
    mov r32 = r14
    mov r33 = r15
.if \Count > 2
    mov r34 = r16
.endif
.if \Count > 3
    mov r35 = r17
    mov r36 = r18
.endif
    br.sptk.many KiUser\Name\()Dispatch
    .endp KiUser\Name\()Dispatcher
.endm

    DISPATCH Apc, 5
    DISPATCH Exception, 2
    DISPATCH Callback, 3
