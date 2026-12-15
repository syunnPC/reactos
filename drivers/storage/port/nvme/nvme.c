/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Storport registration, I/O queue, interrupts and recovery
 */

#include "nvme.h"

static
VOID
NvmeComplete(PNVME_ADAPTER Adapter, PSCSI_REQUEST_BLOCK Srb, UCHAR Status)
{
    if (Status != SRB_STATUS_SUCCESS)
        Srb->DataTransferLength = 0;
    Srb->SrbStatus = Status;
    StorPortNotification(RequestComplete, Adapter, Srb);
}

static
VOID
NvmeArmTimer(PNVME_ADAPTER Adapter)
{
    LARGE_INTEGER Delay;

    /* Also check for lost line interrupts and controller timeouts. */
    Delay.QuadPart = Adapter->Poll ? -10000 : -1000000;
    KeSetTimer(&Adapter->Timer, Delay, &Adapter->Completion);
}

static
ULONG
NvmeChunk(PNVME_ADAPTER Adapter, PNVME_REQUEST Request)
{
    ULONG Shift = Adapter->Namespaces[Request->Srb->Lun].BlockShift;
    return ((Request->Command.Dword12 & 0xffff) + 1) << Shift;
}

static
BOOLEAN
NvmeMap(PNVME_ADAPTER Adapter, PNVME_REQUEST Request, ULONG Slot)
{
    PSCSI_REQUEST_BLOCK Srb = Request->Srb;
    PNVME_COMMAND Cmd = &Request->Command;
    ULONG Offset = NVME_DATA_OFFSET(Adapter) + Slot * NVME_PRPS * sizeof(ULONGLONG);
    PULONGLONG List = (PULONGLONG)(Adapter->Dma + Offset);
    STOR_SCATTER_GATHER_ELEMENT Element;
    PSTOR_SCATTER_GATHER_LIST Sg;

    if (Cmd->Opcode == NVME_IO_FLUSH)
        return TRUE;

    if (!Request->Verify && Srb->DataTransferLength <= Adapter->MaxTransfer)
    {
        Sg = StorPortGetScatterGatherList(Adapter, Srb);
        if (Sg && NvmeBuildPrp(
                      Cmd, Sg->List, Sg->NumberOfElements, Srb->DataTransferLength, Adapter->PageSize, List,
                      Adapter->Physical + Offset, NVME_PRPS))
        {
            return TRUE;
        }
    }

    /* A fragmented controller page cannot be described by a PRP. Share one
     * contiguous buffer for those transfers, MDTS splits and read verification. */
    Request->Bounce = TRUE;
    if (Adapter->BounceBusy)
        return FALSE;

    if (!Request->Verify && !Request->Buffer &&
        StorPortGetSystemAddress(Adapter, Srb, &Request->Buffer) != STOR_STATUS_SUCCESS)
    {
        return FALSE;
    }

    Element.Length = NvmeChunk(Adapter, Request);
    Element.PhysicalAddress.QuadPart = Adapter->Physical + NVME_BUFFER_OFFSET(Adapter);
    if (Cmd->Opcode == NVME_IO_WRITE)
        RtlCopyMemory(Adapter->Dma + NVME_BUFFER_OFFSET(Adapter), Request->Buffer, Element.Length);

    return NvmeBuildPrp(
        Cmd, &Element, 1, Element.Length, Adapter->PageSize, List, Adapter->Physical + Offset, NVME_PRPS);
}

static
VOID
NvmeDispatch(PNVME_ADAPTER Adapter)
{
    PNVME_REQUEST Request;
    ULONG Slot;

    while (Adapter->Active < Adapter->Depth - 1 && !Adapter->Barrier && !IsListEmpty(&Adapter->Pending))
    {
        Request = CONTAINING_RECORD(Adapter->Pending.Flink, NVME_REQUEST, Entry);
        if (Request->Barrier && Adapter->Active)
            break;

        for (Slot = 0; Adapter->Slots[Slot]; Slot++)
            NOTHING;

        if (!NvmeMap(Adapter, Request, Slot))
        {
            if (Request->Bounce && Adapter->BounceBusy)
                break;
            RemoveEntryList(&Request->Entry);
            NvmeComplete(Adapter, Request->Srb, SRB_STATUS_INSUFFICIENT_RESOURCES);
            continue;
        }

        RemoveEntryList(&Request->Entry);
        Adapter->Slots[Slot] = Request;
        Adapter->Active++;
        Adapter->Barrier = Request->Barrier;
        if (Request->Bounce)
            Adapter->BounceBusy = TRUE;
        Request->Command.Cid = (USHORT)Slot;
        Request->Deadline =
            KeQueryInterruptTime() + (Request->Srb->TimeOutValue ? Request->Srb->TimeOutValue : 30) * 10000000ULL;
        NvmeSubmit(Adapter, &Adapter->Io, &Request->Command);
    }
}

