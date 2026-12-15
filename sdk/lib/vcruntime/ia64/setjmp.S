/*
 * PROJECT:     ReactOS vcruntime library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Save the IA-64 nonvolatile register state
 */

    .text
    .auto
    .align 16
    .global _setjmp
    .proc _setjmp
_setjmp:
    mov r14 = r0
    br.sptk .Lsave
    .endp _setjmp

    .align 16
    .global _setjmpex
    .proc _setjmpex
_setjmpex:
    mov r14 = r33
.Lsave:
    mov r15 = r32
    st8 [r15] = r14, 8
    st8 [r15] = gp, 56
    .irp n,2,3,4,5,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    stf.spill [r15] = f\n, 16
    .endr
    mov r14 = ar.fpsr
    st8 [r15] = r14, 8
    .irp n,0,1,2,3,4,5
    mov r14 = b\n
    st8 [r15] = r14, 8
    .endr

    mov r16 = ar.unat
    extr.u r17 = r15, 3, 6
    .irp n,4,5,6,7
    st8.spill [r15] = r\n, 8
    .endr
    mov r18 = ar.unat
    mov ar.unat = r16
    mov r14 = ar.bsp
    st8 [r15] = r14, 8
    mov r14 = ar.pfs
    st8 [r15] = r14, 8
    st8 [r15] = r16, 8
    mov r14 = ar.lc
    st8 [r15] = r14, 8
    st8 [r15] = sp, 8

    /* Map the four address-indexed UNAT bits to GR4-GR7. */
    sub r19 = r0, r17
    shr.u r20 = r18, r17
    and r19 = 63, r19
    shl r18 = r18, r19
    or r20 = r20, r18
    dep.z r20 = r20, 4, 4
    st8 [r15] = r20, 8
    mov r14 = pr
    st8 [r15] = r14
    mov r8 = r0
    br.ret.sptk.many b0
    .endp _setjmpex
