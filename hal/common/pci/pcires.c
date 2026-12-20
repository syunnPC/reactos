/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI bridge configuration, BAR allocation and NT resource lists
 */

#include "hal.h"
#include "pci.h"

/* Both halves of a 64-bit BAR must be probed with address decoding disabled. */
NTSTATUS
HalpPciProbe(PHALP_PCI_CONFIG Config, PPCI_COMMON_HEADER Header, PHALP_PCI_BAR Bars, PULONG CountOut)
{
    ULONG Type = Header->HeaderType & ~PCI_MULTIFUNCTION;
    ULONG Count, Index, Offset, Low, High, Flags, Used = 0;
    ULONG64 Mask;
    USHORT Command, Disabled;
    ULONG Probe[2], Original[2], Length;
    const ULONG CommandOffset = FIELD_OFFSET(PCI_COMMON_HEADER, Command);
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN Success;
    PHALP_PCI_BAR Bar;
    BOOLEAN Io, Wide, Rom;

    switch (Type)
    {
        case PCI_DEVICE_TYPE:
            Count = PCI_TYPE0_ADDRESSES;
            break;
        case PCI_BRIDGE_TYPE:
            Count = PCI_TYPE1_ADDRESSES;
            break;
        case PCI_CARDBUS_BRIDGE_TYPE:
            Count = 1;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }

    Command = Header->Command & ~PCI_DECODE;
    if (!HalpPciTransfer(Config, CommandOffset, &Command, sizeof(Command), TRUE))
        return STATUS_DEVICE_DATA_ERROR;
    if (!HalpPciTransfer(Config, CommandOffset, &Disabled, sizeof(Disabled), FALSE) || (Disabled & PCI_DECODE))
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto RestoreCommand;
    }
    for (Index = 0; Index <= Count; Index++)
    {
        Rom = Index == Count;
        if (Rom)
        {
            if (Type == PCI_CARDBUS_BRIDGE_TYPE)
                break;
            Offset = Type == PCI_BRIDGE_TYPE ? FIELD_OFFSET(PCI_COMMON_HEADER, u.type1.ROMBaseAddress)
                                             : FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.ROMBaseAddress);
        }
        else
        {
            Offset = FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.BaseAddresses[Index]);
        }
        RtlCopyMemory(&Low, (PUCHAR)Header + Offset, sizeof(Low));
        if (Rom && !(Low & PCI_ROMADDRESS_ENABLED))
            break;
        Io = !Rom && (Low & PCI_ADDRESS_IO_SPACE);
        Flags = Low & PCI_ADDRESS_MEMORY_TYPE_MASK;
        Wide = !Rom && !Io && Flags == PCI_TYPE_64BIT;
        if (Wide && ++Index >= Count)
        {
            Status = STATUS_DEVICE_DATA_ERROR;
            break;
        }

        Length = Wide ? sizeof(Original) : sizeof(ULONG);
        RtlCopyMemory(Original, (PUCHAR)Header + Offset, Length);
        High = Wide ? Original[1] : 0;
        Probe[0] = Rom ? PCI_ADDRESS_ROM_ADDRESS_MASK : MAXULONG;
        Probe[1] = MAXULONG;
        Success = HalpPciTransfer(Config, Offset, Probe, Length, TRUE) &&
                  HalpPciTransfer(Config, Offset, Probe, Length, FALSE);

        /* A failed multi-register SAL transfer may have written only the low half. */
        if (!HalpPciTransfer(Config, Offset, Original, Length, TRUE))
            return STATUS_DEVICE_DATA_ERROR;
        if (!Success)
        {
            Status = STATUS_DEVICE_DATA_ERROR;
            break;
        }

        Flags = Rom ? PCI_ADDRESS_ROM_ADDRESS_MASK : Io ? PCI_ADDRESS_IO_ADDRESS_MASK : PCI_ADDRESS_MEMORY_ADDRESS_MASK;
        Mask = Probe[0] & Flags;
        if (Wide)
            Mask |= (ULONG64)Probe[1] << 32;
        if (!Mask)
            continue;

        Bar = &Bars[Used++];
        Bar->Offset = Offset;
        Bar->Wide = Wide;
        Bar->Rom = Rom;
        Bar->Base = ((ULONG64)High << 32) | (Low & Flags);
        Bar->Size = Mask & -Mask;
        Bar->Maximum = Wide ? MAXULONG_PTR : MAXULONG;
        if (Io && !(Mask & 0xffff0000))
            Bar->Maximum = MAXUSHORT;
        if (!Io && !Rom && (Low & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_20BIT)
            Bar->Maximum = 0xfffff;
        Bar->Space = Io ? PciIo : !Rom && (Low & PCI_ADDRESS_MEMORY_PREFETCHABLE) ? PciPrefetch : PciMemory;
        Bar->Assigned = Bar->Base != 0 || (Header->Command & (Io ? PCI_ENABLE_IO_SPACE : PCI_ENABLE_MEMORY_SPACE));
    }

