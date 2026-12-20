/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding clone2 thread and register stack regression test
 */

#include <asm/unistd.h>

    .text
    .explicit
    .global _start
    .proc _start
_start:
    alloc r2 = ar.pfs, 0, 61, 6, 0
    ;;
    mov loc60 = 79
    ;;
    mov loc0 = r13
    ;;
    mov r15 = __NR_getpid
    ;;
    break.i __BREAK_SYSCALL
    ;;
    mov loc1 = r8
    ;;
    mov r15 = __NR_mmap
    ;;
    mov out0 = r0
    ;;
    mov out1 = 0x80000
    ;;
    mov out2 = 3
    ;;
    mov out3 = 0x22
    ;;
    mov out4 = -1
    ;;
    mov out5 = r0
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = 0, r10
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    mov loc2 = r8
    ;;
    adds loc3 = 8, r8
    ;;
    adds loc4 = 16, r8
    ;;
    adds loc5 = 24, r8
    ;;
    mov r14 = -1
    ;;
    st4 [loc3] = r14
    ;;

    /* Skip one RNAT slot immediately after the first live register. */
    mov r15 = __NR_clone2
    ;;
    movl out0 = 0x13d0f00
    ;;
    adds out1 = 0x1f0, loc2
    ;;
    mov out2 = 0x7fe10
    ;;
    mov out3 = loc2
    ;;
    mov out4 = loc3
    ;;
    mov out5 = loc4
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = 0, r10
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    cmp.eq p6, p0 = 0, r8
    ;;
(p6) br.cond.sptk .Lchild
    ;;
    ld4 r14 = [loc2]
    ;;
    cmp.ne p6, p0 = r8, r14
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = r13, loc0
    ;;
(p6) br.cond.spnt .Lfail
    ;;
.Lwait:
    ld4.acq out2 = [loc3]
    ;;
    cmp.eq p6, p0 = 0, out2
    ;;
(p6) br.cond.spnt .Ldone
    ;;
    mov out0 = loc3
    ;;
    mov out1 = r0
    ;;
    mov out3 = r0
    ;;
    mov out4 = r0
    ;;
    mov out5 = r0
    ;;
    mov r15 = __NR_futex
    ;;
    break.i __BREAK_SYSCALL
    ;;
    br.sptk .Lwait
    ;;
.Lchild:
    cmp.ne p6, p0 = 79, loc60
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    cmp.ne p6, p0 = r13, loc4
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    mov r15 = __NR_getpid
    ;;
    break.i __BREAK_SYSCALL
    ;;
    cmp.ne p6, p0 = r8, loc1
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    mov r15 = __NR_gettid
    ;;
    break.i __BREAK_SYSCALL
    ;;
    ld4 r14 = [loc3]
    ;;
    cmp.ne p6, p0 = r8, r14
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    st4.rel [loc5] = loc60
    ;;
    mov r15 = __NR_exit
    ;;
    mov out0 = 7
    ;;
    break.i __BREAK_SYSCALL
    ;;
.Lfail:
    mov out0 = 1
    ;;
    br.sptk .Lexit
    ;;
.Ldone:
    ld4 r14 = [loc5]
    ;;
    cmp.ne p6, p0 = 79, r14
    ;;
(p6) br.cond.spnt .Lfail
    ;;
    mov out0 = r0
    ;;
.Lexit:
    mov r15 = __NR_exit_group
    ;;
    break.i __BREAK_SYSCALL
    ;;
    .endp _start
