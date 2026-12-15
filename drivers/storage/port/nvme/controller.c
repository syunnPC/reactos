/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Controller initialization, admin commands and namespace discovery
 */

#include "nvme.h"

#define NVME_ADMIN_TIMEOUT  30000
#define NVME_ADMIN_FAILED   0xffff

static
BOOLEAN
NvmeWait(PNVME_ADAPTER Adapter, ULONG Mask, ULONG Expected, ULONG Milliseconds)
{
    LARGE_INTEGER Delay;
    ULONGLONG Limit = KeQueryInterruptTime() + Milliseconds * 10000ULL;

    Delay.QuadPart = -10000;
    do
    {
        ULONG Status = NvmeRead(Adapter, NVME_CSTS);
        if (Status == MAXULONG)
            return FALSE;
        if ((Status & Mask) == Expected)
            return TRUE;
        if (Expected && (Status & NVME_CSTS_FATAL))
            return FALSE;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    } while (KeQueryInterruptTime() < Limit);
    return FALSE;
}

BOOLEAN
NvmeDisable(PNVME_ADAPTER Adapter, BOOLEAN Shutdown)
{
    ULONG Control = NvmeRead(Adapter, NVME_CC);

    Adapter->Enabled = FALSE;
    if (Control == MAXULONG)
        return FALSE;

    NvmeWrite(Adapter, NVME_INTMS, MAXULONG);
    if (Control & NVME_CC_ENABLE)
    {
        if (Shutdown)
        {
            NvmeWrite(Adapter, NVME_CC, Control | NVME_CC_SHN);
            NvmeWait(Adapter, NVME_CSTS_SHST, NVME_CSTS_DONE, max(5000, Adapter->Timeout));
        }

        NvmeWrite(Adapter, NVME_CC, 0);
    }
    return NvmeWait(Adapter, NVME_CSTS_READY, 0, Adapter->Timeout);
}

VOID
NvmeSubmit(PNVME_ADAPTER Adapter, PNVME_QUEUE Queue, PNVME_COMMAND Command)
{
    Queue->Sq[Queue->Tail] = *Command;
    if (++Queue->Tail == Queue->Depth)
        Queue->Tail = 0;
    KeMemoryBarrier();
    NvmeWrite(Adapter, Queue->SqDoorbell, Queue->Tail);
}

