/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System V to NT calling convention
 */

#include <asm.inc>
#ifdef _M_IX86
#include <ks386.inc>
#endif

.code
#ifdef _M_AMD64
EXTERN LxDispatch:PROC
PUBLIC LxEntry
LxEntry:
    push rcx
    pushfq
    cld
    push rbp
    push r9
    push r8
    push r10
    push rdx
    push rsi
    push rdi
    push rax
    mov rbp, rsp
    mov rcx, rsp
    and rsp, -16
    sub rsp, 544
    fxsave [rsp + 32]
    call LxDispatch
    fxrstor [rsp + 32]
    mov rcx, [rbp]
    lea rsp, [rbp + 8]
    pop rdi
    pop rsi
    pop rdx
    pop r10
    pop r8
    pop r9
    pop rbp
    popfq
    jrcxz ResumeCaller
    mov r11, [rsp]
    mov rsp, rcx
    mov rcx, r11
    jmp rcx
ResumeCaller:
    mov rcx, [rsp]
    ret 128
#else
EXTERN _LxDispatch:PROC
PUBLIC _LxEntry
_LxEntry:
    pushfd
    cld
    push gs
    push ebp
    push edi
    push esi
    push edx
    push ecx
    push ebx
    push eax
    mov ebp, esp
    and esp, -16
    xor eax, eax
    mov gs, ax
    sub esp, 512
    cmp byte ptr ds:[PROCESSOR_FEATURE_FXSR], 0
    je SaveLegacy
    fxsave [esp]
    jmp Dispatch
SaveLegacy:
    fnsave [esp]
Dispatch:
    sub esp, 12
    push ebp
    call _LxDispatch
    add esp, 16
    cmp byte ptr ds:[PROCESSOR_FEATURE_FXSR], 0
    je RestoreLegacy
    fxrstor [esp]
    jmp RestoreRegisters
RestoreLegacy:
    frstor [esp]
RestoreRegisters:
    /* Move the return PC below the new stack top for clone(2). */
    mov ecx, [ebp]
    test ecx, ecx
    jz ResumeCaller
    sub ecx, 4
    mov edx, [ebp + 36]
    mov [ecx], edx
    jmp RestoreStack
ResumeCaller:
    lea ecx, [ebp + 36]
RestoreStack:
    mov [ebp], ecx
    lea esp, [ebp + 4]
    pop ebx
    pop ecx
    pop edx
    pop esi
    pop edi
    pop ebp
    pop gs
    popfd
    mov esp, [esp - 36]
    ret
#endif
END
