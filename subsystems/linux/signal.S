/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Call a System V signal handler from the native dispatcher
 */

#include <asm.inc>

.code
#ifdef _M_AMD64
PUBLIC LxCallHandler
.PROC LxCallHandler
    push rdi
    .PUSHREG rdi
    push rsi
    .PUSHREG rsi
    sub rsp, 520
    .ALLOCSTACK 520
    .ENDPROLOG

    /* The System V ABI permits the handler to overwrite all XMM registers. */
    fxsave [rsp]
    mov edi, edx
    call rcx
    fxrstor [rsp]
    add rsp, 520
    pop rsi
    pop rdi
    ret
.ENDP
#else
PUBLIC _LxCallHandler
_LxCallHandler:
    push ebp
    mov ebp, esp
    push gs
    and esp, -16
    sub esp, 12
    mov gs, word ptr [ebp + 16]
    push dword ptr [ebp + 12]
    call dword ptr [ebp + 8]
    lea esp, [ebp - 4]
    pop gs
    pop ebp
    ret
#endif
END
