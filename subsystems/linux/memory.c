/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux memory management on NT address spaces
 */

#define _NTSYSTEM_
#include "lx.h"
#include "futex.h"

#define LX_MAP_SHARED 1
#define LX_MAP_PRIVATE 2
#define LX_MAP_FIXED 0x10
#define LX_MAP_ANONYMOUS 0x20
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
    HANDLE Writer;
    BOOLEAN Sealed;
} LX_VIEW;

static LX_VIEW *Views;
static RTL_SRWLOCK ViewLock, MemoryLock;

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
    View->Sealed = Id && !Writer;
    RtlAcquireSRWLockExclusive(&ViewLock);
    View->Next = Views;
    Views = View;
    RtlReleaseSRWLockExclusive(&ViewLock);
    return STATUS_SUCCESS;

Failure:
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

static LONG_PTR
ProtectMemory(PVOID Address, SIZE_T Length, ULONG Prot)
{
    ULONG Old;
    NTSTATUS Status;

    if (((ULONG_PTR)Address & (PAGE_SIZE - 1)) || Prot >= RTL_NUMBER_OF(Protection))
        return -22;
    if (Length > MAXULONG_PTR - (PAGE_SIZE - 1) || (ULONG_PTR)Address > MAXULONG_PTR - ROUND_TO_PAGES(Length))
        return -12;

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
        if (!NT_SUCCESS(Status) || Info.State != MEM_COMMIT)
            return -12;
        Size = Info.RegionSize - ((ULONG_PTR)Address - (ULONG_PTR)Info.BaseAddress);
        Size = min(Length, ROUND_TO_PAGES(Size));
        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Address, &Size, Protection[Prot], &Old);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Address = (PUCHAR)Address + Size;
        Length -= Size;
    }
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
        Status = LxReferenceFile(Fd, &File, &Id, &LengthOnDisk, (Flags & LX_MAP_SHARED) ? &Writer : NULL, !!(Prot & 2));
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
    Size = Length;
    if (Fixed)
    {
        MEMORY_BASIC_INFORMATION Info;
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
            if (Info.Type != MEM_PRIVATE || Length > Info.RegionSize)
            {
                Status = STATUS_CONFLICTING_ADDRESSES;
                goto Done;
            }
            Result = ProtectMemory(Base, Length, 3);
            if (Result)
            {
                if (File)
                    NtClose(File);
                return Result;
            }
            RtlZeroMemory(Base, Length);
            Status = STATUS_SUCCESS;
            goto Populate;
        }
        if ((ULONG_PTR)Base & (MM_ALLOCATION_GRANULARITY - 1))
        {
            Status = STATUS_CONFLICTING_ADDRESSES;
            goto Done;
        }
    }
    else if ((ULONG_PTR)Base & (MM_ALLOCATION_GRANULARITY - 1))
        Base = NULL;

    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status) && Address && !Fixed)
    {
        Base = NULL;
        Size = Length;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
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
        if (NT_SUCCESS(Status) && Protection[Prot] != PAGE_READWRITE)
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
    LxUnlockMemory(FALSE);
    return Result;
}
