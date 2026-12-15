/*
 * PROJECT:     FreeLoader UEFI Support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory Management Functions
 * COPYRIGHT:   Copyright 2022 Justin Miller <justinmiller100@gmail.com>
 */

/* INCLUDES ******************************************************************/

#include <uefildr.h>

#include <debug.h>
DBG_DEFAULT_CHANNEL(WARNING);

#define NEXT_MEMORY_DESCRIPTOR(Descriptor, DescriptorSize) \
    (EFI_MEMORY_DESCRIPTOR*)((char*)(Descriptor) + (DescriptorSize))

ULONG
AddMemoryDescriptor(
    _Inout_ PFREELDR_MEMORY_DESCRIPTOR List,
    _In_ ULONG MaxCount,
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER PageCount,
    _In_ TYPE_OF_MEMORY MemoryType);

/* GLOBALS *******************************************************************/

extern EFI_SYSTEM_TABLE* GlobalSystemTable;
extern EFI_HANDLE GlobalImageHandle;

static EFI_MEMORY_DESCRIPTOR *EfiMemoryMap;
static UINTN EfiMemoryMapCapacity;
static ULONG FreeldrDescCapacity;
UINT32 FreeldrDescCount;
PVOID OsLoaderBase;
SIZE_T OsLoaderSize;
EFI_HANDLE PublicBootHandle;

#ifdef _M_ARM64
extern PVOID UefiServiceStack;
VOID
UefiExitOnFirmwareStack(PVOID Stack);
#endif
#if defined(_M_ARM64) || defined(_M_IA64)
VOID UefiCloseSerialPort(VOID);
#else
void _exituefi(VOID);
#endif

/* FUNCTIONS *****************************************************************/

static
EFI_STATUS
UefiLoadMemoryMap(
    _Out_ UINTN*  LocMapKey,
    _Out_ UINTN*  LocMapSize,
    _Out_ UINTN*  LocDescriptorSize,
    _Out_ UINT32* LocDescriptorVersion)
{
    EFI_STATUS Status;
    EFI_BOOT_SERVICES *BootServices = GlobalSystemTable->BootServices;

    for (;;)
    {
        *LocMapSize = EfiMemoryMapCapacity;
        Status =
            BootServices->GetMemoryMap(LocMapSize, EfiMemoryMap, LocMapKey, LocDescriptorSize, LocDescriptorVersion);
        if (Status != EFI_BUFFER_TOO_SMALL)
            return Status;

        /* Allocating the buffer can split a conventional memory region. */
        if (EfiMemoryMap)
            BootServices->FreePool(EfiMemoryMap);
        EfiMemoryMapCapacity = *LocMapSize + 2 * *LocDescriptorSize;
        Status = BootServices->AllocatePool(EfiLoaderData, EfiMemoryMapCapacity, (VOID **)&EfiMemoryMap);
        if (EFI_ERROR(Status))
            return Status;
    }
}

static
VOID
UefiSetMemory(
    _Inout_ PFREELDR_MEMORY_DESCRIPTOR MemoryMap,
    _In_ ULONG_PTR BaseAddress,
    _In_ PFN_NUMBER SizeInPages,
    _In_ TYPE_OF_MEMORY MemoryType)
{
    PFN_NUMBER BasePage, EndPage;

    /* Only whole NT pages may be reclaimed. A page shared between two
     * firmware regions remains reserved in the page lookup table. */
    BasePage = BYTES_TO_PAGES(BaseAddress);
    EndPage = ((BaseAddress >> EFI_PAGE_SHIFT) + SizeInPages) >> (PAGE_SHIFT - EFI_PAGE_SHIFT);
    if (EndPage <= BasePage)
        return;

    /* Add the memory descriptor */
#ifdef _M_IA64
    /* Keep free RAM beyond the RR7 direct map in a separate descriptor.
     * The kernel can use it, but the loader cannot allocate from it. */
    if (MemoryType == LoaderFree && BasePage < MM_MAX_PAGE_LOADER && EndPage > MM_MAX_PAGE_LOADER)
    {
        FreeldrDescCount =
            AddMemoryDescriptor(MemoryMap, FreeldrDescCapacity, BasePage, MM_MAX_PAGE_LOADER - BasePage, MemoryType);
        BasePage = MM_MAX_PAGE_LOADER;
    }
#endif
    FreeldrDescCount = AddMemoryDescriptor(MemoryMap,
                                           FreeldrDescCapacity,
                                           BasePage,
                                           EndPage - BasePage,
                                           MemoryType);
}