RestoreCommand:
    if (!HalpPciTransfer(Config, CommandOffset, &Header->Command, sizeof(USHORT), TRUE))
        return STATUS_DEVICE_DATA_ERROR;
    *CountOut = Used;
    return Status;
}

BOOLEAN
HalpPciReadWindows(PHALP_PCI_BUS Child, volatile PCI_COMMON_HEADER *Config)
{
    volatile struct _PCI_HEADER_TYPE_1 *Bridge = &Config->u.type1;
    ULONG64 Base, Limit;
    USHORT Command = Config->Command;

    if (Command & PCI_ENABLE_IO_SPACE)
    {
        Base = (Bridge->IOBase & 0xf0) << 8;
        Limit = ((Bridge->IOLimit & 0xf0) << 8) | 0xfff;
        if (Bridge->IOBase & 1)
        {
            Base |= (ULONG)Bridge->IOBaseUpper16 << 16;
            Limit |= (ULONG)Bridge->IOLimitUpper16 << 16;
        }
        if (Base <= Limit && !HalpPciAddWindow(Child, TRUE, FALSE, Base, Base, Limit - Base + 1))
            return FALSE;
    }

    if (Command & PCI_ENABLE_MEMORY_SPACE)
    {
        Base = (ULONG)(Bridge->MemoryBase & 0xfff0) << 16;
        Limit = ((ULONG)Bridge->MemoryLimit << 16) | 0xfffff;
        if (Base <= Limit && !HalpPciAddWindow(Child, FALSE, FALSE, Base, Base, Limit - Base + 1))
            return FALSE;

        Base = (ULONG)(Bridge->PrefetchBase & 0xfff0) << 16;
        Limit = ((ULONG)Bridge->PrefetchLimit << 16) | 0xfffff;
        if (Bridge->PrefetchBase & 1)
        {
            Base |= (ULONG64)Bridge->PrefetchBaseUpper32 << 32;
            Limit |= (ULONG64)Bridge->PrefetchLimitUpper32 << 32;
        }
        if (Base <= Limit && !HalpPciAddWindow(Child, FALSE, TRUE, Base, Base, Limit - Base + 1))
            return FALSE;
    }
    return TRUE;
}

