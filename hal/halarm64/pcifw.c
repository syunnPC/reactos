/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI ECAM, host apertures and interrupt routing from firmware
 */

#include "hal.h"
#include "acpi.h"
#include "fdt.h"
#include "pci.h"

static BOOLEAN
HalpPciMcfg(PMCFG_TABLE Table)
{
    PMCFG_ALLOCATION Entry;
    ULONG Count, Index;
    ULONG64 Offset;

    if (Table->Header.Length < sizeof(*Table))
        return TRUE;
    Count = (Table->Header.Length - FIELD_OFFSET(MCFG_TABLE, Allocation)) / sizeof(*Entry);
    for (Index = 0; Index < Count; Index++)
    {
        Entry = &Table->Allocation[Index];
        /* MCFG always gives the address for bus zero. */
        Offset = Entry->StartBusNumber << PCI_BUS_SHIFT;
        if (Entry->BaseAddress <= MAXULONG_PTR - Offset &&
            !HalpPciAddHost(
                Entry->PciSegmentGroup, Entry->StartBusNumber, Entry->EndBusNumber, Entry->BaseAddress + Offset,
                PciHostMcfg))
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN
HalpPciAcpi(PLOADER_PARAMETER_BLOCK LoaderBlock, PULONG64 Dsdt)
{
    PDESCRIPTION_HEADER Root, Header;
    PFADT Fadt;
    ULONG Count, Index;
    ULONG64 Address;
    BOOLEAN Success = TRUE, Extended;

    Root = HalpMapTable(HalpAcpiRoot(LoaderBlock), TRUE);
    if (!Root)
        return TRUE;

    Extended = Root->Signature == XSDT_SIGNATURE;
    Count = (Root->Length - sizeof(*Root)) / (Extended ? 8 : 4);
    for (Index = 0; Index < Count && Success; Index++)
    {
        Address = Extended ? ((PXSDT)Root)->Tables[Index].QuadPart : ((PRSDT)Root)->Tables[Index];
        Header = HalpMapTable(Address, FALSE);
        if (!Header)
            continue;

        if (Header->Signature == MCFG_SIGNATURE)
            Success = HalpPciMcfg((PMCFG_TABLE)Header);
        else if (Header->Signature == FADT_SIGNATURE && Header->Length >= RTL_SIZEOF_THROUGH_FIELD(FADT, dsdt))
        {
            Fadt = (PFADT)Header;
            *Dsdt = Fadt->dsdt;
            if (Header->Length >= RTL_SIZEOF_THROUGH_FIELD(FADT, x_dsdt) && Fadt->x_dsdt.QuadPart)
                *Dsdt = Fadt->x_dsdt.QuadPart;
        }
        HalpUnmapPhysical(Header, Header->Length);
    }
    HalpUnmapPhysical(Root, Root->Length);
    return Success;
}

static BOOLEAN
HalpPciRanges(PFDT Tree, PUCHAR Node, PHALP_PCI_BUS Bus, BOOLEAN Dma)
{
    PUCHAR Parent = FdtParent(Tree, Node), Data;
    ULONG Ac, Size, Entry, Flags, Space;
    ULONG64 Base, Address, Length;

    if (!Parent)
        return TRUE;
    Ac = FdtValue(Tree, Parent, "#address-cells", 2);
    if (!Ac || Ac > 2)
        return TRUE;
    Data = FdtProperty(Tree, Node, Dma ? "dma-ranges" : "ranges", &Size);
    Entry = (3 + Ac + 2) * 4;
    for (; Size >= Entry; Data += Entry, Size -= Entry)
    {
        Flags = FdtUint(Data);
        Space = (Flags >> 24) & 3;
        Base = FdtCells(Data + 4, 2);
        Address = FdtCells(Data + 12, Ac);
        Length = FdtCells(Data + 12 + 4 * Ac, 2);
        if (!Space || !FdtTranslate(Tree, Parent, &Address, &Length))
            continue;
        if (Dma)
        {
            if (Space != 1 && !HalpRegisterDmaRange(PCIBus, Bus->Number, Bus->LastBus, Address, Base, Length))
                return FALSE;
        }
        else if (!HalpPciAddWindow(Bus, Space == 1, (Flags & (1 << 30)) != 0, Base, Address, Length))
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN
HalpPciInterruptMap(PFDT Tree, PUCHAR Node, PHALP_PCI_BUS Bus)
{
    PUCHAR Mask, Data, Parent = NULL, Specifier;
    ULONG Size, Handle = 0, Ac = 0, Ic = 0, Entry;
    ULONG AddressMask = MAXULONG, PinMask = MAXULONG;
    FDT_TOKEN Token;
    BOOLEAN Gic = FALSE;

    Mask = FdtProperty(Tree, Node, "interrupt-map-mask", &Size);
    if (Mask)
    {
        if (Size != 16)
            return TRUE;
        AddressMask = FdtUint(Mask);
        PinMask = FdtUint(Mask + 12);
    }
    Data = FdtProperty(Tree, Node, "interrupt-map", &Size);
    while (Size >= 20)
    {
        if (!Parent || Handle != FdtUint(Data + 16))
        {
            Handle = FdtUint(Data + 16);
            Parent = Tree->Root;
            for (;;)
            {
                if (!FdtNext(Tree, &Parent, &Token) || Token.Kind == FDT_END)
                    return TRUE;
                if (Token.Kind == FDT_BEGIN_NODE && FdtValue(Tree, Parent, "phandle", 0) == Handle)
                    break;
            }
            if (!Handle)
                break;
            Ac = FdtValue(Tree, Parent, "#address-cells", 0);
            Ic = FdtValue(Tree, Parent, "#interrupt-cells", 0);
            Gic = FdtCompatible(Tree, Parent, "arm,gic-v3") || FdtCompatible(Tree, Parent, "arm,cortex-a15-gic") ||
                  FdtCompatible(Tree, Parent, "arm,gic-400");
        }
        if (Ac > (Size - 20) / 4 || Ic > (Size - 20) / 4 - Ac)
            break;
        Entry = 20 + 4 * (Ac + Ic);
        Specifier = Data + 20 + 4 * Ac;
        if (Gic && Ic >= 3 && !FdtUint(Specifier) && FdtUint(Specifier + 4) < 988 &&
            !HalpPciAddRoute(Bus, FdtUint(Data), AddressMask, FdtUint(Data + 12), PinMask, 32 + FdtUint(Specifier + 4)))
            return FALSE;
        Data += Entry;
        Size -= Entry;
    }
    return TRUE;
}

static BOOLEAN
HalpPciDeviceTree(PFDT Tree)
{
    FDT_TOKEN Token;
    PUCHAR Cursor = Tree->Root, Data, Node;
    ULONG Size, First, Last, Segment, NextSegment = 0;
    ULONG64 Base, Length;
    PHALP_PCI_BUS Bus;
    PCSTR Status;

    while (FdtNext(Tree, &Cursor, &Token) && Token.Kind != FDT_END)
    {
        if (Token.Kind != FDT_BEGIN_NODE || !FdtCompatible(Tree, Cursor, "pci-host-ecam-generic") ||
            FdtValue(Tree, Cursor, "#address-cells", 3) != 3 || FdtValue(Tree, Cursor, "#size-cells", 2) != 2)
            continue;

        for (Node = Cursor; Node; Node = FdtParent(Tree, Node))
        {
            Status = FdtString(Tree, Node, "status");
            if (Status && strcmp(Status, "okay") && strcmp(Status, "ok"))
                break;
        }
        if (Node || !FdtReg(Tree, Cursor, 0, &Base, &Length) || Length < (1 << PCI_BUS_SHIFT))
            continue;

        Data = FdtProperty(Tree, Cursor, "bus-range", &Size);
        if (Data && Size != 8)
            continue;
        First = Data ? FdtUint(Data) : 0;
        Last = Data ? FdtUint(Data + 4) : 255;
        Segment = FdtValue(Tree, Cursor, "linux,pci-domain", NextSegment);
        if (First > Last || Last > 255 || Segment > MAXUSHORT)
            continue;
        NextSegment = Segment + 1;
        Last = min(Last, First + (Length >> PCI_BUS_SHIFT) - 1);
        if (!HalpPciAddHost(Segment, First, Last, Base, PciHostDeviceTree))
            return FALSE;
        Bus = HalpPciFindBus((Segment << 8) | First);
        if (!Bus || Bus->Ecam != Base)
            continue;
        Bus->LastBus = (Segment << 8) | Last;
        if (!HalpPciRanges(Tree, Cursor, Bus, FALSE) || !HalpPciRanges(Tree, Cursor, Bus, TRUE) ||
            !HalpPciInterruptMap(Tree, Cursor, Bus))
            return FALSE;
    }
    return TRUE;
}

BOOLEAN
HalpPciReadFirmware(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    ARM64_LOADER_BLOCK *Arm = &LoaderBlock->u.Arm64;
    ULONG64 Dsdt = 0;
    ULONG Index;
    FDT Tree;

    if (!HalpPciAcpi(LoaderBlock, &Dsdt))
        return FALSE;
    if (FdtOpen(&Tree, Arm->DeviceTree, Arm->DeviceTreeSize) && !HalpPciDeviceTree(&Tree))
        return FALSE;
    if (Dsdt && HalpPciHosts)
    {
        PDESCRIPTION_HEADER Table = HalpMapTable(Dsdt, FALSE);
        if (Table)
        {
            BOOLEAN Success = HalpPciParseDsdt(Table);
            HalpUnmapPhysical(Table, Table->Length);
            if (!Success)
                return FALSE;
        }
    }
    for (Index = 0; Index < Arm->PciRootBridgeCount; Index++)
    {
        if (!HalpPciEfi(&Arm->PciRootBridges[Index], FALSE))
            return FALSE;
    }
    return TRUE;
}
