/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux memory management on NT address spaces
 */

#define _NTSYSTEM_
#include "lx.h"
#include "futex.h"
#include <reactos/elf/common.h>
#ifdef _WIN64
#include <reactos/elf/elf64.h>
typedef Elf64_Phdr LX_PHDR;
#else
#include <reactos/elf/elf32.h>
typedef Elf32_Phdr LX_PHDR;
#endif

#ifndef MEM_DOS_LIM
#define MEM_DOS_LIM 0x40000000
#endif

#define LX_MAP_SHARED 1
#define LX_MAP_PRIVATE 2
#define LX_MAP_FIXED 0x10
#define LX_MAP_ANONYMOUS 0x20
#define LX_MAP_DENYWRITE 0x800
#define LX_MAP_FIXED_NOREPLACE 0x100000

static const ULONG Protection[] = {PAGE_NOACCESS, PAGE_READONLY,     PAGE_READWRITE,         PAGE_READWRITE,
                                   PAGE_EXECUTE,  PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_READWRITE};

static ULONG_PTR StartBreak, CurrentBreak, ReservedBreak;

typedef struct _LX_VIEW
{
    struct _LX_VIEW *Next;
    PVOID Base;
    SIZE_T Length;
    LX_FUTEX_KEY Key;
    HANDLE Writer, Backing;
    ULONG Prot;
    BOOLEAN Sealed;
} LX_VIEW;

static LX_VIEW *Views;
static RTL_SRWLOCK ViewLock, MemoryLock;
static BOOLEAN LockFuture;

VOID
LxLockMemory(VOID)
{
    RtlAcquireSRWLockExclusive(&MemoryLock);
}

VOID
LxUnlockMemory(BOOLEAN Child)
{
    if (Child)
    {
        RtlInitializeSRWLock(&MemoryLock);
        RtlInitializeSRWLock(&ViewLock);
        LockFuture = FALSE;
    }
    else
        RtlReleaseSRWLockExclusive(&MemoryLock);
}

VOID
LxFutexKey(PULONG Address, BOOLEAN Private, LX_FUTEX_KEY *Key)
{
    LX_VIEW *View;
    ULONG_PTR Offset;

    if (!Private)
    {
        RtlAcquireSRWLockShared(&ViewLock);
        for (View = Views; View; View = View->Next)
        {
            Offset = (ULONG_PTR)Address - (ULONG_PTR)View->Base;
            if (Offset < View->Length)
            {
                *Key = View->Key;
                Key->Offset += Offset;
                RtlReleaseSRWLockShared(&ViewLock);
                return;
            }
        }
        RtlReleaseSRWLockShared(&ViewLock);
    }
    Key->Type = LxProcessKey;
    Key->Volume = 0;
    Key->Object = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
    Key->Offset = (ULONG_PTR)Address;
}

static NTSTATUS
ViewKey(HANDLE File, ULONGLONG Offset, LX_FUTEX_KEY *Key)
{
    FILE_INTERNAL_INFORMATION Info;
    FILE_FS_VOLUME_INFORMATION Volume;
    IO_STATUS_BLOCK Io;
    LUID Id;
    NTSTATUS Status;

    if (!File)
    {
        Status = NtAllocateLocallyUniqueId(&Id);
        if (!NT_SUCCESS(Status))
            return Status;
        Key->Type = LxAnonymousKey;
        Key->Object = ((ULONGLONG)(ULONG)Id.HighPart << 32) | Id.LowPart;
        Key->Volume = 0;
        Key->Offset = 0;
        return STATUS_SUCCESS;
    }
    Status = NtQueryInformationFile(File, &Io, &Info, sizeof(Info), FileInternalInformation);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryVolumeInformationFile(File, &Io, &Volume, sizeof(Volume), FileFsVolumeInformation);
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
        return Status;
    Key->Type = LxFileKey;
    Key->Object = Info.IndexNumber.QuadPart;
    Key->Volume = Volume.VolumeSerialNumber;
    Key->Offset = Offset;
    return STATUS_SUCCESS;
}

static NTSTATUS
MapShared(
    PVOID *Address,
    SIZE_T Length,
    ULONG Prot,
    BOOLEAN Fixed,
    HANDLE File,
    ULONGLONG Offset,
    ULONGLONG Id,
    ULONGLONG LengthOnDisk,
    HANDLE Writer)
{
    PVOID Base = *Address;
    LX_VIEW *View;
    HANDLE Section;
    LARGE_INTEGER Size, Start;
    SIZE_T Bytes, Prefix;
    ULONG Access, Old;
    NTSTATUS Status;
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK Io;

    if (!File)
        Offset = 0;
    Prefix = Offset & (MM_ALLOCATION_GRANULARITY - 1);
    if (Prefix > MAXULONG_PTR - Length)
        return STATUS_NO_MEMORY;
    if (Base && ((ULONG_PTR)Base & (MM_ALLOCATION_GRANULARITY - 1)) != Prefix)
    {
        if (Fixed)
            return STATUS_CONFLICTING_ADDRESSES;
        Base = NULL;
    }
    if (Base)
        Base = (PUCHAR)Base - Prefix;
    Bytes = Length + Prefix;
    Start.QuadPart = Offset - Prefix;
    Size.QuadPart = Bytes;
    if (Id)
    {
        if (LengthOnDisk <= Offset + Length - PAGE_SIZE)
            return STATUS_INVALID_PARAMETER;
    }
    else if (File)
    {
        Status = NtQueryInformationFile(File, &Io, &Info, sizeof(Info), FileStandardInformation);
        if (!NT_SUCCESS(Status))
            return Status;
        if ((ULONGLONG)Info.EndOfFile.QuadPart <= Offset + Length - PAGE_SIZE)
            return STATUS_INVALID_PARAMETER;
        Bytes = (SIZE_T)min((ULONGLONG)Bytes, (ULONGLONG)(Info.EndOfFile.QuadPart - Start.QuadPart));
    }

    View = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*View));
    if (!View)
        return STATUS_NO_MEMORY;
    View->Backing = NULL;
    if (File)
    {
        Status = NtDuplicateObject(NtCurrentProcess(), File, NtCurrentProcess(), &View->Backing,
                                   0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            goto Failure;
    }
    if (Id)
    {
        View->Key.Type = LxAnonymousKey;
        View->Key.Object = Id;
        View->Key.Volume = 0;
        View->Key.Offset = Offset;
        Section = File;
    }
    else
    {
        Status = ViewKey(File, Offset, &View->Key);
        if (!NT_SUCCESS(Status))
            goto Failure;

        Access = File ? Protection[Prot ? Prot : 1] : (Prot & 4 ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
        Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, File ? NULL : &Size, Access, SEC_COMMIT, File);
        if (!NT_SUCCESS(Status))
            goto Failure;
    }

    /* NT view offsets are allocation-granularity aligned. Hide the preceding pages. */
    do
    {
        SIZE_T ViewSize = Bytes;
        Status = NtMapViewOfSection(
            Section, NtCurrentProcess(), &Base, 0, 0, &Start, &ViewSize, ViewShare, 0,
            Prot ? Protection[Prot] : PAGE_READONLY);
        if (NT_SUCCESS(Status) || Fixed || !Base)
            break;
        Base = NULL;
    } while (TRUE);
    if (!Id)
        NtClose(Section);
    if (!NT_SUCCESS(Status))
        goto Failure;
    if (Prefix || !Prot)
    {
        SIZE_T Hidden = Prot ? Prefix : Length + Prefix;
        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Hidden, PAGE_NOACCESS, &Old);
        if (!NT_SUCCESS(Status))
        {
            NtUnmapViewOfSection(NtCurrentProcess(), Base);
            goto Failure;
        }
    }

    View->Base = *Address = (PUCHAR)Base + Prefix;
    View->Length = Length;
    View->Writer = Writer;
    View->Prot = Prot;
    View->Sealed = Id && !Writer;
    RtlAcquireSRWLockExclusive(&ViewLock);
    View->Next = Views;
    Views = View;
    RtlReleaseSRWLockExclusive(&ViewLock);
    return STATUS_SUCCESS;

