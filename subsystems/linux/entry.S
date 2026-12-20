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
EXTERN LxFinishThread:PROC
PUBLIC LxLeaveThread
LxLeaveThread:
    mov rsp, rcx
    mov ecx, edx
    xor edx, edx
    sub rsp, 32
    call LxFinishThread
    int 3

EXTERN LxDispatch:PROC
PUBLIC LxEntry
LxEntry:
    push r15
    push r14
    push r13
    push r12
    push rbx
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
    jmp RestoreFrame
PUBLIC LxResumeThread
LxResumeThread:
    mov rbp, rcx
    fxrstor [rdx]
    xor eax, eax
RestoreFrame:
    mov rbx, [rbp + 80]
    mov r12, [rbp + 88]
    mov r13, [rbp + 96]
    mov r14, [rbp + 104]
    mov r15, [rbp + 112]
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
    ret 168
#else
EXTERN _LxFinishThread:PROC
PUBLIC _LxLeaveThread
_LxLeaveThread:
    mov edx, [esp + 8]
    mov esp, [esp + 4]
    sub esp, 8
    push 0
    push edx
    call _LxFinishThread
    int 3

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
PUBLIC _LxResumeThread
_LxResumeThread:
    mov ebp, [esp + 4]
    mov edx, [esp + 8]
    xor eax, eax
    cmp byte ptr ds:[PROCESSOR_FEATURE_FXSR], 0
    je ResumeLegacy
    fxrstor [edx]
    jmp RestoreRegisters
ResumeLegacy:
    frstor [edx]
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
