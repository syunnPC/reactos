/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI PCI root bridge resource enumeration
 */

#include <uefildr.h>

DBG_DEFAULT_CHANNEL(HWDETECT);

extern EFI_SYSTEM_TABLE *GlobalSystemTable;

typedef struct _EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL;

struct _EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL
{
    EFI_HANDLE ParentHandle;
    PVOID PollMem;
    PVOID PollIo;
    PVOID Mem[2];
    PVOID Io[2];
    PVOID Pci[2];
    PVOID CopyMem;
    PVOID Map;
    PVOID Unmap;
    PVOID AllocateBuffer;
    PVOID FreeBuffer;
    PVOID Flush;
    PVOID GetAttributes;
    PVOID SetAttributes;
    EFI_STATUS(EFIAPI *Configuration)(EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL *, VOID **);
    UINT32 SegmentNumber;
};

#include <pshpack1.h>
typedef struct _PCI_ADDRESS_DESCRIPTOR
{
    UCHAR Tag;
    USHORT Size;
    UCHAR Type;
    UCHAR Flags;
    UCHAR TypeFlags;
    ULONGLONG Granularity;
    ULONGLONG Minimum;
    ULONGLONG Maximum;
    ULONGLONG Translation;
    ULONGLONG Length;
} PCI_ADDRESS_DESCRIPTOR, *PPCI_ADDRESS_DESCRIPTOR;
#include <poppack.h>

static PEFI_PCI_ROOT_BRIDGE Roots;
static ULONG RootCount;

/* Configuration returns a list of ACPI QWord Address Space descriptors.
 * Preserve the translation offsets and address space flags verbatim. */
static
ULONG
UefiPciResourceSize(PPCI_ADDRESS_DESCRIPTOR Range)
{
    ULONG Size = 0;

    while (Range->Tag == 0x8a)
    {
        if (Range->Size != sizeof(*Range) - 3 || Size > MAXULONG - sizeof(*Range) - 2)
            return 0;
        Size += sizeof(*Range);
        ++Range;
    }

    return (Size && Range->Tag == 0x79) ? Size + 2 : 0;
}

static
VOID
UefiEnumeratePciRootBridges(VOID)
{
    EFI_GUID Protocol = {0x2f707ebb, 0x4a1a, 0x11d4, {0x9a, 0x38, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};
    EFI_BOOT_SERVICES *Services = GlobalSystemTable->BootServices;
    EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL *Bridge;
    EFI_HANDLE *Handles;
    EFI_STATUS Status;
    UINTN Index, Count;
    PEFI_PCI_ROOT_BRIDGE Root;
    PVOID Resources, Copy;
    ULONG Size;

    Status = Services->LocateHandleBuffer(ByProtocol, &Protocol, NULL, &Count, &Handles);
    if (EFI_ERROR(Status))
        return;

    Roots = MmAllocateMemoryWithType(Count * sizeof(*Roots), LoaderMemoryData);
    if (!Roots)
        goto Cleanup;

    for (Index = 0; Index < Count; ++Index)
    {
        Status = Services->HandleProtocol(Handles[Index], &Protocol, (VOID **)&Bridge);
        if (EFI_ERROR(Status))
            continue;

        Status = Bridge->Configuration(Bridge, &Resources);
        if (EFI_ERROR(Status) || !Resources)
            continue;

        Size = UefiPciResourceSize(Resources);
        if (!Size)
        {
            WARN("Invalid PCI root bridge resources for segment %lu\n", Bridge->SegmentNumber);
            continue;
        }

        Copy = MmAllocateMemoryWithType(Size, LoaderMemoryData);
        if (!Copy)
            break;

        RtlCopyMemory(Copy, Resources, Size);
        Root = &Roots[RootCount++];
        Root->Segment = Bridge->SegmentNumber;
        Root->ResourcesSize = Size;
        Root->Resources = PaToVa(Copy);
    }

Cleanup:
    Services->FreePool(Handles);
}

BOOLEAN
UefiDetectPciBus(
    PCONFIGURATION_COMPONENT_DATA SystemKey,
    PULONG BusNumber,
    PPCI_REGISTRY_INFO BusData)
{
    PPCI_ADDRESS_DESCRIPTOR Range;
    ULONG Index, Buses = 0;

    if (!Roots)
        UefiEnumeratePciRootBridges();

    /* The legacy ARC PCI registry record describes segment zero only. */
    for (Index = 0; Index < RootCount; ++Index)
    {
        if (Roots[Index].Segment != 0)
            continue;

        for (Range = VaToPa(Roots[Index].Resources); Range->Tag == 0x8a; ++Range)
        {
            if (Range->Type == 2 && Range->Minimum <= Range->Maximum && Range->Maximum <= PCI_MAX_BRIDGE_NUMBER)
            {
                Buses = max(Buses, (ULONG)Range->Maximum + 1);
            }
        }
    }

    if (!Buses)
        return FALSE;

    BusData->MajorRevision = 3;
    BusData->MinorRevision = 0;
    BusData->NoBuses = (UCHAR)Buses;
    BusData->HardwareMechanism = 0; /* No x86 configuration ports. */
    return TRUE;
}

ULONG
UefiGetPciRootBridges(_Out_ PEFI_PCI_ROOT_BRIDGE *Bridges)
{
    *Bridges = RootCount ? PaToVa(Roots) : NULL;
    return RootCount;
}