static
VOID
NvmeFinish(PNVME_ADAPTER Adapter, USHORT Slot, USHORT Status)
{
    PNVME_REQUEST Request = Adapter->Slots[Slot];
    PSCSI_REQUEST_BLOCK Srb = Request->Srb;
    PNVME_COMMAND Cmd = &Request->Command;

    Adapter->Slots[Slot] = NULL;
    Adapter->Active--;
    Adapter->Barrier = FALSE;
    if (Request->Bounce)
        Adapter->BounceBusy = FALSE;

    if (Status)
    {
        NvmeError(Srb, Status);
        StorPortNotification(RequestComplete, Adapter, Srb);
        return;
    }

    if (Request->Bounce)
    {
        ULONG Bytes = NvmeChunk(Adapter, Request);
        ULONG Blocks = (Cmd->Dword12 & 0xffff) + 1;

        if (!Request->Verify)
        {
            if (Cmd->Opcode == NVME_IO_READ)
                RtlCopyMemory(Request->Buffer, Adapter->Dma + NVME_BUFFER_OFFSET(Adapter), Bytes);
            Request->Buffer = (PUCHAR)Request->Buffer + Bytes;
        }

        Request->Remaining -= Blocks;
        if (Request->Remaining)
        {
            ULONGLONG Start = ((ULONGLONG)Cmd->Dword11 << 32) | Cmd->Dword10;
            NvmeSetTransfer(Cmd, Start + Blocks, min(Blocks, Request->Remaining), !!(Cmd->Dword12 & (1UL << 30)));
            InsertHeadList(&Adapter->Pending, &Request->Entry);
            return;
        }
    }
    NvmeComplete(Adapter, Srb, SRB_STATUS_SUCCESS);
}

static
VOID
NvmeAbortAll(PNVME_ADAPTER Adapter, UCHAR Status)
{
    ULONG Index;
    PNVME_REQUEST Request;
    PLIST_ENTRY Entry;

    for (Index = 0; Index < Adapter->Depth; Index++)
    {
        Request = Adapter->Slots[Index];
        if (Request)
        {
            Adapter->Slots[Index] = NULL;
            NvmeComplete(Adapter, Request->Srb, Status);
        }
    }
    Adapter->Active = 0;
    Adapter->BounceBusy = FALSE;
    Adapter->Barrier = FALSE;
    while (!IsListEmpty(&Adapter->Pending))
    {
        Entry = RemoveHeadList(&Adapter->Pending);
        Request = CONTAINING_RECORD(Entry, NVME_REQUEST, Entry);
        NvmeComplete(Adapter, Request->Srb, Status);
    }
}

static
BOOLEAN
NvmeQuiesce(PNVME_ADAPTER Adapter, BOOLEAN Shutdown)
{
    PCI_COMMON_CONFIG Pci;

    if (NvmeDisable(Adapter, Shutdown))
        return TRUE;

    /* A failed reset must not leave the controller mastering the SRB buffers. */
    if (StorPortGetBusData(Adapter, PCIConfiguration, 0, 0, &Pci, PCI_COMMON_HDR_LENGTH) == PCI_COMMON_HDR_LENGTH &&
        Pci.VendorID != PCI_INVALID_VENDORID)
    {
        Pci.Command &= ~PCI_ENABLE_BUS_MASTER;
        StorPortSetBusDataByOffset(
            Adapter, PCIConfiguration, 0, 0, &Pci.Command, FIELD_OFFSET(PCI_COMMON_CONFIG, Command),
            sizeof(Pci.Command));
    }
    return FALSE;
}

static
VOID
NTAPI
NvmeRecover(PVOID Context)
{
    PNVME_ADAPTER Adapter = Context;
    KIRQL Irql;
    BOOLEAN Ready;

    Ready = NvmeQuiesce(Adapter, FALSE);
    if (Ready && !Adapter->Stopping)
    {
        Ready = NvmeStart(Adapter, FALSE);
        if (!Ready)
            NvmeQuiesce(Adapter, FALSE);
    }

    KeAcquireSpinLock(&Adapter->Lock, &Irql);
    NvmeAbortAll(Adapter, SRB_STATUS_BUS_RESET);
    Adapter->Online = Ready && !Adapter->Stopping;
    Adapter->Resetting = FALSE;
    if (Adapter->Online && !Adapter->Poll)
        NvmeWrite(Adapter, NVME_INTMC, 1);
    KeSetEvent(&Adapter->Idle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Adapter->Lock, Irql);
}

