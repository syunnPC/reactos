/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NVM Express queue entries and physical region pages
 */

#pragma once

#define NVME_ADMIN_CREATE_SQ    0x01
#define NVME_ADMIN_CREATE_CQ    0x05
#define NVME_ADMIN_IDENTIFY     0x06
#define NVME_ADMIN_SET_FEATURES 0x09
#define NVME_IO_FLUSH           0x00
#define NVME_IO_WRITE           0x01
#define NVME_IO_READ            0x02

typedef struct _NVME_COMMAND
{
    UCHAR Opcode;
    UCHAR Flags;
    USHORT Cid;
    ULONG Nsid;
    ULONGLONG Reserved;
    ULONGLONG Metadata;
    ULONGLONG Prp1;
    ULONGLONG Prp2;
    ULONG Dword10;
    ULONG Dword11;
    ULONG Dword12;
    ULONG Dword13;
    ULONG Dword14;
    ULONG Dword15;
} NVME_COMMAND, *PNVME_COMMAND;

typedef struct _NVME_COMPLETION
{
    ULONG Result;
    ULONG Reserved;
    USHORT SqHead;
    USHORT SqId;
    USHORT Cid;
    USHORT Status;
} NVME_COMPLETION, *PNVME_COMPLETION;

C_ASSERT(sizeof(NVME_COMMAND) == 64);
C_ASSERT(sizeof(NVME_COMPLETION) == 16);

typedef struct _NVME_QUEUE
{
    PNVME_COMMAND Sq;
    volatile NVME_COMPLETION *Cq;
    USHORT Depth;
    USHORT Head;
    USHORT Tail;
    USHORT Phase;
    ULONG SqDoorbell;
    ULONG CqDoorbell;
} NVME_QUEUE, *PNVME_QUEUE;

typedef struct _NVME_NAMESPACE
{
    ULONGLONG Blocks;
    ULONG Id;
    UCHAR BlockShift;
    BOOLEAN ReadOnly;
    UCHAR Eui64[8];
    UCHAR Nguid[16];
} NVME_NAMESPACE, *PNVME_NAMESPACE;

FORCEINLINE
BOOLEAN
NvmeDecodeNamespace(PNVME_NAMESPACE Ns, ULONG Id, const UCHAR *Data)
{
    ULONG Format = (Data[26] & 15) | ((Data[26] & 0x60) >> 1);
    const UCHAR *Lba = Data + 128 + 4 * Format;
    ULONGLONG Capacity;

    RtlCopyMemory(&Ns->Blocks, Data, sizeof(Ns->Blocks));
    RtlCopyMemory(&Capacity, Data + 8, sizeof(Capacity));

    /* The disk class transfers plain blocks without metadata. */
    if (!Capacity || !Ns->Blocks || Format > Data[25] || Lba[0] || Lba[1] || Lba[2] < 9 || Lba[2] >= 32)
    {
        return FALSE;
    }

    Ns->Id = Id;
    Ns->BlockShift = Lba[2];
    Ns->ReadOnly = Data[99] & 1;
    RtlCopyMemory(Ns->Nguid, Data + 104, sizeof(Ns->Nguid));
    RtlCopyMemory(Ns->Eui64, Data + 120, sizeof(Ns->Eui64));
    return TRUE;
}

FORCEINLINE
BOOLEAN
NvmeInRange(const NVME_NAMESPACE *Ns, ULONGLONG Start, ULONG Count)
{
    return Start < Ns->Blocks && Count <= Ns->Blocks - Start;
}

FORCEINLINE
BOOLEAN
NvmeReady(const NVME_QUEUE *Queue)
{
    return (Queue->Cq[Queue->Head].Status & 1) == Queue->Phase;
}

FORCEINLINE
void
NvmeAdvance(PNVME_QUEUE Queue)
{
    if (Queue->Head + 1 == Queue->Depth)
    {
        Queue->Head = 0;
        Queue->Phase ^= 1;
    }
    else
    {
        Queue->Head++;
    }
}

FORCEINLINE
void
NvmeSetTransfer(PNVME_COMMAND Cmd, ULONGLONG Start, ULONG Count, BOOLEAN Fua)
{
    Cmd->Dword10 = (ULONG)Start;
    Cmd->Dword11 = (ULONG)(Start >> 32);
    Cmd->Dword12 = (Count - 1) | (Fua ? (1UL << 30) : 0);
}

/* PRP1 may start part way into a page. PRP2 is either a page or a list. */
FORCEINLINE
BOOLEAN
NvmeBuildPrp(
    PNVME_COMMAND Cmd,
    const STOR_SCATTER_GATHER_ELEMENT *Sg,
    ULONG Elements,
    ULONG Length,
    ULONG PageSize,
    ULONGLONG *List,
    ULONGLONG ListAddress,
    ULONG Capacity)
{
    ULONG Pages = 0, Offset = 0;
    ULONG Mask = PageSize - 1;

    while (Length)
    {
        ULONGLONG Address;
        ULONG Bytes;

        if (!Elements)
            return FALSE;

        Address = Sg->PhysicalAddress.QuadPart + Offset;
        if (Address & (Pages ? Mask : 3))
            return FALSE;

        Bytes = PageSize - ((ULONG)Address & Mask);
        if (Bytes > Length)
            Bytes = Length;
        if (Bytes > Sg->Length - Offset)
            return FALSE;

        if (Pages == 0)
            Cmd->Prp1 = Address;
        else if (Pages <= Capacity)
            List[Pages - 1] = Address;
        else
            return FALSE;

        Pages++;
        Length -= Bytes;
        Offset += Bytes;
        if (Offset == Sg->Length)
        {
            Offset = 0;
            Sg++;
            Elements--;
        }
    }

    Cmd->Prp2 = Pages > 2 ? ListAddress : (Pages == 2 ? List[0] : 0);
    return Pages != 0;
}
