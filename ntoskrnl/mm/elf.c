/*
 * PROJECT:     ReactOS kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System V ELF image sections
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>
#include <reactos/exeformat.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>
#include <reactos/elf/elf64.h>
#include "ARM3/miarm.h"
#include "elf.h"

C_ASSERT(sizeof(Elf32_Ehdr) == 52);
C_ASSERT(sizeof(Elf64_Ehdr) == 64);
C_ASSERT(sizeof(Elf32_Phdr) == 32);
C_ASSERT(sizeof(Elf64_Phdr) == 56);

#define ELF_PAGE_MASK ((ULONGLONG)PAGE_SIZE - 1)

static USHORT
MiElfMachine(PELF_IMAGE_INFORMATION Info)
{
    if (Info->Data == ELFDATA2LSB)
    {
        if (Info->Class == ELFCLASS32)
        {
            if (Info->Machine == EM_386)
                return IMAGE_FILE_MACHINE_I386;
            if (Info->Machine == EM_ARM)
                return IMAGE_FILE_MACHINE_ARMV7;
        }
        else
        {
            if (Info->Machine == EM_X86_64)
                return IMAGE_FILE_MACHINE_AMD64;
            if (Info->Machine == EM_AARCH64)
                return IMAGE_FILE_MACHINE_ARM64;
            if (Info->Machine == EM_IA_64)
                return IMAGE_FILE_MACHINE_IA64;
        }
    }
    return 0;
}

/* Decode the class-specific fields into host byte order. Keep the original
 * program headers for the runtime linker, including processor extensions. */
static BOOLEAN
MiDecodeElfHeader(const VOID *Header, SIZE_T Length, PELF_IMAGE_INFORMATION Info)
{
    const Elf32_Ehdr *H32 = Header;
    const Elf64_Ehdr *H64 = Header;
    BOOLEAN Wide, Swap;
    ULONG Version;
    USHORT HeaderSize;

    if (Length < EI_NIDENT || H32->e_ident[EI_VERSION] != EV_CURRENT)
        return FALSE;

    Info->Class = H32->e_ident[EI_CLASS];
    Info->Data = H32->e_ident[EI_DATA];
    Info->OsAbi = H32->e_ident[EI_OSABI];
    Info->AbiVersion = H32->e_ident[EI_ABIVERSION];
    Wide = Info->Class == ELFCLASS64;
    Swap = Info->Data == ELFDATA2MSB;
    if ((!Wide && Info->Class != ELFCLASS32) || (!Swap && Info->Data != ELFDATA2LSB) ||
        Length < (Wide ? sizeof(*H64) : sizeof(*H32)))
        return FALSE;

    Info->Type = H32->e_type;
    Info->Machine = H32->e_machine;
    Version = H32->e_version;
    Info->EntryPoint = Wide ? H64->e_entry : H32->e_entry;
    Info->PhOffset = Wide ? H64->e_phoff : H32->e_phoff;
    Info->Flags = Wide ? H64->e_flags : H32->e_flags;
    HeaderSize = Wide ? H64->e_ehsize : H32->e_ehsize;
    Info->PhEntSize = Wide ? H64->e_phentsize : H32->e_phentsize;
    Info->PhNum = Wide ? H64->e_phnum : H32->e_phnum;
    if (Swap)
    {
        Info->Type = RtlUshortByteSwap(Info->Type);
        Info->Machine = RtlUshortByteSwap(Info->Machine);
        Version = RtlUlongByteSwap(Version);
        Info->EntryPoint = Wide ? RtlUlonglongByteSwap(Info->EntryPoint) : RtlUlongByteSwap(Info->EntryPoint);
        Info->PhOffset = Wide ? RtlUlonglongByteSwap(Info->PhOffset) : RtlUlongByteSwap(Info->PhOffset);
        Info->Flags = RtlUlongByteSwap(Info->Flags);
        HeaderSize = RtlUshortByteSwap(HeaderSize);
        Info->PhEntSize = RtlUshortByteSwap(Info->PhEntSize);
        Info->PhNum = RtlUshortByteSwap(Info->PhNum);
    }

    return Version == EV_CURRENT && (Info->Type == ET_EXEC || Info->Type == ET_DYN) &&
           HeaderSize >= (Wide ? sizeof(*H64) : sizeof(*H32)) && Info->PhOffset >= HeaderSize && Info->PhNum &&
           Info->PhEntSize >= (Wide ? sizeof(Elf64_Phdr) : sizeof(Elf32_Phdr));
}

