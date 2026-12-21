/*
 * PROJECT:     ReactOS C Runtime Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Integer-only AMD64 memory primitives
 */

#include <asm.inc>

.code64

PUBLIC memcpy
PUBLIC memmove
PUBLIC memset

/* RCX = destination, RDX = source, R8 = byte count. Both entry points
 * tolerate overlap. Keep DF clear even during a fault or interrupt. */
memcpy:
FUNC memmove
    .ENDPROLOG
    mov rax, rcx
    cmp r8, 16
    jb CopySmall
    cmp r8, 32
    ja CopyLarge

    /* Load both ends before the first store. */
    mov r9, [rdx]
    mov r10, [rdx + 8]
    mov r11, [rdx + r8 - 16]
    mov rcx, [rdx + r8 - 8]
    mov [rax], r9
    mov [rax + 8], r10
    mov [rax + r8 - 16], r11
    mov [rax + r8 - 8], rcx
    ret

CopyLarge:
    mov r9, rcx
    sub r9, rdx
    cmp r9, r8
    jae CopyForward
    test r9, r9
    jz CopyDone

    /* Align the end of the destination for descending stores. */
    add rcx, r8
    add rdx, r8
    test cl, 7
    jz CopyBack
CopyBackAlign:
    dec rdx
    dec rcx
    mov r9b, [rdx]
    mov [rcx], r9b
    dec r8
    test cl, 7
    jnz CopyBackAlign
    cmp r8, 32
    jb CopyBackTail
CopyBack:
    sub rdx, 32
    sub rcx, 32
    mov r9, [rdx + 24]
    mov r10, [rdx + 16]
    mov [rcx + 24], r9
    mov [rcx + 16], r10
    mov r9, [rdx + 8]
    mov r10, [rdx]
    mov [rcx + 8], r9
    mov [rcx], r10
    sub r8, 32
    cmp r8, 32
    jae CopyBack
CopyBackTail:
    cmp r8, 16
    jb CopyBackSmall
    sub rdx, 16
    sub rcx, 16
    mov r9, [rdx + 8]
    mov r10, [rdx]
    mov [rcx + 8], r9
    mov [rcx], r10
    sub r8, 16
CopyBackSmall:
    sub rcx, r8
    sub rdx, r8
CopySmall:
    cmp r8d, 8
    jb CopyDword
    mov r9, [rdx]
    mov r10, [rdx + r8 - 8]
    mov [rcx], r9
    mov [rcx + r8 - 8], r10
    ret
CopyDword:
    cmp r8d, 4
    jb CopyWord
    mov r9d, [rdx]
    mov r10d, [rdx + r8 - 4]
    mov [rcx], r9d
    mov [rcx + r8 - 4], r10d
    ret
CopyWord:
    cmp r8d, 2
    jb CopyByte
    mov r9w, [rdx]
    mov r10w, [rdx + r8 - 2]
    mov [rcx], r9w
    mov [rcx + r8 - 2], r10w
    ret
CopyByte:
    test r8d, r8d
    jz CopyDone
    mov r9b, [rdx]
    mov [rcx], r9b
CopyDone:
    ret
ENDFUNC

FUNC CopyForward
    push rdi
    .pushreg rdi
    push rsi
    .pushreg rsi
    .ENDPROLOG
    mov rdi, rcx
    mov rsi, rdx
    neg ecx
    and ecx, 7
    jz CopyAligned
    sub r8, rcx
    rep movsb
CopyAligned:
    mov rcx, r8
    shr rcx, 3
    rep movsq
    and r8d, 7
    jz CopyReturn
    mov ecx, r8d
    rep movsb
CopyReturn:
    pop rsi
    pop rdi
    ret
ENDFUNC

FUNC memset
    push rdi
    .pushreg rdi
    .ENDPROLOG
    mov rdi, rcx
    mov r9, rcx
    movzx eax, dl
    mov rdx, HEX(0101010101010101)
    imul rax, rdx
    cmp r8, 16
    jb FillSmall
    cmp r8, 32
    jbe FillEnds

    /* The first and last qword may overlap the aligned interior. */
    mov [rdi], rax
    lea rcx, [rdi + r8]
    add rdi, 8
    and rdi, -8
    sub rcx, rdi
    shr rcx, 3
    rep stosq
    mov [r9 + r8 - 8], rax
    jmp FillDone
FillEnds:
    mov [rdi + 8], rax
    mov [rdi + r8 - 16], rax
FillQword:
    mov [rdi], rax
    mov [rdi + r8 - 8], rax
    jmp FillDone
FillSmall:
    cmp r8d, 8
    jae FillQword
    cmp r8d, 4
    jb FillWord
    mov [rdi], eax
    mov [rdi + r8 - 4], eax
    jmp FillDone
FillWord:
    cmp r8d, 2
    jb FillByte
    mov [rdi], ax
    mov [rdi + r8 - 2], ax
    jmp FillDone
FillByte:
    test r8d, r8d
    jz FillDone
    mov [rdi], al
FillDone:
    mov rax, r9
    pop rdi
    ret
ENDFUNC

END
