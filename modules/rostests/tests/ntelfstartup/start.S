/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System V process entry and interpreter handoff
 */

    .text
    .globl _start
    .hidden _start
#ifdef __ia64__
    .align 32
    .proc _start
#else
    .type _start,@function
#endif
_start:
#ifdef __x86_64__
    mov %rsp, %rdi
    mov %rdx, %rsi
    call CheckStack
    xor %edx, %edx
    jmp *%rax
#elif defined(__i386__)
    mov %esp, %eax
    sub $8, %esp
    push %edx
    push %eax
    call CheckStack
    add $16, %esp
    xor %edx, %edx
    jmp *%eax
#elif defined(__aarch64__)
    mov x1, x0
    mov x0, sp
    bl CheckStack
    mov x16, x0
    mov x0, xzr
    br x16
#elif defined(__ia64__)
    alloc r2 = ar.pfs, 0, 0, 2, 0
    movl r3 = @gprel(.Lbase)
    .align 16
.Lbase:
    mov r14 = ip
    adds out0 = 16, sp
    mov out1 = r8
    sub gp = r14, r3
    br.call.sptk.many rp = CheckStack
    mov b6 = r8
    mov r8 = r0
    br.sptk.many b6
#endif
#ifdef __ia64__
    .endp _start
#else
    .size _start, .-_start
    .section .note.GNU-stack,"",@progbits
#endif