static VOID
MiElfProgramHeader(PMM_ELF_IMAGE Elf, ULONG Index, Elf64_Phdr *Ph)
{
    PUCHAR Data = Elf->Headers + Index * Elf->Info.PhEntSize;
    BOOLEAN Wide = Elf->Info.Class == ELFCLASS64;

    if (Wide)
    {
        RtlCopyMemory(Ph, Data, sizeof(*Ph));
    }
    else
    {
        Elf32_Phdr Narrow;
        RtlCopyMemory(&Narrow, Data, sizeof(Narrow));
        Ph->p_type = Narrow.p_type;
        Ph->p_flags = Narrow.p_flags;
        Ph->p_offset = Narrow.p_offset;
        Ph->p_vaddr = Narrow.p_vaddr;
        Ph->p_filesz = Narrow.p_filesz;
        Ph->p_memsz = Narrow.p_memsz;
        Ph->p_align = Narrow.p_align;
    }
    if (Elf->Info.Data == ELFDATA2MSB)
    {
        Ph->p_type = RtlUlongByteSwap(Ph->p_type);
        Ph->p_flags = RtlUlongByteSwap(Ph->p_flags);
        Ph->p_offset = Wide ? RtlUlonglongByteSwap(Ph->p_offset) : RtlUlongByteSwap(Ph->p_offset);
        Ph->p_vaddr = Wide ? RtlUlonglongByteSwap(Ph->p_vaddr) : RtlUlongByteSwap(Ph->p_vaddr);
        Ph->p_filesz = Wide ? RtlUlonglongByteSwap(Ph->p_filesz) : RtlUlongByteSwap(Ph->p_filesz);
        Ph->p_memsz = Wide ? RtlUlonglongByteSwap(Ph->p_memsz) : RtlUlongByteSwap(Ph->p_memsz);
        Ph->p_align = Wide ? RtlUlonglongByteSwap(Ph->p_align) : RtlUlongByteSwap(Ph->p_align);
    }
}

static BOOLEAN
MiElfContains(const Elf64_Phdr *Load, ULONGLONG Offset, ULONGLONG Length)
{
    return Offset >= Load->p_offset && Length <= Load->p_filesz && Offset - Load->p_offset <= Load->p_filesz - Length;
}

static int __cdecl
MiCompareElfLoads(const VOID *Left, const VOID *Right)
{
    const MM_ELF_LOAD *A = Left, *B = Right;

    return (A->Address > B->Address) - (A->Address < B->Address);
}

