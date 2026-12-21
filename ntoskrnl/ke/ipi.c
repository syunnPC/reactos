/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ke/ipi.c
 * PURPOSE:         Inter-Processor Packet Interface
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern KSPIN_LOCK KiReverseStallIpiLock;

/* PRIVATE FUNCTIONS *********************************************************/

#ifndef _M_AMD64
#ifdef CONFIG_SMP
static volatile LONG KiPacketSenders[MAXIMUM_PROCESSORS];
#endif

VOID
FASTCALL
KiIpiSend(KAFFINITY Targets, ULONG Request)
{
#ifdef CONFIG_SMP
    KAFFINITY Remaining = Targets;
    ULONG Cpu;

    while (BitScanForwardAffinity(&Cpu, Remaining))
    {
        InterlockedBitTestAndSet((PLONG)&KiProcessorBlock[Cpu]->RequestSummary, Request);
        Remaining &= ~AFFINITY_MASK(Cpu);
    }
    HalRequestIpi(Targets);
#endif
}

BOOLEAN
NTAPI
KiIpiServiceRoutine(PKTRAP_FRAME TrapFrame, PKEXCEPTION_FRAME ExceptionFrame)
{
#ifdef CONFIG_SMP
    PKPRCB Prcb = KeGetCurrentPrcb();
    ULONG Requests = InterlockedExchange((PLONG)&Prcb->RequestSummary, 0);

#ifdef _M_IX86
    if (Requests & (1 << IPI_FREEZE))
        KiProcessorFreezeHandler(TrapFrame, ExceptionFrame);
#endif
    if (Requests & (1 << IPI_APC))
        HalRequestSoftwareInterrupt(APC_LEVEL);
    if (Requests & (1 << IPI_DPC))
    {
        Prcb->DpcInterruptRequested = TRUE;
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }
    if (Requests & (1 << IPI_PACKET_READY))
    {
        KAFFINITY Senders = InterlockedExchange(&KiPacketSenders[Prcb->Number], 0);
        ULONG Cpu;

        while (BitScanForwardAffinity(&Cpu, Senders))
        {
            PKPRCB Sender = KiProcessorBlock[Cpu];
            Sender->WorkerRoutine(Sender, (PVOID)Sender->CurrentPacket[0],
                                  (PVOID)Sender->CurrentPacket[1], (PVOID)Sender->CurrentPacket[2]);
            Senders &= ~AFFINITY_MASK(Cpu);
        }
    }
#endif
    return TRUE;
}

#ifdef CONFIG_SMP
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
    KAFFINITY Remaining = Targets;
    ULONG Cpu;

    Sender->WorkerRoutine = Worker;
    Sender->CurrentPacket[0] = Function;
    Sender->CurrentPacket[1] = (PVOID)Argument;
    Sender->CurrentPacket[2] = Count;
    Sender->TargetSet = Targets;
    while (BitScanForwardAffinity(&Cpu, Remaining))
    {
        /* Each sender retains its packet until every target acknowledges it. */
        InterlockedBitTestAndSet(&KiPacketSenders[Cpu], Sender->Number);
        Remaining &= ~AFFINITY_MASK(Cpu);
    }
    KiIpiSend(Targets, IPI_PACKET_READY);
}
#endif
#endif

#ifdef CONFIG_SMP
VOID
FASTCALL
KiIpiSignalPacketDone(PKIPI_CONTEXT Packet)
{
    PKPRCB Sender = Packet;
    PKPRCB Prcb = KeGetCurrentPrcb();

    InterlockedBitTestAndResetAffinity(&Sender->TargetSet, Prcb->Number);
}

static VOID
NTAPI
KiIpiGenericCallTarget(PKIPI_CONTEXT Packet, PVOID Function, PVOID Argument, PVOID Barrier)
{
    InterlockedDecrement((PLONG)Barrier);
    while (*(volatile ULONG *)Barrier)
    {
        KiCheckForFreeze();
        YieldProcessor();
    }
    KeMemoryBarrier();
    ((PKIPI_BROADCAST_WORKER)Function)((ULONG_PTR)Argument);
    KiIpiSignalPacketDone(Packet);
}
#endif

/* PUBLIC FUNCTIONS **********************************************************/

