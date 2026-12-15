/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Plug and Play enumeration of firmware PCI host bridges
 */

#include "hal.h"
#include "pci.h"

typedef struct _HALP_PCI_PDO
{
    PDEVICE_OBJECT Next;
    PHALP_PCI_BUS Bus;
} HALP_PCI_PDO, *PHALP_PCI_PDO;

typedef struct _HALP_PCI_FDO
{
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT RootBridges;
    ULONG RootCount;
} HALP_PCI_FDO, *PHALP_PCI_FDO;

static PDEVICE_OBJECT HalpBusFdo;

static NTSTATUS
HalpQueryRelations(PIRP Irp, PDEVICE_OBJECT Device, ULONG Count)
{
    PDEVICE_RELATIONS Previous = (PDEVICE_RELATIONS)Irp->IoStatus.Information;
    PDEVICE_RELATIONS Relations;
    ULONG Index = Previous ? Previous->Count : 0;

    Relations = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(DEVICE_RELATIONS, Objects[Index + Count]), TAG_PCI);
    if (!Relations)
        return STATUS_INSUFFICIENT_RESOURCES;

    if (Previous)
    {
        RtlCopyMemory(Relations->Objects, Previous->Objects, Index * sizeof(PDEVICE_OBJECT));
        ExFreePool(Previous);
    }
    Relations->Count = Index + Count;
    for (; Index < Relations->Count; Index++)
    {
        ObReferenceObject(Device);
        Relations->Objects[Index] = Device;
        Device = ((PHALP_PCI_PDO)Device->DeviceExtension)->Next;
    }
    Irp->IoStatus.Information = (ULONG_PTR)Relations;
    return STATUS_SUCCESS;
}

static NTSTATUS
HalpQueryBridgeId(PIRP Irp, BUS_QUERY_ID_TYPE Type, PHALP_PCI_BUS Bus)
{
    static const WCHAR PciDeviceId[] = L"PCI_HAL\\PNP0A03";
    static const WCHAR PciHardwareIds[] = L"PCI_HAL\\PNP0A03\0*PNP0A03\0";
    static const WCHAR DeviceId[] = L"PCI_HAL\\PNP0A08";
    static const WCHAR HardwareIds[] = L"PCI_HAL\\PNP0A08\0*PNP0A08\0";
    static const WCHAR CompatibleIds[] = L"*PNP0A03\0";
    WCHAR Instance[sizeof(ULONG) * 2 + 1];
    UNICODE_STRING InstanceId;
    PCWSTR Id;
    PWSTR Buffer;
    ULONG Size;

    switch (Type)
    {
        case BusQueryDeviceID:
            Id = Bus->Express ? DeviceId : PciDeviceId;
            Size = sizeof(DeviceId);
            break;
        case BusQueryHardwareIDs:
            Id = Bus->Express ? HardwareIds : PciHardwareIds;
            Size = sizeof(HardwareIds);
            break;
        case BusQueryCompatibleIDs:
            Id = CompatibleIds;
            Size = sizeof(CompatibleIds);
            break;
        case BusQueryInstanceID:
            Id = Instance;
            RtlInitEmptyUnicodeString(&InstanceId, Instance, sizeof(Instance));
            RtlIntegerToUnicodeString(Bus->Number, 16, &InstanceId);
            Size = InstanceId.Length + sizeof(WCHAR);
            break;
        default:
            return Irp->IoStatus.Status;
    }

    Buffer = ExAllocatePoolWithTag(PagedPool, Size, TAG_PCI);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Buffer, Id, Size);
    Irp->IoStatus.Information = (ULONG_PTR)Buffer;
    return STATUS_SUCCESS;
}