Failure:
    if (View->Backing)
        NtClose(View->Backing);
    RtlFreeHeap(RtlGetProcessHeap(), 0, View);
    return Status;
}

static NTSTATUS
UnmapShared(PVOID Address, SIZE_T *Size)
{
    LX_VIEW **Link, *View;
    NTSTATUS Status;

    RtlAcquireSRWLockExclusive(&ViewLock);
    for (Link = &Views; (View = *Link); Link = &View->Next)
    {
        if ((ULONG_PTR)Address - (ULONG_PTR)View->Base >= View->Length)
            continue;
        if (View->Base != Address || View->Length > *Size)
        {
            RtlReleaseSRWLockExclusive(&ViewLock);
            return STATUS_NOT_SUPPORTED;
        }
        Status = NtUnmapViewOfSection(NtCurrentProcess(), Address);
        if (NT_SUCCESS(Status))
        {
            *Size = View->Length;
            *Link = View->Next;
            if (View->Writer)
                NtClose(View->Writer);
            if (View->Backing)
                NtClose(View->Backing);
            RtlFreeHeap(RtlGetProcessHeap(), 0, View);
        }
        RtlReleaseSRWLockExclusive(&ViewLock);
        return Status;
    }
    RtlReleaseSRWLockExclusive(&ViewLock);
    return STATUS_NOT_FOUND;
}

static LONG_PTR
BreakMemory(ULONG_PTR End)
{
    PVOID Base;
    SIZE_T Size;
    ULONG_PTR OldEnd, NewEnd, Limit;
    NTSTATUS Status;

    if (!StartBreak)
    {
        Base = NULL;
        Size = MM_ALLOCATION_GRANULARITY;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return 0;
        CurrentBreak = StartBreak = (ULONG_PTR)Base;
        ReservedBreak = StartBreak + Size;
    }
    if (End < StartBreak || End > MAXULONG_PTR - MM_ALLOCATION_GRANULARITY)
        return CurrentBreak;

    OldEnd = ROUND_TO_PAGES(CurrentBreak);
    NewEnd = ROUND_TO_PAGES(End);
    Limit = ALIGN_UP_BY(NewEnd, MM_ALLOCATION_GRANULARITY);
    if (Limit > ReservedBreak)
    {
        Base = (PVOID)ReservedBreak;
        Size = Limit - ReservedBreak;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return CurrentBreak;
        ReservedBreak = Limit;
    }

    /* NT commits and decommits only within one reservation per call. */
    while (OldEnd != NewEnd)
    {
        MEMORY_BASIC_INFORMATION Info;
        ULONG_PTR Address = min(OldEnd, NewEnd);
        Status =
            NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)Address, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status))
            return CurrentBreak;
        Base = (PVOID)Address;
        Size = min(Info.RegionSize, max(OldEnd, NewEnd) - Address);
        if (OldEnd < NewEnd)
        {
            Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_COMMIT, PAGE_READWRITE);
            if (!NT_SUCCESS(Status))
                return CurrentBreak;
            OldEnd += Size;
        }
        else
        {
            Status = NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_DECOMMIT);
            if (!NT_SUCCESS(Status))
                return CurrentBreak;
            NewEnd += Size;
        }
    }
    CurrentBreak = End;
    return End;
}

typedef struct _LX_PRIVATE
{
    struct _LX_PRIVATE *Next;
    PUCHAR Base;
    SIZE_T Length;
} LX_PRIVATE;

static LX_PRIVATE *PrivateViews;

static LX_PRIVATE **
PrivateAt(PVOID Address)
{
    LX_PRIVATE **Link;
    for (Link = &PrivateViews; *Link; Link = &(*Link)->Next)
        if ((ULONG_PTR)Address - (ULONG_PTR)(*Link)->Base < (*Link)->Length)
            break;
    return Link;
}

static ULONG
PrivateProtection(ULONG Prot)
{
    if (Prot & 2)
        return Prot & 4 ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY;
    return Protection[Prot];
}

