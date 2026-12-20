/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 interprocessor requests and broadcast calls
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

extern KSPIN_LOCK KiReverseStallIpiLock;

VOID
FASTCALL
KiIpiSend(KAFFINITY Targets, ULONG Request)
{
    ULONG Cpu;
    PKPRCB Prcb = KeGetCurrentPrcb();

    for (Cpu = 0; Cpu < KeNumberProcessors; Cpu++)
    {
        if (Targets & AFFINITY_MASK(Cpu))
            InterlockedOr64((PLONG64)&KiProcessorBlock[Cpu]->RequestSummary, 1ULL << Request);
    }
#ifdef CONFIG_SMP
    if (Targets & ~Prcb->SetMember)
        HalRequestIpi(Targets & ~Prcb->SetMember);
#endif
    if (Targets & Prcb->SetMember)
    {
        KIRQL OldIrql = KfRaiseIrql(IPI_LEVEL);
        KiIpiServiceRoutine(NULL, NULL);
        KeLowerIrql(OldIrql);
    }
}

BOOLEAN
NTAPI
KiIpiServiceRoutine(PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKPRCB Sender;
    ULONG64 Requests;

    Requests = InterlockedExchange64((PLONG64)&Prcb->RequestSummary, 0);
    if (Requests & (1ULL << IPI_FREEZE))
        KiProcessorFreezeHandler(Trap, Exception);
    if (Requests & (1ULL << IPI_APC))
        HalRequestSoftwareInterrupt(APC_LEVEL);
    if (Requests & (1ULL << IPI_DPC))
    {
        Prcb->DpcInterruptRequested = TRUE;
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }
    if (Requests & (1ULL << IPI_PACKET_READY))
    {
        Sender = Prcb->SignalDone;
        Sender->WorkerRoutine(Sender, Sender->CurrentPacket[0], Sender->CurrentPacket[1], Sender->CurrentPacket[2]);
    }
    return Requests != 0;
}

#ifdef CONFIG_SMP
static
VOID
KiIpiWait(_In_ PKPRCB Prcb)
{
    const ULONG64 Freeze = 1ULL << IPI_FREEZE;

    /* A freeze IPI cannot preempt another IPI. Consume only its request
     * bit so the interrupt handler can still process queued work. */
    if (Prcb->RequestSummary & Freeze)
    {
        BOOLEAN Enabled = KeDisableInterrupts();
        if (InterlockedAnd64((PLONG64)&Prcb->RequestSummary, ~Freeze) & Freeze)
            KiProcessorFreezeHandler(NULL, NULL);
        KeRestoreInterrupts(Enabled);
    }
    YieldProcessor();
}

VOID
NTAPI
KiIpiSendPacket(
    KAFFINITY Targets,
    PKIPI_WORKER Worker,
    PKIPI_BROADCAST_WORKER Function,
    ULONG_PTR Argument,
    PULONG Count)
{
    PKPRCB Sender = KeGetCurrentPrcb();
    ULONG Cpu;

    Sender->WorkerRoutine = Worker;
    Sender->CurrentPacket[0] = Function;
    Sender->CurrentPacket[1] = (PVOID)Argument;
    Sender->CurrentPacket[2] = Count;
    Sender->TargetSet = Targets;
    for (Cpu = 0; Cpu < KeNumberProcessors; Cpu++)
    {
        if (Targets & AFFINITY_MASK(Cpu))
        {
            PKPRCB Target = KiProcessorBlock[Cpu];
            while (InterlockedCompareExchangePointer((PVOID *)&Target->SignalDone, Sender, NULL))
                KiIpiWait(Sender);
        }
    }
    KiIpiSend(Targets, IPI_PACKET_READY);
}

VOID
FASTCALL
KiIpiSignalPacketDone(PKIPI_CONTEXT Packet)
{
    PKPRCB Sender = Packet;
    PKPRCB Prcb = KeGetCurrentPrcb();

    InterlockedExchangePointer((PVOID *)&Prcb->SignalDone, NULL);
    InterlockedAnd64((PLONG64)&Sender->TargetSet, ~Prcb->SetMember);
}

static
VOID
NTAPI
KiIpiGenericCallTarget(PKIPI_CONTEXT Packet, PVOID Function, PVOID Argument, PVOID Barrier)
{
    PKPRCB Prcb = KeGetCurrentPrcb();

    InterlockedDecrement((PLONG)Barrier);
    while (*(volatile ULONG *)Barrier)
        KiIpiWait(Prcb);
    KeMemoryBarrier();
    ((PKIPI_BROADCAST_WORKER)Function)((ULONG_PTR)Argument);
    KiIpiSignalPacketDone(Packet);
}
#endif

ULONG_PTR
NTAPI
KeIpiGenericCall(PKIPI_BROADCAST_WORKER Function, ULONG_PTR Argument)
{
    ULONG_PTR Result;
    KIRQL Irql = KeGetCurrentIrql();
#ifdef CONFIG_SMP
    PKPRCB Prcb;
    KAFFINITY Targets;
    volatile ULONG Count;
#endif

    if (Irql < DISPATCH_LEVEL)
        KfRaiseIrql(DISPATCH_LEVEL);
    KeAcquireSpinLockAtDpcLevel(&KiReverseStallIpiLock);
#ifdef CONFIG_SMP
    Prcb = KeGetCurrentPrcb();
    Targets = KeActiveProcessors & ~Prcb->SetMember;
    Count = __builtin_popcountll(Targets) + 1;
    if (Targets)
    {
        KiIpiSendPacket(Targets, KiIpiGenericCallTarget, Function, Argument, (PULONG)&Count);
        while (Count != 1)
            KiIpiWait(Prcb);
    }
#endif
    KfRaiseIrql(IPI_LEVEL);
#ifdef CONFIG_SMP
    InterlockedDecrement((PLONG)&Count);
#endif
    Result = Function(Argument);
#ifdef CONFIG_SMP
    while (Prcb->TargetSet)
        KiIpiWait(Prcb);
    KeMemoryBarrier();
#endif
    KeReleaseSpinLockFromDpcLevel(&KiReverseStallIpiLock);
    KeLowerIrql(Irql);
    return Result;
}
