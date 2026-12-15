/*
 * PROJECT:     ReactOS Serial Port Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Firmware-configured ARM64 serial console
 */

#include <ntifs.h>
#include <ntddser.h>
#include <ndk/halfuncs.h>
#include <cportlib/cportlib.h>
#include <cportlib/uartinfo.h>
#include <stdio.h>

typedef struct _PL011_EXTENSION
{
    CPPORT Port;
    SERIAL_TIMEOUTS Timeouts;
    LIST_ENTRY Reads;
    KTIMER Timer;
    KDPC Poll;
} PL011_EXTENSION, *PPL011_EXTENSION;

DRIVER_INITIALIZE DriverEntry;
static DRIVER_DISPATCH Pl011Dispatch;
static DRIVER_CANCEL Pl011CancelRead;
static KDEFERRED_ROUTINE Pl011Poll;
static DRIVER_UNLOAD Pl011Unload;

static NTSTATUS
Pl011Complete(PIRP Irp, NTSTATUS Status, ULONG_PTR Count)
{
    Irp->IoStatus.Information = Count;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static VOID NTAPI
Pl011CancelRead(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    IoReleaseCancelSpinLock(Irp->CancelIrql);
    Pl011Complete(Irp, STATUS_CANCELLED, 0);
}

/* SPCR and stdout-path need not supply an interrupt. Poll only during reads. */
static VOID
Pl011SchedulePoll(PPL011_EXTENSION Device)
{
    LARGE_INTEGER Delay;

    Delay.QuadPart = -(LONGLONG)KeQueryTimeIncrement();
    KeSetTimer(&Device->Timer, Delay, &Device->Poll);
}

/* Process one character at a time under the cancel spin lock. */
static NTSTATUS
Pl011ReadByte(PPL011_EXTENSION Device, PIRP Irp)
{
    ULONG Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.Read.Length;
    PUCHAR Buffer = Irp->AssociatedIrp.SystemBuffer;
    ULONGLONG Deadline = (ULONG_PTR)Irp->Tail.Overlay.DriverContext[0];

    if (Device->Port.Address == KdComPortInUse)
        return STATUS_DEVICE_BUSY;

    if (CpGetByte(&Device->Port, Buffer + Irp->IoStatus.Information, FALSE, FALSE) == CP_GET_SUCCESS)
    {
        if (++Irp->IoStatus.Information == Length)
            return STATUS_SUCCESS;
        return STATUS_MORE_PROCESSING_REQUIRED;
    }

    if (Deadline && KeQueryInterruptTime() >= Deadline)
        return STATUS_TIMEOUT;
    return STATUS_PENDING;
}

static VOID NTAPI
Pl011Poll(PKDPC Dpc, PVOID Context, PVOID Argument1, PVOID Argument2)
{
    PPL011_EXTENSION Device = Context;
    PIRP Irp;
    KIRQL Irql;
    NTSTATUS Status;

    IoAcquireCancelSpinLock(&Irql);
    while (!IsListEmpty(&Device->Reads))
    {
        Irp = CONTAINING_RECORD(Device->Reads.Flink, IRP, Tail.Overlay.ListEntry);
        Status = Pl011ReadByte(Device, Irp);
        if (Status == STATUS_PENDING)
        {
            Pl011SchedulePoll(Device);
            break;
        }

        if (Status != STATUS_MORE_PROCESSING_REQUIRED)
        {
            RemoveHeadList(&Device->Reads);
            IoSetCancelRoutine(Irp, NULL);
        }
        IoReleaseCancelSpinLock(Irql);
        if (Status != STATUS_MORE_PROCESSING_REQUIRED)
            Pl011Complete(Irp, Status, Irp->IoStatus.Information);
        IoAcquireCancelSpinLock(&Irql);
    }
    IoReleaseCancelSpinLock(Irql);
}

static NTSTATUS
Pl011Read(PPL011_EXTENSION Device, PIRP Irp, ULONG Length)
{
    ULONGLONG Deadline = 0;
    NTSTATUS Status;
    KIRQL Irql;

    if (!Length)
        return Pl011Complete(Irp, STATUS_SUCCESS, 0);

    if (Device->Timeouts.ReadTotalTimeoutConstant)
        Deadline = KeQueryInterruptTime() + Device->Timeouts.ReadTotalTimeoutConstant * 10000ULL;
    Irp->Tail.Overlay.DriverContext[0] = (PVOID)Deadline;

    IoAcquireCancelSpinLock(&Irql);
    if (Irp->Cancel)
    {
        IoReleaseCancelSpinLock(Irql);
        return Pl011Complete(Irp, STATUS_CANCELLED, 0);
    }

    if (IsListEmpty(&Device->Reads))
    {
        /* Single-character console reads can usually complete inline. */
        if (Length == 1)
        {
            Status = Pl011ReadByte(Device, Irp);
            if (Status != STATUS_PENDING)
            {
                IoReleaseCancelSpinLock(Irql);
                return Pl011Complete(Irp, Status, Irp->IoStatus.Information);
            }
        }
        Pl011SchedulePoll(Device);
    }
    IoMarkIrpPending(Irp);
    IoSetCancelRoutine(Irp, Pl011CancelRead);
    InsertTailList(&Device->Reads, &Irp->Tail.Overlay.ListEntry);
    IoReleaseCancelSpinLock(Irql);
    return STATUS_PENDING;
}

static NTSTATUS
Pl011Control(PPL011_EXTENSION Device, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    PSERIAL_TIMEOUTS Timeouts = Buffer;
    ULONG Output = Stack->Parameters.DeviceIoControl.OutputBufferLength;

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_SERIAL_GET_BAUD_RATE:
            if (Output < sizeof(SERIAL_BAUD_RATE))
                return STATUS_BUFFER_TOO_SMALL;
            ((PSERIAL_BAUD_RATE)Buffer)->BaudRate = Device->Port.BaudRate;
            Irp->IoStatus.Information = sizeof(SERIAL_BAUD_RATE);
            return STATUS_SUCCESS;

        case IOCTL_SERIAL_GET_TIMEOUTS:
            if (Output < sizeof(*Timeouts))
                return STATUS_BUFFER_TOO_SMALL;
            *Timeouts = Device->Timeouts;
            Irp->IoStatus.Information = sizeof(*Timeouts);
            return STATUS_SUCCESS;

        case IOCTL_SERIAL_SET_TIMEOUTS:
            if (Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(*Timeouts))
                return STATUS_BUFFER_TOO_SMALL;
            if (Timeouts->ReadIntervalTimeout || Timeouts->ReadTotalTimeoutMultiplier ||
                Timeouts->WriteTotalTimeoutMultiplier || Timeouts->WriteTotalTimeoutConstant)
                return STATUS_NOT_SUPPORTED;
            Device->Timeouts = *Timeouts;
            return STATUS_SUCCESS;

        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS NTAPI
Pl011Dispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PPL011_EXTENSION Device = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PUCHAR Buffer = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status = STATUS_SUCCESS;
    PIRP Read;
    KIRQL Irql;
    ULONG i;

    Irp->IoStatus.Information = 0;
    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CLEANUP:
            IoAcquireCancelSpinLock(&Irql);
            while (!IsListEmpty(&Device->Reads))
            {
                Read = CONTAINING_RECORD(RemoveHeadList(&Device->Reads), IRP, Tail.Overlay.ListEntry);
                IoSetCancelRoutine(Read, NULL);
                IoReleaseCancelSpinLock(Irql);
                Pl011Complete(Read, STATUS_CANCELLED, 0);
                IoAcquireCancelSpinLock(&Irql);
            }
            IoReleaseCancelSpinLock(Irql);
            break;

        case IRP_MJ_CLOSE:
            break;

        case IRP_MJ_CREATE:
            if (Stack->Parameters.Create.Options & FILE_DIRECTORY_FILE)
                Status = STATUS_NOT_A_DIRECTORY;
            else if (Device->Port.Address == KdComPortInUse)
                Status = STATUS_DEVICE_BUSY;
            else
                Irp->IoStatus.Information = FILE_OPENED;
            break;

        case IRP_MJ_DEVICE_CONTROL:
            Status = Pl011Control(Device, Irp, Stack);
            break;

        case IRP_MJ_READ:
            return Pl011Read(Device, Irp, Stack->Parameters.Read.Length);

        case IRP_MJ_WRITE:
            for (i = 0; i < Stack->Parameters.Write.Length; ++i)
            {
                if (Device->Port.Address == KdComPortInUse)
                {
                    Status = STATUS_DEVICE_BUSY;
                    break;
                }
                CpPutByte(&Device->Port, Buffer[i]);
            }
            Irp->IoStatus.Information = i;
            break;

        default:
            Status = STATUS_INVALID_DEVICE_REQUEST;
    }
    return Pl011Complete(Irp, Status, Irp->IoStatus.Information);
}