static NTSTATUS
MapPrivateView(HANDLE Section, PVOID *Address, SIZE_T Bytes, ULONGLONG Offset, ULONG Access, BOOLEAN Fixed)
{
    LARGE_INTEGER Start;
    PVOID Base = *Address;
    LX_PRIVATE *View;
    NTSTATUS Status;

    View = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*View));
    if (!View)
        return STATUS_NO_MEMORY;
    do
    {
        SIZE_T Size = Bytes;
        /* File views may start on a page boundary inside an ELF image. */
        ULONG Flags = ((ULONG_PTR)Base | Offset) & (MM_ALLOCATION_GRANULARITY - 1) ? MEM_DOS_LIM : 0;
        Start.QuadPart = Offset;
        Status = NtMapViewOfSection(Section, NtCurrentProcess(), &Base, 0, 0, &Start, &Size,
                                    ViewShare, Flags, Access);
        if (NT_SUCCESS(Status) || !Base || Fixed)
            break;
        Base = NULL;
    } while (TRUE);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, View);
        return Status;
    }
    View->Next = PrivateViews;
    View->Base = *Address = Base;
    View->Length = ROUND_TO_PAGES(Bytes);
    PrivateViews = View;
    return STATUS_SUCCESS;
}

/* The dynamic linker initially maps the whole DSO with the first load's
 * protection. Use separate data views at the subsequent PT_LOAD addresses
 * so MAP_FIXED can replace each one without faulting in the other loads.
 * The initial mapping still exposes file offsets, not relocated image data. */
static NTSTATUS
MapElfViews(HANDLE File, HANDLE Section, PVOID *Address, SIZE_T Length, SIZE_T Bytes, ULONG Access)
{
    HANDLE Image;
    ELF_IMAGE_INFORMATION Info;
    LX_PHDR *Headers;
    LX_PRIVATE *Previous = PrivateViews;
    PVOID Base = NULL, Part;
    SIZE_T Size = Length, Offset = 0, FileEnd = ROUND_TO_PAGES(Bytes);
    NTSTATUS Status;
    ULONG i;

    Status = NtCreateSection(&Image, SECTION_QUERY, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQuerySection(Image, SectionElfImageInformation, &Info, sizeof(Info), NULL);
    if (!NT_SUCCESS(Status) || Info.Type != ET_DYN || Info.ImageSize != Length ||
        Info.PhEntSize != sizeof(*Headers))
    {
        NtClose(Image);
        return STATUS_NOT_SUPPORTED;
    }
    Headers = RtlAllocateHeap(RtlGetProcessHeap(), 0, Info.PhNum * sizeof(*Headers));
    if (!Headers)
    {
        NtClose(Image);
        return STATUS_NO_MEMORY;
    }
    Status = NtQuerySection(Image, SectionElfProgramHeaders, Headers, Info.PhNum * sizeof(*Headers), NULL);
    NtClose(Image);
    if (!NT_SUCCESS(Status))
        goto Done;

    /* Keep the zero-filled tail beyond EOF as private memory. */
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE, Access);
    if (!NT_SUCCESS(Status))
        goto Done;
    if (FileEnd < Length)
    {
        Part = (PUCHAR)Base + FileEnd;
        Size = Length - FileEnd;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Part, 0, &Size, MEM_COMMIT, Access);
        if (!NT_SUCCESS(Status))
            goto Release;
    }
    Size = FileEnd;
    Status = NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
    if (!NT_SUCCESS(Status))
        goto Release;

    for (i = 0; Offset < FileEnd; ++i)
    {
        SIZE_T End = FileEnd;
        if (i < Info.PhNum)
        {
            if (Headers[i].p_type != PT_LOAD)
                continue;
            End = ALIGN_DOWN_BY(Headers[i].p_vaddr - Info.ImageBase, PAGE_SIZE);
            if (End <= Offset || End >= FileEnd)
                continue;
        }
        Part = (PUCHAR)Base + Offset;
        Status = MapPrivateView(Section, &Part, min(End, Bytes) - Offset, Offset, Access, TRUE);
        if (!NT_SUCCESS(Status))
        {
            while (PrivateViews != Previous)
            {
                LX_PRIVATE *View = PrivateViews;
                PrivateViews = View->Next;
                NtUnmapViewOfSection(NtCurrentProcess(), View->Base);
                RtlFreeHeap(RtlGetProcessHeap(), 0, View);
            }
            if (FileEnd == Length)
                goto Done;
            Base = (PUCHAR)Base + FileEnd;
            goto Release;
        }
        Offset = End;
    }
    *Address = Base;
    goto Done;

Release:
    Size = 0;
    NtFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
Done:
    RtlFreeHeap(RtlGetProcessHeap(), 0, Headers);
    return Status;
}

static NTSTATUS
PrivateSection(PVOID *Address, SIZE_T Length, ULONG Prot, HANDLE File, ULONGLONG Offset, BOOLEAN Fixed,
               BOOLEAN Image)
{
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Info;
    SIZE_T Bytes;
    HANDLE Section;
    NTSTATUS Status;
    ULONG Access = PrivateProtection(Prot);

    /* Writable relocation targets need private storage before the linker
     * changes their protection for RELRO. */
    if (!Prot || (Fixed && (Prot & 2)) || ((ULONG_PTR)*Address & (PAGE_SIZE - 1)))
        return STATUS_NOT_SUPPORTED;
    Status = NtQueryInformationFile(File, &Io, &Info, sizeof(Info), FileStandardInformation);
    if (!NT_SUCCESS(Status) || Info.EndOfFile.QuadPart <= Offset)
        return STATUS_NOT_SUPPORTED;
    Bytes = min(Length, (ULONGLONG)Info.EndOfFile.QuadPart - Offset);
    if (ROUND_TO_PAGES(Bytes) < Length && !Image)
        return STATUS_NOT_SUPPORTED;
    if (Prot & 4)
    {
        /* Reopen the same file object, even if the path has been renamed. */
        OBJECT_ATTRIBUTES Attributes;
        UNICODE_STRING Name = RTL_CONSTANT_STRING(L"");
        HANDLE Executable;

        InitializeObjectAttributes(&Attributes, &Name, 0, File, NULL);
        Status = NtOpenFile(&Executable, FILE_READ_DATA | FILE_EXECUTE, &Attributes, &Io,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_NON_DIRECTORY_FILE);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, NULL, Access, SEC_COMMIT, Executable);
        NtClose(Executable);
    }
    else
        Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, NULL, Access, SEC_COMMIT, File);
    if (NT_SUCCESS(Status))
    {
        if (Image)
            Status = MapElfViews(File, Section, Address, Length, Bytes, Access);
        if ((!Image || !NT_SUCCESS(Status)) && ROUND_TO_PAGES(Bytes) == Length)
            Status = MapPrivateView(Section, Address, Bytes, Offset, Access, Fixed);
        NtClose(Section);
    }
    return Status;
}