static NTSTATUS
HalpQueryBridgeResources(PIRP Irp, PHALP_PCI_BUS Bus)
{
    PCM_RESOURCE_LIST Resources;
    PCM_PARTIAL_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc;

    Resources = ExAllocatePoolZero(PagedPool, sizeof(*Resources), TAG_PCI);
    if (!Resources)
        return STATUS_INSUFFICIENT_RESOURCES;

    Resources->Count = 1;
    Resources->List[0].InterfaceType = PCIBus;
    Resources->List[0].BusNumber = Bus->Number;
    List = &Resources->List[0].PartialResourceList;
    List->Version = List->Revision = 1;
    List->Count = 1;
    Desc = List->PartialDescriptors;
    Desc->Type = CmResourceTypeBusNumber;
    Desc->ShareDisposition = CmResourceShareDeviceExclusive;
    Desc->u.BusNumber.Start = Bus->Number;
    Desc->u.BusNumber.Length = Bus->LastBus - Bus->Number + 1;
    Irp->IoStatus.Information = (ULONG_PTR)Resources;
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
HalpBusDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PHALP_PCI_PDO Extension = Device->DeviceExtension;
    PHALP_PCI_FDO Fdo = HalpBusFdo->DeviceExtension;
    PDEVICE_CAPABILITIES Caps;
    NTSTATUS Status = Irp->IoStatus.Status;

    if (Stack->MajorFunction == IRP_MJ_POWER)
    {
        PoStartNextPowerIrp(Irp);
        if (Device == HalpBusFdo)
        {
            IoSkipCurrentIrpStackLocation(Irp);
            return PoCallDriver(Fdo->LowerDevice, Irp);
        }
        if (Stack->MinorFunction == IRP_MN_QUERY_POWER || Stack->MinorFunction == IRP_MN_SET_POWER)
            Status = STATUS_SUCCESS;
    }
    else if (Device == HalpBusFdo)
    {
        if (Stack->MajorFunction == IRP_MJ_PNP && Stack->MinorFunction == IRP_MN_QUERY_DEVICE_RELATIONS &&
            Stack->Parameters.QueryDeviceRelations.Type == BusRelations)
        {
            Irp->IoStatus.Status = HalpQueryRelations(Irp, Fdo->RootBridges, Fdo->RootCount);
        }
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(Fdo->LowerDevice, Irp);
    }
    else if (Stack->MajorFunction == IRP_MJ_PNP)
    {
        switch (Stack->MinorFunction)
        {
            case IRP_MN_QUERY_ID:
                Status = HalpQueryBridgeId(Irp, Stack->Parameters.QueryId.IdType, Extension->Bus);
                break;
            case IRP_MN_QUERY_RESOURCES:
                Status = HalpQueryBridgeResources(Irp, Extension->Bus);
                break;
            case IRP_MN_QUERY_DEVICE_RELATIONS:
                if (Stack->Parameters.QueryDeviceRelations.Type == TargetDeviceRelation)
                    Status = HalpQueryRelations(Irp, Device, 1);
                break;
            case IRP_MN_QUERY_CAPABILITIES:
                Caps = Stack->Parameters.DeviceCapabilities.Capabilities;
                Caps->UniqueID = TRUE;
                Caps->Address = Extension->Bus->Number;
                Caps->DeviceState[PowerSystemWorking] = PowerDeviceD0;
                Caps->DeviceState[PowerSystemShutdown] = PowerDeviceD3;
                Status = STATUS_SUCCESS;
                break;
            case IRP_MN_START_DEVICE:
            case IRP_MN_QUERY_STOP_DEVICE:
            case IRP_MN_STOP_DEVICE:
            case IRP_MN_CANCEL_STOP_DEVICE:
            case IRP_MN_CANCEL_REMOVE_DEVICE:
            case IRP_MN_REMOVE_DEVICE:
            case IRP_MN_SURPRISE_REMOVAL:
                Status = STATUS_SUCCESS;
                break;
        }
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS
NTAPI
HalpBusDriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    PDEVICE_OBJECT Parent = NULL, Device;
    PHALP_PCI_HOST Host;
    PHALP_PCI_BUS Bus;
    PHALP_PCI_PDO Extension;
    PHALP_PCI_FDO Fdo;
    ULONG Index;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    Driver->MajorFunction[IRP_MJ_PNP] = HalpBusDispatch;
    Driver->MajorFunction[IRP_MJ_POWER] = HalpBusDispatch;
    Driver->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = HalpBusDispatch;

    Status = IoCreateDevice(
        Driver, sizeof(*Fdo), NULL, FILE_DEVICE_BUS_EXTENDER, FILE_AUTOGENERATED_DEVICE_NAME, FALSE, &HalpBusFdo);
    if (!NT_SUCCESS(Status))
        return Status;

    Fdo = HalpBusFdo->DeviceExtension;
    for (Host = HalpPciHosts; Host; Host = Host->Next)
    {
        for (Index = 0; Index <= Host->Last - Host->First; Index++)
        {
            Bus = &Host->Bus[Index];
            if (!HalpPciIsRoot(Bus))
                continue;

            Status = IoCreateDevice(
                Driver, sizeof(*Extension), NULL, FILE_DEVICE_BUS_EXTENDER, FILE_AUTOGENERATED_DEVICE_NAME, FALSE,
                &Device);
            if (!NT_SUCCESS(Status))
                goto Failure;

            Extension = Device->DeviceExtension;
            Extension->Bus = Bus;
            Extension->Next = Fdo->RootBridges;
            Fdo->RootBridges = Device;
            Fdo->RootCount++;
            Device->Flags &= ~DO_DEVICE_INITIALIZING;
        }
    }

    Status = IoReportDetectedDevice(Driver, Internal, 0, 0, NULL, NULL, FALSE, &Parent);
    if (!NT_SUCCESS(Status))
        goto Failure;

    Parent->Flags &= ~DO_DEVICE_INITIALIZING;
    Status = IoAttachDeviceToDeviceStackSafe(HalpBusFdo, Parent, &Fdo->LowerDevice);
    if (NT_SUCCESS(Status))
    {
        HalpBusFdo->Flags &= ~DO_DEVICE_INITIALIZING;
        return Status;
    }

Failure:
    while (Fdo->RootBridges)
    {
        Device = Fdo->RootBridges;
        Fdo->RootBridges = ((PHALP_PCI_PDO)Device->DeviceExtension)->Next;
        IoDeleteDevice(Device);
    }
    IoDeleteDevice(HalpBusFdo);
    HalpBusFdo = NULL;
    return Status;
}

NTSTATUS
NTAPI
HalpInitPnpDriver(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Driver\\PCI_HAL");

    if (!HalpPciHosts)
        return STATUS_SUCCESS;
    return IoCreateDriver(&Name, HalpBusDriverEntry);
}
