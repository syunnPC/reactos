/* SPDX-License-Identifier: MIT */

    .text
    .align 16
    .global _SEH2Enter
    .proc _SEH2Enter
_SEH2Enter:
    mov r14 = b5
    mov r15 = b0
    mov r16 = r32
    mov r8 = r0
    ;;
    st8 [r16] = r14, 8
    ;;
    st8 [r16] = r15
    mov b5 = r32
    br.ret.sptk.many b0
    .endp _SEH2Enter
