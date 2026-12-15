/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI bridge configuration and BAR allocation for unconfigured hosts
 */

#include "hal.h"
#include "pci.h"

#define PCI_IO_GRANULARITY 0x1000
#define PCI_MEMORY_GRANULARITY 0x100000

typedef struct _HALP_PCI_REQUEST
{
    struct _HALP_PCI_REQUEST *Next;
    PHALP_PCI_BUS Child;
    ULONG Slot;
    ULONG64 Alignment;
    HALP_PCI_BAR Bar;
} HALP_PCI_REQUEST, *PHALP_PCI_REQUEST;

typedef struct _HALP_PCI_PLAN
{
    PHALP_PCI_REQUEST Requests;
    ULONG NextBus;
    ULONG NextDevice;
    UCHAR Bridges[PCI_MAX_DEVICES];
    BOOLEAN Numbered;
} HALP_PCI_PLAN, *PHALP_PCI_PLAN;

static BOOLEAN
HalpPciRequest(PHALP_PCI_PLAN Plan, ULONG Slot, PHALP_PCI_BUS Child, PHALP_PCI_BAR Bar, ULONG64 Alignment)
{
    PHALP_PCI_REQUEST *Link, Request = HalpPciAllocate(sizeof(*Request));

    if (!Request)
        return FALSE;

    Request->Bar = *Bar;
    Request->Child = Child;
    Request->Alignment = Alignment;
    Request->Slot = Slot;
    for (Link = &Plan->Requests; *Link && (*Link)->Alignment >= Alignment; Link = &(*Link)->Next)
    {
        /* Pack large alignments first to avoid holes in bridge windows. */
    }
    Request->Next = *Link;
    *Link = Request;
    return TRUE;
}

static BOOLEAN
HalpPciCollect(PHALP_PCI_BUS Bus, PHALP_PCI_PLAN Plan, ULONG Slot, volatile PCI_COMMON_HEADER *Config)
{
    HALP_PCI_CONFIG Access = {Config, 0};
    PCI_COMMON_HEADER Header;
    HALP_PCI_BAR Bars[PCI_BAR_COUNT];
    ULONG Index, Count;
    UCHAR Secondary, Last;

    if ((Config->HeaderType & ~PCI_MULTIFUNCTION) == PCI_BRIDGE_TYPE)
    {
        Plan->Bridges[Slot & 31] |= 1 << (Slot >> 5);
        Secondary = Config->u.type1.SecondaryBus;
        Last = Config->u.type1.SubordinateBus;
        if (Secondary > (UCHAR)Bus->Number && Last >= Secondary && Last <= (UCHAR)Bus->LastBus)
            Plan->NextBus = max(Plan->NextBus, (Bus->Number & ~255) + Last + 1);
    }

    if (!HalpPciTransfer(&Access, 0, &Header, sizeof(Header), FALSE) ||
        !NT_SUCCESS(HalpPciProbe(&Access, &Header, Bars, &Count)))
        return FALSE;
    for (Index = 0; Index < Count; Index++)
    {
        if (!HalpPciRequest(Plan, Slot, NULL, &Bars[Index], Bars[Index].Size))
            return FALSE;
    }
    return TRUE;
}

/* Reserve configured subordinate ranges before numbering any reset bridges. */
static BOOLEAN
HalpPciScan(PHALP_PCI_BUS Bus, PHALP_PCI_PLAN Plan)
{
    ULONG Device, Function, Slot;
    volatile PCI_COMMON_HEADER *Config;
    BOOLEAN Multi, Success;

    Plan->NextBus = Bus->Number + 1;
    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        Multi = FALSE;
        for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
        {
            Slot = PCI_SLOT(Device, Function);
            Config = HalpPciMap(Bus, Slot);
            if (!Config)
                return FALSE;
            Success = TRUE;
            if (Config->VendorID && Config->VendorID != PCI_INVALID_VENDORID)
            {
                if (!Function)
                    Multi = (Config->HeaderType & PCI_MULTIFUNCTION) != 0;
                Success = HalpPciCollect(Bus, Plan, Slot, Config);
            }
            HalpPciUnmap(Config);
            if (!Success)
                return FALSE;
            if (!Multi)
                break;
        }
    }
    return TRUE;
}