/* NT unmaps a section as a unit. Preserve private changes and per-region
 * protections before splitting its address range into private VADs. */
static NTSTATUS
DetachSection(LX_PRIVATE **Link, BOOLEAN Discard)
{
    LX_PRIVATE *View = *Link;
    PUCHAR Snapshot = NULL, Base = View->Base;
    SIZE_T Size = View->Length, Offset;
    ULONG Old;
    NTSTATUS Status;
    PULONG Protections = NULL;
    MEMORY_BASIC_INFORMATION Info;

    if (!Discard)
    {
        Protections = RtlAllocateHeap(RtlGetProcessHeap(), 0, (Size / PAGE_SIZE) * sizeof(ULONG));
        if (!Protections)
            return STATUS_NO_MEMORY;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&Snapshot, 0, &Size,
                                         MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            goto Done;
        for (Offset = 0; Offset < View->Length; Offset += Size)
        {
            PVOID Part = Base + Offset;
            Status = NtQueryVirtualMemory(NtCurrentProcess(), Part, MemoryBasicInformation, &Info, sizeof(Info), NULL);
            if (!NT_SUCCESS(Status))
                goto Done;
            Size = min(View->Length - Offset, Info.RegionSize);
            for (SIZE_T i = 0; i < Size; i += PAGE_SIZE)
                Protections[(Offset + i) / PAGE_SIZE] = Info.Protect;
            if (Info.Protect == PAGE_NOACCESS)
            {
                Status = NtProtectVirtualMemory(NtCurrentProcess(), &Part, &Size, PAGE_READONLY, &Old);
                if (!NT_SUCCESS(Status))
                    goto Done;
            }
            RtlCopyMemory(Snapshot + Offset, Part, Size);
            if (Info.Protect == PAGE_NOACCESS)
                NtProtectVirtualMemory(NtCurrentProcess(), &Part, &Size, PAGE_NOACCESS, &Old);
        }
    }
    Status = NtUnmapViewOfSection(NtCurrentProcess(), Base);
    if (!NT_SUCCESS(Status))
        goto Done;
    *Link = View->Next;
    Size = View->Length;
    RtlFreeHeap(RtlGetProcessHeap(), 0, View);
    if (!Discard)
    {
        SIZE_T Length = Size;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&Base, 0, &Size,
                                         MEM_RESERVE | MEM_COMMIT | MEM_DOS_LIM, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            goto Done;
        RtlCopyMemory(Base, Snapshot, Length);
        for (Offset = 0; Offset < Length; Offset += Size)
        {
            PVOID Part = Base + Offset;
            ULONG Access = Protections[Offset / PAGE_SIZE];
            Size = PAGE_SIZE;
            while (Offset + Size < Length && Access == Protections[(Offset + Size) / PAGE_SIZE])
                Size += PAGE_SIZE;
            if (Access == PAGE_WRITECOPY)
                Access = PAGE_READWRITE;
            if (Access == PAGE_EXECUTE_WRITECOPY)
                Access = PAGE_EXECUTE_READWRITE;
            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Part, &Size, Access, &Old);
            if (!NT_SUCCESS(Status))
                break;
        }
    }
Done:
    if (Snapshot)
    {
        Size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&Snapshot, &Size, MEM_RELEASE);
    }
    if (Protections)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Protections);
    return Status;
}

/* Anonymous PROT_NONE mappings reserve address space without charging every
 * page. Other NT reservations, including the brk tail, are not Linux VMAs. */
static BOOLEAN
SparseRegion(const MEMORY_BASIC_INFORMATION *Info)
{
    return Info->Type == MEM_PRIVATE && Info->State == MEM_RESERVE &&
           Info->AllocationProtect == PAGE_NOACCESS;
}

static LONG_PTR
ProtectMemory(PVOID Address, SIZE_T Length, ULONG Prot)
{
    ULONG Old;
    NTSTATUS Status;

    if (((ULONG_PTR)Address & (PAGE_SIZE - 1)) || Prot >= RTL_NUMBER_OF(Protection))
        return -22;
    if (Length > MAXULONG_PTR - (PAGE_SIZE - 1) || (ULONG_PTR)Address > MAXULONG_PTR - ROUND_TO_PAGES(Length))
        return -12;

    PVOID Start = Address;
    /* PT_GNU_RELRO may cover parts of multiple NT section views. */
    Length = ROUND_TO_PAGES(Length);
    if (Prot & 2)
    {
        LX_VIEW *View;
        for (View = Views; View; View = View->Next)
            if (View->Sealed && (PUCHAR)Address < (PUCHAR)View->Base + View->Length &&
                (PUCHAR)Address + Length > (PUCHAR)View->Base)
                return -13;
    }
    while (Length)
    {
        MEMORY_BASIC_INFORMATION Info;
        SIZE_T Size;

        Status = NtQueryVirtualMemory(NtCurrentProcess(), Address, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status) || (Info.State != MEM_COMMIT && !SparseRegion(&Info)))
            return -12;
        Size = Info.RegionSize - ((ULONG_PTR)Address - (ULONG_PTR)Info.BaseAddress);
        Size = min(Length, ROUND_TO_PAGES(Size));
        if (SparseRegion(&Info))
        {
            if (Prot)
                Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Address, 0, &Size,
                                                 MEM_COMMIT, Protection[Prot]);
        }
        else
            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Address, &Size,
                                            *PrivateAt(Address) ? PrivateProtection(Prot) : Protection[Prot], &Old);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Address = (PUCHAR)Address + Size;
        Length -= Size;
    }
    for (LX_VIEW *View = Views; View; View = View->Next)
        if (Start <= View->Base && (PUCHAR)Address >= (PUCHAR)View->Base + View->Length)
            View->Prot = Prot;
    return 0;
}

