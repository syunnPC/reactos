/*
 * FILE:            hal/halx86/apic/apictrap.S
 * COPYRIGHT:       See COPYING in the top level directory
 * PURPOSE:         System Traps, Entrypoints and Exitpoints
 * PROGRAMMER:      Timo Kreuzer (timo.kreuzer@reactos.org)
 * NOTE:            See asmmacro.S for the shared entry/exit code.
 */

/* INCLUDES ******************************************************************/

#include <asm.inc>

#ifdef _M_AMD64
#include <ksamd64.inc>
#include <trapamd64.inc>
.code

/* The clock handlers already send an EOI in HalEndSystemInterrupt. */
TRAP_ENTRY HalpClockInterrupt, TF_IRQL
TRAP_ENTRY HalpClockIpi, TF_IRQL
TRAP_ENTRY HalpProfileInterrupt, 0

PUBLIC ApicSpuriousService
ApicSpuriousService:
    iretq

/* Rearm the error status register, then end the interrupt */
EXTERN HalpX2Apic:BYTE
PUBLIC ApicErrorService
ApicErrorService:
    cmp byte ptr [rip + HalpX2Apic], 0
    je ApicErrorMmio
    push rax
    push rcx
    push rdx
    xor eax, eax
    xor edx, edx
    mov ecx, HEX(828)
    wrmsr
    mov ecx, HEX(80B)
    wrmsr
    pop rdx
    pop rcx
    pop rax
    iretq
ApicErrorMmio:
    mov dword ptr [APIC_ESR], 0
    mov dword ptr [APIC_EOI], 0
    iretq

#else
#include <ks386.inc>
#include <internal/i386/asmmacro.S>
.code

TRAP_ENTRY HalpClockInterrupt, KI_PUSH_FAKE_ERROR_CODE
TRAP_ENTRY HalpClockIpi, KI_PUSH_FAKE_ERROR_CODE
TRAP_ENTRY HalpProfileInterrupt, KI_PUSH_FAKE_ERROR_CODE
TRAP_ENTRY HalpTrap0D, 0
TRAP_ENTRY HalpApcInterrupt, KI_PUSH_FAKE_ERROR_CODE
TRAP_ENTRY HalpDispatchInterrupt, KI_PUSH_FAKE_ERROR_CODE

PUBLIC _ApicSpuriousService
_ApicSpuriousService:
    iret

APIC_ESR = HEX(0FFFE0280)
APIC_EOI = HEX(0FFFE00B0)

/* Rearm the error status register, then end the interrupt. SS is used
   because DS is not valid when the interrupt arrives in V86 mode */
EXTERN _HalpX2Apic:BYTE
PUBLIC _ApicErrorService
_ApicErrorService:
    cmp byte ptr ss:[_HalpX2Apic], 0
    je ApicErrorMmio
    push eax
    push ecx
    push edx
    xor eax, eax
    xor edx, edx
    mov ecx, HEX(828)
    wrmsr
    mov ecx, HEX(80B)
    wrmsr
    pop edx
    pop ecx
    pop eax
    iret
ApicErrorMmio:
    mov dword ptr ss:[APIC_ESR], 0
    mov dword ptr ss:[APIC_EOI], 0
    iret

#endif





END