static BOOLEAN
MiValidateElfLoads(PMM_ELF_IMAGE Elf, ULONGLONG FileSize, PSECTION_IMAGE_INFORMATION Image)
{
    PELF_IMAGE_INFORMATION Info = &Elf->Info;
    ULONG PhSize = Info->PhNum * Info->PhEntSize;
    ULONGLONG End = 0, PhAddress = ELF_ADDRESS_UNMAPPED;
    BOOLEAN HasTls = FALSE, HasDynamic = FALSE, ExecutableEntry = FALSE;
    Elf64_Phdr Ph;
    ULONG i;

    Info->PhAddress = Info->InterpAddress = ELF_ADDRESS_UNMAPPED;
    Info->Alignment = PAGE_SIZE;
    for (i = 0; i < Info->PhNum; i++)
    {
        MiElfProgramHeader(Elf, i, &Ph);
        if (Ph.p_type == PT_NULL)
            continue;
        if (Ph.p_filesz && (Ph.p_offset > FileSize || Ph.p_filesz > FileSize - Ph.p_offset))
            return FALSE;

        switch (Ph.p_type)
        {
            case PT_PHDR:
                if (Elf->LoadCount || PhAddress != ELF_ADDRESS_UNMAPPED || Ph.p_offset != Info->PhOffset ||
                    Ph.p_filesz != PhSize || Ph.p_memsz < PhSize)
                    return FALSE;
                PhAddress = Ph.p_vaddr;
                break;

            case PT_INTERP:
                if (Elf->LoadCount || Info->InterpSize || Ph.p_filesz < 2)
                    return FALSE;
                Info->InterpOffset = Ph.p_offset;
                Info->InterpSize = Ph.p_filesz;
                break;

            case PT_GNU_STACK:
                if (Ph.p_memsz > (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS)
                    return FALSE;
                Info->StackSize = Ph.p_memsz;
                Info->StackFlags = Ph.p_flags;
                break;

            case PT_GNU_RELRO:
                if (Ph.p_memsz > ~(ULONGLONG)0 - Ph.p_vaddr)
                    return FALSE;
                Info->RelroAddress = Ph.p_vaddr;
                Info->RelroSize = Ph.p_memsz;
                break;

            case PT_TLS:
                if (HasTls || Ph.p_filesz > Ph.p_memsz || Ph.p_memsz > ~(ULONGLONG)0 - Ph.p_vaddr ||
                    (Ph.p_align & (Ph.p_align - 1)))
                    return FALSE;
                HasTls = TRUE;
                Info->TlsAddress = Ph.p_vaddr;
                Info->TlsFileSize = Ph.p_filesz;
                Info->TlsMemorySize = Ph.p_memsz;
                Info->TlsAlignment = Ph.p_align;
                break;

            case PT_DYNAMIC:
                if (HasDynamic || Ph.p_filesz > Ph.p_memsz || Ph.p_memsz > ~(ULONGLONG)0 - Ph.p_vaddr)
                    return FALSE;
                HasDynamic = TRUE;
                Info->DynamicAddress = Ph.p_vaddr;
                Info->DynamicSize = Ph.p_memsz;
                break;

            case PT_LOAD:
                if (Ph.p_filesz > Ph.p_memsz || (Ph.p_align & (Ph.p_align - 1)) ||
                    ((Ph.p_vaddr ^ Ph.p_offset) & (max(Ph.p_align, PAGE_SIZE) - 1)) ||
                    Ph.p_memsz > ~(ULONGLONG)0 - Ph.p_vaddr)
                    return FALSE;
                if (!Ph.p_memsz)
                    break;
                Elf->Loads[Elf->LoadCount].Address = Ph.p_vaddr;
                Elf->Loads[Elf->LoadCount++].Index = i;
                break;
        }
    }

    /* Keep the file order intact for AT_PHDR and section queries. */
    qsort(Elf->Loads, Elf->LoadCount, sizeof(*Elf->Loads), MiCompareElfLoads);
    for (i = 0; i < Elf->LoadCount; ++i)
    {
        MiElfProgramHeader(Elf, Elf->Loads[i].Index, &Ph);
        if (Ph.p_vaddr < End)
            return FALSE;
        if (!End)
            Info->ImageBase = Ph.p_vaddr & ~ELF_PAGE_MASK;
        End = Ph.p_vaddr + Ph.p_memsz;
        Info->Alignment = max(Info->Alignment, Ph.p_align);
        if (Ph.p_flags & PF_X)
        {
            Image->ImageContainsCode = TRUE;
            if (Info->EntryPoint >= Ph.p_vaddr && Info->EntryPoint < End)
                ExecutableEntry = TRUE;
        }

        if (MiElfContains(&Ph, Info->PhOffset, PhSize) &&
            (Info->PhAddress == ELF_ADDRESS_UNMAPPED ||
             PhAddress == Ph.p_vaddr + (Info->PhOffset - Ph.p_offset)))
            Info->PhAddress = Ph.p_vaddr + (Info->PhOffset - Ph.p_offset);
        if (Info->InterpSize && Info->InterpAddress == ELF_ADDRESS_UNMAPPED &&
            MiElfContains(&Ph, Info->InterpOffset, Info->InterpSize))
            Info->InterpAddress = Ph.p_vaddr + (Info->InterpOffset - Ph.p_offset);
    }
    /* Other ABIs may use a function descriptor as the entry point. */
    if (Info->EntryPoint && !ExecutableEntry && (Info->Machine == EM_386 || Info->Machine == EM_X86_64))
        return FALSE;

    if (!End || End > ~(ULONGLONG)0 - ELF_PAGE_MASK || (Info->Class == ELFCLASS32 && End > (1ULL << 32)) ||
        (PhAddress != ELF_ADDRESS_UNMAPPED && PhAddress != Info->PhAddress))
        return FALSE;

    Info->ImageSize = ((End + ELF_PAGE_MASK) & ~ELF_PAGE_MASK) - Info->ImageBase;
    return Info->ImageSize <= (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS;
}

static ULONG
MiElfProtection(ULONG Flags)
{
    static const ULONG Protection[] = {PAGE_NOACCESS, PAGE_EXECUTE,      PAGE_READWRITE, PAGE_EXECUTE_READWRITE,
                                       PAGE_READONLY, PAGE_EXECUTE_READ, PAGE_READWRITE, PAGE_EXECUTE_READWRITE};

    return Protection[Flags & (PF_R | PF_W | PF_X)];
}

/* Count the runs first so the nonpaged segment array is exactly sized.
 * Full pages use normal section paging. A partial page may contain pieces
 * of several loads with unrelated file offsets and zero-filled gaps. */
static ULONG
MiBuildElfSegments(PMM_ELF_IMAGE Elf, PMM_SECTION_SEGMENT Segments)
{
    ULONGLONG Cursor = Elf->Info.ImageBase;
    ULONGLONG Address, Page, Next, FileEnd, End;
    ULONG i, Count = 0, PageFlags = 0;
    PMM_SECTION_SEGMENT Segment;
    Elf64_Phdr Ph;

    for (i = 0; i < Elf->LoadCount; ++i)
    {
        MiElfProgramHeader(Elf, Elf->Loads[i].Index, &Ph);

        Address = Ph.p_vaddr;
        Page = Address & ~ELF_PAGE_MASK;
        if (Page > Cursor)
        {
            if (Segments)
            {
                Segment = &Segments[Count];
                Segment->Image.VirtualAddress = (ULONG_PTR)(Cursor - Elf->Info.ImageBase);
                Segment->Length.QuadPart = Page - Cursor;
                Segment->Protection = PAGE_NOACCESS;
                Segment->WriteCopy = TRUE;
            }
            ++Count;
            Cursor = Page;
        }

        FileEnd = Address + Ph.p_filesz;
        End = Address + Ph.p_memsz;
        while (Address < End)
        {
            BOOLEAN FileData = Address < FileEnd;
            BOOLEAN Partial;

            Next = FileData ? FileEnd : End;
            Page = Address & ~ELF_PAGE_MASK;
            Partial = Address != Page || Next - Address < PAGE_SIZE;
            if (Partial)
                Next = min(Next, Page + PAGE_SIZE);
            else
                Next &= ~ELF_PAGE_MASK;

            if (Page == Cursor)
            {
                ++Count;
                PageFlags = 0;
                Cursor = Partial ? Page + PAGE_SIZE : Next;
                if (Segments)
                {
                    Segment = &Segments[Count - 1];
                    Segment->Image.VirtualAddress = (ULONG_PTR)(Page - Elf->Info.ImageBase);
                    Segment->Length.QuadPart = Cursor - Page;
                    Segment->WriteCopy = TRUE;
                    if (Partial)
                        Segment->Image.ElfPageHeader = i + 1;
                    else if (FileData)
                        Segment->Image.FileOffset = Ph.p_offset + (Address - Ph.p_vaddr);
                }
            }

            PageFlags |= Ph.p_flags;
            if (Segments)
            {
                Segment = &Segments[Count - 1];
                Segment->Protection = MiElfProtection(PageFlags);
                if (FileData)
                    Segment->RawLength = Segment->Length;
            }
            Address = Next;
        }
    }
    return Count;
}

static NTSTATUS
MiReadElfRange(
    PVOID File,
    PEXEFMT_CB_READ_FILE ReadFile,
    ULONGLONG Offset,
    ULONGLONG Length,
    PUCHAR *Data,
    PVOID *Allocation)
{
    LARGE_INTEGER Position;
    ULONG ReadSize;
    NTSTATUS Status;

    if (Length > MAXULONG - 2 * PAGE_SIZE)
        return STATUS_INVALID_IMAGE_FORMAT;
    Position.QuadPart = Offset;
    Status = ReadFile(File, &Position, (ULONG)Length, (PVOID *)Data, Allocation, &ReadSize);
    if (!NT_SUCCESS(Status))
        return Status;
    return ReadSize >= Length ? STATUS_SUCCESS : STATUS_INVALID_IMAGE_FORMAT;
}

NTSTATUS
MiReadElfPage(PMM_SECTION_SEGMENT Segment, PMM_ELF_IMAGE Elf, PMDL Mdl, PEXEFMT_CB_READ_FILE ReadFile)
{
    ULONGLONG Page = Elf->Info.ImageBase + Segment->Image.VirtualAddress;
    ULONGLONG Start, End;
    PUCHAR Mapping, Data;
    Elf64_Phdr Ph;
    ULONG i;
    NTSTATUS Status = STATUS_SUCCESS;

    ASSERT(MmGetMdlByteCount(Mdl) == PAGE_SIZE);
    Mapping = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
    if (!Mapping)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Mapping, PAGE_SIZE);
    for (i = Segment->Image.ElfPageHeader - 1; i < Elf->LoadCount; ++i)
    {
        PVOID Allocation = NULL;
        MiElfProgramHeader(Elf, Elf->Loads[i].Index, &Ph);
        if (Ph.p_vaddr >= Page + PAGE_SIZE)
            break;
        if (!Ph.p_filesz)
            continue;
        Start = max(Page, Ph.p_vaddr);
        End = min(Page + PAGE_SIZE, Ph.p_vaddr + Ph.p_filesz);
        if (End <= Start)
            continue;
        Status = MiReadElfRange(
            Segment->FileObject, ReadFile, Ph.p_offset + (Start - Ph.p_vaddr), End - Start, &Data, &Allocation);
        if (NT_SUCCESS(Status))
            RtlCopyMemory(Mapping + (SIZE_T)(Start - Page), Data, (SIZE_T)(End - Start));
        if (Allocation)
            ExFreePool(Allocation);
        if (!NT_SUCCESS(Status))
            break;
    }
    MmUnmapLockedPages(Mapping, Mdl);
    return Status;
}

VOID
MiFreeElfImage(PMM_ELF_IMAGE Elf)
{
    if (Elf->Loads)
        ExFreePoolWithTag(Elf->Loads, TAG_MM_SECTION_SEGMENT);
    if (Elf->HeaderBuffer)
        ExFreePool(Elf->HeaderBuffer);
    if (Elf->InterpreterBuffer)
        ExFreePool(Elf->InterpreterBuffer);
    ExFreePoolWithTag(Elf, TAG_MM_SECTION_SEGMENT);
}

NTSTATUS
NTAPI
ElfFmtCreateSection(
    const VOID *Header,
    SIZE_T Length,
    PVOID File,
    PMM_IMAGE_SECTION_OBJECT Image,
    PULONG Flags,
    PEXEFMT_CB_READ_FILE ReadFile,
    PEXEFMT_CB_ALLOCATE_SEGMENTS AllocateSegments)
{
    PSECTION_IMAGE_INFORMATION SectionInfo = &Image->ImageInformation;
    PMM_ELF_IMAGE Elf;
    PELF_IMAGE_INFORMATION Info;
    ULONGLONG Base, PhSize;
    LARGE_INTEGER FileSize;
    NTSTATUS Status;

    if (Length < SELFMAG || !RtlEqualMemory(Header, ELFMAG, SELFMAG))
        return STATUS_ROS_EXEFMT_UNKNOWN_FORMAT;

    Status = FsRtlGetFileSize(File, &FileSize);
    if (!NT_SUCCESS(Status))
        return Status;

    Elf = ExAllocatePoolZero(PagedPool, sizeof(*Elf), TAG_MM_SECTION_SEGMENT);
    if (!Elf)
        return STATUS_INSUFFICIENT_RESOURCES;
    Image->Elf = Elf;
    Info = &Elf->Info;
    if (!MiDecodeElfHeader(Header, Length, Info))
        return STATUS_INVALID_IMAGE_FORMAT;

    PhSize = Info->PhNum * Info->PhEntSize;
    if (Info->PhOffset > (ULONGLONG)FileSize.QuadPart || PhSize > FileSize.QuadPart - Info->PhOffset)
        return STATUS_INVALID_IMAGE_FORMAT;
    Status = MiReadElfRange(File, ReadFile, Info->PhOffset, PhSize, &Elf->Headers, &Elf->HeaderBuffer);
    if (!NT_SUCCESS(Status))
        return Status;

    Elf->Loads = ExAllocatePoolWithTag(PagedPool, Info->PhNum * sizeof(*Elf->Loads), TAG_MM_SECTION_SEGMENT);
    if (!Elf->Loads)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!MiValidateElfLoads(Elf, FileSize.QuadPart, SectionInfo))
        return STATUS_INVALID_IMAGE_FORMAT;

    if (Info->InterpSize)
    {
        Status = MiReadElfRange(
            File, ReadFile, Info->InterpOffset, Info->InterpSize, &Elf->Interpreter, &Elf->InterpreterBuffer);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!Elf->Interpreter[0] || Elf->Interpreter[Info->InterpSize - 1] ||
            memchr(Elf->Interpreter, 0, (SIZE_T)Info->InterpSize - 1))
            return STATUS_INVALID_IMAGE_FORMAT;
    }

    Image->NrSegments = MiBuildElfSegments(Elf, NULL);
    Image->Segments = AllocateSegments(Image->NrSegments);
    if (!Image->Segments)
        return STATUS_INSUFFICIENT_RESOURCES;
    MiBuildElfSegments(Elf, Image->Segments);
    *Flags = EXEFMT_LOAD_ASSUME_SEGMENTS_OK;

    Base = Info->ImageBase;
    if (Info->Type == ET_DYN &&
        (Base < (ULONG_PTR)MM_LOWEST_USER_ADDRESS || Base > (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS - Info->ImageSize))
    {
        Base = max(0x10000000ULL, Info->Alignment) + (Base & (Info->Alignment - 1));
    }
    Image->BasedAddress = (PVOID)(ULONG_PTR)Base;
    SectionInfo->SubSystemType = IMAGE_SUBSYSTEM_ELF;
    SectionInfo->MaximumStackSize = max(8 * 1024 * 1024, (SIZE_T)Info->StackSize);
    SectionInfo->CommittedStackSize = PAGE_SIZE;
    SectionInfo->Machine = MiElfMachine(Info);
    SectionInfo->ImageFileSize = (ULONG)min(Info->ImageSize, MAXULONG);
    SectionInfo->ImageCharacteristics = IMAGE_FILE_EXECUTABLE_IMAGE;
    if (Info->Class == ELFCLASS32)
        SectionInfo->ImageCharacteristics |= IMAGE_FILE_32BIT_MACHINE;
    if (Info->Type == ET_EXEC)
        SectionInfo->ImageCharacteristics |= IMAGE_FILE_RELOCS_STRIPPED;
    else if (!Info->EntryPoint && !Info->InterpSize)
        SectionInfo->ImageCharacteristics |= IMAGE_FILE_DLL;
    if (Info->EntryPoint)
        SectionInfo->TransferAddress = (PVOID)(ULONG_PTR)(Base + (Info->EntryPoint - Info->ImageBase));

    return STATUS_SUCCESS;
}

