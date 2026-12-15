/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef EXPLICIT
    .section .note.ABI-tag,"a",@note
    .balign 4
    .long 4, 16, 1
    .asciz "GNU"
    .long 0, 3, 2, 0
#endif

    .text
    .globl _start
_start:
#ifdef __x86_64__
    mov %rsp, %rdi
    call Check
    mov %eax, %edi
    mov $231, %eax
    syscall
#else
    mov %esp, %eax
    sub $12, %esp
    push %eax
    call Check
    mov %eax, %ebx
    mov $252, %eax
    int $0x80
#endif
    ud2

    .globl Invoke
Invoke:
#ifdef __x86_64__
    mov %rdi, %rax
    mov %rsi, %rdi
    mov %rdx, %rsi
    mov %rcx, %rdx
    mov %r8, %r10
    mov %r9, %r8
    mov 8(%rsp), %r9
    movq $-1, -128(%rsp)
    syscall
    cmpq $-1, -128(%rsp)
    jne 1f
    ret
1:  ud2
#else
    push %ebp
    push %edi
    push %esi
    push %ebx
    mov 20(%esp), %eax
    mov 24(%esp), %ebx
    mov 28(%esp), %ecx
    mov 32(%esp), %edx
    mov 36(%esp), %esi
    mov 40(%esp), %edi
    mov 44(%esp), %ebp
    int $0x80
    pop %ebx
    pop %esi
    pop %edi
    pop %ebp
    ret
#endif
    .section .note.GNU-stack,"",@progbits

    .text
    .globl CheckRegisters
CheckRegisters:
#ifdef __x86_64__
    mov $39, %eax
    mov $11, %edi
    mov $12, %esi
    mov $13, %edx
    mov $14, %r10d
    mov $15, %r8d
    mov $16, %r9d
    movd %eax, %xmm0
    syscall
    cmp $11, %rdi
    jne 1f
    cmp $12, %rsi
    jne 1f
    cmp $13, %rdx
    jne 1f
    cmp $14, %r10
    jne 1f
    cmp $15, %r8
    jne 1f
    cmp $16, %r9
    jne 1f
    movd %xmm0, %eax
    cmp $39, %eax
    jne 1f
    mov $1, %eax
    ret
1:  xor %eax, %eax
    ret
#else
    push %ebx
    push %esi
    push %edi
    push %ebp
    mov $20, %eax
    mov $11, %ebx
    mov $12, %ecx
    mov $13, %edx
    mov $14, %esi
    mov $15, %edi
    mov $16, %ebp
    int $0x80
    xor %eax, %eax
    cmp $11, %ebx
    jne 1f
    cmp $12, %ecx
    jne 1f
    cmp $13, %edx
    jne 1f
    cmp $14, %esi
    jne 1f
    cmp $15, %edi
    jne 1f
    cmp $16, %ebp
    jne 1f
    mov $1, %eax
1:  pop %ebp
    pop %edi
    pop %esi
    pop %ebx
    ret
#endif
