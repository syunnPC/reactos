/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ARM64 NT startup address space
 */

#include <uefildr.h>
#include "../../winldr.h"

DBG_DEFAULT_CHANNEL(WINDOWS);

extern EFI_SYSTEM_TABLE *GlobalSystemTable;

static PHARDWARE_PTE RootTable;

VOID
Arm64CleanCode(ULONG_PTR Base, SIZE_T Size);

DECLSPEC_NORETURN
VOID
Arm64EnterKernel(
    PLOADER_PARAMETER_BLOCK LoaderBlock,
    KERNEL_ENTRY_POINT EntryPoint,
    ULONG_PTR Stack,
    PHARDWARE_PTE Root);

static
PVOID
MempAllocate(SIZE_T Size, TYPE_OF_MEMORY Type)
{
    PVOID Address = MmAllocateMemoryWithType(Size, Type);

    if (!Address)
        FrLdrBugCheckWithMessage(
            MEMORY_INIT_FAILURE, __FILE__, __LINE__, "Cannot allocate %Iu bytes for memory type %u", Size, Type);
    RtlZeroMemory(Address, ALIGN_UP_BY(Size, PAGE_SIZE));
    return Address;
}

/* A table descriptor is also a leaf when visited through the self map. */
static
HARDWARE_PTE
MempDescriptor(ULONG_PTR Pa, BOOLEAN Execute)
{
    HARDWARE_PTE Entry = {0};

    Entry.Valid = 1;
    Entry.NotLargePage = 1;
    Entry.Shareability = 3;
    Entry.Accessed = 1;
    Entry.PageFrameNumber = Pa >> PAGE_SHIFT;
    Entry.PrivilegedNoExecute = !Execute;
    Entry.UserNoExecute = 1;
    Entry.Writable = 1;
    return Entry;
}

static
PHARDWARE_PTE
MempGetPte(ULONG_PTR Va)
{
    PHARDWARE_PTE Table = RootTable;
    ULONG Shift;

    for (Shift = PXI_SHIFT; Shift > PTI_SHIFT; Shift -= 9)
    {
        PHARDWARE_PTE Entry = &Table[(Va >> Shift) & PXI_MASK];

        if (!Entry->Valid)
        {
            Table = MempAllocate(PAGE_SIZE, LoaderStartupPdrPage);
            *Entry = MempDescriptor((ULONG_PTR)Table, FALSE);
        }
        else
        {
            Table = (PHARDWARE_PTE)((ULONG_PTR)Entry->PageFrameNumber << PAGE_SHIFT);
        }
    }

    return &Table[(Va >> PTI_SHIFT) & PTI_MASK_ARM64];
}

static
VOID
MempMapPages(ULONG_PTR Va, ULONG_PTR Pa, PFN_NUMBER Pages, BOOLEAN Execute, ULONG CacheType)
{
    while (Pages--)
    {
        PHARDWARE_PTE Entry = MempGetPte(Va);
        if (Entry->Valid && Entry->PageFrameNumber != (Pa >> PAGE_SHIFT))
            FrLdrBugCheckWithMessage(MEMORY_INIT_FAILURE, __FILE__, __LINE__, "Conflicting mappings at %p", (PVOID)Va);

        *Entry = MempDescriptor(Pa, Execute);
        Entry->CacheType = CacheType;
        Va += PAGE_SIZE;
        Pa += PAGE_SIZE;
    }
}