static LONG_PTR
UnmapMemory(PVOID Address, SIZE_T Length)
{
    MEMORY_BASIC_INFORMATION Info;
    SIZE_T Size;
    NTSTATUS Status;

    if (((ULONG_PTR)Address & (PAGE_SIZE - 1)) || !Length || Length > MAXULONG_PTR - (PAGE_SIZE - 1) ||
        (ULONG_PTR)Address > MAXULONG_PTR - ROUND_TO_PAGES(Length))
        return -22;

    Length = ROUND_TO_PAGES(Length);
    while (Length)
    {
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Address, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Size = min(Length, Info.RegionSize - ((ULONG_PTR)Address - (ULONG_PTR)Info.BaseAddress));
        if (Info.State != MEM_FREE)
        {
            SIZE_T ViewSize = Length;
            LX_PRIVATE **Link = PrivateAt(Address);
            if (*Link)
            {
                BOOLEAN Whole = Address == (*Link)->Base && Length >= (*Link)->Length;
                Size = (*Link)->Length;
                Status = DetachSection(Link, Whole);
                if (!NT_SUCCESS(Status))
                    return LxError(Status);
                if (Whole)
                {
                    Address = (PUCHAR)Address + Size;
                    Length -= Size;
                }
                continue;
            }
            Status = UnmapShared(Address, &ViewSize);
            if (Status == STATUS_NOT_FOUND)
            {
                if (Info.Type != MEM_PRIVATE)
                    return -95;
                Status = NtFreeVirtualMemory(NtCurrentProcess(), &Address, &Size, MEM_RELEASE);
            }
            else
                Size = ViewSize;
            if (!NT_SUCCESS(Status))
                return LxError(Status);
        }
        Address = (PUCHAR)Address + Size;
        Length -= Size;
    }
    return 0;
}

/* A private file mapping is populated independently of the open file offset. */
static NTSTATUS
ReadMapping(HANDLE File, PUCHAR Address, SIZE_T Length, LONGLONG Offset)
{
    FILE_POSITION_INFORMATION Position;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Start;
    NTSTATUS Status, Restore;

    Status = NtQueryInformationFile(File, &Io, &Position, sizeof(Position), FilePositionInformation);
    if (!NT_SUCCESS(Status))
        return Status;
    Start.QuadPart = Offset;
    while (Length)
    {
        ULONG Size = (ULONG)min(Length, MAXLONG);
        Status = NtReadFile(File, NULL, NULL, NULL, &Io, Address, Size, &Start, NULL);
        if (Status == STATUS_PENDING)
        {
            Status = NtWaitForSingleObject(File, FALSE, NULL);
            if (NT_SUCCESS(Status))
                Status = Io.Status;
        }
        if (Status == STATUS_END_OF_FILE)
            Status = STATUS_SUCCESS;
        if (!NT_SUCCESS(Status) || !Io.Information)
            break;
        Length -= Io.Information;
        Address += Io.Information;
        Start.QuadPart += Io.Information;
    }
    Restore = NtSetInformationFile(File, &Io, &Position, sizeof(Position), FilePositionInformation);
    return NT_SUCCESS(Status) ? Restore : Status;
}