NTSTATUS
MiChooseElfImageBase(PMMSUPPORT AddressSpace, PMM_IMAGE_SECTION_OBJECT Image, PULONG_PTR BaseAddress)
{
    PELF_IMAGE_INFORMATION Info = &Image->Elf->Info;
    ULONG_PTR Base = *BaseAddress ? *BaseAddress : (ULONG_PTR)Image->BasedAddress;
    ULONG_PTR Highest = (ULONG_PTR)MM_HIGHEST_VAD_ADDRESS;
    ULONG_PTR Size = (ULONG_PTR)Info->ImageSize;
    ULONG_PTR Alignment, Offset;

    if (Info->Type == ET_EXEC && Base != Info->ImageBase)
        return STATUS_CONFLICTING_ADDRESSES;

    if (Base >= (ULONG_PTR)MM_LOWEST_USER_ADDRESS && Base <= Highest - Size &&
        !((Base - Info->ImageBase) & (Info->Alignment - 1)) && MmIsAddressRangeFree(AddressSpace, (PVOID)Base, Size))
    {
        *BaseAddress = Base;
        return STATUS_SUCCESS;
    }
    if (*BaseAddress || Info->Type == ET_EXEC || Info->Alignment > Highest)
        return STATUS_CONFLICTING_ADDRESSES;

    /* p_align constrains the load bias, not the address of the first page. */
    Alignment = (ULONG_PTR)Info->Alignment;
    Offset = (ULONG_PTR)Info->ImageBase & (Alignment - 1);
    if (Offset > Highest - Size)
        return STATUS_CONFLICTING_ADDRESSES;
    Base = (ULONG_PTR)MmFindGap(AddressSpace, Size + Offset, Alignment, FALSE);
    if (!Base || Base > Highest - Size - Offset)
        return STATUS_CONFLICTING_ADDRESSES;
    *BaseAddress = Base + Offset;
    return STATUS_SUCCESS;
}

