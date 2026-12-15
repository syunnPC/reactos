/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 interrupt objects and shared vector dispatch
 */

#include <ntoskrnl.h>

static
VOID
NTAPI
KiArm64DeviceInterrupt(
    _In_ PKTRAP_FRAME Trap,
    _In_ ULONG Vector)
{
    PKINTERRUPT First = KeGetCurrentPrcb()->InterruptObject[Vector];
    PKINTERRUPT Interrupt = First;
    KIRQL Irql;
    BOOLEAN Handled;

    do
    {
        Irql = KfRaiseIrql(Interrupt->SynchronizeIrql);
        KeAcquireSpinLockAtDpcLevel(Interrupt->ActualLock);
        Interrupt->TrapFrame = Trap;
        Interrupt->DispatchCount++;
        Handled = Interrupt->ServiceRoutine(Interrupt, Interrupt->ServiceContext);
        if (Handled)
            Interrupt->ServiceCount++;
        Interrupt->TrapFrame = NULL;
        KeReleaseSpinLockFromDpcLevel(Interrupt->ActualLock);
        KeLowerIrql(Irql);
        if (Handled && Interrupt->Mode == LevelSensitive)
            break;
        Interrupt = CONTAINING_RECORD(Interrupt->InterruptListEntry.Flink, KINTERRUPT, InterruptListEntry);
    } while (Interrupt != First);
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
    PKIPCR Pcr;
    PKINTERRUPT First;
    ULONG Vector = Interrupt->Vector;
    KIRQL OldIrql;

    if (Vector < 32 || Vector >= RTL_NUMBER_OF(Pcr->Idt) || (ULONG)Interrupt->Number >= KeNumberProcessors ||
        Interrupt->SynchronizeIrql < Interrupt->Irql)
        return FALSE;

    KeSetSystemAffinityThread((KAFFINITY)1 << Interrupt->Number);
    OldIrql = KfRaiseIrql(HIGH_LEVEL);
    Pcr = (PKIPCR)KeGetPcr();
    First = Pcr->Prcb.InterruptObject[Vector];
    if (!Interrupt->Connected)
    {
        if (!First && !Pcr->Idt[Vector])
        {
            Pcr->Prcb.InterruptObject[Vector] = Interrupt;
            Pcr->Idt[Vector] = KiArm64DeviceInterrupt;
            Interrupt->Connected = HalEnableSystemInterrupt(Vector, Interrupt->Irql, Interrupt->Mode);
            if (!Interrupt->Connected)
            {
                Pcr->Prcb.InterruptObject[Vector] = NULL;
                Pcr->Idt[Vector] = NULL;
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
    PKIPCR Pcr;
    KIRQL OldIrql;

    if (!Interrupt->Connected)
        return FALSE;
    KeSetSystemAffinityThread((KAFFINITY)1 << Interrupt->Number);
    OldIrql = KfRaiseIrql(HIGH_LEVEL);
    Pcr = (PKIPCR)KeGetPcr();
    if (Interrupt->Connected)
    {
        if (IsListEmpty(&Interrupt->InterruptListEntry))
        {
            HalDisableSystemInterrupt(Vector, Interrupt->Irql);
            Pcr->Idt[Vector] = NULL;
            Pcr->Prcb.InterruptObject[Vector] = NULL;
        }
        else
        {
            if (Pcr->Prcb.InterruptObject[Vector] == Interrupt)
            {
                Pcr->Prcb.InterruptObject[Vector] =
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