/* A candidate must fit through the entire path to the host. */
static BOOLEAN
HalpPciFitRange(
    PHALP_PCI_BUS Bus,
    HALP_PCI_SPACE Space,
    ULONG64 Length,
    ULONG Alignment,
    PULONG64 Minimum,
    PULONG64 Maximum)
{
    PHALP_PCI_BUS Current;
    PHALP_PCI_WINDOW Window, Best;
    ULONG64 Base, Limit, Start, End, Next;

    if (!Length || (Alignment & (Alignment - 1)))
        return FALSE;
    Base = ALIGN_UP_BY(*Minimum, Alignment);
    if (Base < *Minimum)
        return FALSE;

    while (Base <= *Maximum && Length - 1 <= *Maximum - Base)
    {
        Limit = *Maximum;
        for (Current = Bus; Current; Current = Current->Parent)
        {
            if (!Current->Windows && !Current->Parent && Current->HostType == PciHostMcfg && Space != PciIo)
                continue;

            Best = NULL;
            for (Window = Current->Windows; Window; Window = Window->Next)
            {
                if (Window->Io != (Space == PciIo) || (Window->Prefetch && Space != PciPrefetch))
                    continue;

                Start = ALIGN_UP_BY(max(Base, Window->Base), Alignment);
                End = min(Window->Limit, *Maximum);
                if (Start < Base || Start < Window->Base || Start > End || Length - 1 > End - Start)
                    continue;
                if (!Best || Start < Next || (Start == Next && Window->Limit > Best->Limit))
                {
                    Best = Window;
                    Next = Start;
                }
            }
            if (!Best)
                return FALSE;
            if (Next > Base)
            {
                /* Moving up to a parent window invalidates the previous intersections. */
                Base = Next;
                break;
            }
            Limit = min(Limit, Best->Limit);
        }
        if (!Current)
        {
            *Minimum = Base;
            *Maximum = Limit;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN
HalpPciContains(PHALP_PCI_BUS Bus, PHALP_PCI_BAR Bar)
{
    ULONG64 Base = Bar->Base;
    ULONG64 Limit = Base + Bar->Size - 1;

    return HalpPciFitRange(Bus, Bar->Space, Bar->Size, 1, &Base, &Limit);
}

static VOID
HalpPciDescribeRange(PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc, PHALP_PCI_BAR Bar, BOOLEAN Window)
{
    Desc->ShareDisposition = CmResourceShareDeviceExclusive;
    Desc->u.Generic.Start.QuadPart = Bar->Base;
    Desc->u.Generic.Length = Bar->Size;
    if (Bar->Space == PciIo)
    {
        Desc->Type = CmResourceTypePort;
        Desc->Flags = CM_RESOURCE_PORT_IO | CM_RESOURCE_PORT_POSITIVE_DECODE |
                      (Window ? CM_RESOURCE_PORT_WINDOW_DECODE : CM_RESOURCE_PORT_BAR);
        if (Bar->Maximum == MAXUSHORT)
            Desc->Flags |= CM_RESOURCE_PORT_16_BIT_DECODE;
    }
    else
    {
        Desc->Type = CmResourceTypeMemory;
        Desc->Flags = Window     ? CM_RESOURCE_MEMORY_WINDOW_DECODE
                      : Bar->Rom ? CM_RESOURCE_MEMORY_READ_ONLY
                                 : CM_RESOURCE_MEMORY_BAR;
        if (Bar->Space == PciPrefetch)
            Desc->Flags |= CM_RESOURCE_MEMORY_PREFETCHABLE;
        if (Bar->Size > MAXULONG)
        {
            Desc->Type = CmResourceTypeMemoryLarge;
            if (Bar->Size <= CM_RESOURCE_MEMORY_LARGE_40_MAXLEN)
            {
                Desc->Flags |= CM_RESOURCE_MEMORY_LARGE_40;
                Desc->u.Generic.Length = Bar->Size >> 8;
            }
            else if (Bar->Size <= CM_RESOURCE_MEMORY_LARGE_48_MAXLEN)
            {
                Desc->Flags |= CM_RESOURCE_MEMORY_LARGE_48;
                Desc->u.Generic.Length = Bar->Size >> 16;
            }
            else
            {
                Desc->Flags |= CM_RESOURCE_MEMORY_LARGE_64;
                Desc->u.Generic.Length = Bar->Size >> 32;
            }
        }
    }
}

NTSTATUS
NTAPI
HalAssignSlotResources(
    PUNICODE_STRING RegistryPath,
    PUNICODE_STRING DriverClassName,
    PDRIVER_OBJECT DriverObject,
    PDEVICE_OBJECT DeviceObject,
    INTERFACE_TYPE BusType,
    ULONG BusNumber,
    ULONG SlotNumber,
    PCM_RESOURCE_LIST *AllocatedResources)
{
    PHALP_PCI_BUS Bus, Child = NULL;
    PHALP_PCI_WINDOW Window;
    HALP_PCI_CONFIG Config;
    PCI_COMMON_HEADER Header, Current;
    HALP_PCI_BAR Bars[PCI_BAR_COUNT];
    PCM_RESOURCE_LIST Resources;
    PCM_PARTIAL_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc;
    ULONG Count, Index, Other, Size, Interrupt, Forwarded = 0;
    USHORT Decode = 0;
    BOOLEAN Conflict;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    *AllocatedResources = NULL;
    if (BusType != PCIBus || SlotNumber > 0xff)
        return STATUS_INVALID_PARAMETER;
    Bus = HalpPciFindBus(BusNumber);
    if (!Bus || (!Bus->Parent && Bus->LastBus < Bus->Number))
        return STATUS_NO_SUCH_DEVICE;

    Status = HalpPciOpen(&Config, Bus, SlotNumber, &Header);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!Header.VendorID || Header.VendorID == PCI_INVALID_VENDORID)
        Status = STATUS_NO_SUCH_DEVICE;
    else
        Status = HalpPciProbe(&Config, &Header, Bars, &Count);
    HalpPciClose(&Config);
    if (!NT_SUCCESS(Status))
        return Status;

    Interrupt = HalpPciInterrupt(Bus, SlotNumber, Header.u.type0.InterruptPin, Header.u.type0.InterruptLine);
    if ((Header.HeaderType & ~PCI_MULTIFUNCTION) == PCI_BRIDGE_TYPE)
    {
        Child = HalpPciFindBus((BusNumber & ~255) | Header.u.type1.SecondaryBus);
        if (Child && Child->Parent == Bus && Child->BridgeSlot == SlotNumber)
        {
            Forwarded = 1;
            for (Window = Child->Windows; Window; Window = Window->Next)
                Forwarded++;
        }
    }

    for (Index = 0; Index < Count; Index++)
    {
        /* A firmware-assigned aperture can start at PCI address zero. */
        if ((Bars[Index].Base & (Bars[Index].Size - 1)) ||
            (!Bars[Index].Assigned && !(Bus->Firmware && Bus->Windows)) || !HalpPciContains(Bus, &Bars[Index]))
            return STATUS_CONFLICTING_ADDRESSES;
        for (Other = 0; Other < Index; Other++)
        {
            if ((Bars[Index].Space == PciIo) == (Bars[Other].Space == PciIo) &&
                Bars[Index].Base <= Bars[Other].Base + Bars[Other].Size - 1 &&
                Bars[Other].Base <= Bars[Index].Base + Bars[Index].Size - 1)
                return STATUS_CONFLICTING_ADDRESSES;
        }
        Decode |= Bars[Index].Space == PciIo ? PCI_ENABLE_IO_SPACE : PCI_ENABLE_MEMORY_SPACE;
    }

    Size = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) +
           (Count + !!Interrupt) * sizeof(*Desc);
    Resources = HalpPciAllocate(Size + Forwarded * sizeof(*Desc));
    if (!Resources)
        return STATUS_INSUFFICIENT_RESOURCES;

    Resources->Count = 1;
    Resources->List[0].InterfaceType = BusType;
    Resources->List[0].BusNumber = BusNumber;
    List = &Resources->List[0].PartialResourceList;
    List->Version = List->Revision = 1;
    for (Index = 0; Index < Count; Index++)
        HalpPciDescribeRange(&List->PartialDescriptors[List->Count++], &Bars[Index], FALSE);

    if (Interrupt)
    {
        Desc = &List->PartialDescriptors[List->Count++];
        Desc->Type = CmResourceTypeInterrupt;
        Desc->ShareDisposition = CmResourceShareShared;
        Desc->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
        Desc->u.Interrupt.Level = Desc->u.Interrupt.Vector = Interrupt;
        Desc->u.Interrupt.Affinity = (KAFFINITY)-1;
    }

    if (List->Count)
    {
        Status = IoReportResourceUsage(
            DriverClassName, DriverObject, DeviceObject ? NULL : Resources, DeviceObject ? 0 : Size, DeviceObject,
            DeviceObject ? Resources : NULL, DeviceObject ? Size : 0, FALSE, &Conflict);
        if (!NT_SUCCESS(Status) || Conflict)
        {
            ExFreePoolWithTag(Resources, TAG_PCI);
            return NT_SUCCESS(Status) ? STATUS_CONFLICTING_ADDRESSES : Status;
        }
    }

    /* Windows forward child resources and are not exclusive BAR claims. */
    if (Forwarded)
    {
        HALP_PCI_BAR Range = {0};

        Desc = &List->PartialDescriptors[List->Count++];
        Desc->Type = CmResourceTypeBusNumber;
        Desc->ShareDisposition = CmResourceShareDeviceExclusive;
        Desc->u.BusNumber.Start = Child->Number;
        Desc->u.BusNumber.Length = Child->LastBus - Child->Number + 1;
        for (Window = Child->Windows; Window; Window = Window->Next)
        {
            Range.Base = Window->Base;
            Range.Size = Window->Limit - Window->Base + 1;
            Range.Space = Window->Io ? PciIo : Window->Prefetch ? PciPrefetch : PciMemory;
            Desc = &List->PartialDescriptors[List->Count++];
            HalpPciDescribeRange(Desc, &Range, TRUE);
            Desc->ShareDisposition = CmResourceShareShared;
        }
    }

    /* EFI can leave assigned BARs disabled on devices it did not start. */
    if (Decode & ~Header.Command)
    {
        Status = HalpPciOpen(&Config, Bus, SlotNumber, &Current);
        if (NT_SUCCESS(Status))
        {
            if (Current.VendorID != Header.VendorID || Current.DeviceID != Header.DeviceID ||
                Current.HeaderType != Header.HeaderType)
                Status = STATUS_NO_SUCH_DEVICE;
            for (Index = 0; NT_SUCCESS(Status) && Index < Count; Index++)
            {
                ULONG Offset = Bars[Index].Offset;
                ULONG Length = Bars[Index].Wide ? sizeof(ULONG64) : sizeof(ULONG);
                if (RtlCompareMemory((PUCHAR)&Current + Offset, (PUCHAR)&Header + Offset, Length) != Length)
                    Status = STATUS_CONFLICTING_ADDRESSES;
            }
            Current.Command |= Decode;
            if (NT_SUCCESS(Status) &&
                !HalpPciTransfer(
                    &Config, FIELD_OFFSET(PCI_COMMON_HEADER, Command), &Current.Command, sizeof(USHORT), TRUE))
                Status = STATUS_DEVICE_DATA_ERROR;
            HalpPciClose(&Config);
        }
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Resources, TAG_PCI);
            return Status;
        }
    }
    *AllocatedResources = Resources;
    return STATUS_SUCCESS;
}

