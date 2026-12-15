/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCIe NVMe controller and request state
 */

#pragma once

#include <ntddk.h>
#include <storport.h>
#include "protocol.h"

#define NDEBUG
#include <debug.h>

#define NVME_CAP        0x00
#define NVME_VERSION    0x08
#define NVME_INTMS      0x0c
#define NVME_INTMC      0x10
#define NVME_CC         0x14
#define NVME_CSTS       0x1c
#define NVME_AQA        0x24
#define NVME_ASQ        0x28
#define NVME_ACQ        0x30
#define NVME_DOORBELL   0x1000

#define NVME_CC_ENABLE  1
#define NVME_CC_SHN     (1 << 14)
#define NVME_CSTS_READY 1
#define NVME_CSTS_FATAL 2
#define NVME_CSTS_SHST  (3 << 2)
#define NVME_CSTS_DONE  (2 << 2)

/* A submission queue occupies one minimum controller page. */
#define NVME_DEPTH      (4096 / sizeof(NVME_COMMAND))
#define NVME_TRANSFER   (128 * 1024)
#define NVME_PRPS       (NVME_TRANSFER / 4096)
#define NVME_LUNS       SCSI_MAXIMUM_LUNS_PER_TARGET

typedef struct _NVME_REQUEST
{
    LIST_ENTRY Entry;
    PSCSI_REQUEST_BLOCK Srb;
    NVME_COMMAND Command;
    ULONGLONG Deadline;
    PVOID Buffer;
    ULONG Remaining;
    BOOLEAN Verify;
    BOOLEAN Bounce;
    BOOLEAN Barrier;
} NVME_REQUEST, *PNVME_REQUEST;

typedef struct _NVME_ADAPTER
{
    PUCHAR Registers;
    ULONG PageSize;
    ULONG Stride;
    ULONG Timeout;
    ULONG MaxTransfer;
    ULONG Version;
    ULONG Depth;
    BOOLEAN Poll;
    BOOLEAN WriteCache;
    BOOLEAN Enabled;
    PUCHAR Dma;
    ULONGLONG Physical;
    NVME_QUEUE Admin;
    NVME_QUEUE Io;
    UCHAR Model[40];
    UCHAR Serial[20];
    UCHAR Revision[8];
    ULONG NamespaceCount;
    UCHAR LunList[8 + NVME_LUNS * 8];
    NVME_NAMESPACE Namespaces[NVME_LUNS];

    KSPIN_LOCK Lock;
    KDPC Completion;
    KTIMER Timer;
    KEVENT Idle;
    WORK_QUEUE_ITEM ResetWork;
    volatile LONG Stopping;
    volatile LONG ResetRequested;
    volatile BOOLEAN Online;
    BOOLEAN Resetting;
    BOOLEAN Barrier;
    BOOLEAN BounceBusy;
    LIST_ENTRY Pending;
    ULONG Active;
    PNVME_REQUEST Slots[NVME_DEPTH];
} NVME_ADAPTER, *PNVME_ADAPTER;

/* DMA layout: admin SQ/CQ, I/O SQ/CQ, Identify data and the active NSID list.
 * After discovery the last two areas hold PRP lists and a transfer buffer. */
#define NVME_DATA_OFFSET(a)  (4 * (a)->PageSize)
#define NVME_LIST_BYTES      (NVME_DEPTH * NVME_PRPS * sizeof(ULONGLONG))
#define NVME_BUFFER_OFFSET(a) (NVME_DATA_OFFSET(a) + max(NVME_LIST_BYTES, (a)->PageSize))

FORCEINLINE
ULONG
NvmeRead(PNVME_ADAPTER Adapter, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Adapter->Registers + Offset));
}

FORCEINLINE
VOID
NvmeWrite(PNVME_ADAPTER Adapter, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Adapter->Registers + Offset), Value);
}

VOID
NvmeSubmit(
    PNVME_ADAPTER Adapter,
    PNVME_QUEUE Queue,
    PNVME_COMMAND Command);

BOOLEAN
NvmeConfigure(
    PNVME_ADAPTER Adapter,
    PPORT_CONFIGURATION_INFORMATION Config);

BOOLEAN
NvmeStart(
    PNVME_ADAPTER Adapter,
    BOOLEAN Discover);

BOOLEAN
NvmeDisable(
    PNVME_ADAPTER Adapter,
    BOOLEAN Shutdown);

BOOLEAN
NvmeTranslate(
    PNVME_ADAPTER Adapter,
    PNVME_REQUEST Request);

VOID
NvmeError(
    PSCSI_REQUEST_BLOCK Srb,
    USHORT Status);