static LONG_PTR
MapMemory(PVOID Address, SIZE_T Length, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Offset)
{
    HANDLE File = NULL, Writer = NULL;
    ULONGLONG Id = 0, LengthOnDisk = 0;
    PVOID Base = Address;
    SIZE_T Size;
    BOOLEAN Fixed = !!(Flags & (LX_MAP_FIXED | LX_MAP_FIXED_NOREPLACE));
    BOOLEAN Sparse = !Prot && (Flags & LX_MAP_ANONYMOUS);
    ULONG Allocation = Sparse ? MEM_RESERVE : MEM_RESERVE | MEM_COMMIT;
    ULONG Access = Sparse ? PAGE_NOACCESS : PAGE_READWRITE;
    NTSTATUS Status;
    LONG_PTR Result;

    if (!Length || (Offset & (PAGE_SIZE - 1)) || Prot >= RTL_NUMBER_OF(Protection) ||
        (Fixed && ((ULONG_PTR)Address & (PAGE_SIZE - 1))))
        return -22;
    if ((Flags & 0xf) != LX_MAP_PRIVATE && (Flags & 0xf) != LX_MAP_SHARED)
        return -95;
    if (Length > MAXULONG_PTR - (PAGE_SIZE - 1))
        return -12;
    Length = ROUND_TO_PAGES(Length);
    if (Fixed && (!Address || (ULONG_PTR)Address > MAXULONG_PTR - Length))
        return -12;

    if (!(Flags & LX_MAP_ANONYMOUS))
    {
        if (Offset > MAXLONGLONG || Length > MAXLONGLONG - Offset)
            return -75;
        Status = LxReferenceFile(Fd, &File, &Id, &LengthOnDisk, &Offset,
                                 (Flags & LX_MAP_SHARED) ? &Writer : NULL, !!(Prot & 2));
        if (!NT_SUCCESS(Status))
            goto Done;
    }

    if ((Flags & 0xf) == LX_MAP_SHARED)
    {
        Status = MapShared(&Base, Length, Prot, Fixed, File, Offset, Id, LengthOnDisk, Writer);
        if ((Flags & LX_MAP_FIXED_NOREPLACE) && Status == STATUS_CONFLICTING_ADDRESSES)
            Status = STATUS_OBJECT_NAME_COLLISION;
        goto Done;
    }
    if (Fixed && !(Flags & LX_MAP_FIXED_NOREPLACE))
    {
        LX_PRIVATE **Link = PrivateAt(Base);
        if (*Link && (*Link)->Base == Base && (*Link)->Length <= Length)
        {
            Result = UnmapMemory(Base, Length);
            if (Result)
            {
                if (File)
                    NtClose(File);
                return Result;
            }
        }
    }
    if (File && !Id)
    {
        BOOLEAN Image = !Base && !Fixed && !Offset && Prot == 1 && (Flags & LX_MAP_DENYWRITE);
        Status = PrivateSection(&Base, Length, Prot, File, Offset, Fixed, Image);
        if (NT_SUCCESS(Status))
            goto Done;
    }
    Size = Length;
    if (Fixed)
    {
        MEMORY_BASIC_INFORMATION Info;
        LX_PRIVATE **Link = PrivateAt(Base);
        if (*Link && !(Flags & LX_MAP_FIXED_NOREPLACE))
        {
            Status = DetachSection(Link, FALSE);
            if (!NT_SUCCESS(Status))
                goto Done;
        }
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Base, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status))
            goto Done;
        if (Info.State != MEM_FREE)
        {
            if (Flags & LX_MAP_FIXED_NOREPLACE)
            {
                Status = STATUS_OBJECT_NAME_COLLISION;
                goto Done;
            }
            if (Info.Type != MEM_PRIVATE)
            {
                Status = STATUS_CONFLICTING_ADDRESSES;
                goto Done;
            }
            if (Info.AllocationProtect == PAGE_NOACCESS)
            {
                /* A fixed mapping can span both untouched and committed parts
                 * of a reservation. Drop only pages that have backing. */
                SIZE_T Remaining = Length;
                PUCHAR Cursor = Base;
                for (;;)
                {
                    PVOID Part = Cursor;
                    SIZE_T Bytes = min(Info.RegionSize, Remaining);
                    if (Info.Type != MEM_PRIVATE || Info.AllocationProtect != PAGE_NOACCESS)
                    {
                        Status = STATUS_CONFLICTING_ADDRESSES;
                        goto Done;
                    }
                    if (Info.State == MEM_COMMIT)
                    {
                        Status = NtFreeVirtualMemory(NtCurrentProcess(), &Part, &Bytes, MEM_DECOMMIT);
                        if (!NT_SUCCESS(Status))
                            goto Done;
                    }
                    if (!Sparse)
                    {
                        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Part, 0, &Bytes,
                                                         MEM_COMMIT, PAGE_READWRITE);
                        if (!NT_SUCCESS(Status))
                            goto Done;
                    }
                    Remaining -= Bytes;
                    if (!Remaining)
                        goto Populate;
                    Cursor += Bytes;
                    Status = NtQueryVirtualMemory(NtCurrentProcess(), Cursor, MemoryBasicInformation,
                                                  &Info, sizeof(Info), NULL);
                    if (!NT_SUCCESS(Status))
                        goto Done;
                }
            }
            Result = ProtectMemory(Base, Length, 3);
            if (Result)
            {
                if (File)
                    NtClose(File);
                return Result;
            }
            RtlZeroMemory(Base, Length);
            if (Sparse)
                return ProtectMemory(Base, Length, 0);
            Status = STATUS_SUCCESS;
            goto Populate;
        }
        if ((ULONG_PTR)Base & (MM_ALLOCATION_GRANULARITY - 1))
            Allocation |= MEM_DOS_LIM;
    }
    else if ((ULONG_PTR)Base & (MM_ALLOCATION_GRANULARITY - 1))
        Base = NULL;

    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, Allocation, Access);
    if (!NT_SUCCESS(Status) && Address && !Fixed)
    {
        Base = NULL;
        Size = Length;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, Allocation, Access);
    }
Populate:
    if (NT_SUCCESS(Status))
    {
        if (Id && Offset < LengthOnDisk)
        {
            PVOID Source = NULL;
            SIZE_T Prefix = Offset & (MM_ALLOCATION_GRANULARITY - 1);
            SIZE_T Bytes = (SIZE_T)min(LengthOnDisk - Offset, Length), ViewSize = Prefix + Bytes;
            LARGE_INTEGER Start;
            Start.QuadPart = Offset - Prefix;
            Status = NtMapViewOfSection(
                File, NtCurrentProcess(), &Source, 0, 0, &Start, &ViewSize, ViewUnmap, 0, PAGE_READONLY);
            if (NT_SUCCESS(Status))
            {
                RtlCopyMemory(Base, (PUCHAR)Source + Prefix, Bytes);
                NtUnmapViewOfSection(NtCurrentProcess(), Source);
            }
        }
        else if (File && !Id)
            Status = ReadMapping(File, Base, Length, Offset);
        if (NT_SUCCESS(Status) && !Sparse && Protection[Prot] != PAGE_READWRITE)
        {
            ULONG Old;
            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, Protection[Prot], &Old);
        }
        if (!NT_SUCCESS(Status))
            UnmapMemory(Base, Length);
    }
Done:
    if (Writer && !NT_SUCCESS(Status))
        NtClose(Writer);
    if (File)
        NtClose(File);
    return NT_SUCCESS(Status) ? (LONG_PTR)Base : LxError(Status);
}

LONG_PTR
LxProtect(PVOID Address, SIZE_T Length, ULONG Prot)
{
    LONG_PTR Result;

    LxLockMemory();
    Result = ProtectMemory(Address, Length, Prot);
    LxUnlockMemory(FALSE);
    return Result;
}

LONG_PTR
LxUnmap(PVOID Address, SIZE_T Length)
{
    LONG_PTR Result;

    LxLockMemory();
    Result = UnmapMemory(Address, Length);
    LxUnlockMemory(FALSE);
    return Result;
}

LONG_PTR
LxBreak(ULONG_PTR End)
{
    LONG_PTR Result;

    LxLockMemory();
    Result = BreakMemory(End);
    LxUnlockMemory(FALSE);
    return Result;
}

LONG_PTR
LxMap(PVOID Address, SIZE_T Length, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Offset)
{
    LONG_PTR Result;

    LxLockMemory();
    Result = MapMemory(Address, Length, Prot, Flags, Fd, Offset);
    if (LockFuture && (ULONG_PTR)Result < (ULONG_PTR)-4095)
    {
        PVOID Base = (PVOID)Result;
        NtLockVirtualMemory(NtCurrentProcess(), &Base, &Length, MAP_PROCESS);
    }
    LxUnlockMemory(FALSE);
    return Result;
}