static
TYPE_OF_MEMORY
UefiConvertToFreeldrDesc(EFI_MEMORY_TYPE EfiMemoryType)
{
    switch (EfiMemoryType)
    {
        case EfiReservedMemoryType:
            return LoaderReserve;
        case EfiLoaderCode:
            return LoaderLoadedProgram;
        case EfiLoaderData:
            return LoaderLoadedProgram;
        case EfiBootServicesCode:
            return LoaderFirmwareTemporary;
        case EfiBootServicesData:
            return LoaderFirmwareTemporary;
        case EfiRuntimeServicesCode:
            return LoaderFirmwarePermanent;
        case EfiRuntimeServicesData:
            return LoaderFirmwarePermanent;
        case EfiConventionalMemory:
            return LoaderFree;
        case EfiUnusableMemory:
            return LoaderBad;
        case EfiACPIReclaimMemory:
            return LoaderSpecialMemory;
        case EfiACPIMemoryNVS:
            return LoaderSpecialMemory;
        case EfiMemoryMappedIO:
            return LoaderReserve;
        case EfiMemoryMappedIOPortSpace:
            return LoaderReserve;
        default:
            break;
    }
    return LoaderReserve;
}

PFREELDR_MEMORY_DESCRIPTOR
UefiMemGetMemoryMap(ULONG *MemoryMapSize)
{
    EFI_LOADED_IMAGE_PROTOCOL *LoadedImage;
    UINT32 DescriptorVersion;
    SIZE_T FreeldrMemMapSize;
    UINTN DescriptorSize;
    EFI_STATUS Status;
    UINTN MapSize;
    UINTN MapKey;
    UINT32 Index;

    EFI_GUID EfiLoadedImageProtocol = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    PFREELDR_MEMORY_DESCRIPTOR FreeldrMem = NULL;
    EFI_MEMORY_DESCRIPTOR* MapEntry = NULL;
    UINT32 EntryCount = 0;
    FreeldrDescCount = 0;

    Status = GlobalSystemTable->BootServices->HandleProtocol(GlobalImageHandle,
                                                             &EfiLoadedImageProtocol,
                                                             (VOID**)&LoadedImage);
    if (Status != EFI_SUCCESS)
    {
        TRACE("Failed to find LoadedImageHandle with status: %d\n", Status);
        UiMessageBoxCritical("Unable to initialize memory manager.");
        return NULL;
    }
    OsLoaderBase = LoadedImage->ImageBase;
    OsLoaderSize = LoadedImage->ImageSize;
    PublicBootHandle = LoadedImage->DeviceHandle;

    TRACE("UefiMemGetMemoryMap: Gather memory map\n");
    Status = UefiLoadMemoryMap(&MapKey, &MapSize, &DescriptorSize, &DescriptorVersion);
    if (EFI_ERROR(Status))
        return NULL;

    TRACE("Value of MapKey: %d\n", MapKey);
    TRACE("Value of MapSize: %d\n", MapSize);
    TRACE("Value of DescriptorSize: %d\n", DescriptorSize);
    TRACE("Value of DescriptorVersion: %d\n", DescriptorVersion);

    EntryCount = (MapSize / DescriptorSize);

    /* Reserve room for page zero and the zero-length terminator. */
    FreeldrDescCapacity = EntryCount + 1;
#ifdef _M_IA64
    ++FreeldrDescCapacity; /* A free range may straddle the direct map limit. */
#endif
    FreeldrMemMapSize = sizeof(*FreeldrMem) * (FreeldrDescCapacity + 1);
    Status = GlobalSystemTable->BootServices->AllocatePool(EfiLoaderData,
                                                           FreeldrMemMapSize,
                                                           (void**)&FreeldrMem);
    if (Status != EFI_SUCCESS)
    {
        TRACE("Failed to allocate pool with status %d\n", Status);
        UiMessageBoxCritical("Unable to initialize memory manager.");
        return NULL;
    }

    RtlZeroMemory(FreeldrMem, FreeldrMemMapSize);
    MapEntry = EfiMemoryMap;
    for (Index = 0; Index < EntryCount; ++Index)
    {
        TYPE_OF_MEMORY MemoryType = UefiConvertToFreeldrDesc(MapEntry->Type);
#if defined(_M_ARM64) || defined(_M_IA64)
        if (MapEntry->Attribute & EFI_MEMORY_RUNTIME)
            MemoryType = LoaderFirmwarePermanent;
#endif
        if (MemoryType == LoaderFree)
        {
            Status = GlobalSystemTable->BootServices->AllocatePages(AllocateAddress,
                                                                    EfiLoaderData,
                                                                    MapEntry->NumberOfPages,
                                                                    &MapEntry->PhysicalStart);
            if (Status != EFI_SUCCESS)
            {
                /* We failed to reserve the page, so change its type */
                MemoryType = LoaderFirmwareTemporary;
            }
        }

        /* We really don't want to touch these reserved spots at all */
        if (MemoryType != LoaderReserve)
        {
            UefiSetMemory(FreeldrMem,
                          MapEntry->PhysicalStart,
                          MapEntry->NumberOfPages,
                          MemoryType);
        }

        MapEntry = NEXT_MEMORY_DESCRIPTOR(MapEntry, DescriptorSize);
    }

    /* Windows expects the first page to be reserved, otherwise it asserts.
     * However it can be just a free page on some UEFI systems. */
    UefiSetMemory(FreeldrMem, 0, PAGE_SIZE / EFI_PAGE_SIZE, LoaderFirmwarePermanent);
    *MemoryMapSize = FreeldrDescCount;
    return FreeldrMem;
}

