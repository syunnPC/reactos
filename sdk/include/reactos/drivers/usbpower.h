/*
 * PROJECT:     ReactOS USB drivers
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Shutdown power policy for USB function drivers
 */

#pragma once

static REQUEST_POWER_COMPLETE UsbDevicePowerDownComplete;
static IO_COMPLETION_ROUTINE UsbSystemShutdownComplete;

_Use_decl_annotations_
static
VOID
NTAPI
UsbDevicePowerDownComplete(
    PDEVICE_OBJECT DeviceObject,
    UCHAR MinorFunction,
    POWER_STATE PowerState,
    PVOID Context,
    PIO_STATUS_BLOCK IoStatus)
{
    PIRP Irp = Context;

    UNREFERENCED_PARAMETER(MinorFunction);
    UNREFERENCED_PARAMETER(PowerState);

    if (!NT_SUCCESS(IoStatus->Status))
        DPRINT1("USB device %p failed to enter D3: 0x%08lx\n", DeviceObject, IoStatus->Status);

    PoStartNextPowerIrp(Irp);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

_Use_decl_annotations_
static
NTSTATUS
NTAPI
UsbSystemShutdownComplete(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PVOID Context)
{
    POWER_STATE State;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* Keep the system IRP pending until the hub has powered down the port. */
    if (NT_SUCCESS(Irp->IoStatus.Status))
    {
        State.DeviceState = PowerDeviceD3;
        Status = PoRequestPowerIrp(Context, IRP_MN_SET_POWER, State, UsbDevicePowerDownComplete, Irp, NULL);
        if (Status == STATUS_PENDING)
            return STATUS_MORE_PROCESSING_REQUIRED;

        DPRINT1("USB device %p failed to request D3: 0x%08lx\n", Context, Status);
    }

    PoStartNextPowerIrp(Irp);
    return STATUS_CONTINUE_COMPLETION;
}

static
NTSTATUS
UsbDispatchPower(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _In_ PDEVICE_OBJECT LowerDeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    if (Stack->MinorFunction == IRP_MN_SET_POWER && Stack->Parameters.Power.Type == SystemPowerState &&
        Stack->Parameters.Power.State.SystemState == PowerSystemShutdown)
    {
        IoMarkIrpPending(Irp);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, UsbSystemShutdownComplete, PhysicalDeviceObject, TRUE, TRUE, TRUE);
        PoCallDriver(LowerDeviceObject, Irp);
        return STATUS_PENDING;
    }

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(LowerDeviceObject, Irp);
}