ULONG_PTR
NTAPI
KeIpiGenericCall(PKIPI_BROADCAST_WORKER Function, ULONG_PTR Argument)
{
    ULONG_PTR Result;
    KIRQL OldIrql = KeGetCurrentIrql();
    KIRQL Irql;
#ifdef CONFIG_SMP
    PKPRCB Prcb;
    KAFFINITY Targets, Remaining;
    volatile ULONG Count = 1;
#endif

    if (OldIrql < SYNCH_LEVEL)
        KeRaiseIrql(SYNCH_LEVEL, &Irql);
    KeAcquireSpinLockAtDpcLevel(&KiReverseStallIpiLock);
#ifdef CONFIG_SMP
    Prcb = KeGetCurrentPrcb();
    Targets = KeActiveProcessors & ~Prcb->SetMember;
    if (Targets)
    {
        for (Remaining = Targets; Remaining; Remaining &= Remaining - 1)
            ++Count;
        KiIpiSendPacket(Targets, KiIpiGenericCallTarget, Function, Argument, (PULONG)&Count);
        while (Count != 1)
        {
            KiCheckForFreeze();
            YieldProcessor();
        }
    }
#endif
    KeRaiseIrql(IPI_LEVEL, &Irql);
#ifdef CONFIG_SMP
    InterlockedDecrement((PLONG)&Count);
#endif
    Result = Function(Argument);
#ifdef CONFIG_SMP
    KiIpiStallOnPacketTargets(Prcb);
#endif
    KeReleaseSpinLockFromDpcLevel(&KiReverseStallIpiLock);
    KeLowerIrql(OldIrql);
    return Result;
}

#if defined(_M_AMD64) || defined(_M_IX86)
extern volatile LONG KiTbFlushTimeStamp;

typedef struct _KI_TB_RANGE
{
    PVOID Base;
    SIZE_T Count;
    BOOLEAN KernelSpace;
} KI_TB_RANGE;

static
VOID
KiFlushLocalRange(_In_ const KI_TB_RANGE *Range)
{
    SIZE_T i;

    if (Range->Count <= KE_TB_FLUSH_RANGE_LIMIT)
    {
        for (i = 0; i < Range->Count; ++i)
            __invlpg((PUCHAR)Range->Base + (i << PAGE_SHIFT));
    }
    else if (Range->KernelSpace)
        KeFlushCurrentTb();
    else
        __writecr3(__readcr3());
}

#ifdef CONFIG_SMP
static
VOID
NTAPI
KiFlushTargetTb(
    _In_ PKIPI_CONTEXT Packet,
    _In_ PVOID Unused,
    _In_ PVOID Argument,
    _In_ PVOID Unused2)
{
    KiFlushLocalRange(Argument);
    KiIpiSignalPacketDone(Packet);
}
#endif

VOID
NTAPI
KeFlushRangeTb(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T PageCount,
    _In_ BOOLEAN AllProcessors,
    _In_ BOOLEAN KernelSpace)
{
    KI_TB_RANGE Range = {BaseAddress, PageCount, KernelSpace};
#ifdef CONFIG_SMP
    PKPRCB Prcb = NULL;
    KIRQL OldIrql = KeGetCurrentIrql();
    KAFFINITY Targets = 0;
#endif

    if (!PageCount)
        return;

#ifdef CONFIG_SMP
    /* A sender must remain on this CPU and be able to service incoming IPIs. */
    if (AllProcessors && KeNumberProcessors > 1 && OldIrql < IPI_LEVEL &&
        (__readeflags() & EFLAGS_INTERRUPT_MASK))
    {
        if (OldIrql < SYNCH_LEVEL)
            KeRaiseIrqlToSynchLevel();
        Prcb = KeGetCurrentPrcb();
        Targets = KeActiveProcessors & ~Prcb->SetMember;
        if (!KernelSpace)
        {
            /* Publish the PTE stores before sampling the active set. A CPU
             * joining after this snapshot loads CR3 after setting its bit. */
            KeMemoryBarrier();
            Targets &= PsGetCurrentProcess()->Pcb.ActiveProcessors;
        }
        if (Targets)
            KiIpiSendPacket(Targets, KiFlushTargetTb, NULL, (ULONG_PTR)&Range, NULL);
    }
#endif

    KiFlushLocalRange(&Range);

#ifdef CONFIG_SMP
    /* The packet references our stack until the last target acknowledges. */
    if (Targets)
        KiIpiStallOnPacketTargets(Prcb);
    if (Prcb && OldIrql < SYNCH_LEVEL)
        KeLowerIrql(OldIrql);
#endif
}

VOID
NTAPI
KeFlushSingleTb(
    _In_ PVOID Address,
    _In_ BOOLEAN AllProcessors)
{
    KeFlushRangeTb(Address, 1, AllProcessors, Address >= MmSystemRangeStart);
}

VOID
NTAPI
KeFlushEntireTb(
    _In_ BOOLEAN Invalid,
    _In_ BOOLEAN AllProcessors)
{
    KeFlushRangeTb(NULL, KE_TB_FLUSH_RANGE_LIMIT + 1, AllProcessors, TRUE);
    InterlockedIncrement(&KiTbFlushTimeStamp);
}
#elif defined(_M_ARM)
VOID
NTAPI
KeFlushRangeTb(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T PageCount,
    _In_ BOOLEAN AllProcessors,
    _In_ BOOLEAN KernelSpace)
{
    UNREFERENCED_PARAMETER(BaseAddress);
    UNREFERENCED_PARAMETER(KernelSpace);
    if (PageCount)
        KeFlushEntireTb(TRUE, AllProcessors);
}
#endif
