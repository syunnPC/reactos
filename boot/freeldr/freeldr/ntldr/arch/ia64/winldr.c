/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     IA-64 NT startup in EFI physical mode
 */

#include <uefildr.h>
#include "../../winldr.h"

DBG_DEFAULT_CHANNEL(WINDOWS);

extern EFI_SYSTEM_TABLE *GlobalSystemTable;

DECLSPEC_NORETURN
VOID
Ia64EnterKernel(
    PLOADER_PARAMETER_BLOCK LoaderBlock,
    PPLABEL_DESCRIPTOR EntryPoint,
    ULONG_PTR Stack,
    ULONG_PTR BStore);

VOID
WinLdrSetupMachineDependent(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PVOID Stack;

    Stack = MmAllocateMemoryWithType(KERNEL_STACK_SIZE + KERNEL_BSTORE_SIZE, LoaderStartupKernelStack);
    if (!Stack)
        FrLdrBugCheckWithMessage(MEMORY_INIT_FAILURE, __FILE__, __LINE__, "Cannot allocate kernel stacks.");

    RtlZeroMemory(Stack, KERNEL_STACK_SIZE + KERNEL_BSTORE_SIZE);
    LoaderBlock->u.IA64.BStore = (ULONG_PTR)PaToVa(Stack);
    LoaderBlock->KernelStack = LoaderBlock->u.IA64.BStore + KERNEL_BSTORE_SIZE + KERNEL_STACK_SIZE;
    LoaderBlock->OemFontFile = PaToVa(LoaderBlock->OemFontFile);
    LoaderBlock->u.IA64.SystemTable = GlobalSystemTable;
    LoaderBlock->u.IA64.PciRootBridgeCount = UefiGetPciRootBridges(&LoaderBlock->u.IA64.PciRootBridges);
}

VOID
WinLdrSetVirtualAddressMap(
    EFI_MEMORY_DESCRIPTOR *Map,
    UINTN MapSize,
    UINTN DescriptorSize,
    UINT32 DescriptorVersion)
{
    PIA64_LOADER_BLOCK Block = &WinLdrSystemBlock->LoaderBlock.u.IA64;
    EFI_RUNTIME_SERVICES *Services = GlobalSystemTable->RuntimeServices;
    EFI_MEMORY_DESCRIPTOR *Descriptor, *FullMap;
    UINTN Offset, RuntimeSize = 0;

    /* The EFI pool containing the final map is reclaimable by the kernel. */
    FullMap = MmAllocateMemoryWithType(MapSize, LoaderMemoryData);
    if (!FullMap)
        FrLdrBugCheckWithMessage(MEMORY_INIT_FAILURE, __FILE__, __LINE__, "Cannot retain the EFI memory map.");

    RtlCopyMemory(FullMap, Map, MapSize);
    Block->MemoryMap = PaToVa(FullMap);
    Block->MemoryMapSize = MapSize;
    Block->DescriptorSize = DescriptorSize;
    Block->DescriptorVersion = DescriptorVersion;

    /* Keep the full map for the HAL. Pass only runtime descriptors, with
     * the original firmware stride, to the physical-mode EFI service. */
    for (Offset = 0; Offset < MapSize; Offset += DescriptorSize)
    {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((PUCHAR)FullMap + Offset);
        if (!(Descriptor->Attribute & EFI_MEMORY_RUNTIME))
            continue;

        Descriptor->VirtualStart = IA64_EFI_RUNTIME_BASE + Descriptor->PhysicalStart;
        RtlCopyMemory((PUCHAR)Map + RuntimeSize, Descriptor, DescriptorSize);
        RuntimeSize += DescriptorSize;
    }

    Block->SetVirtualAddressMapStatus = EFI_UNSUPPORTED;
    if (RuntimeSize && Services && Services->SetVirtualAddressMap)
    {
        Block->SetVirtualAddressMapStatus =
            Services->SetVirtualAddressMap(RuntimeSize, DescriptorSize, DescriptorVersion, Map);
    }
}

VOID
MempMapLoaderMemory(PPAGE_LOOKUP_TABLE_ITEM MemoryMap, PFN_NUMBER NoEntries)
{
    PFN_NUMBER Page;
    ULONG_PTR Address, End;

    /* Publish the loaded bundles to the instruction cache before execution. */
    for (Page = 0; Page < NoEntries; ++Page)
    {
        switch (MemoryMap[Page].PageAllocated)
        {
            case LoaderSystemCode:
            case LoaderHalCode:
            case LoaderBootDriver:
                Address = Page << PAGE_SHIFT;
                End = Address + PAGE_SIZE;
                for (; Address < End; Address += 16)
                    __asm__ volatile("fc %0" : : "r"(Address) : "memory");
                break;
            default:
                break;
        }
    }
    __asm__ volatile("sync.i;;\n\tsrlz.i;;" : : : "memory");
}

VOID
MempDump(VOID)
{
    TRACE("EFI system table %p, memory map %p\n", GlobalSystemTable, WinLdrSystemBlock->LoaderBlock.u.IA64.MemoryMap);
}

DECLSPEC_NORETURN
VOID
WinLdrEnterKernel(PLOADER_PARAMETER_BLOCK LoaderBlock, KERNEL_ENTRY_POINT EntryPoint)
{
    PLOADER_PARAMETER_EXTENSION Extension = VaToPa(LoaderBlock->Extension);
    PPLABEL_DESCRIPTOR Descriptor = VaToPa(EntryPoint);
    PLABEL_DESCRIPTOR PhysicalEntry;

    Extension->LoaderPagesSpanned = MmGetLoaderPagesSpanned();

    /* Only the initial call runs in physical mode. Keep the relocated
     * function descriptor and loader block intact for the RR7 mapping. */
    PhysicalEntry.EntryPoint = Descriptor->EntryPoint - KSEG0_BASE;
    PhysicalEntry.GlobalPointer = Descriptor->GlobalPointer - KSEG0_BASE;
    Ia64EnterKernel(
        LoaderBlock, &PhysicalEntry, LoaderBlock->KernelStack - KSEG0_BASE, LoaderBlock->u.IA64.BStore - KSEG0_BASE);
}
