/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <ntdef.h>
#include <ntimage.h>
#include <Uefi.h>

typedef int(NTAPI *DLL_MAIN)(PVOID, ULONG, PVOID);
typedef NTSTATUS(NTAPI *NATIVE_ENTRY)(PVOID, PUNICODE_STRING);

extern const UCHAR Library[], Program[];

#define IMAGE_REL_BASED_DIR64 10
#define NT_HEADERS(P) ((PIMAGE_NT_HEADERS)((P) + ((PIMAGE_DOS_HEADER)(P))->e_lfanew))
#define OPTIONAL_HEADER(P) (NT_HEADERS(P)->OptionalHeader)
#define DIRECTORY(P, N) ((P) + OPTIONAL_HEADER(P).DataDirectory[N].VirtualAddress)
#define ENTRY(P) ((P) + OPTIONAL_HEADER(P).AddressOfEntryPoint)

/* Only the two local test images are mapped by this fixture. */
static PUCHAR
MapImage(EFI_BOOT_SERVICES *Services, const UCHAR *File)
{
    PIMAGE_NT_HEADERS Header = NT_HEADERS(File);
    PIMAGE_OPTIONAL_HEADER Optional = &Header->OptionalHeader;
    PIMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(Header);
    PIMAGE_DATA_DIRECTORY Relocs = &Optional->DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    PIMAGE_BASE_RELOCATION Block;
    EFI_PHYSICAL_ADDRESS Address = 0;
    PUCHAR Base, Limit;
    ULONG i;

    if (EFI_ERROR(Services->AllocatePages(
            AllocateAnyPages, EfiLoaderCode, EFI_SIZE_TO_PAGES(Optional->SizeOfImage), &Address)))
        return NULL;

    Base = (PUCHAR)Address;
    Services->SetMem(Base, Optional->SizeOfImage, 0);
    Services->CopyMem(Base, (PVOID)File, Optional->SizeOfHeaders);
    for (i = 0; i < Header->FileHeader.NumberOfSections; ++i, ++Section)
    {
        if (Section->SizeOfRawData)
            Services->CopyMem(
                Base + Section->VirtualAddress, (PVOID)(File + Section->PointerToRawData), Section->SizeOfRawData);
    }

    Block = (PIMAGE_BASE_RELOCATION)(Base + Relocs->VirtualAddress);
    Limit = (PUCHAR)Block + Relocs->Size;
    while ((PUCHAR)Block < Limit)
    {
        PUSHORT Fixup = (PUSHORT)(Block + 1);
        PUCHAR Next = (PUCHAR)Block + Block->SizeOfBlock;
        for (; (PUCHAR)Fixup < Next; ++Fixup)
        {
            if (*Fixup >> 12 == IMAGE_REL_BASED_DIR64)
            {
                PULONG_PTR Pointer = (PULONG_PTR)(Base + Block->VirtualAddress + (*Fixup & 4095));
                *Pointer += Address - Optional->ImageBase;
            }
        }
        Block = (PIMAGE_BASE_RELOCATION)Next;
    }
    for (i = 0; i < Optional->SizeOfImage; i += 16)
        __asm__ volatile("fc %0" : : "r"(Base + i) : "memory");
    __asm__ volatile("sync.i;;\n\tsrlz.i;;" : : : "memory");
    return Base;
}

int
TestModules(EFI_BOOT_SERVICES *Services)
{
    PUCHAR Dll = MapImage(Services, Library);
    PUCHAR Exe = MapImage(Services, Program);
    int Success = 0;
    UNICODE_STRING Path = RTL_CONSTANT_STRING(L"X");

    if (Dll && Exe)
    {
        PIMAGE_EXPORT_DIRECTORY Exports = (PVOID)DIRECTORY(Dll, IMAGE_DIRECTORY_ENTRY_EXPORT);
        PIMAGE_IMPORT_DESCRIPTOR Imports = (PVOID)DIRECTORY(Exe, IMAGE_DIRECTORY_ENTRY_IMPORT);
        PULONG Addresses = (PULONG)(Dll + Exports->AddressOfFunctions);
        PULONG_PTR Iat = (PULONG_PTR)(Exe + Imports->FirstThunk);

        Iat[0] = (ULONG_PTR)(Dll + Addresses[0]);
        Iat[1] = (ULONG_PTR)(Dll + Addresses[1]);
        Success = ((DLL_MAIN)ENTRY(Dll))(Dll, 1, NULL) && ((NATIVE_ENTRY)ENTRY(Exe))(Exe, &Path) == 0;
    }
    if (Exe)
        Services->FreePages((UINTN)Exe, EFI_SIZE_TO_PAGES(OPTIONAL_HEADER(Exe).SizeOfImage));
    if (Dll)
        Services->FreePages((UINTN)Dll, EFI_SIZE_TO_PAGES(OPTIONAL_HEADER(Dll).SizeOfImage));
    return Success;
}