static
VOID
NTAPI
NvmeDpc(PKDPC Dpc, PVOID Context, PVOID Argument1, PVOID Argument2)
{
    PNVME_ADAPTER Adapter = Context;
    PNVME_QUEUE Queue = &Adapter->Io;
    ULONGLONG Now;
    ULONG Index;
    BOOLEAN Reset;
    USHORT Start;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);
    if (Adapter->Stopping || !Adapter->Online)
    {
        KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
        return;
    }

    Reset = InterlockedExchange(&Adapter->ResetRequested, 0) != 0;
    Start = Queue->Head;
    while (NvmeReady(Queue))
    {
        volatile NVME_COMPLETION *Cqe = &Queue->Cq[Queue->Head];
        USHORT Slot;

        KeMemoryBarrier();
        Slot = Cqe->Cid;
        if (Cqe->SqId != 1 || Slot >= Adapter->Depth || !Adapter->Slots[Slot])
        {
            Reset = TRUE;
            break;
        }

        NvmeFinish(Adapter, Slot, (Cqe->Status >> 1) & 0x7ff);
        NvmeAdvance(Queue);
    }

    if (Start != Queue->Head)
        NvmeWrite(Adapter, Queue->CqDoorbell, Queue->Head);

    Now = KeQueryInterruptTime();
    for (Index = 0; Index < Adapter->Depth; Index++)
    {
        if (Adapter->Slots[Index] && Now >= Adapter->Slots[Index]->Deadline)
            Reset = TRUE;
    }

    if (Reset || (NvmeRead(Adapter, NVME_CSTS) & NVME_CSTS_FATAL))
    {
        Adapter->Online = FALSE;
        Adapter->Resetting = TRUE;
        NvmeWrite(Adapter, NVME_INTMS, MAXULONG);
        KeClearEvent(&Adapter->Idle);
        ExQueueWorkItem(&Adapter->ResetWork, DelayedWorkQueue);
    }
    else
    {
        NvmeDispatch(Adapter);
        if (!Adapter->Poll)
            NvmeWrite(Adapter, NVME_INTMC, 1);
        if (Adapter->Active)
            NvmeArmTimer(Adapter);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
}

static
BOOLEAN
NTAPI
NvmeInterrupt(PVOID Extension)
{
    PNVME_ADAPTER Adapter = Extension;

    if (Adapter->Stopping || !Adapter->Online || !NvmeReady(&Adapter->Io))
        return FALSE;

    NvmeWrite(Adapter, NVME_INTMS, 1);
    KeInsertQueueDpc(&Adapter->Completion, NULL, NULL);
    return TRUE;
}

static
BOOLEAN
NTAPI
NvmeStartIo(PVOID Extension, PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_ADAPTER Adapter = Extension;
    PNVME_REQUEST Request = Srb->SrbExtension;
    BOOLEAN Idle;

    RtlZeroMemory(Request, sizeof(*Request));
    Request->Srb = Srb;

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);
    if (!Adapter->Online || Adapter->Stopping)
    {
        NvmeComplete(Adapter, Srb, Adapter->Resetting ? SRB_STATUS_BUSY : SRB_STATUS_NO_DEVICE);
    }
    else if (!NvmeTranslate(Adapter, Request))
    {
        StorPortNotification(RequestComplete, Adapter, Srb);
    }
    else
    {
        Idle = !Adapter->Active;
        InsertTailList(&Adapter->Pending, &Request->Entry);
        NvmeDispatch(Adapter);
        if (Idle && Adapter->Active)
            NvmeArmTimer(Adapter);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
    return TRUE;
}

static
BOOLEAN
NTAPI
NvmeResetBus(PVOID Extension, ULONG PathId)
{
    PNVME_ADAPTER Adapter = Extension;

    if (PathId || Adapter->Stopping)
        return FALSE;
    InterlockedExchange(&Adapter->ResetRequested, 1);
    KeInsertQueueDpc(&Adapter->Completion, NULL, NULL);
    return TRUE;
}

