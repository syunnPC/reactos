/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 local SAPIC interrupts and interrupt objects
 */

#include <ntoskrnl.h>

VOID NTAPI
HalpDispatchInterrupt(ULONG Vector, PKTRAP_FRAME Trap);

VOID
KiIa64ExternalInterrupt(_Inout_ PKTRAP_FRAME Trap)
{
    ULONG64 Vector;

    __asm__ __volatile__("mov %0 = cr.ivr;; srlz.d;;" : "=r" (Vector) :: "memory");
    if (Vector == 15)
        return;

    /* A dispatch interrupt can switch threads. Retire the local vector
     * before handing priority and any I/O SAPIC acknowledgement to HAL. */
    __asm__ __volatile__("mov cr.eoi = r0;; srlz.d;;" ::: "memory");
    HalpDispatchInterrupt((ULONG)Vector, Trap);
}

VOID
NTAPI
KeInitializeInterrupt(
    PKINTERRUPT Interrupt,
    PKSERVICE_ROUTINE ServiceRoutine,
    PVOID ServiceContext,
    PKSPIN_LOCK SpinLock,
    ULONG Vector,
    KIRQL Irql,
    KIRQL SynchronizeIrql,
    KINTERRUPT_MODE Mode,
    BOOLEAN ShareVector,
    CHAR ProcessorNumber,
    BOOLEAN FloatingSave)
{
    RtlZeroMemory(Interrupt, sizeof(*Interrupt));
    Interrupt->Type = InterruptObject;
    Interrupt->Size = sizeof(*Interrupt);
    InitializeListHead(&Interrupt->InterruptListEntry);
    Interrupt->ServiceRoutine = ServiceRoutine;
    Interrupt->ServiceContext = ServiceContext;
    KeInitializeSpinLock(&Interrupt->SpinLock);
    Interrupt->ActualLock = SpinLock ? SpinLock : &Interrupt->SpinLock;
    Interrupt->Vector = Vector;
    Interrupt->Irql = Irql;
    Interrupt->SynchronizeIrql = SynchronizeIrql;
    Interrupt->Mode = Mode;
    Interrupt->ShareVector = ShareVector;
    Interrupt->Number = ProcessorNumber;
    Interrupt->FloatingSave = FloatingSave;
}

BOOLEAN
NTAPI
KeConnectInterrupt(PKINTERRUPT Interrupt)
{
    PKPRCB Prcb;
    PKINTERRUPT First;
    ULONG Vector = Interrupt->Vector;
    KIRQL OldIrql;

    if (Vector < (DEVICE_LEVEL_BASE << 4) || Vector >= RTL_NUMBER_OF(Prcb->InterruptObject) ||
        (ULONG)Interrupt->Number >= KeNumberProcessors || Interrupt->SynchronizeIrql < Interrupt->Irql)
        return FALSE;

    KeSetSystemAffinityThread((KAFFINITY)1 << Interrupt->Number);
    OldIrql = KfRaiseIrql(HIGH_LEVEL);
    Prcb = KeGetCurrentPrcb();
    First = Prcb->InterruptObject[Vector];
    if (!Interrupt->Connected)
    {
        if (!First)
        {
            Prcb->InterruptObject[Vector] = Interrupt;
            Interrupt->Connected = HalEnableSystemInterrupt(Vector, Interrupt->Irql, Interrupt->Mode);
            if (!Interrupt->Connected)
            {
                Prcb->InterruptObject[Vector] = NULL;
            }
        }
        else if (
            First && First->ShareVector && Interrupt->ShareVector && First->Mode == Interrupt->Mode &&
            First->Irql == Interrupt->Irql)
        {
            InsertTailList(&First->InterruptListEntry, &Interrupt->InterruptListEntry);
            Interrupt->Connected = TRUE;
        }
    }
    KeLowerIrql(OldIrql);
    KeRevertToUserAffinityThread();
    return Interrupt->Connected;
}

BOOLEAN
NTAPI
KeDisconnectInterrupt(PKINTERRUPT Interrupt)
{
    ULONG Vector = Interrupt->Vector;
    PKPRCB Prcb;
    KIRQL OldIrql;

    if (!Interrupt->Connected)
        return FALSE;
    KeSetSystemAffinityThread((KAFFINITY)1 << Interrupt->Number);
    OldIrql = KfRaiseIrql(HIGH_LEVEL);
    Prcb = KeGetCurrentPrcb();
    if (Interrupt->Connected)
    {
        if (IsListEmpty(&Interrupt->InterruptListEntry))
        {
            HalDisableSystemInterrupt(Vector, Interrupt->Irql);
            Prcb->InterruptObject[Vector] = NULL;
        }
        else
        {
            if (Prcb->InterruptObject[Vector] == Interrupt)
            {
                Prcb->InterruptObject[Vector] =
                    CONTAINING_RECORD(Interrupt->InterruptListEntry.Flink, KINTERRUPT, InterruptListEntry);
            }
            RemoveEntryList(&Interrupt->InterruptListEntry);
            InitializeListHead(&Interrupt->InterruptListEntry);
        }
        Interrupt->Connected = FALSE;
    }
    KeLowerIrql(OldIrql);
    KeRevertToUserAffinityThread();
    return TRUE;
}

BOOLEAN
NTAPI
KeSynchronizeExecution(
    PKINTERRUPT Interrupt,
    PKSYNCHRONIZE_ROUTINE Routine,
    PVOID Context)
{
    KIRQL OldIrql = KeAcquireInterruptSpinLock(Interrupt);
    BOOLEAN Result = Routine(Context);
    KeReleaseInterruptSpinLock(Interrupt, OldIrql);
    return Result;
}