static BOOLEAN
HalpPciNextBridge(PHALP_PCI_BUS Bus, PHALP_PCI_PLAN Plan, PHALP_PCI_BUS *Result)
{
    volatile PCI_COMMON_HEADER *Config;
    volatile struct _PCI_HEADER_TYPE_1 *Bridge;
    PHALP_PCI_BUS Child;
    ULONG Slot, Function, Secondary, Last;
    BOOLEAN Reset, Success;

    *Result = NULL;
    while (Plan->NextDevice < PCI_MAX_DEVICES)
    {
        if (!Plan->Bridges[Plan->NextDevice])
        {
            Plan->NextDevice++;
            continue;
        }

        Function = __builtin_ctz(Plan->Bridges[Plan->NextDevice]);
        Plan->Bridges[Plan->NextDevice] &= ~(1 << Function);
        Slot = PCI_SLOT(Plan->NextDevice, Function);
        Config = HalpPciMap(Bus, Slot);
        if (!Config)
            return FALSE;
        Bridge = &Config->u.type1;
        Secondary = (Bus->Number & ~255) | Bridge->SecondaryBus;
        Last = (Bus->Number & ~255) | Bridge->SubordinateBus;
        Reset = !Bridge->SecondaryBus && !Bridge->SubordinateBus;
        if (Reset)
        {
            Secondary = Plan->NextBus;
            Last = Bus->LastBus;
        }
        Child = HalpPciFindBus(Secondary);
        if (Secondary <= Bus->Number || Last < Secondary || Last > Bus->LastBus || !Child || Child->Parent)
        {
            HalpPciUnmap(Config);
            continue;
        }

        Child->Parent = Bus;
        Child->Firmware = Bus->Firmware;
        Child->BridgeSlot = Slot;
        Child->LastBus = Last;
        if (Reset)
        {
            Bridge->PrimaryBus = Bus->Number;
            Bridge->SubordinateBus = Last;
            Bridge->SecondaryBus = Secondary;
            Bridge->IOBase = 0xf0;
            Bridge->IOLimit = 0;
            Bridge->MemoryBase = Bridge->PrefetchBase = 0xfff0;
            Bridge->MemoryLimit = Bridge->PrefetchLimit = 0;
            Plan[Secondary - Bus->Number].Numbered = TRUE;
        }
        Success = Reset || HalpPciReadWindows(Child, Config);
        HalpPciUnmap(Config);
        *Result = Child;
        return Success;
    }
    return TRUE;
}