/* Retain the backing object even when userspace has already closed its fd.
 * Map the replacement before retiring a movable view. In particular, do
 * not copy pages: other processes can be writing them during the move. */
static LONG_PTR
RemapShared(LX_VIEW *View, SIZE_T New, ULONG Flags, PVOID Target)
{
    PVOID Base = View->Base;
    SIZE_T Old = View->Length;
    ULONGLONG Offset = View->Key.Offset;
    ULONGLONG Id = View->Key.Type == LxAnonymousKey ? View->Key.Object : 0;
    ULONG Prot = View->Prot, Access = Protection[Prot];
    LONG_PTR Result;
    NTSTATUS Status;
    HANDLE Writer = NULL;

    if (!View->Backing)
        return -95;
    if (!(Flags & 2) && New == Old)
        return (LONG_PTR)Base;
    if (New > MAXLONGLONG - Offset)
        return -22;
    if (Flags & 2)
    {
        if (!Target || ((ULONG_PTR)Target & (MM_ALLOCATION_GRANULARITY - 1)) !=
                       (Offset & (MM_ALLOCATION_GRANULARITY - 1)))
            return -22;
        Result = UnmapMemory(Target, New);
        if (Result)
            return Result;
    }
    else if (!(Flags & 1) || New < Old)
    {
        /* NT cannot resize a view in place. Reuse the original section
         * offset and restore the original mapping if the tail is occupied. */
        LARGE_INTEGER Start;
        SIZE_T Prefix = Offset & (MM_ALLOCATION_GRANULARITY - 1);
        SIZE_T Bytes = New + Prefix;
        PVOID Address = (PUCHAR)Base - Prefix;
        HANDLE Section = View->Backing;
        ULONG Previous;

        Start.QuadPart = Offset - Prefix;
        if (!Id)
        {
            Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, NULL, Access, SEC_COMMIT, View->Backing);
            if (!NT_SUCCESS(Status))
                return LxError(Status);
        }
        Status = NtUnmapViewOfSection(NtCurrentProcess(), Base);
        if (NT_SUCCESS(Status))
        {
            Status = NtMapViewOfSection(Section, NtCurrentProcess(), &Address, 0, 0, &Start, &Bytes,
                                        ViewShare, 0, Access);
            if (!NT_SUCCESS(Status))
            {
                Address = (PUCHAR)Base - Prefix;
                Bytes = Old + Prefix;
                Status = NtMapViewOfSection(Section, NtCurrentProcess(), &Address, 0, 0, &Start, &Bytes,
                                            ViewShare, 0, Access);
                Result = -12;
            }
            else
            {
                RtlAcquireSRWLockExclusive(&ViewLock);
                View->Length = New;
                RtlReleaseSRWLockExclusive(&ViewLock);
                Result = (LONG_PTR)Base;
            }
            if (NT_SUCCESS(Status) && Prefix)
                Status = NtProtectVirtualMemory(NtCurrentProcess(), &Address, &Prefix, PAGE_NOACCESS, &Previous);
        }
        if (!Id)
            NtClose(Section);
        return NT_SUCCESS(Status) ? Result : LxError(Status);
    }
    else
        Target = NULL;
    if (View->Writer)
    {
        Status = NtDuplicateObject(NtCurrentProcess(), View->Writer, NtCurrentProcess(), &Writer,
                                   0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
    }
    Status = MapShared(&Target, New, Prot, !!(Flags & 2), View->Backing, Offset, Id, MAXLONGLONG, Writer);
    if (!NT_SUCCESS(Status))
    {
        if (Writer)
            NtClose(Writer);
        return LxError(Status);
    }
    Status = UnmapShared(Base, &Old);
    if (!NT_SUCCESS(Status))
        UnmapShared(Target, &New);
    return NT_SUCCESS(Status) ? (LONG_PTR)Target : LxError(Status);
}

static LONG_PTR
Remap(PUCHAR Base, SIZE_T Old, SIZE_T New, ULONG Flags, PUCHAR Target)
{
    MEMORY_BASIC_INFORMATION Info;
    SIZE_T Copy, Size;
    ULONG Access, Previous;
    LONG_PTR Result;
    NTSTATUS Status;
    PVOID End;

    if (!Old || !New || (Flags & ~3) || (Flags == 2) || ((ULONG_PTR)Base & (PAGE_SIZE - 1)) ||
        Old > MAXULONG_PTR - PAGE_SIZE || New > MAXULONG_PTR - PAGE_SIZE)
        return -22;
    Old = ROUND_TO_PAGES(Old);
    New = ROUND_TO_PAGES(New);
    if ((ULONG_PTR)Base > MAXULONG_PTR - Old)
        return -22;
    if ((Flags & 2) && (((ULONG_PTR)Target & (PAGE_SIZE - 1)) || (ULONG_PTR)Target > MAXULONG_PTR - New ||
                        (Base < Target + New && Target < Base + Old)))
        return -22;
    /* A pagefile section can be reported as MEM_PRIVATE by NT. */
    for (LX_VIEW *View = Views; View; View = View->Next)
    {
        if ((ULONG_PTR)Base - (ULONG_PTR)View->Base >= View->Length)
            continue;
        if (View->Base != Base || View->Length != Old)
            return -14;
        return RemapShared(View, New, Flags, Target);
    }
    Copy = min(Old, New);
    if (!NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), Base, MemoryBasicInformation, &Info, sizeof(Info), NULL)) ||
        Info.State != MEM_COMMIT || Old > Info.RegionSize)
        return -14;
    if (Info.Type != MEM_PRIVATE && !*PrivateAt(Base))
        return -95;
    Access = Info.Protect;
    if (Access == PAGE_WRITECOPY)
        Access = PAGE_READWRITE;
    if (Access == PAGE_EXECUTE_WRITECOPY)
        Access = PAGE_EXECUTE_READWRITE;
    if (!(Flags & 2))
    {
        if (New <= Old)
        {
            Result = Old == New ? 0 : UnmapMemory(Base + New, Old - New);
            return Result ? Result : (LONG_PTR)Base;
        }
        End = Base + Old;
        Size = New - Old;
        if (!((ULONG_PTR)End & (MM_ALLOCATION_GRANULARITY - 1)) &&
            NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &End, 0, &Size,
                                               MEM_RESERVE | MEM_COMMIT, Access)))
            return (LONG_PTR)Base;
        if (!(Flags & 1))
            return -12;
        Target = NULL;
    }
    if (!LxAccessible(Base, Copy, FALSE))
        return -14;
    Result = MapMemory(Target, New, 3, LX_MAP_ANONYMOUS | LX_MAP_PRIVATE | ((Flags & 2) ? LX_MAP_FIXED : 0), -1, 0);
    if ((ULONG_PTR)Result >= (ULONG_PTR)-4095)
        return Result;
    Target = (PUCHAR)Result;
    RtlCopyMemory(Target, Base, Copy);
    Size = New;
    Status = NtProtectVirtualMemory(NtCurrentProcess(), (PVOID *)&Target, &Size, Access, &Previous);
    Result = NT_SUCCESS(Status) ? UnmapMemory(Base, Old) : LxError(Status);
    if (Result)
        UnmapMemory(Target, New);
    return Result ? Result : (LONG_PTR)Target;
}