static PMM_ELF_IMAGE
MiGetElfImage(PSECTION Section)
{
    if (!Section || !Section->u.Flags.Image || !MiIsRosSectionObject(Section))
        return NULL;
    return ((PMM_IMAGE_SECTION_OBJECT)Section->Segment)->Elf;
}

NTSTATUS
NTAPI
MmGetElfImageInformation(PSECTION Section, PELF_IMAGE_INFORMATION Information)
{
    PMM_ELF_IMAGE Elf = MiGetElfImage(Section);

    if (!Elf)
        return STATUS_INVALID_IMAGE_FORMAT;
    *Information = Elf->Info;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmQueryElfImageData(PSECTION Section, BOOLEAN Interpreter, PVOID Buffer, SIZE_T Length, PSIZE_T ResultLength)
{
    PMM_ELF_IMAGE Elf = MiGetElfImage(Section);
    NTSTATUS Status = STATUS_SUCCESS;
    SIZE_T Size;

    if (!Elf)
        return STATUS_INVALID_IMAGE_FORMAT;
    Size = Interpreter ? (SIZE_T)Elf->Info.InterpSize : Elf->Info.PhNum * Elf->Info.PhEntSize;
    _SEH2_TRY
    {
        if (Length < Size)
            Status = STATUS_BUFFER_TOO_SMALL;
        else if (Size)
            RtlCopyMemory(Buffer, Interpreter ? Elf->Interpreter : Elf->Headers, Size);
        if (ResultLength)
            *ResultLength = Size;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    return Status;
}