static BOOLEAN
HalpPciSizeBridge(PHALP_PCI_BUS Bus, PHALP_PCI_PLAN Plan, PHALP_PCI_PLAN Parent)
{
    PHALP_PCI_REQUEST Request;
    PHALP_PCI_WINDOW Window;
    HALP_PCI_BAR Bar = {0};
    HALP_PCI_SPACE Space;
    ULONG64 Alignment, Granularity;
    volatile PCI_COMMON_HEADER *Config;

    if (!Plan->Numbered)
    {
        for (Window = Bus->Windows; Window; Window = Window->Next)
        {
            Bar.Space = Window->Io ? PciIo : Window->Prefetch ? PciPrefetch : PciMemory;
            Bar.Base = Window->Base;
            Bar.Size = Window->Limit - Window->Base + 1;
            Bar.Assigned = TRUE;
            if (!HalpPciRequest(Parent, Bus->BridgeSlot, Bus, &Bar, 1))
                return FALSE;
        }
        return TRUE;
    }

    Config = HalpPciMap(Bus->Parent, Bus->BridgeSlot);
    if (!Config)
        return FALSE;
    Bus->LastBus = Plan->NextBus - 1;
    Config->u.type1.SubordinateBus = Bus->LastBus;
    Parent->NextBus = Plan->NextBus;
    for (Space = PciIo; Space <= PciPrefetch; Space++)
    {
        Granularity = Space == PciIo ? PCI_IO_GRANULARITY : PCI_MEMORY_GRANULARITY;
        Alignment = Granularity;
        Bar.Size = 0;
        Bar.Space = Space;
        Bar.Maximum = Space == PciPrefetch && (Config->u.type1.PrefetchBase & 1) ? MAXULONG_PTR : MAXULONG;
        if (Space == PciIo && !(Config->u.type1.IOBase & 1))
            Bar.Maximum = MAXUSHORT;
        for (Request = Plan->Requests; Request; Request = Request->Next)
        {
            if (Request->Bar.Space != Space)
                continue;
            Alignment = max(Alignment, Request->Alignment);
            Bar.Maximum = min(Bar.Maximum, Request->Bar.Maximum);
            if (Bar.Size > MAXULONG_PTR - (Request->Alignment - 1) ||
                ALIGN_UP_BY(Bar.Size, Request->Alignment) > MAXULONG_PTR - Request->Bar.Size)
            {
                HalpPciUnmap(Config);
                return FALSE;
            }
            Bar.Size = ALIGN_UP_BY(Bar.Size, Request->Alignment) + Request->Bar.Size;
        }
        if (Bar.Size > MAXULONG_PTR - (Granularity - 1))
        {
            HalpPciUnmap(Config);
            return FALSE;
        }
        Bar.Size = ALIGN_UP_BY(Bar.Size, Granularity);
        if (Bar.Size && !HalpPciRequest(Parent, Bus->BridgeSlot, Bus, &Bar, Alignment))
        {
            HalpPciUnmap(Config);
            return FALSE;
        }
    }
    HalpPciUnmap(Config);
    return TRUE;
}

static BOOLEAN
HalpPciPlace(PHALP_PCI_BUS Bus, PHALP_PCI_PLAN Plan, PHALP_PCI_REQUEST Request)
{
    PHALP_PCI_WINDOW Window;
    PHALP_PCI_REQUEST Other;
    PHALP_PCI_BAR Bar = &Request->Bar;
    BOOLEAN Io = Bar->Space == PciIo;
    ULONG64 Base, Limit, Next;

    for (Window = Bus->Windows; Window; Window = Window->Next)
    {
        if (Io != Window->Io || (Window->Prefetch && Bar->Space != PciPrefetch))
            continue;

        Limit = min(Bar->Maximum, Window->Limit);
        Base = ALIGN_UP_BY(max(Window->Base, 1), Request->Alignment);
        while (Base && Base <= Limit && Bar->Size - 1 <= Limit - Base)
        {
            Next = Base;
            for (Other = Plan->Requests; Other; Other = Other->Next)
            {
                if (Other->Bar.Assigned && (Other->Bar.Space == PciIo) == Io &&
                    Base <= Other->Bar.Base + Other->Bar.Size - 1 && Base + Bar->Size - 1 >= Other->Bar.Base)
                {
                    Next = ALIGN_UP_BY(Other->Bar.Base + Other->Bar.Size, Request->Alignment);
                    break;
                }
            }
            if (!Other)
            {
                Bar->Base = Base;
                Bar->Assigned = TRUE;
                return TRUE;
            }
            if (Next <= Base)
                break;
            Base = Next;
        }
    }
    return FALSE;
}

