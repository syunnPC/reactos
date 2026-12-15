/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Local SAPIC task priority and software interrupts
 */

#include "hal.h"

VOID
HalpSetIrql(KIRQL Irql)
{
    KeGetPcr()->CurrentIrql = Irql;
    HALP_WRITE_REG(cr.tpr, Irql == HIGH_LEVEL ? HALP_MASKED : HALP_VECTOR(Irql));
}

KIRQL
NTAPI
KeGetCurrentIrql(VOID)
{
    return KeGetPcr()->CurrentIrql;
}

KIRQL
FASTCALL
KfRaiseIrql(KIRQL NewIrql)
{
    ULONG64 Psr = HalpMaskInterrupts();
    KIRQL OldIrql = KeGetCurrentIrql();

    if (NewIrql < OldIrql || NewIrql > HIGH_LEVEL)
        KeBugCheckEx(IRQL_NOT_GREATER_OR_EQUAL, NewIrql, OldIrql, 0, 0);

    HalpSetIrql(NewIrql);
    HalpRestoreInterrupts(Psr);
    return OldIrql;
}

VOID
FASTCALL
KfLowerIrql(KIRQL NewIrql)
{
    ULONG64 Psr = HalpMaskInterrupts();
    KIRQL OldIrql = KeGetCurrentIrql();

    if (NewIrql > OldIrql)
        KeBugCheckEx(IRQL_NOT_LESS_OR_EQUAL, NewIrql, OldIrql, 0, 0);

    HalpSetIrql(NewIrql);
    HalpRestoreInterrupts(Psr);
}

VOID
NTAPI
KeRaiseIrql(KIRQL NewIrql, PKIRQL OldIrql)
{
    *OldIrql = KfRaiseIrql(NewIrql);
}

VOID
NTAPI
KeLowerIrql(KIRQL NewIrql)
{
    KfLowerIrql(NewIrql);
}

VOID
FASTCALL
HalRequestSoftwareInterrupt(KIRQL Request)
{
    ULONG64 Psr = HalpMaskInterrupts();
    PHALP_PROCESSOR_DATA Clock = HalpProcessorData();

    if (Request != DISPATCH_LEVEL && Request != APC_LEVEL)
        KeBugCheckEx(INVALID_SOFTWARE_INTERRUPT, Request, 0, 0, 0);

    /* A cancelled self-IPI may already be in the IRR. Coalesce requests here. */
    if (!(Clock->Pending & (1UL << Request)))
    {
        Clock->Pending |= 1UL << Request;
        HalpSendInterrupt(KeGetCurrentProcessorNumber(), HALP_VECTOR(Request));
    }
    HalpRestoreInterrupts(Psr);
}

VOID
FASTCALL
HalClearSoftwareInterrupt(KIRQL Request)
{
    ULONG64 Psr = HalpMaskInterrupts();

    if (Request == DISPATCH_LEVEL || Request == APC_LEVEL)
        HalpProcessorData()->Pending &= ~(1UL << Request);
    HalpRestoreInterrupts(Psr);
}
