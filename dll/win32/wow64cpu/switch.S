/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <asm.inc>
.code

PUBLIC Wow64Enter
.PROC Wow64Enter
    push rbx
    .pushreg rbx
    push rbp
    .pushreg rbp
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    .endprolog
    mov r10, rsp
    mov r11, rcx
    mov eax, [r11]
    mov ecx, [r11 + 4]
    mov edx, [r11 + 8]
    mov ebx, [r11 + 12]
    mov esp, [r11 + 16]
    mov ebp, [r11 + 20]
    mov esi, [r11 + 24]
    mov edi, [r11 + 28]
    push HEX(23)
    mov r8d, [r11 + 32]
    push r8
#ifdef _USE_ML
    DB HEX(48), HEX(cb)
#else
    .byte 0x48, 0xcb
#endif
.ENDP

PUBLIC Wow64Leave
.PROC Wow64Leave
    .endprolog
    mov eax, [rsp]
    add rsp, 4
    mov [r11 + 36], eax
    mov [r11 + 4], ecx
    mov [r11 + 8], edx
    mov [r11 + 12], ebx
    mov [r11 + 16], esp
    mov [r11 + 20], ebp
    mov [r11 + 24], esi
    mov [r11 + 28], edi
    mov rsp, r10
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
.ENDP
END
