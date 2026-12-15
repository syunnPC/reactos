/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interrupt priorities and software interrupt delivery
 */

#include "hal.h"

typedef VOID(NTAPI *PHALP_SOFTWARE_ROUTINE)(VOID);

KIRQL
NTAPI
(KeGetCurrentIrql)(VOID)
{
    return KeGetPcr()->CurrentIrql;
}

KIRQL
FASTCALL
KfRaiseIrql(KIRQL NewIrql)
{
    ULONG64 Mask = HalpMaskInterrupts();
    PKPCR Pcr = KeGetPcr();
    KIRQL OldIrql = Pcr->CurrentIrql;

    if (NewIrql < OldIrql || NewIrql > HIGH_LEVEL)
        KeBugCheckEx(IRQL_NOT_GREATER_OR_EQUAL, NewIrql, OldIrql, 0, 0);
    Pcr->CurrentIrql = NewIrql;
    HalpSetPriority(NewIrql);
    HalpRestoreInterrupts(Mask);
    return OldIrql;
}

VOID
FASTCALL
KfLowerIrql(KIRQL NewIrql)
{
    ULONG64 Mask = HalpMaskInterrupts();
    PKIPCR Pcr = (PKIPCR)KeGetPcr();
    KIRQL Level;
    PHALP_SOFTWARE_ROUTINE Routine;

    if (NewIrql > Pcr->CurrentIrql)
        KeBugCheckEx(IRQL_NOT_LESS_OR_EQUAL, NewIrql, Pcr->CurrentIrql, 0, 0);

    for (;;)
    {
        if (NewIrql < DISPATCH_LEVEL && Pcr->DispatchInterrupt)
            Level = DISPATCH_LEVEL;
        else if (NewIrql < APC_LEVEL && Pcr->ApcInterrupt)
            Level = APC_LEVEL;
        else
            break;

        Routine = Pcr->Idt[Level];
        if (!Routine)
            KeBugCheckEx(INVALID_SOFTWARE_INTERRUPT, Level, 0, 0, 0);

        HalClearSoftwareInterrupt(Level);
        Pcr->CurrentIrql = Level;
        HalpSetPriority(Level);
        __asm__ volatile("msr daifclr, #2" ::: "memory");
        Routine();
        HalpMaskInterrupts();
        Pcr = (PKIPCR)KeGetPcr();
    }

    Pcr->CurrentIrql = NewIrql;
    HalpSetPriority(NewIrql);
    HalpRestoreInterrupts(Mask);
}

VOID
FASTCALL
HalRequestSoftwareInterrupt(KIRQL Request)
{
    ULONG64 Mask = HalpMaskInterrupts();
    PKPCR Pcr = KeGetPcr();

    if (Request == DISPATCH_LEVEL)
        Pcr->DispatchInterrupt = TRUE;
    else if (Request == APC_LEVEL)
        Pcr->ApcInterrupt = TRUE;

    if (Request > Pcr->CurrentIrql)
        KfLowerIrql(Pcr->CurrentIrql);
    HalpRestoreInterrupts(Mask);
}

VOID
FASTCALL
HalClearSoftwareInterrupt(KIRQL Request)
{
    if (Request == DISPATCH_LEVEL)
        KeGetPcr()->DispatchInterrupt = FALSE;
    else if (Request == APC_LEVEL)
        KeGetPcr()->ApcInterrupt = FALSE;
}