VOID
MempMapLoaderMemory(PPAGE_LOOKUP_TABLE_ITEM MemoryMap, PFN_NUMBER NoEntries)
{
    extern PVOID OsLoaderBase;
    extern SIZE_T OsLoaderSize;
    PFN_NUMBER Page, Start, FreePages;
    TYPE_OF_MEMORY Type;
    ULONG_PTR Pa;
    BOOLEAN Execute;

    /* The stack switch and branch use only registers after the MMU switch. */
    Pa = (ULONG_PTR)OsLoaderBase;
    MempMapPages(Pa, Pa, BYTES_TO_PAGES(OsLoaderSize), TRUE, 0);

    for (Page = 0; Page < NoEntries;)
    {
        Start = Page;
        Type = MemoryMap[Page].PageAllocated;
        do
        {
            ++Page;
        } while (Page < NoEntries && MemoryMap[Page].PageAllocated == Type);

        /* In particular, never map physical holes or MMIO as normal RAM. */
        switch (Type)
        {
            case LoaderSystemCode:
            case LoaderHalCode:
            case LoaderBootDriver:
            case LoaderConsoleInDriver:
            case LoaderConsoleOutDriver:
                Execute = TRUE;
                break;

            case LoaderExceptionBlock:
            case LoaderSystemBlock:
            case LoaderStartupDpcStack:
            case LoaderStartupPanicStack:
            case LoaderXIPRom:
            case LoaderOsloaderHeap:
            case LoaderStartupKernelStack:
            case LoaderStartupPcrPage:
            case LoaderRegistryData:
            case LoaderMemoryData:
            case LoaderNlsData:
                Execute = FALSE;
                break;

            default:
                continue;
        }

        if (Page > MM_MAX_PAGE_LOADER)
            FrLdrBugCheckWithMessage(
                MEMORY_INIT_FAILURE, __FILE__, __LINE__, "Physical page %Ix exceeds the kernel direct map", Page - 1);

        Pa = Start << PAGE_SHIFT;
        if (Execute)
            Arm64CleanCode(Pa, (Page - Start) << PAGE_SHIFT);
        MempMapPages(KSEG0_BASE + Pa, Pa, Page - Start, Execute, 0);
    }

    /* Mapping the page tables can itself allocate additional tables. */
    do
    {
        FreePages = FreePagesInLookupTable;
        for (Page = 0; Page < NoEntries; ++Page)
        {
            if (MemoryMap[Page].PageAllocated == LoaderStartupPdrPage)
            {
                Pa = Page << PAGE_SHIFT;
                MempMapPages(KSEG0_BASE + Pa, Pa, 1, FALSE, 0);
            }
        }
    } while (FreePages != FreePagesInLookupTable);
}

/* Run on the firmware stack with the original physical mappings still in
 * effect. Use the exact descriptor stride and version from ExitBootServices. */
VOID
WinLdrSetVirtualAddressMap(
    EFI_MEMORY_DESCRIPTOR *Map,
    UINTN MapSize,
    UINTN DescriptorSize,
    UINT32 DescriptorVersion)
{
    EFI_RUNTIME_SERVICES *Services = GlobalSystemTable->RuntimeServices;
    EFI_MEMORY_DESCRIPTOR *Descriptor;
    PVIRTUAL_EFI_RUNTIME_SERVICES Virtual;
    EFI_STATUS Status;
    UINTN Offset, RuntimeSize = 0;
    ULONG CacheType;
    BOOLEAN Execute;

    if (!RootTable || !Services || !Services->SetVirtualAddressMap)
        return;

    for (Offset = 0; Offset < MapSize; Offset += DescriptorSize)
    {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((PUCHAR)Map + Offset);
        if (!(Descriptor->Attribute & EFI_MEMORY_RUNTIME))
            continue;

        if ((Descriptor->PhysicalStart >> PAGE_SHIFT) + Descriptor->NumberOfPages > MM_MAX_PAGE_LOADER)
            return;

        Descriptor->VirtualStart = KSEG0_BASE + Descriptor->PhysicalStart;
        Execute = Descriptor->Type == EfiRuntimeServicesCode && !(Descriptor->Attribute & EFI_MEMORY_XP);
        if (Descriptor->Type == EfiMemoryMappedIO || Descriptor->Type == EfiMemoryMappedIOPortSpace)
            CacheType = 3;
        else if (Descriptor->Attribute & EFI_MEMORY_WB)
            CacheType = 0;
        else if (Descriptor->Attribute & (EFI_MEMORY_WC | EFI_MEMORY_WT))
            CacheType = 1;
        else
            CacheType = 3;

        MempMapPages(
            Descriptor->VirtualStart, Descriptor->PhysicalStart, Descriptor->NumberOfPages, Execute, CacheType);
        RtlMoveMemory((PUCHAR)Map + RuntimeSize, Descriptor, DescriptorSize);
        RuntimeSize += DescriptorSize;
    }

    if (!RuntimeSize)
        return;

    Status = Services->SetVirtualAddressMap(RuntimeSize, DescriptorSize, DescriptorVersion, Map);
    if (EFI_ERROR(Status))
        return;

    /* Services still points at the physical table. The firmware has replaced
     * the callable entries with VAs, except for the two physical-only calls. */
    C_ASSERT(sizeof(*Virtual) == sizeof(*Services) - FIELD_OFFSET(EFI_RUNTIME_SERVICES, GetTime));
    Virtual = MempAllocate(sizeof(*Virtual), LoaderMemoryData);
    RtlCopyMemory(Virtual, &Services->GetTime, sizeof(*Virtual));
    Virtual->SetVirtualAddressMap = 0;
    Virtual->ConvertPointer = 0;
    WinLdrSystemBlock->LoaderBlock.u.Arm64.RuntimeServices = PaToVa(Virtual);
}

