/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux IA-64 register stack, TLS and system call ABI
 */

#include <asm/unistd.h>

    .text
    .global _start
    .proc _start
_start:
    /* Put an RNAT collection between out1 and out2. */
    alloc r2 = ar.pfs, 0, 61, 6, 0
    movl r3 = @gprel(.Lbase)
    .align 16
.Lbase:
    mov r14 = ip
    ;;
    sub gp = r14, r3
    ;;
    mov loc0 = gp
    mov loc1 = sp
    mov loc60 = 37
    mov r13 = sp

    mov r15 = __NR_close
    mov out0 = -1
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = -1, r10
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = 9, r8
(p6) br.cond.spnt .Lfail
    ;;

    mov r15 = __NR_mmap
    mov out0 = r0
    mov out1 = 8192
    mov out2 = 3
    mov out3 = 0x22
    mov out4 = -1
    mov out5 = r0
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = r0, r10
(p6) br.cond.spnt .Lfail
    ;;
    adds r14 = 8191, r8
    ;;
    st1 [r14] = loc60
    mov out0 = r8
    mov out1 = 8192
    mov r15 = __NR_munmap
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = r0, r10
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = loc0, gp
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = loc1, r13
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = 37, loc60
(p6) br.cond.spnt .Lfail
    ;;

    mov out0 = 1
    addl out1 = @gprel(.Lmessage), gp
    mov out2 = .Lend - .Lmessage
    mov r15 = __NR_write
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = out2, r8
(p6) br.cond.spnt .Lfail
    ;;
    mov out0 = r0
    br.sptk .Lexit
.Lfail:
    mov out0 = 1
.Lexit:
    mov r15 = __NR_exit_group
    ;;
    break.i __BREAK_SYSCALL
    .endp _start

    .section .rodata
.Lmessage:
    .ascii "IA-64 Linux ABI passed\n"
.Lend:
