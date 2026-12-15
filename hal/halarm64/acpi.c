/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ACPI interrupt, timer, serial console and PSCI discovery
 */

#include "hal.h"
#include "acpi.h"

#define GTDT_SIGNATURE 'TDTG'
#define SPCR_SIGNATURE 'RCPS'
#define MADT_GICC  11
#define MADT_GICD  12
#define MADT_GICR  14
#define SPCR_PL011 3
#define SPCR_SBSA_32 13
#define SPCR_SBSA 14

#include <pshpack1.h>
typedef struct _HALP_GTDT
{
    DESCRIPTION_HEADER Header;
    ULONG64 CounterBase;
    ULONG Reserved;
    ULONG SecureTimer[2];
    ULONG PhysicalId;
    ULONG PhysicalFlags;
    ULONG VirtualId;
    ULONG VirtualFlags;
} HALP_GTDT, *PHALP_GTDT;

typedef struct _HALP_SPCR
{
    DESCRIPTION_HEADER Header;
    UCHAR InterfaceType;
    UCHAR Reserved[3];
    GEN_ADDR Base;
    UCHAR InterruptType;
    UCHAR Irq;
    ULONG Gsi;
    UCHAR Baud;
    UCHAR Settings[17];
    ULONG Clock;
    ULONG PreciseBaud;
} HALP_SPCR, *PHALP_SPCR;

typedef struct _HALP_GICC
{
    UCHAR Type;
    UCHAR Length;
    USHORT Reserved;
    ULONG Id;
    ULONG Uid;
    ULONG Flags;
    ULONG ParkingVersion;
    ULONG PerformanceInterrupt;
    ULONG64 ParkedAddress;
    ULONG64 Base;
    ULONG64 GicV;
    ULONG64 GicH;
    ULONG VirtualInterrupt;
    ULONG64 GicR;
    ULONG64 Mpidr;
} HALP_GICC, *PHALP_GICC;

typedef struct _HALP_GICD
{
    UCHAR Type;
    UCHAR Length;
    USHORT Reserved;
    ULONG Id;
    ULONG64 Base;
    ULONG Gsi;
    UCHAR Version;
} HALP_GICD, *PHALP_GICD;

typedef struct _HALP_GICR
{
    UCHAR Type;
    UCHAR Length;
    USHORT Reserved;
    ULONG64 Base;
    ULONG Size;
} HALP_GICR, *PHALP_GICR;
#include <poppack.h>

ULONG64
HalpAcpiRoot(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PCONFIGURATION_COMPONENT_DATA Node = LoaderBlock->ConfigurationRoot;
    PCM_PARTIAL_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG64 Address;

    if (!Node)
        return 0;
    for (Node = Node->Child; Node; Node = Node->Sibling)
    {
        if (Node->ComponentEntry.Type != MultiFunctionAdapter || !Node->ComponentEntry.Identifier ||
            strcmp(Node->ComponentEntry.Identifier, "ACPI BIOS"))
            continue;

        List = Node->ConfigurationData;
        if (!List ||
            Node->ComponentEntry.ConfigurationDataLength <
                FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors[1]) + sizeof(Address) ||
            List->Count != 1)
            continue;

        Descriptor = &List->PartialDescriptors[0];
        if (Descriptor->Type != CmResourceTypeDeviceSpecific ||
            Descriptor->u.DeviceSpecificData.DataSize < sizeof(Address))
            continue;
        RtlCopyMemory(&Address, Descriptor + 1, sizeof(Address));
        return Address;
    }
    return 0;
}

PDESCRIPTION_HEADER
HalpMapTable(ULONG64 Address, BOOLEAN Root)
{
    PDESCRIPTION_HEADER Header;
    ULONG Index, Length, Signature;
    UCHAR Sum = 0;

    if (!Address)
        return NULL;
    Header = HalpMapPhysical(Address, sizeof(*Header), FALSE);
    if (!Header)
        return NULL;
    Length = Header->Length;
    Signature = Header->Signature;
    HalpUnmapPhysical(Header, sizeof(*Header));
    if (Length < sizeof(*Header))
        return NULL;

    if (Root)
    {
        if (Signature != XSDT_SIGNATURE && Signature != RSDT_SIGNATURE)
            return NULL;
    }
    else if (
        Signature != APIC_SIGNATURE && Signature != GTDT_SIGNATURE && Signature != SPCR_SIGNATURE &&
        Signature != FADT_SIGNATURE && Signature != MCFG_SIGNATURE && Signature != DSDT_SIGNATURE)
    {
        return NULL;
    }

    Header = HalpMapPhysical(Address, Length, FALSE);
    if (!Header)
        return NULL;

    for (Index = 0; Index < Length; Index++)
        Sum += ((PUCHAR)Header)[Index];
    if (Sum || Header->Length != Length || Header->Signature != Signature)
    {
        HalpUnmapPhysical(Header, Length);
        return NULL;
    }
    return Header;
}

static BOOLEAN
HalpParseMadt(PDESCRIPTION_HEADER Header, PHALP_PLATFORM Platform)
{
    PUCHAR Data = (PUCHAR)(Header + 1) + 8;
    PUCHAR End = (PUCHAR)Header + Header->Length;
    PHALP_GICC Cpu;
    PHALP_GICD Dist;
    PHALP_GICR Redist;
    UCHAR Version = 0;

    while (Data < End)
    {
        if (End - Data < 2 || Data[1] < 2 || Data[1] > End - Data)
            return FALSE;
        switch (Data[0])
        {
            case MADT_GICC:
                Cpu = (PHALP_GICC)Data;
                if (Cpu->Length < sizeof(*Cpu) || !(Cpu->Flags & 1))
                    break;
                if (Cpu->Mpidr == HalpAffinity())
                {
                    Platform->CpuInterface = Cpu->Base;
                    Platform->BootRedistributor = Cpu->GicR;
                }
                else if (Platform->CpuCount < RTL_NUMBER_OF(Platform->Cpus))
                {
                    Platform->Cpus[Platform->CpuCount].Affinity = Cpu->Mpidr;
                    Platform->Cpus[Platform->CpuCount++].Redistributor = Cpu->GicR;
                }
                break;

            case MADT_GICD:
                Dist = (PHALP_GICD)Data;
                if (Dist->Length < sizeof(*Dist) || Dist->Gsi)
                    return FALSE;
                Platform->Distributor = Dist->Base;
                Version = Dist->Version;
                break;

            case MADT_GICR:
                Redist = (PHALP_GICR)Data;
                if (Redist->Length < sizeof(*Redist) || !Redist->Base || Redist->Size < 0x20000 ||
                    Platform->RegionCount == RTL_NUMBER_OF(Platform->Regions))
                    return FALSE;
                Platform->Regions[Platform->RegionCount].Base = Redist->Base;
                Platform->Regions[Platform->RegionCount++].Size = Redist->Size;
                break;
        }
        Data += Data[1];
    }
    if (!Platform->Distributor)
        return FALSE;
    if (Version == 3 || Version == 4 || (!Version && (Platform->RegionCount || Platform->BootRedistributor)))
        return Platform->RegionCount || Platform->BootRedistributor;
    return (!Version || Version == 2) && Platform->CpuInterface && !Platform->RegionCount;
}

static VOID
HalpParseSpcr(PHALP_SPCR Spcr, PHALP_PLATFORM Platform)
{
    static const ULONG Rates[] = {0, 0, 0, 9600, 19200, 0, 57600, 115200};

    if (Spcr->Header.Length < FIELD_OFFSET(HALP_SPCR, Clock) ||
        (Spcr->InterfaceType != SPCR_PL011 && Spcr->InterfaceType != SPCR_SBSA_32 &&
         Spcr->InterfaceType != SPCR_SBSA) ||
        Spcr->Base.AddressSpaceID || Spcr->Base.BitOffset)
        return;

    Platform->Serial = Spcr->Base.Address.QuadPart;
    if (Spcr->Baud < RTL_NUMBER_OF(Rates))
        Platform->BaudRate = Rates[Spcr->Baud];
    if (Spcr->InterfaceType == SPCR_PL011 && Spcr->Header.Revision >= 3 &&
        Spcr->Header.Length >= FIELD_OFFSET(HALP_SPCR, PreciseBaud))
        Platform->SerialClock = Spcr->Clock;
    if (Spcr->Header.Revision >= 4 && Spcr->Header.Length >= sizeof(*Spcr) && Spcr->PreciseBaud)
        Platform->BaudRate = Spcr->PreciseBaud;
}

BOOLEAN
HalpReadAcpi(PLOADER_PARAMETER_BLOCK LoaderBlock, PHALP_PLATFORM Platform)
{
    PDESCRIPTION_HEADER Root = HalpMapTable(HalpAcpiRoot(LoaderBlock), TRUE), Header;
    ULONG EntrySize, Count, Index;
    ULONG64 Address;
    BOOLEAN Gic = FALSE;
    PHALP_GTDT Timer;
    USHORT Flags;

    if (!Root)
        return FALSE;
    EntrySize = Root->Signature == XSDT_SIGNATURE ? 8 : 4;
    Count = (Root->Length - sizeof(*Root)) / EntrySize;
    for (Index = 0; Index < Count; Index++)
    {
        Address = EntrySize == 8 ? ((PXSDT)Root)->Tables[Index].QuadPart : ((PRSDT)Root)->Tables[Index];
        Header = HalpMapTable(Address, FALSE);
        if (!Header)
            continue;

        switch (Header->Signature)
        {
            case APIC_SIGNATURE:
                Gic = HalpParseMadt(Header, Platform);
                break;
            case GTDT_SIGNATURE:
                Timer = (PHALP_GTDT)Header;
                if (Header->Length >= sizeof(*Timer))
                {
                    Platform->TimerId = Timer->VirtualId;
                    Platform->TimerEdge = Timer->VirtualFlags & 1;
                    if (Timer->PhysicalId >= 16 && Timer->PhysicalId < 32 && Timer->PhysicalId != Timer->VirtualId)
                    {
                        Platform->ProfileId = Timer->PhysicalId;
                        Platform->ProfileEdge = Timer->PhysicalFlags & 1;
                    }
                }
                break;
            case SPCR_SIGNATURE:
                HalpParseSpcr((PHALP_SPCR)Header, Platform);
                break;
            case FADT_SIGNATURE:
                if (Header->Length >= FIELD_OFFSET(FADT, minor_revision))
                {
                    Flags = ((PFADT)Header)->arm_boot_arch;
                    Platform->Psci = Flags & 1;
                    Platform->Hvc = (Flags & 2) != 0;
                }
                break;
        }
        HalpUnmapPhysical(Header, Header->Length);
    }
    HalpUnmapPhysical(Root, Root->Length);
    return Gic && Platform->TimerId >= 16 && Platform->TimerId < 32;
}