static
VOID
WinLdrCopyDeviceTree(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    static const EFI_GUID DeviceTreeGuid =
        {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};
    EFI_CONFIGURATION_TABLE *Table = GlobalSystemTable->ConfigurationTable;
    UINTN Index;
    PULONG Header;
    ULONG Size;
    PVOID Tree;

    for (Index = 0; Index < GlobalSystemTable->NumberOfTableEntries; ++Index)
    {
        if (!RtlEqualMemory(&Table[Index].VendorGuid, &DeviceTreeGuid, sizeof(EFI_GUID)))
            continue;

        /* The flattened device tree starts with big-endian magic and totalsize. */
        Header = Table[Index].VendorTable;
        if (!Header || RtlUlongByteSwap(Header[0]) != 0xd00dfeed)
            break;

        Size = RtlUlongByteSwap(Header[1]);
        if (Size < 10 * sizeof(ULONG))
            break;

        Tree = MempAllocate(Size, LoaderMemoryData);
        RtlCopyMemory(Tree, Header, Size);
        LoaderBlock->u.Arm64.DeviceTree = PaToVa(Tree);
        LoaderBlock->u.Arm64.DeviceTreeSize = Size;
        TRACE("Device tree at %p (%lu bytes)\n", Tree, Size);
        return;
    }
}

VOID
WinLdrSetupMachineDependent(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PVOID Stack, SharedData;
    ULONG_PTR Index;

    RootTable = MempAllocate(PAGE_SIZE, LoaderStartupPdrPage);
    RootTable[(PXE_BASE >> PXI_SHIFT) & PXI_MASK] = MempDescriptor((ULONG_PTR)RootTable, FALSE);

    /* Leave the HAL's device slots invalid, with tables ready for early MMIO. */
    for (Index = MM_HAL_VA_START >> PDI_SHIFT; Index <= MM_HAL_VA_END >> PDI_SHIFT; ++Index)
        MempGetPte(Index << PDI_SHIFT);

    SharedData = MempAllocate(PAGE_SIZE, LoaderStartupPcrPage);
    MempMapPages(KI_USER_SHARED_DATA, (ULONG_PTR)SharedData, 1, FALSE, 0);

    Stack = MempAllocate(KERNEL_STACK_SIZE, LoaderStartupKernelStack);
    LoaderBlock->KernelStack = (ULONG_PTR)PaToVa(Stack) + KERNEL_STACK_SIZE;
    WinLdrCopyDeviceTree(LoaderBlock);
    LoaderBlock->u.Arm64.PciRootBridgeCount = UefiGetPciRootBridges(&LoaderBlock->u.Arm64.PciRootBridges);
}

VOID
MempDump(VOID)
{
    TRACE("ARM64 translation root %p, self map %p\n", RootTable, (PVOID)PXE_BASE);
}

DECLSPEC_NORETURN
VOID
WinLdrEnterKernel(PLOADER_PARAMETER_BLOCK LoaderBlock, KERNEL_ENTRY_POINT EntryPoint)
{
    PLOADER_PARAMETER_EXTENSION Extension = VaToPa(LoaderBlock->Extension);

    Extension->LoaderPagesSpanned = MmGetLoaderPagesSpanned();
    Arm64EnterKernel(PaToVa(LoaderBlock), EntryPoint, LoaderBlock->KernelStack, RootTable);
}
