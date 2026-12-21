/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Static Linux executable. Expect "translated\n" and exit status 42. */
.text
.global _start
_start:
#if defined(__aarch64__)
    mov x0, #1
    adr x1, message
    mov x2, #11
    mov x8, #64
    svc #0
    mov x0, #0
    mov x1, #6
1:  add x0, x0, #7
    subs x1, x1, #1
    b.ne 1b
    mov x8, #93
    svc #0
#elif defined(__x86_64__)
    mov $1, %edi
    lea message(%rip), %rsi
    mov $11, %edx
    mov $1, %eax
    syscall
    xor %edi, %edi
    mov $6, %ecx
1:  add $7, %edi
    sub $1, %ecx
    jne 1b
    mov $60, %eax
    syscall
#elif defined(__i386__)
    mov $1, %ebx
    mov $message, %ecx
    mov $11, %edx
    mov $4, %eax
    int $0x80
    xor %ebx, %ebx
    mov $6, %ecx
1:  add $7, %ebx
    sub $1, %ecx
    jne 1b
    mov $1, %eax
    int $0x80
#elif defined(__ia64__)
    mov r32 = 1
    movl r33 = message
    mov r34 = 11
    mov r15 = 1027
    break 0x100000
    mov r32 = 0
    mov r14 = 6
1:  adds r32 = 7, r32
    adds r14 = -1, r14
    cmp.ne p6,p7 = r14, r0
(p6) br.cond.sptk 1b
    mov r15 = 1025
    break 0x100000
#else
#error Unsupported guest
#endif
message:
    .ascii "translated\n"