VOID
UefiExitBootServices(VOID)
{
    UINTN MapKey;
    UINTN MapSize;
    EFI_STATUS Status;
    UINTN DescriptorSize;
    UINT32 DescriptorVersion;

    TRACE("Attempting to exit boot services\n");
    UefiCloseTextConsole();
#if defined(_M_ARM64) || defined(_M_IA64)
    UefiCloseSerialPort();
#endif
    do
    {
        Status = UefiLoadMemoryMap(&MapKey, &MapSize, &DescriptorSize, &DescriptorVersion);
        if (EFI_ERROR(Status))
            break;

        Status = GlobalSystemTable->BootServices->ExitBootServices(GlobalImageHandle, MapKey);
    } while (Status == EFI_INVALID_PARAMETER);

    if (Status != EFI_SUCCESS)
    {
        TRACE("Failed to exit boot services with status: %d\n", Status);
        FrLdrBugCheckWithMessage(EXIT_BOOTSERVICES_FAILURE,
                                 __FILE__,
                                 __LINE__,
                                 "Failed to exit boot services with status: %d",
                                 Status);
    }
    else
    {
        TRACE("Exited bootservices\n");
#if defined(_M_ARM64) || defined(_M_IA64)
        WinLdrSetVirtualAddressMap(EfiMemoryMap, MapSize, DescriptorSize, DescriptorVersion);
#endif
    }
}

VOID
UefiPrepareForReactOS(VOID)
{
#ifdef _M_IA64
    UefiExitBootServices();
#elif defined(_M_ARM64)
    UefiExitOnFirmwareStack(UefiServiceStack);
#else
    _exituefi();
#endif
}