static
SCSI_ADAPTER_CONTROL_STATUS
NTAPI
NvmeControl(PVOID Extension, SCSI_ADAPTER_CONTROL_TYPE Type, PVOID Parameters)
{
    PNVME_ADAPTER Adapter = Extension;
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST List = Parameters;

    switch (Type)
    {
        case ScsiQuerySupportedControlTypes:
            if (List->MaxControlType > ScsiStopAdapter)
                List->SupportedTypeList[ScsiStopAdapter] = TRUE;
            return ScsiAdapterControlSuccess;
        case ScsiStopAdapter:
            InterlockedExchange(&Adapter->Stopping, 1);
            if (Adapter->Online)
                NvmeWrite(Adapter, NVME_INTMS, MAXULONG);
            return ScsiAdapterControlSuccess;
        default:
            return ScsiAdapterControlUnsuccessful;
    }
}

static
VOID
NTAPI
NvmeFree(PVOID Extension)
{
    PNVME_ADAPTER Adapter = Extension;
    KIRQL Irql;

    if (!Adapter->Registers)
        return;

    InterlockedExchange(&Adapter->Stopping, 1);
    KeAcquireSpinLock(&Adapter->Lock, &Irql);
    Adapter->Online = FALSE;
    KeCancelTimer(&Adapter->Timer);
    KeReleaseSpinLock(&Adapter->Lock, Irql);
    KeRemoveQueueDpc(&Adapter->Completion);
    KeFlushQueuedDpcs();
    KeWaitForSingleObject(&Adapter->Idle, Executive, KernelMode, FALSE, NULL);
    if (Adapter->Enabled)
        NvmeQuiesce(Adapter, TRUE);
    NvmeAbortAll(Adapter, SRB_STATUS_NO_DEVICE);
    StorPortFreeDeviceBase(Adapter, Adapter->Registers);
    Adapter->Registers = NULL;
}

static
ULONG
NTAPI
NvmeFindAdapter(
    PVOID Extension,
    PVOID Context,
    PVOID BusInformation,
    PCHAR Arguments,
    PPORT_CONFIGURATION_INFORMATION Config,
    PBOOLEAN Again)
{
    PNVME_ADAPTER Adapter = Extension;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(Arguments);

    *Again = FALSE;
    KeInitializeSpinLock(&Adapter->Lock);
    KeInitializeTimer(&Adapter->Timer);
    KeInitializeDpc(&Adapter->Completion, NvmeDpc, Adapter);
    KeInitializeEvent(&Adapter->Idle, NotificationEvent, TRUE);
    ExInitializeWorkItem(&Adapter->ResetWork, NvmeRecover, Adapter);
    InitializeListHead(&Adapter->Pending);

    if (!NvmeConfigure(Adapter, Config))
    {
        NvmeFree(Adapter);
        return SP_RETURN_ERROR;
    }
    return SP_RETURN_FOUND;
}

static
BOOLEAN
NTAPI
NvmePassiveInitialize(PVOID Extension)
{
    PNVME_ADAPTER Adapter = Extension;

    if (!NvmeQuiesce(Adapter, FALSE) || !NvmeStart(Adapter, TRUE))
    {
        NvmeFree(Adapter);
        return FALSE;
    }

    Adapter->Online = TRUE;
    if (!Adapter->Poll)
        NvmeWrite(Adapter, NVME_INTMC, 1);
    return TRUE;
}

static
BOOLEAN
NTAPI
NvmeInitialize(PVOID Extension)
{
    return StorPortEnablePassiveInitialization(Extension, NvmePassiveInitialize);
}

NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    HW_INITIALIZATION_DATA Init = {0};

    Init.HwInitializationDataSize = sizeof(Init);
    Init.AdapterInterfaceType = PCIBus;
    Init.HwFindAdapter = NvmeFindAdapter;
    Init.HwInitialize = NvmeInitialize;
    Init.HwStartIo = NvmeStartIo;
    Init.HwInterrupt = NvmeInterrupt;
    Init.HwResetBus = NvmeResetBus;
    Init.HwAdapterControl = NvmeControl;
    Init.HwFreeAdapterResources = NvmeFree;
    Init.DeviceExtensionSize = sizeof(NVME_ADAPTER);
    Init.SrbExtensionSize = sizeof(NVME_REQUEST);
    Init.NumberOfAccessRanges = 1;
    Init.NeedPhysicalAddresses = TRUE;
    Init.TaggedQueuing = TRUE;
    Init.AutoRequestSense = TRUE;
    Init.MultipleRequestPerLu = TRUE;

    return StorPortInitialize(DriverObject, RegistryPath, &Init, NULL);
}
