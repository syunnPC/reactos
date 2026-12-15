/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 boot address space
 */

#include <ntoskrnl.h>
#include <Uefi.h>

C_ASSERT(PTE_PER_PAGE * sizeof(MMPTE) == PAGE_SIZE);
C_ASSERT(sizeof(KUSER_SHARED_DATA) <= PAGE_SIZE);
C_ASSERT(PTE_BASE == KADDRESS_BASE + (1ULL << PXI_SHIFT));

ULONG_PTR MmUserProbeAddress = MI_USER_PROBE_ADDRESS;
PVOID MmHighestUserAddress = MI_HIGHEST_USER_ADDRESS;
PVOID MmSystemRangeStart = MI_DEFAULT_SYSTEM_RANGE_START;

MMPTE ValidKernelPde = {{MI_BOOT_DATA}};
MMPTE ValidKernelPte = {{MI_BOOT_DATA}};
MMPTE ValidKernelPdeLocal = {{MI_BOOT_DATA}};
MMPTE ValidKernelPteLocal = {{MI_BOOT_DATA}};

typedef struct _MI_BOOT_TABLES
{
    PLIST_ENTRY ListHead;
    PLIST_ENTRY Current;
    PFN_NUMBER NextPage;
    PFN_NUMBER EndPage;
    PMMPTE Root;
} MI_BOOT_TABLES, *PMI_BOOT_TABLES;

static MEMORY_ALLOCATION_DESCRIPTOR MiBootPageDescriptor;

/* The entry argument and GP are physical. Pointers inside the loader
 * block, including both links in each descriptor, already refer to RR7. */
FORCEINLINE
PVOID
MiLoaderPhysical(_In_ PVOID Address)
{
    return (PVOID)((ULONG_PTR)Address - KSEG0_BASE);
}

