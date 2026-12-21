/* SPDX-License-Identifier: LGPL-2.1-or-later */

    .text
    .align 16
    .global AtlWndProcThunk
    .proc AtlWndProcThunk
AtlWndProcThunk:
    .prologue
    .body
    /* The thunk descriptor supplies gp = { this, WNDPROC }. Replace HWND
       and tail-call the original descriptor without changing the frame. */
    ld8 r32 = [gp], 8
    ld8 r14 = [gp]
    ld8 r15 = [r14], 8
    ld8 gp = [r14]
    mov b6 = r15
    br.sptk.many b6
    .endp AtlWndProcThunk
