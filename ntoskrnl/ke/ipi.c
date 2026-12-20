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

    if (Requests & (1 << IPI_APC))
        HalRequestSoftwareInterrupt(APC_LEVEL);
    if (Requests & (1 << IPI_DPC))
    {
        Prcb->DpcInterruptRequested = TRUE;
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }
    if (Requests & (1 << IPI_PACKET_READY))
    {
        PKPRCB Sender = (PKPRCB)Prcb->SignalDone;
        Sender->WorkerRoutine(Sender, (PVOID)Sender->CurrentPacket[0],
                              (PVOID)Sender->CurrentPacket[1], (PVOID)Sender->CurrentPacket[2]);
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
        PKPRCB Target = KiProcessorBlock[Cpu];
        while (InterlockedCompareExchangePointer((PVOID *)&Target->SignalDone, Sender, NULL))
            YieldProcessor();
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

#ifndef _M_AMD64
    InterlockedExchangePointer((PVOID *)&Prcb->SignalDone, NULL);
#endif
    InterlockedBitTestAndResetAffinity(&Sender->TargetSet, Prcb->Number);
}

static VOID
NTAPI
KiIpiGenericCallTarget(PKIPI_CONTEXT Packet, PVOID Function, PVOID Argument, PVOID Barrier)
{
    InterlockedDecrement((PLONG)Barrier);
    while (*(volatile ULONG *)Barrier)
        YieldProcessor();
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

    if (OldIrql < DISPATCH_LEVEL)
        KeRaiseIrql(DISPATCH_LEVEL, &Irql);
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
            YieldProcessor();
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