static
USHORT
NvmeAdmin(PNVME_ADAPTER Adapter, UCHAR Opcode, ULONG Nsid, ULONGLONG Prp, ULONG Dword10, ULONG Dword11)
{
    PNVME_QUEUE Queue = &Adapter->Admin;
    volatile NVME_COMPLETION *Cqe = Queue->Cq + Queue->Head;
    NVME_COMMAND Cmd = {0};
    ULONGLONG Limit;
    LARGE_INTEGER Delay;
    USHORT Status;

    Cmd.Opcode = Opcode;
    Cmd.Nsid = Nsid;
    Cmd.Cid = Queue->Tail;
    Cmd.Prp1 = Prp;
    Cmd.Dword10 = Dword10;
    Cmd.Dword11 = Dword11;
    NvmeSubmit(Adapter, Queue, &Cmd);

    Limit = KeQueryInterruptTime() + NVME_ADMIN_TIMEOUT * 10000ULL;
    Delay.QuadPart = -10000;
    while (!NvmeReady(Queue))
    {
        if (Adapter->Stopping || (NvmeRead(Adapter, NVME_CSTS) & NVME_CSTS_FATAL) || KeQueryInterruptTime() >= Limit)
        {
            DPRINT1("nvme: admin opcode %x timed out or controller stopped\n", Opcode);
            return NVME_ADMIN_FAILED;
        }
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    KeMemoryBarrier();
    if (Cqe->Cid != Cmd.Cid || Cqe->SqId != 0)
        return NVME_ADMIN_FAILED;

    Status = (Cqe->Status >> 1) & 0x7ff;
    NvmeAdvance(Queue);
    NvmeWrite(Adapter, Queue->CqDoorbell, Queue->Head);
    return Status;
}

static
BOOLEAN
NvmeIdentifyNamespace(PNVME_ADAPTER Adapter, ULONG Id)
{
    PUCHAR Data = Adapter->Dma + NVME_DATA_OFFSET(Adapter);
    PNVME_NAMESPACE Ns = &Adapter->Namespaces[Adapter->NamespaceCount];
    USHORT Status;

    Status = NvmeAdmin(Adapter, NVME_ADMIN_IDENTIFY, Id, Adapter->Physical + NVME_DATA_OFFSET(Adapter), 0, 0);
    if (Status)
        return Status == 0x0b; /* Inactive NSID during sequential enumeration */

    if (NvmeDecodeNamespace(Ns, Id, Data) && (1UL << Ns->BlockShift) <= Adapter->MaxTransfer)
    {
        DPRINT1(
            "nvme: NSID %lu, %I64u blocks of %lu bytes, LUN %lu\n", Id, Ns->Blocks, 1UL << Ns->BlockShift,
            Adapter->NamespaceCount);
        Adapter->NamespaceCount++;
    }
    return TRUE;
}

static
BOOLEAN
NvmeDiscover(PNVME_ADAPTER Adapter)
{
    PUCHAR Data = Adapter->Dma + NVME_DATA_OFFSET(Adapter);
    PULONG Ids = (PULONG)(Adapter->Dma + NVME_BUFFER_OFFSET(Adapter));
    ULONG Last = 0, Count, Index;
    USHORT Status;

    if (NvmeAdmin(Adapter, NVME_ADMIN_IDENTIFY, 0, Adapter->Physical + NVME_DATA_OFFSET(Adapter), 1, 0))
    {
        return FALSE;
    }

    RtlCopyMemory(Adapter->Serial, Data + 4, sizeof(Adapter->Serial));
    RtlCopyMemory(Adapter->Model, Data + 24, sizeof(Adapter->Model));
    RtlCopyMemory(Adapter->Revision, Data + 64, sizeof(Adapter->Revision));
    RtlCopyMemory(&Count, Data + 516, sizeof(Count));
    Adapter->WriteCache = Data[525] & 1;
    Adapter->MaxTransfer = NVME_TRANSFER;
    if (Data[77] && Data[77] < 6)
        Adapter->MaxTransfer = min(NVME_TRANSFER, Adapter->PageSize << Data[77]);

    Adapter->NamespaceCount = 0;
    if (Adapter->Version >= 0x10200)
    {
        while (Last < Count && Adapter->NamespaceCount < NVME_LUNS)
        {
            Status =
                NvmeAdmin(Adapter, NVME_ADMIN_IDENTIFY, Last, Adapter->Physical + NVME_BUFFER_OFFSET(Adapter), 2, 0);
            if (!Last && (Status == 1 || Status == 2))
                break;
            if (Status)
                return FALSE;

            for (Index = 0; Index < 1024 && Adapter->NamespaceCount < NVME_LUNS; Index++)
            {
                if (!Ids[Index])
                    return TRUE;
                if (Ids[Index] <= Last || Ids[Index] == MAXULONG)
                    return FALSE;
                Last = Ids[Index];
                if (!NvmeIdentifyNamespace(Adapter, Last))
                    return FALSE;
            }
        }
        if (Last)
            return TRUE;
    }

    /* Before NVMe 1.2 there was no Identify Active Namespace ID List. */
    while (Last < Count && Last < MAXULONG - 1 && Adapter->NamespaceCount < NVME_LUNS)
    {
        if (!NvmeIdentifyNamespace(Adapter, ++Last))
            return FALSE;
    }
    return TRUE;
}

static
VOID
NvmeInitQueue(PNVME_ADAPTER Adapter, PNVME_QUEUE Queue, ULONG Id)
{
    ULONG Offset = 2 * Id * Adapter->PageSize;

    Queue->Sq = (PNVME_COMMAND)(Adapter->Dma + Offset);
    Queue->Cq = (PNVME_COMPLETION)(Adapter->Dma + Offset + Adapter->PageSize);
    Queue->Head = Queue->Tail = 0;
    Queue->Phase = 1;
    Queue->Depth = (USHORT)Adapter->Depth;
    Queue->SqDoorbell = NVME_DOORBELL + 2 * Id * Adapter->Stride;
    Queue->CqDoorbell = Queue->SqDoorbell + Adapter->Stride;
}

BOOLEAN
NvmeStart(PNVME_ADAPTER Adapter, BOOLEAN Discover)
{
    ULONG Size = Adapter->Depth - 1;
    ULONG Mps = (NvmeRead(Adapter, NVME_CAP + 4) >> 16) & 15;
    ULONGLONG Base = Adapter->Physical;

    RtlZeroMemory(Adapter->Dma, NVME_DATA_OFFSET(Adapter));
    NvmeInitQueue(Adapter, &Adapter->Admin, 0);
    NvmeInitQueue(Adapter, &Adapter->Io, 1);

    NvmeWrite(Adapter, NVME_AQA, Size | (Size << 16));
    NvmeWrite(Adapter, NVME_ASQ, (ULONG)Base);
    NvmeWrite(Adapter, NVME_ASQ + 4, (ULONG)(Base >> 32));
    Base += Adapter->PageSize;
    NvmeWrite(Adapter, NVME_ACQ, (ULONG)Base);
    NvmeWrite(Adapter, NVME_ACQ + 4, (ULONG)(Base >> 32));

    /* NVM command set, round robin, 64-byte SQEs and 16-byte CQEs. */
    Adapter->Enabled = TRUE;
    NvmeWrite(Adapter, NVME_CC, (4 << 20) | (6 << 16) | (Mps << 7) | NVME_CC_ENABLE);
    if (!NvmeWait(Adapter, NVME_CSTS_READY | NVME_CSTS_FATAL, NVME_CSTS_READY, Adapter->Timeout))
        return FALSE;

    NvmeWrite(Adapter, NVME_INTMS, MAXULONG);
    if (Discover && !NvmeDiscover(Adapter))
        return FALSE;

    /* Request one queue pair, then create the CQ before its associated SQ. */
    Base += Adapter->PageSize;
    Size = (Size << 16) | 1;
    if (NvmeAdmin(Adapter, NVME_ADMIN_SET_FEATURES, 0, 0, 7, 0) ||
        NvmeAdmin(Adapter, NVME_ADMIN_CREATE_CQ, 0, Base + Adapter->PageSize, Size, Adapter->Poll ? 1 : 3) ||
        NvmeAdmin(Adapter, NVME_ADMIN_CREATE_SQ, 0, Base, Size, (1 << 16) | 1))
    {
        return FALSE;
    }
    return TRUE;
}

BOOLEAN
NvmeConfigure(PNVME_ADAPTER Adapter, PPORT_CONFIGURATION_INFORMATION Config)
{
    PACCESS_RANGE Bar = &(*Config->AccessRanges)[0];
    ULONG Low, High, Length, Offset;
    PUCHAR Dma;
    STOR_PHYSICAL_ADDRESS Address;

    if (!Bar->RangeInMemory || Bar->RangeLength < NVME_DOORBELL + 16)
        return FALSE;

    Adapter->Registers =
        StorPortGetDeviceBase(Adapter, PCIBus, Config->SystemIoBusNumber, Bar->RangeStart, Bar->RangeLength, FALSE);
    if (!Adapter->Registers)
        return FALSE;

    Low = NvmeRead(Adapter, NVME_CAP);
    High = NvmeRead(Adapter, NVME_CAP + 4);
    Adapter->Version = NvmeRead(Adapter, NVME_VERSION);
    Adapter->Stride = 4 << (High & 15);
    Adapter->PageSize = 4096UL << ((High >> 16) & 15);
    Adapter->Depth = min(NVME_DEPTH, (Low & 0xffff) + 1);
    Adapter->Timeout = max(1, Low >> 24) * 500;
    Adapter->Poll = !Config->BusInterruptLevel && !Config->BusInterruptVector;

    if (Low == MAXULONG || !(High & (1 << 5)) || Adapter->Depth < 2 ||
        Bar->RangeLength < NVME_DOORBELL + 3 * Adapter->Stride + sizeof(ULONG))
    {
        return FALSE;
    }

    Config->NumberOfBuses = 1;
    Config->MaximumNumberOfTargets = 1;
    Config->MaximumNumberOfLogicalUnits = NVME_LUNS;
    Config->MaximumTransferLength = NVME_TRANSFER;
    Config->NumberOfPhysicalBreaks = BYTES_TO_PAGES(NVME_TRANSFER) + 1;
    Config->AlignmentMask = 3;
    Config->Dma64BitAddresses = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;
    Config->Master = TRUE;
    Config->ScatterGather = TRUE;
    Config->CachesData = TRUE;
    Config->SynchronizationModel = StorSynchronizeFullDuplex;

    Length = NVME_BUFFER_OFFSET(Adapter) + NVME_TRANSFER;
    Dma = StorPortGetUncachedExtension(Adapter, Config, Length + Adapter->PageSize - 1);
    if (!Dma)
        return FALSE;

    Address = StorPortGetPhysicalAddress(Adapter, NULL, Dma, &Low);
    Offset = (0 - Address.LowPart) & (Adapter->PageSize - 1);
    if (Low < Length + Offset)
        return FALSE;
    Adapter->Dma = Dma + Offset;
    Adapter->Physical = Address.QuadPart + Offset;
    return TRUE;
}