static BOOLEAN
HalpPciAdjustRange(PHALP_PCI_BUS Bus, PIO_RESOURCE_DESCRIPTOR Desc)
{
    ULONG64 Base = Desc->u.Generic.MinimumAddress.QuadPart;
    ULONG64 Limit = Desc->u.Generic.MaximumAddress.QuadPart;
    HALP_PCI_SPACE Space = Desc->Type == CmResourceTypePort                  ? PciIo
                           : (Desc->Flags & CM_RESOURCE_MEMORY_PREFETCHABLE) ? PciPrefetch
                                                                             : PciMemory;

    ULONG64 Alignment;
    ULONG64 Length = RtlIoDecodeMemIoResource(Desc, &Alignment, NULL, NULL);

    if (!HalpPciFitRange(Bus, Space, Length, max(Alignment, 1), &Base, &Limit))
        return FALSE;

    Desc->u.Generic.MinimumAddress.QuadPart = Base;
    Desc->u.Generic.MaximumAddress.QuadPart = Limit;
    return TRUE;
}

static NTSTATUS
HalpPciFilterResources(
    PHALP_PCI_BUS Bus,
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements,
    PIO_RESOURCE_REQUIREMENTS_LIST Result)
{
    PIO_RESOURCE_LIST List = Requirements->List, Output = Result->List;
    PIO_RESOURCE_DESCRIPTOR Desc, Target;
    PCI_COMMON_HEADER Header;
    ULONG Index, Item, Remaining, Interrupt = MAXULONG;
    BOOLEAN Valid, Matched;
    const ULONG HeaderSize = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List);
    const ULONG ListHeader = FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors);

    RtlCopyMemory(Result, Requirements, HeaderSize);
    Result->AlternativeLists = 0;
    Remaining = Requirements->ListSize - HeaderSize;
    for (Index = 0; Index < Requirements->AlternativeLists; Index++)
    {
        if (Remaining < ListHeader || List->Count > (Remaining - ListHeader) / sizeof(*Desc))
            return STATUS_INVALID_PARAMETER;
        Remaining -= ListHeader + List->Count * sizeof(*Desc);
        RtlCopyMemory(Output, List, ListHeader);
        Output->Count = 0;
        Valid = Matched = TRUE;
        for (Item = 0; Item < List->Count; Item++)
        {
            Desc = &List->Descriptors[Item];
            if (!(Desc->Option & IO_RESOURCE_ALTERNATIVE))
            {
                if (!Matched)
                {
                    Valid = FALSE;
                    break;
                }
                Matched = FALSE;
            }

            Target = &Output->Descriptors[Output->Count];
            *Target = *Desc;
            if (Desc->Type == CmResourceTypeInterrupt && !(Desc->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
            {
                if (Interrupt == MAXULONG)
                {
                    if (HalGetBusData(
                            PCIConfiguration, Requirements->BusNumber, Requirements->SlotNumber, &Header,
                            sizeof(Header)) != sizeof(Header))
                        return STATUS_NO_SUCH_DEVICE;
                    Interrupt = HalpPciInterrupt(
                        Bus, Requirements->SlotNumber, Header.u.type0.InterruptPin, Header.u.type0.InterruptLine);
                }
                if (!Interrupt)
                    continue;
                Target->u.Interrupt.MinimumVector = Target->u.Interrupt.MaximumVector = Interrupt;
                Target->ShareDisposition = CmResourceShareShared;
                Target->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
            }
            else if (
                (Desc->Type == CmResourceTypePort || Desc->Type == CmResourceTypeMemory ||
                 Desc->Type == CmResourceTypeMemoryLarge) &&
                !HalpPciAdjustRange(Bus, Target))
            {
                continue;
            }

            /* Promote the first usable alternative if the preferred BAR did not fit. */
            if (!Matched)
                Target->Option &= ~IO_RESOURCE_ALTERNATIVE;
            Matched = TRUE;
            Output->Count++;
        }
        if (Valid && Matched)
        {
            Result->AlternativeLists++;
            Output = (PIO_RESOURCE_LIST)&Output->Descriptors[Output->Count];
        }
        List = (PIO_RESOURCE_LIST)&List->Descriptors[List->Count];
    }

    Result->ListSize = (PUCHAR)Output - (PUCHAR)Result;
    return Result->AlternativeLists ? STATUS_SUCCESS : STATUS_CONFLICTING_ADDRESSES;
}

NTSTATUS
NTAPI
HalAdjustResourceList(PIO_RESOURCE_REQUIREMENTS_LIST *ResourceList)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Requirements = *ResourceList, Result;
    PHALP_PCI_BUS Bus;
    NTSTATUS Status;

    if (!Requirements || Requirements->InterfaceType != PCIBus)
        return STATUS_SUCCESS;
    if (Requirements->ListSize < FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List))
        return STATUS_INVALID_PARAMETER;
    Bus = HalpPciResourceBus(Requirements->BusNumber);
    if (!Bus)
        return STATUS_NO_SUCH_DEVICE;
    if (!Requirements->AlternativeLists)
        return STATUS_SUCCESS;

    Result = ExAllocatePoolWithTag(PagedPool, Requirements->ListSize, TAG_PCI);
    if (!Result)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = HalpPciFilterResources(Bus, Requirements, Result);
    if (NT_SUCCESS(Status))
        RtlCopyMemory(Requirements, Result, Result->ListSize);
    ExFreePoolWithTag(Result, TAG_PCI);
    return Status;
}