static BOOLEAN
HalpPciProgram(PHALP_PCI_BUS Bus, PHALP_PCI_REQUEST Request)
{
    PHALP_PCI_BAR Bar = &Request->Bar;
    volatile PCI_COMMON_HEADER *Config;
    volatile struct _PCI_HEADER_TYPE_1 *Bridge;
    volatile ULONG *Register;
    ULONG64 Base = Bar->Base, Limit = Base + Bar->Size - 1;
    USHORT Command;

    if (Request->Child &&
        !HalpPciAddWindow(Request->Child, Bar->Space == PciIo, Bar->Space == PciPrefetch, Base, Base, Bar->Size))
        return FALSE;
    Config = HalpPciMap(Bus, Request->Slot);
    if (!Config)
        return FALSE;

    Command = Config->Command;
    Config->Command = Command & ~PCI_DECODE;
    Bridge = &Config->u.type1;
    if (!Request->Child)
    {
        Register = (volatile ULONG *)((PUCHAR)Config + Bar->Offset);
        Register[0] = Base;
        if (Bar->Wide)
            Register[1] = Base >> 32;
    }
    else if (Bar->Space == PciIo)
    {
        Bridge->IOBaseUpper16 = Base >> 16;
        Bridge->IOLimitUpper16 = Limit >> 16;
        Bridge->IOBase = (Base >> 8) & 0xf0;
        Bridge->IOLimit = (Limit >> 8) & 0xf0;
    }
    else if (Bar->Space == PciMemory)
    {
        Bridge->MemoryBase = (Base >> 16) & 0xfff0;
        Bridge->MemoryLimit = (Limit >> 16) & 0xfff0;
    }
    else
    {
        Bridge->PrefetchBaseUpper32 = Base >> 32;
        Bridge->PrefetchLimitUpper32 = Limit >> 32;
        Bridge->PrefetchBase = (Base >> 16) & 0xfff0;
        Bridge->PrefetchLimit = (Limit >> 16) & 0xfff0;
    }
    if (Request->Child)
    {
        Command |= PCI_ENABLE_BUS_MASTER;
        Command |= Bar->Space == PciIo ? PCI_ENABLE_IO_SPACE : PCI_ENABLE_MEMORY_SPACE;
    }
    Config->Command = Command;
    HalpPciUnmap(Config);
    return TRUE;
}

BOOLEAN
HalpPciConfigure(PHALP_PCI_BUS Root)
{
    PHALP_PCI_BUS Bus = Root, Child;
    PHALP_PCI_PLAN Plans, Plan, Parent;
    PHALP_PCI_REQUEST Request, Next;
    ULONG Index, Count = Root->LastBus - Root->Number + 1;
    BOOLEAN Success = TRUE;

    Plans = HalpPciAllocate(Count * sizeof(*Plans));
    if (!Plans)
        return FALSE;

    /* Depth-first traversal without consuming kernel stack per bridge. */
    while (Success && Bus)
    {
        Plan = &Plans[Bus->Number - Root->Number];
        if ((!Plan->NextBus && !HalpPciScan(Bus, Plan)) || !HalpPciNextBridge(Bus, Plan, &Child))
        {
            Success = FALSE;
            break;
        }
        if (Child)
        {
            Bus = Child;
            continue;
        }
        if (Bus->Parent)
        {
            Parent = &Plans[Bus->Parent->Number - Root->Number];
            Success = HalpPciSizeBridge(Bus, Plan, Parent);
        }
        Bus = Bus->Parent;
    }

    for (Index = 0; Index < Count; Index++)
    {
        Plan = &Plans[Index];
        Bus = HalpPciFindBus(Root->Number + Index);
        for (Request = Plan->Requests; Success && Request; Request = Request->Next)
        {
            if (!Request->Bar.Assigned && HalpPciPlace(Bus, Plan, Request))
                Success = HalpPciProgram(Bus, Request);
        }
        for (Request = Plan->Requests; Request; Request = Next)
        {
            Next = Request->Next;
            ExFreePoolWithTag(Request, TAG_PCI);
        }
    }
    ExFreePoolWithTag(Plans, TAG_PCI);
    return Success;
}