CODE_SEG("INIT")
static
PMMPTE
MiAllocateBootPage(_Inout_ PMI_BOOT_TABLES Tables)
{
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PMMPTE Page;

    /* Only the last run can be partially consumed. Leave the list intact
     * until all tables have been built, including on allocation failure. */
    while (Tables->NextPage == Tables->EndPage)
    {
        Tables->Current = MiLoaderPhysical(Tables->Current->Flink);
        if (Tables->Current == Tables->ListHead)
            return NULL;

        Descriptor = CONTAINING_RECORD(Tables->Current, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (Descriptor->MemoryType != LoaderFree || !Descriptor->PageCount)
            continue;

        if (Descriptor->BasePage >= MI_IA64_PFN_COUNT ||
            Descriptor->PageCount > MI_IA64_PFN_COUNT - Descriptor->BasePage)
            return NULL;

        Tables->NextPage = max(Descriptor->BasePage, 1);
        Tables->EndPage = Descriptor->BasePage + Descriptor->PageCount;
    }

    Page = (PMMPTE)(Tables->NextPage++ << PAGE_SHIFT);
    RtlZeroMemory(Page, PAGE_SIZE);
    return Page;
}

CODE_SEG("INIT")
static
VOID
MiReserveBootPages(_In_ PMI_BOOT_TABLES Tables)
{
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PLIST_ENTRY Entry;

    for (Entry = MiLoaderPhysical(Tables->ListHead->Flink); Entry != Tables->Current;
         Entry = MiLoaderPhysical(Entry->Flink))
    {
        Descriptor = CONTAINING_RECORD(Entry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (Descriptor->MemoryType == LoaderFree)
            Descriptor->MemoryType = LoaderStartupPdrPage;
    }

    Descriptor = CONTAINING_RECORD(Entry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
    if (Tables->NextPage != Tables->EndPage)
    {
        PLIST_ENTRY Previous = MiLoaderPhysical(Entry->Blink);
        PLIST_ENTRY Link = &MiBootPageDescriptor.ListEntry;

        MiBootPageDescriptor.BasePage = Descriptor->BasePage;
        MiBootPageDescriptor.PageCount = Tables->NextPage - Descriptor->BasePage;
        Descriptor->BasePage = Tables->NextPage;
        Descriptor->PageCount = Tables->EndPage - Tables->NextPage;
        Link->Blink = Entry->Blink;
        Link->Flink = Previous->Flink;
        Previous->Flink = Entry->Blink = (PLIST_ENTRY)(KSEG0_BASE + (ULONG_PTR)Link);
        Descriptor = &MiBootPageDescriptor;
    }
    Descriptor->MemoryType = LoaderStartupPdrPage;
}

CODE_SEG("INIT")
static
BOOLEAN
MiMapBootPages(
    _Inout_ PMI_BOOT_TABLES Tables,
    _In_ ULONG_PTR Address,
    _In_ PFN_NUMBER Page,
    _In_ PFN_NUMBER Count,
    _In_ ULONG_PTR Attributes)
{
    PMMPTE Table, Entry, Child;
    ULONG_PTR Offset;
    ULONG Shift;

    if (Page >= MI_IA64_PFN_COUNT || Count > MI_IA64_PFN_COUNT - Page)
        return FALSE;

    while (Count)
    {
        Table = Tables->Root;
        Offset = MiIa64TableOffset(Address);
        for (Shift = PXI_SHIFT; Shift > PTI_SHIFT; Shift -= 10)
        {
            Entry = Table + ((Offset >> Shift) & (PTE_PER_PAGE - 1));
            if (!Entry->u.Hard.Valid)
            {
                Child = MiAllocateBootPage(Tables);
                if (!Child)
                    return FALSE;

                /* Intermediate entries are writable leaves in the self map. */
                Entry->u.Long = (ULONG_PTR)Child | MI_BOOT_DATA;
            }
            Table = (PMMPTE)(Entry->u.Long & PTE_FRAME_MASK);
        }

        Entry = Table + ((Offset >> PTI_SHIFT) & (PTE_PER_PAGE - 1));
        do
        {
            /* Two adjacent 4 KiB EFI descriptors can share one NT page. */
            Entry->u.Long |= (Page << PAGE_SHIFT) | Attributes;
            ++Page;
            ++Entry;
            Address += PAGE_SIZE;
        } while (--Count && Entry != Table + PTE_PER_PAGE);
    }
    return TRUE;
}

CODE_SEG("INIT")
static
BOOLEAN
MiMapFirmwareMemory(
    _Inout_ PMI_BOOT_TABLES Tables,
    _In_ PIA64_LOADER_BLOCK Block)
{
    EFI_MEMORY_DESCRIPTOR *Descriptor;
    PUCHAR Map = MiLoaderPhysical(Block->MemoryMap);
    SIZE_T Offset, Size;
    ULONG_PTR Attributes, Base;

    if (!Block->MemoryMapSize)
        return TRUE;

    if (!Block->MemoryMap || Block->DescriptorSize < sizeof(*Descriptor) ||
        Block->MemoryMapSize % Block->DescriptorSize)
        return FALSE;

    for (Offset = 0; Offset < Block->MemoryMapSize; Offset += Block->DescriptorSize)
    {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)(Map + Offset);
        if (!(Descriptor->Attribute & EFI_MEMORY_RUNTIME) && Descriptor->Type != EfiRuntimeServicesCode &&
            Descriptor->Type != EfiRuntimeServicesData && Descriptor->Type != EfiPalCode)
            continue;

        Base = Descriptor->PhysicalStart;
        if (Base > MI_REGION_OFFSET_MASK ||
            Descriptor->NumberOfPages > ((MI_REGION_OFFSET_MASK + 1 - Base) >> EFI_PAGE_SHIFT))
            return FALSE;

        Size = EFI_PAGES_TO_SIZE(Descriptor->NumberOfPages);
        Attributes = MI_BOOT_DATA;
        if (Descriptor->Type == EfiRuntimeServicesCode || Descriptor->Type == EfiPalCode)
            Attributes |= PTE_EXECUTE;
        if (!(Descriptor->Attribute & EFI_MEMORY_WB))
            Attributes |= PTE_DISABLE_CACHE;

        if (!MiMapBootPages(
                Tables, IA64_EFI_RUNTIME_BASE + PAGE_ROUND_DOWN(Base), Base >> PAGE_SHIFT,
                BYTES_TO_PAGES(BYTE_OFFSET(Base) + Size), Attributes))
            return FALSE;
    }
    return TRUE;
}

CODE_SEG("INIT")
ULONG_PTR
NTAPI
MiInitializeBootPageTables(_Inout_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    MI_BOOT_TABLES Tables = {0};
    PLIST_ENTRY Entry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    ULONG_PTR Attributes;
    PMMPTE SharedPage;

    Tables.ListHead = Tables.Current = &LoaderBlock->MemoryDescriptorListHead;
    Tables.Root = MiAllocateBootPage(&Tables);
    if (!Tables.Root)
        return 0;

    Tables.Root[MI_SELF_MAP_INDEX].u.Long = (ULONG_PTR)Tables.Root | MI_BOOT_DATA;

    /* Loaded images and loader allocations share the kernel region. Keep
     * region zero empty for the first process's private user mappings. */
    for (Entry = MiLoaderPhysical(Tables.ListHead->Flink); Entry != Tables.ListHead;
         Entry = MiLoaderPhysical(Entry->Flink))
    {
        Descriptor = CONTAINING_RECORD(Entry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        switch (Descriptor->MemoryType)
        {
            case LoaderFree:
            case LoaderBad:
            case LoaderReserve:
            case LoaderBBTMemory:
            case LoaderLargePageFiller:
            case LoaderFirmwarePermanent:
            case LoaderFirmwareTemporary:
            case LoaderLoadedProgram:
            case LoaderOsloaderStack:
            case LoaderSpecialMemory:
            case LoaderHALCachedMemory:
                continue;

            case LoaderSystemCode:
            case LoaderHalCode:
            case LoaderBootDriver:
            case LoaderConsoleInDriver:
            case LoaderConsoleOutDriver:
            case LoaderXIPRom:
                Attributes = MI_BOOT_DATA | PTE_EXECUTE;
                break;

            default:
                Attributes = MI_BOOT_DATA;
                break;
        }

        if (Descriptor->BasePage >= ((PTE_BASE - KSEG0_BASE) >> PAGE_SHIFT) ||
            Descriptor->PageCount > ((PTE_BASE - KSEG0_BASE) >> PAGE_SHIFT) - Descriptor->BasePage ||
            !MiMapBootPages(
                &Tables, KSEG0_BASE + (Descriptor->BasePage << PAGE_SHIFT), Descriptor->BasePage, Descriptor->PageCount,
                Attributes))
            return 0;
    }

    if (!MiMapFirmwareMemory(&Tables, &LoaderBlock->u.IA64))
        return 0;

    SharedPage = MiAllocateBootPage(&Tables);
    if (!SharedPage ||
        !MiMapBootPages(&Tables, KI_USER_SHARED_DATA, (ULONG_PTR)SharedPage >> PAGE_SHIFT, 1, MI_BOOT_DATA))
        return 0;

    MiReserveBootPages(&Tables);
    KeMemoryBarrier();
    return (ULONG_PTR)Tables.Root;
}