static VOID
Pl011LinkName(PUNICODE_STRING Name, PWCHAR Buffer)
{
    _swprintf(Buffer, L"\\DosDevices\\COM%lu", (ULONG)DEFAULT_DEBUG_PORT);
    RtlInitUnicodeString(Name, Buffer);
}

static VOID NTAPI
Pl011Unload(PDRIVER_OBJECT DriverObject)
{
    PDEVICE_OBJECT DeviceObject = DriverObject->DeviceObject;
    PPL011_EXTENSION Device = DeviceObject->DeviceExtension;
    WCHAR Buffer[32];
    UNICODE_STRING Name;

    Pl011LinkName(&Name, Buffer);
    IoDeleteSymbolicLink(&Name);
    KeCancelTimer(&Device->Timer);
    KeFlushQueuedDpcs();
    IoDeleteDevice(DeviceObject);
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\SerialConsole");
    UNICODE_STRING Link;
    WCHAR Buffer[32];
    PDEVICE_OBJECT DeviceObject;
    PPL011_EXTENSION Device;
    PUCHAR Address;
    ULONG Clock, BaudRate;
    NTSTATUS Status;

    if (!HalArm64GetSerialPort(&Address, &Clock, &BaudRate))
        return STATUS_NO_SUCH_DEVICE;
    if (Address == KdComPortInUse)
        return STATUS_DEVICE_BUSY;

    Status = IoCreateDevice(
        DriverObject, sizeof(*Device), &Name, FILE_DEVICE_SERIAL_PORT, FILE_DEVICE_SECURE_OPEN, TRUE, &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Keep the HAL's line settings, including firmware-only SBSA configuration. */
    Device = DeviceObject->DeviceExtension;
    CpSetSerialPort(Address, Clock, BaudRate);
    Device->Port.Address = Address;
    Device->Port.BaudRate = BaudRate;
    InitializeListHead(&Device->Reads);
    KeInitializeTimer(&Device->Timer);
    KeInitializeDpc(&Device->Poll, Pl011Poll, Device);

    DriverObject->DriverUnload = Pl011Unload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = Pl011Dispatch;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = Pl011Dispatch;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = Pl011Dispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Pl011Dispatch;
    DriverObject->MajorFunction[IRP_MJ_READ] = Pl011Dispatch;
    DriverObject->MajorFunction[IRP_MJ_WRITE] = Pl011Dispatch;
    DeviceObject->Flags |= DO_BUFFERED_IO;

    Pl011LinkName(&Link, Buffer);
    Status = IoCreateSymbolicLink(&Link, &Name);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DeviceObject);
        return Status;
    }
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
