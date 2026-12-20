/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IPI code for x64
 * COPYRIGHT:   Copyright 2023 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

VOID
FASTCALL
KiIpiSend(
    _In_ KAFFINITY TargetSet,
    _In_ ULONG IpiRequest)
{
    /* Check if we can send the IPI directly */
    if (IpiRequest == IPI_APC)
    {
        HalSendSoftwareInterrupt(TargetSet, APC_LEVEL);
    }
    else if (IpiRequest == IPI_DPC)
    {
        HalSendSoftwareInterrupt(TargetSet, DISPATCH_LEVEL);
    }
    else if (IpiRequest == IPI_FREEZE)
    {
        /* On x64 the freeze IPI is an NMI */
        HalSendNMI(TargetSet);
    }
    else
    {
        ASSERT(FALSE);
    }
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

    Sender->TargetSet = Targets;
    while (BitScanForwardAffinity(&Cpu, Remaining))
    {
        PKPRCB Target = KiProcessorBlock[Cpu];
        PKREQUEST_PACKET Packet = &Target->RequestMailbox[Sender->Number].RequestPacket;

        /* Each sender owns its mailbox until the target acknowledges it. */
        Packet->WorkerRoutine = Worker;
        Packet->CurrentPacket[0] = Function;
        Packet->CurrentPacket[1] = (PVOID)Argument;
        Packet->CurrentPacket[2] = Count;
        InterlockedOr64((PLONG64)&Target->SenderSummary, Sender->SetMember);
        Remaining &= ~AFFINITY_MASK(Cpu);
    }
    HalRequestIpi(Targets);
}

BOOLEAN
NTAPI
KiIpiServiceRoutine(PKTRAP_FRAME TrapFrame, PKEXCEPTION_FRAME ExceptionFrame)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    KAFFINITY Senders = InterlockedExchange64((PLONG64)&Prcb->SenderSummary, 0);
    ULONG Cpu;

    while (BitScanForwardAffinity(&Cpu, Senders))
    {
        PKREQUEST_PACKET Packet = &Prcb->RequestMailbox[Cpu].RequestPacket;
        PKIPI_WORKER Worker = Packet->WorkerRoutine;

        Worker(KiProcessorBlock[Cpu], Packet->CurrentPacket[0], Packet->CurrentPacket[1], Packet->CurrentPacket[2]);
        Senders &= ~AFFINITY_MASK(Cpu);
    }
    return TRUE;
}
#endif
