/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 Application Processor (AP) spinup setup
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

#include <asm.inc>
#include <ksamd64.inc>

PUBLIC HalpAPEntry16
PUBLIC HalpAPEntryData
PUBLIC HalpAPEntry32
PUBLIC HalpAPEntry64
PUBLIC HalpAPEntryEnd
PUBLIC HalpAPResume

#define OFFSET16(Label) (Label - HalpAPEntry16)

.code16
HalpAPEntry16:
    cli
    mov ax, cs
    mov ds, ax

    /* Claim the last DWORD in the SIPI page unless the BSP cancelled. */
    xor eax, eax
    mov edx, 1
    lock cmpxchg dword ptr [PAGE_SIZE - 4], edx
    je ApClaimed
ApCancelled:
    hlt
    jmp ApCancelled
ApClaimed:
    cld
    xor ebp, ebp
    mov bp, cs
    shl ebp, 4
    lgdt [OFFSET16(TempGdtr)]

    mov eax, cr0
    or eax, 1
    mov cr0, eax

    /* Far jump through the flat protected-mode code descriptor */
    .byte HEX(66), HEX(EA)
HalpAPEntryData:
    .long 0
    .short 8
TempGdtr:
    .short 31
    .long 0
TempGdt:
    .quad 0
    .quad HEX(00CF9A000000FFFF)
    .quad HEX(00AF9A000000FFFF)
    .quad HEX(00CF92000000FFFF)
PageTableRoot:
    .long 0
LongJump:
    .long 0
    .short HEX(10)
Efer:
    .quad 0
ProcessorState:
    .quad 0
Resume:
    .quad 0
.endcode16

.code32
HalpAPEntry32:
    mov ax, HEX(18)
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, HEX(6A0) /* PAE, PGE, OSFXSR, OSXMMEXCPT */
    mov cr4, eax
    mov eax, [ebp + OFFSET16(PageTableRoot)]
    mov cr3, eax

    mov ecx, HEX(C0000080)
    mov eax, [ebp + OFFSET16(Efer)]
    mov edx, [ebp + OFFSET16(Efer) + 4]
    wrmsr
    mov eax, cr0
    and eax, HEX(9FFFFFF3) /* Enable caching and clear TS/EM */
    or eax, HEX(80010000)
    mov cr0, eax
    jmp fword ptr [ebp + OFFSET16(LongJump)]

.code64
HalpAPEntry64:
    mov ebp, ebp
    mov rsi, [rbp + OFFSET16(ProcessorState)]
    jmp qword ptr [rbp + OFFSET16(Resume)]
HalpAPEntryEnd:

/* No references to the identity mapping after switching to the real CR3. */
HalpAPResume:
    mov rax, [rsi + PsCr3]
    mov cr3, rax
    mov rax, [rsi + PsCr4]
    mov cr4, rax
    mov rax, [rsi + PsCr0]
    mov cr0, rax
    lgdt [rsi + PsGdtr + 6]
    lidt [rsi + PsIdtr + 6]
    ltr word ptr [rsi + PsTr]
    mov ax, [rsi + PsContextFrame + CxSegSs]
    mov ss, ax
    mov ax, [rsi + PsContextFrame + CxSegDs]
    mov ds, ax
    mov es, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax

    mov ecx, HEX(C0000101)
    mov eax, [rsi + PsSpecialRegisters + SrMsrGsBase]
    mov edx, [rsi + PsSpecialRegisters + SrMsrGsBase + 4]
    wrmsr
    inc ecx
    mov eax, [rsi + PsSpecialRegisters + SrMsrGsSwap]
    mov edx, [rsi + PsSpecialRegisters + SrMsrGsSwap + 4]
    wrmsr

    mov rsp, [rsi + PsContextFrame + CxRsp]
    mov eax, [rsi + PsContextFrame + CxEFlags]
    push rax
    popfq
    mov rcx, [rsi + PsContextFrame + CxRcx]
    xor ebp, ebp
    jmp qword ptr [rsi + PsContextFrame + CxRip]
END