static LONG
LockRange(PVOID Base, SIZE_T Length, BOOLEAN Lock)
{
    NTSTATUS Status;
    if (!Length)
        return 0;
    Status = Lock ? NtLockVirtualMemory(NtCurrentProcess(), &Base, &Length, MAP_PROCESS) :
                    NtUnlockVirtualMemory(NtCurrentProcess(), &Base, &Length, MAP_PROCESS);
    return !Lock && Status == STATUS_NOT_LOCKED ? 0 : LxError(Status);
}

static LONG
LockAll(ULONG Flags)
{
    MEMORY_BASIC_INFORMATION Info;
    ULONG_PTR Base = 0;
    LONG Result;
    if (Flags & ~7 || (Flags && !(Flags & 3)))
        return -22;
    LockFuture = !!(Flags & 2);
    if (Flags && !(Flags & 1))
        return 0;
    while (NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)Base, MemoryBasicInformation, &Info,
                                           sizeof(Info), NULL)))
    {
        if (Info.State == MEM_COMMIT && !(Info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        {
            Result = LockRange(Info.BaseAddress, Info.RegionSize, !!Flags);
            if (Result && Flags)
                return Result;
        }
        if ((ULONG_PTR)Info.BaseAddress + Info.RegionSize <= Base)
            break;
        Base = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
    }
    return 0;
}

static LONG
Advise(PUCHAR Base, SIZE_T Length, ULONG Advice, PUCHAR Vector)
{
    MEMORY_BASIC_INFORMATION Info;
    SIZE_T Size;
    NTSTATUS Status;
    if (((ULONG_PTR)Base & (PAGE_SIZE - 1)) || Length > MAXULONG_PTR - PAGE_SIZE)
        return -22;
    Length = ROUND_TO_PAGES(Length);
    if ((ULONG_PTR)Base > MAXULONG_PTR - Length)
        return -12;
    if (!Vector && Advice > 4 && Advice != 8)
        return -22;
    if (Vector && !LxAccessible(Vector, Length / PAGE_SIZE, TRUE))
        return -14;
    while (Length)
    {
        PVOID Part = Base;
        Status = NtQueryVirtualMemory(NtCurrentProcess(), Base, MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status) || (Info.State != MEM_COMMIT && !SparseRegion(&Info)))
            return -12;
        Size = min(Length, Info.RegionSize);
        if (SparseRegion(&Info))
        {
            if (Vector)
            {
                RtlZeroMemory(Vector, Size / PAGE_SIZE);
                Vector += Size / PAGE_SIZE;
            }
        }
        else if (Vector)
        {
            struct { PVOID Address; ULONG_PTR Flags; } Page;
            for (SIZE_T i = 0; i < Size; i += PAGE_SIZE)
            {
                Page.Address = Base + i;
                Status = NtQueryVirtualMemory(NtCurrentProcess(), NULL, MemoryWorkingSetExList, &Page, sizeof(Page), NULL);
                if (!NT_SUCCESS(Status))
                    return -38;
                *Vector++ = Page.Flags & 1;
            }
        }
        else if (Advice == 8 && Info.Type != MEM_PRIVATE)
            return -22;
        else if ((Advice == 4 || Advice == 8) && Info.Type == MEM_PRIVATE)
        {
            /* MADV_FREE permits immediate reclamation. Recommit demand-zero
             * pages with their original access, including PROT_NONE. */
            Status = NtFreeVirtualMemory(NtCurrentProcess(), &Part, &Size, MEM_DECOMMIT);
            if (NT_SUCCESS(Status))
                Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Part, 0, &Size, MEM_COMMIT, Info.Protect);
            if (!NT_SUCCESS(Status))
                return LxError(Status);
        }
        Length -= Size;
        Base += Size;
    }
    return 0;
}

LONG_PTR
LxMemoryCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E)
{
    LONG_PTR Result;

    LxLockMemory();
    switch (Number)
    {
        case LX_NR(163, 25, 216, 1156):
            Result = Remap((PUCHAR)A, B, C, D, (PUCHAR)E);
            break;
        case LX_NR(219, 28, 233, 1209):
            Result = Advise((PUCHAR)A, B, C, NULL);
            break;
        case LX_NR(218, 27, 232, 1208):
            Result = C || !B ? Advise((PUCHAR)A, B, 0, (PUCHAR)C) : -14;
            break;
        case LX_NR(150, 149, 228, 1153):
        case LX_NR(151, 150, 229, 1158):
            Result = LockRange((PVOID)A, B, Number == LX_NR(150, 149, 228, 1153));
            break;
        case LX_NR(152, 151, 230, 1154):
            Result = A ? LockAll(A) : -22;
            break;
        case LX_NR(153, 152, 231, 1159):
            Result = LockAll(0);
            break;
        default:
            Result = -38;
    }
    LxUnlockMemory(FALSE);
    return Result;
}
