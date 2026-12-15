/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI host bridges, firmware apertures and INTx routing
 */

#include "hal.h"
#include "pci.h"

PHALP_PCI_HOST HalpPciHosts;

PVOID
HalpPciAllocate(SIZE_T Size)
{
    PVOID Buffer = ExAllocatePoolWithTag(NonPagedPool, Size, TAG_PCI);

    if (Buffer)
        RtlZeroMemory(Buffer, Size);
    return Buffer;
}

static PHALP_PCI_HOST
HalpPciFindHost(ULONG Number)
{
    PHALP_PCI_HOST Host;

    for (Host = HalpPciHosts; Host; Host = Host->Next)
    {
        if (Number >= Host->First && Number <= Host->Last)
            return Host;
    }
    return NULL;
}

PHALP_PCI_BUS
HalpPciFindBus(ULONG Number)
{
    PHALP_PCI_HOST Host = HalpPciFindHost(Number);

    return Host ? &Host->Bus[Number - Host->First] : NULL;
}

/* EFI host apertures also describe spare bus numbers reserved by firmware. */
PHALP_PCI_BUS
HalpPciResourceBus(ULONG Number)
{
    PHALP_PCI_HOST Host = HalpPciFindHost(Number);
    PHALP_PCI_BUS Bus;

    if (!Host)
        return NULL;
    Bus = &Host->Bus[Number - Host->First];
    if (!Bus->Parent && Bus->HostType == PciHostSal)
        return Host->Bus;
    return Bus;
}

BOOLEAN
HalpPciTranslate(ULONG Number, ULONG Space, PULONG64 Address)
{
    PHALP_PCI_BUS Bus = HalpPciResourceBus(Number);
    PHALP_PCI_WINDOW Window;

    if (!Bus)
        return FALSE;
    do
    {
        for (Window = Bus->Windows; Window; Window = Window->Next)
        {
            if (Space == Window->Io && *Address >= Window->Base && *Address <= Window->Limit)
                break;
        }
        if (!Window)
            return !Space && !Bus->Windows && !Bus->Parent && Bus->HostType == PciHostMcfg;
        *Address = Window->SystemBase + (*Address - Window->Base);
        Bus = Bus->Parent;
    } while (Bus);
    return TRUE;
}

BOOLEAN
HalpPciAddWindow(PHALP_PCI_BUS Bus, BOOLEAN Io, BOOLEAN Prefetch, ULONG64 Base, ULONG64 SystemBase, ULONG64 Length)
{
    PHALP_PCI_WINDOW Window;

    if (!Length || Length - 1 > MAXULONG_PTR - Base || Length - 1 > MAXULONG_PTR - SystemBase)
        return TRUE;

    Window = HalpPciAllocate(sizeof(*Window));
    if (!Window)
        return FALSE;

    Window->Base = Base;
    Window->Limit = Base + Length - 1;
    Window->SystemBase = SystemBase;
    Window->Io = Io;
    Window->Prefetch = Prefetch;
    Window->Next = Bus->Windows;
    Bus->Windows = Window;
    return TRUE;
}

BOOLEAN
HalpPciAddRoute(PHALP_PCI_BUS Bus, ULONG Address, ULONG Mask, ULONG Pin, ULONG PinMask, ULONG Interrupt)
{
    PHALP_PCI_ROUTE Route;

    if (!HalpPciValidInterrupt(Interrupt))
        return TRUE;

    Route = HalpPciAllocate(sizeof(*Route));
    if (!Route)
        return FALSE;

    Route->Address = Address;
    Route->Mask = Mask;
    Route->Pin = Pin;
    Route->PinMask = PinMask;
    Route->Interrupt = Interrupt;
    Route->Next = Bus->Routes;
    Bus->Routes = Route;
    return TRUE;
}

/* Bus numbers include the PCI segment in bits 8..23. */
BOOLEAN
HalpPciAddHost(ULONG Segment, ULONG First, ULONG Last, ULONG64 Ecam, HALP_PCI_HOST_TYPE Type)
{
    PHALP_PCI_HOST Host;
    PHALP_PCI_BUS Bus;
    ULONG Index, Count;

    if (Segment > MAXUSHORT || First > Last || Last > PCI_MAX_BRIDGE_NUMBER || (Ecam & ((1 << PCI_BUS_SHIFT) - 1)))
        return TRUE;
    Count = Last - First + 1;
    if (Ecam > (1ULL << 48) - (Count << PCI_BUS_SHIFT))
        return TRUE;

    First |= Segment << 8;
    Last |= Segment << 8;
    for (Host = HalpPciHosts; Host; Host = Host->Next)
    {
        if (First <= Host->Last && Last >= Host->First)
            return TRUE;
    }

    Host = HalpPciAllocate(FIELD_OFFSET(HALP_PCI_HOST, Bus[Count]));
    if (!Host)
        return FALSE;
    Host->First = First;
    Host->Last = Last;
    Host->Bus[0].LastBus = Last;
    for (Index = 0; Index < Count; Index++)
    {
        Bus = &Host->Bus[Index];
        Bus->Number = First + Index;
        Bus->HostType = Type;
        Bus->Firmware = Type != PciHostDeviceTree;
        Bus->Express = Type != PciHostSal;
        if (Type != PciHostSal)
            Bus->Ecam = Ecam + (Index << PCI_BUS_SHIFT);
    }
    Host->Next = HalpPciHosts;
    HalpPciHosts = Host;
    return TRUE;
}

/* EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL.Configuration() returns QWord descriptors. */
#include <pshpack1.h>
typedef struct _HALP_PCI_QWORD
{
    UCHAR Tag;
    USHORT Size;
    UCHAR Type;
    UCHAR Flags;
    UCHAR TypeFlags;
    ULONG64 Granularity;
    ULONG64 Minimum;
    ULONG64 Maximum;
    ULONG64 Translation;
    ULONG64 Length;
} HALP_PCI_QWORD, *PHALP_PCI_QWORD;
#include <poppack.h>

BOOLEAN
HalpPciEfi(PEFI_PCI_ROOT_BRIDGE Bridge, BOOLEAN CreateHost)
{
    PHALP_PCI_QWORD Range = Bridge->Resources;
    PHALP_PCI_BUS Bus;
    ULONG First = MAXULONG, Last = 0;
    ULONG Size = Bridge->ResourcesSize, Count = 0, Index;

    if (Bridge->Segment > MAXUSHORT)
        return TRUE;
    while (Size >= sizeof(*Range) && Range[Count].Tag == 0x8a && Range[Count].Size == sizeof(*Range) - 3)
    {
        if (Range[Count].Type == 2 && Range[Count].Minimum <= Range[Count].Maximum &&
            Range[Count].Maximum <= PCI_MAX_BRIDGE_NUMBER)
        {
            First = Range[Count].Minimum;
            Last = Range[Count].Maximum;
        }
        Size -= sizeof(*Range);
        Count++;
    }
    if (First > Last || Size < 2 || Range[Count].Tag != 0x79)
        return TRUE;

    if (CreateHost && !HalpPciAddHost(Bridge->Segment, First, Last, 0, PciHostSal))
        return FALSE;
    Bus = HalpPciFindBus((Bridge->Segment << 8) | First);
    if (!Bus || (CreateHost && Bus->LastBus != ((Bridge->Segment << 8) | Last)))
        return TRUE;

    /* EFI may also have configured a root described by the device tree. */
    Bus->Firmware = TRUE;
    if (Bus->Windows)
        return TRUE;

    Bus->LastBus = (Bridge->Segment << 8) | Last;
    for (Index = 0; Index < Count; Index++, Range++)
    {
        if (Range->Type <= 1 && !HalpPciAddWindow(
                                    Bus, Range->Type == 1, (Range->TypeFlags & 6) == 6,
                                    Range->Minimum + Range->Translation, Range->Minimum, Range->Length))
            return FALSE;
    }
    return TRUE;
}

ULONG
HalpPciInterrupt(PHALP_PCI_BUS Bus, ULONG Slot, UCHAR Pin, UCHAR Line)
{
    PHALP_PCI_ROUTE Route;
    ULONG Address;

    if (!Pin || Pin > 4)
        return 0;

    while (Bus->Parent)
    {
        Pin = 1 + ((Pin - 1 + (Slot & 31)) & 3);
        Slot = Bus->BridgeSlot;
        Bus = Bus->Parent;
    }
    Address = ((Bus->Number & 255) << 16) | (PCI_DEVFN(Slot) << 8);
    for (Route = Bus->Routes; Route; Route = Route->Next)
    {
        if (!((Route->Address ^ Address) & Route->Mask) && !((Route->Pin ^ Pin) & Route->PinMask))
            return Route->Interrupt;
    }
    return Line != 0xff && Line && HalpPciValidInterrupt(Line) ? Line : 0;
}

/* Firmware has already numbered the buses. Visit only reachable bridges. */
BOOLEAN
HalpPciScanFirmware(PHALP_PCI_BUS Root)
{
    PHALP_PCI_BUS Bus, Child;
    PCI_COMMON_HEADER Header;
    ULONG Number, Device, Function, Slot, Secondary, Last;
    BOOLEAN Multi;

    for (Number = Root->Number; Number <= Root->LastBus; Number++)
    {
        Bus = HalpPciFindBus(Number);
        if (!Bus || (Bus != Root && !Bus->Parent))
            continue;
        for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
        {
            Multi = FALSE;
            for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
            {
                if (Function && !Multi)
                    break;
                Slot = PCI_SLOT(Device, Function);
                if (HalGetBusData(PCIConfiguration, Number, Slot, &Header, sizeof(Header)) != sizeof(Header) ||
                    !Header.VendorID || Header.VendorID == PCI_INVALID_VENDORID)
                    continue;
                if (!Function)
                    Multi = (Header.HeaderType & PCI_MULTIFUNCTION) != 0;
                if ((Header.HeaderType & ~PCI_MULTIFUNCTION) != PCI_BRIDGE_TYPE)
                    continue;

                Secondary = (Number & ~255) | Header.u.type1.SecondaryBus;
                Last = (Number & ~255) | Header.u.type1.SubordinateBus;
                if (Secondary <= Number || Last < Secondary || Last > Bus->LastBus)
                    continue;
                Child = HalpPciFindBus(Secondary);
                if (!Child || Child->Parent || HalpPciIsRoot(Child))
                    continue;
                Child->Parent = Bus;
                Child->BridgeSlot = Slot;
                Child->LastBus = Last;
                Child->Firmware = TRUE;
                if (!HalpPciReadWindows(Child, &Header))
                    return FALSE;
            }
        }
    }
    return TRUE;
}
