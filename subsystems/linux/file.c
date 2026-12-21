/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux file descriptions and native I/O
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "tmpfs.h"
#include "input.h"
#include "drm.h"
#include "surface.h"
#include <ndk/kefuncs.h>
#include <ndk/cmfuncs.h>
#include <reactos/unix.h>
#include <reactos/libs/ntcon.h>
#include <wincon.h>
#include <winreg.h>
#include <winioctl.h>
#include <reactos/drivers/ksecdd/ksecioctl.h>
#undef IOCTL_SERIAL_LSRMST_INSERT
#undef SERIAL_LSRMST_ESCAPE
#undef SERIAL_LSRMST_LSR_DATA
#undef SERIAL_LSRMST_LSR_NODATA
#undef SERIAL_LSRMST_MST
#include <ntddser.h>
#include <reactos/drivers/blue/ntddblue.h>
#include <reactos/drivers/blue/ntconio.h>

#define FILE_PIPE_CONNECTED_STATE 3
#define LX_PATH_MAX 4096
#define LX_ENTRY_SIZE (FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName) + LX_PATH_MAX * sizeof(WCHAR))
#define LX_MAX_RW_COUNT 0x7ffff000
#define LX_SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define LX_LOCK(Lock) RtlEnterCriticalSection(&(Lock))
#define LX_UNLOCK(Lock) RtlLeaveCriticalSection(&(Lock))

/* FileIdFullDirectoryInformation extends the common directory record
 * after FileNameLength. Older filesystems only supply the common fields. */
struct _LX_DIRECTORY_ENTRY
{
    ULONG NextEntryOffset, FileIndex;
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    LARGE_INTEGER EndOfFile, AllocationSize;
    ULONG FileAttributes, FileNameLength, EaSize;
    LARGE_INTEGER FileId;
    WCHAR FileName[1];
};

C_ASSERT(FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName) == 80);

typedef struct
{
    LX_FILE *File;
    BOOLEAN CloseOnExec;
} LX_FD;

static RTL_CRITICAL_SECTION TableLock;
static RTL_CRITICAL_SECTION InputLock;
static LX_FD *Table;
static ULONG Capacity;
ULONG
LxDescriptorCount(VOID)
{
    return Capacity;
}

/* A volatile per-logon key keeps metadata available between Linux process
 * lifetimes, including on volumes without persistent extended attributes. */
static HANDLE ModeKey;

static VOID
OpenModeKey(VOID)
{
    OBJECT_ATTRIBUTES Attributes;
    HANDLE User;
    WCHAR Buffer[48];
    UNICODE_STRING Name;

    if (!NT_SUCCESS(RtlOpenCurrentUser(KEY_CREATE_SUB_KEY, &User)))
        return;
    _snwprintf(Buffer, RTL_NUMBER_OF(Buffer), L"LxFileModes-%08lx%08lx", LxLogon.HighPart, LxLogon.LowPart);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_INHERIT | OBJ_CASE_INSENSITIVE, User, NULL);
    NtCreateKey(&ModeKey, KEY_QUERY_VALUE | KEY_SET_VALUE, &Attributes, 0, NULL, REG_OPTION_VOLATILE, NULL);
    NtClose(User);
}

static VOID
ModeName(LX_FILE_KEY *Key, PUNICODE_STRING Name, PWSTR Buffer)
{
    _snwprintf(Buffer, 32, L"%08lx-%08lx%08lx", Key->Volume, (ULONG)(Key->Inode >> 32), (ULONG)Key->Inode);
    RtlInitUnicodeString(Name, Buffer);
}

static ULONG CreationMask = 0022;
static BOOLEAN InMounts, UseDrivePath;
static ULONGLONG TmpDirectory;
static UNICODE_STRING UnixRoot;
static VOID CloseDescriptor(LX_FILE *File);
static NTSTATUS QueryPosition(LX_FILE *File, ULONG Whence, PLARGE_INTEGER Offset);
static HANDLE ConsoleInput, ConsoleOutput, KeyThread;
static LX_TERMIOS Termios = {0x500, 5, 0xbf, 0x8a3b, 0, {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22}, 38400, 38400};
static LX_WINSIZE Window = {25, 80};

static PVOID
Allocate(SIZE_T Size)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
}

static VOID
Free(PVOID Buffer)
{
    if (Buffer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
}

/* Keep faults in user buffers out of critical sections and cleanup paths. */
BOOLEAN
FileCopyIn(PVOID Destination, const VOID *Source, SIZE_T Size)
{
    /* The native copy probes the requested bytes without walking the rest of the VAD. */
    return NT_SUCCESS(NtReadVirtualMemory(NtCurrentProcess(), (PVOID)Source, Destination, Size, NULL));
}

LONG
FileCopyOut(PVOID Destination, const VOID *Source, SIZE_T Size)
{
    /* Check cross-page outputs before writing any part of the result. */
    if (Size > PAGE_SIZE - ((ULONG_PTR)Destination & (PAGE_SIZE - 1)) && !LxAccessible(Destination, Size, TRUE))
        return -14;
    return NT_SUCCESS(NtWriteVirtualMemory(NtCurrentProcess(), Destination, (PVOID)Source, Size, NULL)) ? 0 : -14;
}

static LONG_PTR
Error(NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_END_OF_FILE:
            return 0;
        case STATUS_PIPE_EMPTY:
            return -11;
        case STATUS_PIPE_BROKEN:
        case STATUS_PIPE_DISCONNECTED:
        case STATUS_PIPE_CLOSING:
            return -32;
        case STATUS_REPARSE_POINT_NOT_RESOLVED:
            return -40;
        case STATUS_NOT_A_DIRECTORY:
            return -20;
        case STATUS_FILE_IS_A_DIRECTORY:
            return -21;
        case STATUS_DIRECTORY_NOT_EMPTY:
            return -39;
        case STATUS_OBJECT_NAME_COLLISION:
            return -17;
        case STATUS_NAME_TOO_LONG:
            return -36;
        case STATUS_NOT_SAME_DEVICE:
            return -18;
        case STATUS_MEDIA_WRITE_PROTECTED:
            return -30;
        case STATUS_DELETE_PENDING:
            return -2;
        default:
            return NT_SUCCESS(Status) ? 0 : LxError(Status);
    }
}

static NTSTATUS
Finish(HANDLE Handle, NTSTATUS Status, PIO_STATUS_BLOCK Io)
{
    if (Status == STATUS_PENDING)
    {
        Status = NtWaitForSingleObject(Handle, FALSE, NULL);
        if (NT_SUCCESS(Status))
            Status = Io->Status;
    }
    return Status;
}

static NTSTATUS
Duplicate(HANDLE Source, PHANDLE Destination)
{
    return NtDuplicateObject(
        NtCurrentProcess(), Source, NtCurrentProcess(), Destination, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
}

LX_FILE *
LxNewFile(HANDLE Handle, ULONG Flags, LX_TYPE Type, PWSTR Path)
{
    LX_FILE *File = Allocate(sizeof(*File));

    if (!File)
        return NULL;
    if (!NT_SUCCESS(RtlInitializeCriticalSection(&File->Lock)))
    {
        Free(File);
        return NULL;
    }
    {
        LUID Id;
        NtAllocateLocallyUniqueId(&Id);
        File->Id = ((ULONGLONG)(ULONG)Id.HighPart << 32) | Id.LowPart;
    }
    File->References = 1;
    File->Handle = Handle;
    File->Flags = Flags & ~(LX_O_CREAT | LX_O_EXCL | LX_O_TRUNC | LX_O_CLOEXEC);
    File->Type = Type;
    File->Path = Path;
    return File;
}

VOID
LxRelease(LX_FILE *File)
{
    if (File && !InterlockedDecrement(&File->References))
    {
        if (File->Type == LxInotify && File->Socket && File->Shared)
            LxInotifyClose(File);
        if ((File->Type == LxRegular || File->Type == LxDirectory) && !(File->Flags & LX_O_PATH))
            LxFileEvent(File->Path, File->Flags & LX_O_ACCMODE ? LX_IN_CLOSE_WR : LX_IN_CLOSE_RD,
                        File->Type == LxDirectory, NULL);
        if (File->Type == LxTerminal && File->Socket && File->Shared)
            LxVtClose(File);
        if (File->Type == LxSocket)
            LxCloseSocket(File);
        if (File->Type == LxSurface)
            LxSurfaceClose(File);
        if (File->Type == LxDrmCard && File->State)
            LxDrmClose(File);
        if (File->Type == LxEvdev && File->State)
            LxInputClose(File);
        if (LX_PTY(File) && File->Handle)
            LxPtyClose(File);
        if (LX_TMP_FILE(File))
            LxTmpClose(File);
        if (File->Inode)
            NtUnmapViewOfSection(NtCurrentProcess(), File->Inode);
        if (File->Backing)
            NtClose(File->Backing);
        if (File->State)
            NtUnmapViewOfSection(NtCurrentProcess(), File->State);
        if (File->Shared && File->Type == LxEpoll)
            LxCloseEpoll(File);
        if (File->Shared)
        {
            NtClose(File->Shared);
            if ((File->Type == LxRegular || File->Type == LxDirectory || File->Type == LxMemfd) &&
                (LxSessionFiles->Locks || LxSessionFiles->Records))
                LxNotify();
        }
        if (File->Handle)
            NtClose(File->Handle);
        RtlDeleteCriticalSection(&File->Lock);
        Free(File->Path);
        Free(File->Entry);
        Free(File);
    }
}

LX_FILE *
LxLookup(ULONG Fd)
{
    LX_FILE *File;

    LX_LOCK(TableLock);
    File = Fd < Capacity ? Table[Fd].File : NULL;
    if (File)
        InterlockedIncrement(&File->References);
    LX_UNLOCK(TableLock);
    return File;
}

NTSTATUS
LxReferenceFile(
    LONG Fd,
    PHANDLE Handle,
    PULONGLONG Id,
    PULONGLONG Length,
    PULONGLONG Offset,
    PHANDLE Writer,
    BOOLEAN Writable)
{
    LX_FILE *File = LxLookup(Fd);
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    if (File && File->Type == LxDrmCard)
    {
        LX_FILE *Buffer = Writer && File->State ? LxDrmMap(File, *Offset) : NULL;
        LxRelease(File);
        if (!Buffer)
            return STATUS_INVALID_PARAMETER;
        File = Buffer;
        *Offset = 0;
    }
    if (File)
    {
        if (File->Type == LxSurface)
            Status = Writer && !*Offset ? LxSurfaceMap(File, Handle, Id, Length) : STATUS_INVALID_PARAMETER;
        else if (File->Type == LxMemfd)
        {
            LxIpcLock();
            *Id = LX_TMP_FILE(File) ? LX_FILE_NODE(File)->Id : LX_MEM_ID(File);
            *Length = LX_FILE_SIZE(File);
            Status = (File->Flags & LX_O_PATH) || (File->Flags & LX_O_ACCMODE) == LX_O_WRONLY
                     ? STATUS_ACCESS_DENIED : LxMemMapping(File, Writer, Writable);
            if (NT_SUCCESS(Status))
                Status = NtDuplicateObject(
                    NtCurrentProcess(), File->Handle, NtCurrentProcess(), Handle, 0, 0, DUPLICATE_SAME_ACCESS);
            LxIpcUnlock();
        }
        else if (File->Type == LxRegular && !(File->Flags & LX_O_PATH))
            Status = NtDuplicateObject(
                NtCurrentProcess(), File->Handle, NtCurrentProcess(), Handle, 0, 0, DUPLICATE_SAME_ACCESS);
        else
            Status = STATUS_INVALID_DEVICE_REQUEST;
        LxRelease(File);
    }
    return Status;
}

/* Consume one reference, including on failure. */
LONG
LxInstall(LX_FILE *File, ULONG Fd, BOOLEAN Exact, BOOLEAN CloseOnExec)
{
    LX_FD *Slots;
    LX_FILE *Previous = NULL;
    const ULONG Limit = min(MAXLONG, MAXULONG_PTR / sizeof(*Slots));
    ULONG Count;
    LONG Result = -24;

    LX_LOCK(TableLock);
    if (!Exact)
        while (Fd < Capacity && Table[Fd].File)
            ++Fd;
    if (Fd >= LxFileLimit())
        goto Done;
    if (Fd >= Capacity)
    {
        if (Fd >= Limit)
            goto Done;
        Count = Capacity ? Capacity : 16;
        if (Count <= Limit / 2)
            Count *= 2;
        Count = max(Count, Fd + 1);
        Slots = Allocate((SIZE_T)Count * sizeof(*Slots));
        if (!Slots)
            goto Done;
        if (Capacity)
            RtlCopyMemory(Slots, Table, Capacity * sizeof(*Slots));
        Free(Table);
        Table = Slots;
        Capacity = Count;
    }
    Previous = Table[Fd].File;
    Table[Fd].File = File;
    Table[Fd].CloseOnExec = CloseOnExec;
    Result = Fd;
Done:
    LX_UNLOCK(TableLock);
    if (Result < 0)
        LxRelease(File);
    else
        CloseDescriptor(Previous);
    return Result;
}

LONG
LxClose(ULONG Fd)
{
    LX_FILE *File = NULL;

    LX_LOCK(TableLock);
    if (Fd < Capacity)
    {
        File = Table[Fd].File;
        Table[Fd].File = NULL;
    }
    LX_UNLOCK(TableLock);
    CloseDescriptor(File);
    return File ? 0 : -9;
}

static LONG
Dup(ULONG Fd, LONG NewFd, BOOLEAN Exact, ULONG Flags)
{
    LX_FILE *File;

    if (NewFd < 0)
        return Exact ? -9 : -22;
    if (Flags & ~LX_O_CLOEXEC)
        return -22;
    File = LxLookup(Fd);
    if (!File)
        return -9;
    if (Exact && Fd == NewFd)
    {
        LxRelease(File);
        return Fd;
    }
    return LxInstall(File, NewFd, Exact, !!Flags);
}

static DEVICE_TYPE
DeviceType(HANDLE Handle)
{
    FILE_FS_DEVICE_INFORMATION Info;
    IO_STATUS_BLOCK Io;

    if (Handle && NT_SUCCESS(NtQueryVolumeInformationFile(Handle, &Io, &Info, sizeof(Info), FileFsDeviceInformation)))
        return Info.DeviceType;
    return 0;
}

/* Exec transports descriptor numbers and duplicate relationships in an
 * unnamed section. Only the suspended child receives handles to its files. */
typedef struct
{
    ULONG Fd, First, Flags;
    LX_TYPE Type;
    HANDLE Handle, Shared, Backing;
    ULONGLONG Id;
    ULONG Socket;
    ULONGLONG Position;
    ULONG PathBytes, EntryBytes;
} LX_SAVED_FILE;

typedef struct
{
    ULONG Count, Mask;
    BOOLEAN InMounts, UseDrivePath;
    ULONGLONG TmpDirectory;
    HANDLE Input, Output;
    LX_TERMIOS Settings;
    LX_WINSIZE Size;
    LX_SAVED_FILE Files[ANYSIZE_ARRAY];
} LX_SAVED_TABLE;

static NTSTATUS
PassHandle(HANDLE Process, HANDLE Source, PHANDLE Destination)
{
    if (!Source)
    {
        *Destination = NULL;
        return STATUS_SUCCESS;
    }
    return NtDuplicateObject(NtCurrentProcess(), Source, Process, Destination, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
}

static NTSTATUS
SetRuntimeHandle(HANDLE Process, HANDLE Section)
{
    PROCESS_BASIC_INFORMATION Basic;
    PRTL_USER_PROCESS_PARAMETERS Params;
    UNICODE_STRING Runtime;
    NTSTATUS Status;
    HANDLE Remote;

    Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtReadVirtualMemory(Process, &Basic.PebBaseAddress->ProcessParameters, &Params, sizeof(Params), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtReadVirtualMemory(Process, &Params->RuntimeData, &Runtime, sizeof(Runtime), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Runtime.Length < sizeof(HANDLE) + sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;

    /* RtlCreateUserProcess stores self-relative string offsets until startup. */
    Status = NtDuplicateObject(NtCurrentProcess(), Section, Process, &Remote, SECTION_MAP_READ | SECTION_QUERY, 0, 0);
    if (!NT_SUCCESS(Status))
        return Status;
    return NtWriteVirtualMemory(Process, (PUCHAR)Params + (ULONG_PTR)Runtime.Buffer, &Remote, sizeof(Remote), NULL);
}

static BOOLEAN
IsTerminal(HANDLE Handle)
{
    DEVICE_TYPE Type = DeviceType(Handle);
    return Type == FILE_DEVICE_SCREEN || Type == FILE_DEVICE_KEYBOARD || Type == FILE_DEVICE_SERIAL_PORT;
}

NTSTATUS
LxExportFiles(PRTL_USER_PROCESS_INFORMATION Child)
{
    HANDLE Process = Child->ProcessHandle, Section;
    LX_SAVED_TABLE *Saved = NULL;
    LX_SAVED_FILE *Item;
    LX_FILE *File;
    LARGE_INTEGER Length;
    SIZE_T Size = 0;
    ULONG Fd, Count = 0;
    PUCHAR Data;
    NTSTATUS Status;

    LxIpcLock();
    LX_LOCK(TableLock);
    Length.QuadPart = FIELD_OFFSET(LX_SAVED_TABLE, Files);
    for (Fd = Capacity; Fd--;)
    {
        File = Table[Fd].File;
        if (!File || Table[Fd].CloseOnExec)
            continue;
        Status = LxEnsureMemfd(File);
        if (!NT_SUCCESS(Status))
        {
            LxIpcUnlock();
            goto Done;
        }
        ++Count;
        File->First = Fd;
        Length.QuadPart += sizeof(LX_SAVED_FILE);
        if (File->Path)
            Length.QuadPart += (wcslen(File->Path) + 1) * sizeof(WCHAR);
        if (File->Type == LxDirectory)
            Length.QuadPart += LX_ENTRY_SIZE;
    }
    LxIpcUnlock();
    Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, &Length, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(Status))
        goto Done;
    Status = NtMapViewOfSection(
        Section, NtCurrentProcess(), (PVOID *)&Saved, 0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        goto CloseSection;
    Saved->Count = Count;
    Saved->Mask = CreationMask;
    Saved->InMounts = InMounts;
    Saved->TmpDirectory = TmpDirectory;
    Saved->UseDrivePath = UseDrivePath;
    Saved->Settings = Termios;
    Saved->Size = Window;
    if (ConsoleInput)
        Status = PassHandle(Process, ConsoleInput, &Saved->Input);
    if (NT_SUCCESS(Status) && ConsoleOutput)
        Status = PassHandle(Process, ConsoleOutput, &Saved->Output);
    if (!NT_SUCCESS(Status))
        goto Unmap;

    Item = Saved->Files;
    Data = (PUCHAR)&Item[Count];
    for (Fd = 0; Fd < Capacity; ++Fd)
    {
        File = Table[Fd].File;
        if (!File || Table[Fd].CloseOnExec)
            continue;
        Item->Fd = Fd;
        Item->First = File->First;
        if (Fd == File->First)
        {
            Status = PassHandle(Process, File->Handle, &Item->Handle);
            if (!NT_SUCCESS(Status))
                goto Unmap;
            Status = PassHandle(Process, File->Shared, &Item->Shared);
            if (!NT_SUCCESS(Status))
                goto Unmap;
            Status = PassHandle(Process, File->Backing, &Item->Backing);
            if (!NT_SUCCESS(Status))
                goto Unmap;
            Item->Id = File->Id;
            Item->Socket = File->Socket;
            Item->Flags = File->Flags;
            Item->Type = File->Type;
            Item->Position = File->Position;
            if (File->Path)
            {
                Item->PathBytes = (wcslen(File->Path) + 1) * sizeof(WCHAR);
                RtlCopyMemory(Data, File->Path, Item->PathBytes);
                Data += Item->PathBytes;
            }
            if (File->Type == LxDirectory)
            {
                LX_LOCK(File->Lock);
                Item->Position = File->Position;
                if (File->Pending)
                {
                    Item->EntryBytes = FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName) + File->Entry->FileNameLength;
                    RtlCopyMemory(Data, File->Entry, Item->EntryBytes);
                    Data += Item->EntryBytes;
                }
                LX_UNLOCK(File->Lock);
            }
        }
        ++Item;
    }
    Status = SetRuntimeHandle(Process, Section);
Unmap:
    NtUnmapViewOfSection(NtCurrentProcess(), Saved);
CloseSection:
    NtClose(Section);
Done:
    LX_UNLOCK(TableLock);
    return Status;
}

static NTSTATUS
ImportTable(LX_SAVED_TABLE *Saved, SIZE_T Size)
{
    LX_SAVED_FILE *Item;
    LX_FILE *File;
    ULONG Index;
    PUCHAR Data, End = (PUCHAR)Saved + Size;
    PWSTR Path;
    PRTL_USER_PROCESS_PARAMETERS Params = NtCurrentPeb()->ProcessParameters;

    if (Size < FIELD_OFFSET(LX_SAVED_TABLE, Files) ||
        Saved->Count > (Size - FIELD_OFFSET(LX_SAVED_TABLE, Files)) / sizeof(*Item))
        return STATUS_INVALID_PARAMETER;
    CreationMask = Saved->Mask;
    InMounts = Saved->InMounts;
    TmpDirectory = Saved->TmpDirectory;
    UseDrivePath = Saved->UseDrivePath;
    Termios = Saved->Settings;
    Window = Saved->Size;
    ConsoleInput = Saved->Input;
    ConsoleOutput = Saved->Output;
    if (ConsoleInput || ConsoleOutput)
    {
        Params->StandardInput = ConsoleInput;
        Params->StandardOutput = ConsoleOutput;
        if (!LxHostedInput())
            NtConOpen();
    }

    Data = (PUCHAR)&Saved->Files[Saved->Count];
    for (Index = 0; Index < Saved->Count; ++Index)
    {
        Item = &Saved->Files[Index];
        if (Item->First == Item->Fd)
        {
            Path = NULL;
            if (Item->PathBytes)
            {
                if (Item->PathBytes > End - Data || (Item->PathBytes & 1) ||
                    ((PWSTR)Data)[Item->PathBytes / sizeof(WCHAR) - 1])
                    return STATUS_INVALID_PARAMETER;
                Path = Allocate(Item->PathBytes);
                if (!Path)
                    return STATUS_NO_MEMORY;
                RtlCopyMemory(Path, Data, Item->PathBytes);
                Data += Item->PathBytes;
            }
            File = LxNewFile(Item->Handle, Item->Flags, Item->Type, Path);
            if (!File)
            {
                Free(Path);
                return STATUS_NO_MEMORY;
            }
            if (File->Type == LxTerminal)
                File->Device = DeviceType(File->Handle);
            File->Backing = Item->Backing;
            File->Id = Item->Id;
            File->Socket = Item->Socket;
            if (Item->Shared && !NT_SUCCESS(LxAttachState(File, Item->Shared)))
            {
                LxRelease(File);
                return STATUS_NO_MEMORY;
            }
            File->Position = Item->Position;
            if (Item->EntryBytes)
            {
                if (Item->EntryBytes > End - Data || Item->EntryBytes > LX_ENTRY_SIZE ||
                    Item->EntryBytes < FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName))
                {
                    LxRelease(File);
                    return STATUS_INVALID_PARAMETER;
                }
                File->Entry = Allocate(LX_ENTRY_SIZE);
                if (!File->Entry)
                {
                    LxRelease(File);
                    return STATUS_NO_MEMORY;
                }
                RtlCopyMemory(File->Entry, Data, Item->EntryBytes);
                if (File->Entry->FileNameLength != Item->EntryBytes - FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName))
                {
                    LxRelease(File);
                    return STATUS_INVALID_PARAMETER;
                }
                File->Pending = TRUE;
                Data += Item->EntryBytes;
            }
        }
        else
        {
            File = LxLookup(Item->First);
            if (!File)
                return STATUS_INVALID_PARAMETER;
        }
        if (LxInstall(File, Item->Fd, TRUE, FALSE) < 0)
            return STATUS_NO_MEMORY;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ImportFiles(HANDLE Section)
{
    LX_SAVED_TABLE *Saved = NULL;
    SIZE_T Size = 0;
    NTSTATUS Status;

    Status = NtMapViewOfSection(
        Section, NtCurrentProcess(), (PVOID *)&Saved, 0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READONLY);
    NtClose(Section);
    if (NT_SUCCESS(Status))
    {
        Status = ImportTable(Saved, Size);
        NtUnmapViewOfSection(NtCurrentProcess(), Saved);
    }
    return Status;
}

static VOID
ResetLock(PRTL_CRITICAL_SECTION Lock)
{
    Lock->OwningThread = NULL;
    Lock->LockCount = -1;
    Lock->RecursionCount = 0;
    Lock->LockSemaphore = NULL;
}

NTSTATUS
LxLockFiles(VOID)
{
    ULONG Fd;
    NTSTATUS Status;

    LxIpcLock();
    LX_LOCK(TableLock);
    for (Fd = 0; Fd < Capacity; ++Fd)
    {
        if (!Table[Fd].File)
            continue;
        Status = LxEnsureMemfd(Table[Fd].File);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

VOID
LxUnlockFiles(ULONG ChildPid)
{
    ULONG Fd;

    if (ChildPid)
        for (Fd = 0; Fd < Capacity; ++Fd)
            if (Table[Fd].File && Table[Fd].File->Type == LxSocket)
                LxForkSocket(Table[Fd].File, ChildPid);
    LX_UNLOCK(TableLock);
    LxIpcUnlock();
}

VOID
LxAfterForkFiles(VOID)
{
    ULONG Fd;

    LxDrmAfterFork();
    ResetLock(&TableLock);
    ResetLock(&InputLock);
    KeyThread = NULL;
    for (Fd = 0; Fd < Capacity; ++Fd)
    {
        LX_FILE *File = Table[Fd].File;
        if (File)
        {
            ResetLock(&File->Lock);
            /* LPC connections belong to the process that created the window. */
            File->Surface = NULL;
            File->References = 0;
        }
    }
    for (Fd = 0; Fd < Capacity; ++Fd)
        if (Table[Fd].File)
            ++Table[Fd].File->References;
}

VOID
LxCloseFiles(VOID)
{
    ULONG Fd;

    LxIpcLock();
    LX_LOCK(TableLock);
    for (Fd = 0; Fd < Capacity; ++Fd)
        if (Table[Fd].CloseOnExec)
            CloseDescriptor(Table[Fd].File);
        else
            LxRelease(Table[Fd].File);
    Free(Table);
    Table = NULL;
    Capacity = 0;
    LX_UNLOCK(TableLock);
    LxIpcUnlock();
}

NTSTATUS
LxInitializeFiles(VOID)
{
    PRTL_USER_PROCESS_PARAMETERS Params = NtCurrentPeb()->ProcessParameters;
    HANDLE Handles[3], Handle;
    OBJECT_HANDLE_FLAG_INFORMATION Inherit = {TRUE, FALSE};
    PUNICODE_STRING Runtime = &Params->RuntimeData;
    DEVICE_TYPE Device;
    LX_TYPE Type;
    LX_FILE *File;
    ULONG Index;
    NTSTATUS Status;

    Status = LxInitializeIpc();
    if (!NT_SUCCESS(Status))
        return Status;
    LxDrmInitialize();
    OpenModeKey();
    Status = RtlQueryUnixRoot(L"Linux", &UnixRoot);
    if (!NT_SUCCESS(Status))
        return Status;
    LxInitializeApps(UnixRoot.Buffer);
    Status = RtlInitializeCriticalSection(&TableLock);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = RtlInitializeCriticalSection(&InputLock);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Runtime->Length >= sizeof(HANDLE) + sizeof(ULONG) &&
        *(PULONG)((PUCHAR)Runtime->Buffer + sizeof(HANDLE)) == LX_STARTUP_VERSION)
    {
        Handle = *(PHANDLE)Runtime->Buffer;
        if (Handle)
            return ImportFiles(Handle);
    }

    Status = LxHostedInput() ? STATUS_DEVICE_BUSY : NtConOpen();
    if (NT_SUCCESS(Status))
        NtConGetHandles(&ConsoleInput, &ConsoleOutput);
    Handles[0] = Params->StandardInput ? Params->StandardInput : ConsoleInput;
    Handles[1] = Params->StandardOutput ? Params->StandardOutput : ConsoleOutput;
    Handles[2] = Params->StandardError ? Params->StandardError : ConsoleOutput;
    if (!IsTerminal(ConsoleInput))
        ConsoleInput = NULL;
    if (!IsTerminal(ConsoleOutput))
        ConsoleOutput = IsTerminal(Handles[2]) ? Handles[2] : NULL;
    if (!ConsoleInput && DeviceType(ConsoleOutput) == FILE_DEVICE_SERIAL_PORT)
        ConsoleInput = ConsoleOutput;
    if (!ConsoleOutput && DeviceType(ConsoleInput) == FILE_DEVICE_SERIAL_PORT)
        ConsoleOutput = ConsoleInput;
    for (Index = 0; Index < 3; ++Index)
    {
        Handle = Handles[Index];
        if (!Handle || (ULONG_PTR)Handle >= (ULONG_PTR)-3)
            continue;
        Status = NtSetInformationObject(Handle, ObjectHandleFlagInformation, &Inherit, sizeof(Inherit));
        if (!NT_SUCCESS(Status))
            return Status;
        Device = DeviceType(Handle);
        if (Device == FILE_DEVICE_NAMED_PIPE)
            Type = LxPipe;
        else if (Device == FILE_DEVICE_KEYBOARD || Device == FILE_DEVICE_SERIAL_PORT || Device == FILE_DEVICE_SCREEN)
            Type = LxTerminal;
        else
            Type = LxRegular;

        /* ntcon retains its terminal handles. A pipe must lose its last
         * reference as soon as its final descriptor is closed. */
        if (Type == LxTerminal || (Index && Handle == Handles[0]) || (Index == 2 && Handle == Handles[1]))
        {
            Status = Duplicate(Handle, &Handle);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        File = LxNewFile(Handle, Index ? LX_O_WRONLY : 0, Type, NULL);
        if (!File)
        {
            NtClose(Handle);
            return STATUS_NO_MEMORY;
        }
        File->Device = Device;
        if (LxInstall(File, Index, TRUE, FALSE) < 0)
            return STATUS_NO_MEMORY;
    }
    return STATUS_SUCCESS;
}

static LONG
ReadPath(PCSTR User, PWSTR *Path)
{
    CHAR *Bytes;
    PWSTR Wide;
    ULONG Length = 0, Count, Size;
    NTSTATUS Status;

    Bytes = Allocate(LX_PATH_MAX);
    if (!Bytes)
        return -12;
    while (Length < LX_PATH_MAX)
    {
        Count = PAGE_SIZE - ((ULONG_PTR)(User + Length) & (PAGE_SIZE - 1));
        Count = min(Count, LX_PATH_MAX - Length);
        if (!FileCopyIn(Bytes + Length, User + Length, Count))
        {
            Free(Bytes);
            return -14;
        }
        if (memchr(Bytes + Length, 0, Count))
            break;
        Length += Count;
    }
    if (Length == LX_PATH_MAX)
    {
        Free(Bytes);
        return -36;
    }

    Length = strlen(Bytes);
    Wide = Allocate((Length + 1) * sizeof(WCHAR));
    if (!Wide)
    {
        Free(Bytes);
        return -12;
    }
    Status = RtlUTF8ToUnicodeN(Wide, Length * sizeof(WCHAR), &Size, Bytes, Length);
    Free(Bytes);
    if (Status != STATUS_SUCCESS || wcschr(Wide, L'\\'))
    {
        Free(Wide);
        return Status == STATUS_SUCCESS ? -22 : -84;
    }
    *Path = Wide;
    return 0;
}

static BOOLEAN
MountedDrive(PCWSTR Path)
{
    return !wcsncmp(Path, L"/mnt/", 5) && RtlDowncaseUnicodeChar(Path[5]) >= L'a' &&
           RtlDowncaseUnicodeChar(Path[5]) <= L'z' && (!Path[6] || Path[6] == L'/');
}

static PWSTR
DosPath(PCWSTR Dos, BOOLEAN DrivePath)
{
    ULONG Length = UnixRoot.Length / sizeof(WCHAR);
    PWSTR Path, Ptr;
    WCHAR Mount[] = L"/mnt/c";

    if (Dos[0] == L'\\' && Dos[1] == L'?' && Dos[2] == L'?' && Dos[3] == L'\\')
        Dos += 4;
    while (Length && UnixRoot.Buffer[Length - 1] == L'\\')
        --Length;
    Path = Allocate((wcslen(Dos) + RTL_NUMBER_OF(Mount) + 1) * sizeof(WCHAR));
    if (!Path)
        return NULL;

    if (!DrivePath && !_wcsnicmp(Dos, UnixRoot.Buffer, Length) && (!Dos[Length] || Dos[Length] == L'\\'))
        Dos += Length;
    else if (*Dos && Dos[1] == L':')
    {
        Mount[5] = RtlDowncaseUnicodeChar(*Dos);
        wcscpy(Path, Mount);
        Dos += 2;
    }
    wcscat(Path, *Dos ? Dos : L"/");
    for (Ptr = Path; *Ptr; ++Ptr)
        if (*Ptr == L'\\')
            *Ptr = L'/';
    if (Ptr > Path + 1 && Ptr[-1] == L'/')
        Ptr[-1] = 0;
    return Path;
}

static PWSTR
FromDos(PCWSTR Dos)
{
    return DosPath(Dos, FALSE);
}

static PWSTR
LxImagePath(VOID)
{
    PCWSTR Image = NtCurrentPeb()->ProcessParameters->ImagePathName.Buffer;
    PCWSTR Root = SharedUserData->NtSystemRoot;
    PWSTR Dos, Path;

    if (!_wcsnicmp(Image, L"\\SystemRoot\\", 12))
    {
        Image += 11;
        Dos = Allocate((wcslen(Root) + wcslen(Image) + 1) * sizeof(WCHAR));
        if (!Dos)
            return NULL;
        wcscpy(Dos, Root);
        wcscat(Dos, Image);
        Path = FromDos(Dos);
        Free(Dos);
        return Path;
    }
    if (!_wcsnicmp(Image, L"\\DosDevices\\", 12))
        Image += 12;
    else if (!_wcsnicmp(Image, L"\\GLOBAL??\\", 10))
        Image += 10;
    return FromDos(Image);
}

NTSTATUS
LxInitializePaths(PULONG_PTR Argv0, PCHAR *ExecName)
{
    PUNICODE_STRING Runtime = &NtCurrentPeb()->ProcessParameters->RuntimeData;
    PCHAR Argument = (PCHAR)*Argv0, Bytes, p;
    PWSTR Path = LxImagePath();
    BOOLEAN Exec, Absolute;
    ULONG Length, Size;
    NTSTATUS Status;

    if (!Path)
        return STATUS_NO_MEMORY;
    Size = (wcslen(Path) + 1) * sizeof(WCHAR);
    Status = RtlUnicodeToUTF8N(NULL, 0, &Length, Path, Size);
    if (!NT_SUCCESS(Status))
    {
        Free(Path);
        return Status;
    }

    /* execve supplies its own argv[0], which need not name an executable. */
    Exec = Runtime->Length >= sizeof(HANDLE) + sizeof(ULONG) &&
           *(PULONG)((PUCHAR)Runtime->Buffer + sizeof(HANDLE)) == LX_STARTUP_VERSION;
    Absolute = !Exec && (*Argument == '\\' || (*Argument && Argument[1] == ':'));

    /* Keep both strings independent, even if the program rewrites argv[0]. */
    Bytes = *ExecName;
    if (strlen(Bytes) + 1 < Length)
    {
        Bytes = Allocate(Length);
        if (!Bytes)
        {
            Free(Path);
            return STATUS_NO_MEMORY;
        }
    }
    Status = RtlUnicodeToUTF8N(Bytes, Length, &Length, Path, Size);
    Free(Path);
    if (!NT_SUCCESS(Status))
        return Status;
    *ExecName = Bytes;
    if (Absolute)
    {
        if (strlen(Argument) + 1 < Length)
        {
            Argument = Allocate(Length);
            if (!Argument)
                return STATUS_NO_MEMORY;
            *Argv0 = (ULONG_PTR)Argument;
        }
        RtlCopyMemory(Argument, Bytes, Length);
    }
    else if (!Exec)
    {
        for (p = Argument; *p; ++p)
            if (*p == '\\')
                *p = '/';
    }
    LxVirtualArgs(Argv0);
    return STATUS_SUCCESS;
}

static PWSTR
CurrentPath(VOID)
{
    PWSTR Path;
    RtlAcquirePebLock();
    if (TmpDirectory)
    {
        ULONG i;
        ULONGLONG Id = TmpDirectory;
        RtlReleasePebLock();
        Path = NULL;
        LxIpcLock();
        for (i = 1; i < RTL_NUMBER_OF(LxTmp->Nodes); ++i)
        {
            LX_TMP_NODE *Node = &LxTmp->Nodes[i];
            if (Id == Node->Id && Node->Path[0])
            {
                Path = Allocate((wcslen(Node->Path) + 1) * sizeof(WCHAR));
                if (Path)
                    wcscpy(Path, Node->Path);
                break;
            }
        }
        LxIpcUnlock();
        return Path;
    }
    if (InMounts)
    {
        Path = Allocate(sizeof(L"/mnt"));
        if (Path)
            wcscpy(Path, L"/mnt");
    }
    else
        Path = DosPath(NtCurrentPeb()->ProcessParameters->CurrentDirectory.DosPath.Buffer, UseDrivePath);
    RtlReleasePebLock();
    return Path;
}

/* Query the directory by handle so renaming it doesn't invalidate openat. */
static PWSTR
FilePath(LX_FILE *File)
{
    PFILE_NAME_INFORMATION Name;
    PWSTR Path = NULL;
    WCHAR Drive;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Size = UNICODE_STRING_MAX_BYTES;
    PWSTR Dos;

    if (LX_TMP_FILE(File))
    {
        LxIpcLock();
        Path = Allocate((wcslen(LX_FILE_NODE(File)->Path) + 1) * sizeof(WCHAR));
        if (Path)
            wcscpy(Path, LX_FILE_NODE(File)->Path);
        LxIpcUnlock();
        return Path;
    }
    if (File->Path && LxVirtualFs(File->Path))
    {
        Path = Allocate((wcslen(File->Path) + 1) * sizeof(WCHAR));
        if (Path)
            wcscpy(Path, File->Path);
        return Path;
    }
    if (!File->Path)
    {
        PCWSTR Name = File->Type == LxPipe ? L"pipe" : File->Type == LxSocket ? L"socket" : L"anon_inode";
        Path = Allocate(64 * sizeof(WCHAR));
        if (Path)
        {
            if (File->Type == LxTerminal)
                wcscpy(Path, L"/dev/tty");
            else
                _snwprintf(Path, 64, L"%s:[%I64u]", Name, File->Id);
        }
        return Path;
    }
    PCWSTR Apps = LxApplicationRoot(File->Path);
    Drive = MountedDrive(File->Path) ? File->Path[5] : Apps ? Apps[0] : UnixRoot.Buffer[0];
    Name = Allocate(Size + sizeof(WCHAR));
    if (!Name)
        return NULL;
    Status = File->Handle ? NtQueryInformationFile(File->Handle, &Io, Name, Size, FileNameInformation)
                          : STATUS_INVALID_HANDLE;
    if (NT_SUCCESS(Status) && Name->FileNameLength && Name->FileName[0] == L'\\')
    {
        Dos = (PWSTR)Name;
        Dos[0] = Drive;
        Dos[1] = L':';
        Path = DosPath(Dos, MountedDrive(File->Path));
    }
    else
    {
        Path = Allocate((wcslen(File->Path) + 1) * sizeof(WCHAR));
        if (Path)
            wcscpy(Path, File->Path);
    }
    Free(Name);
    return Path;
}

static BOOLEAN
DeviceLink(PCWSTR Path, PWSTR Target, BOOLEAN Absolute)
{
    return LxInputLink(Path, Target, Absolute) || LxDrmLink(Path, Target, Absolute);
}

static LONG
Resolve(LONG Dir, PCSTR User, PWSTR *Result)
{
    PWSTR Input, Path, Base = NULL, Ptr, End, Start;
    LX_FILE *File;
    LONG ErrorCode = ReadPath(User, &Input);

    if (ErrorCode)
        return ErrorCode;
    if (!*Input)
    {
        Free(Input);
        return -2;
    }
    if (*Input != L'/')
    {
        if (Dir == LX_AT_FDCWD)
            Base = CurrentPath();
        else
        {
            File = LxLookup(Dir);
            if (!File || File->Type != LxDirectory)
            {
                Free(Input);
                LxRelease(File);
                return File ? -20 : -9;
            }
            Base = FilePath(File);
            LxRelease(File);
        }
        if (!Base)
        {
            Free(Input);
            return -12;
        }
    }

    Path = Allocate(((Base ? wcslen(Base) : 0) + wcslen(Input) + LX_INPUT_LINK_SIZE + 2) * sizeof(WCHAR));
    if (!Path)
    {
        Free(Input);
        Free(Base);
        return -12;
    }
    if (Base && Base[1])
        wcscpy(Path, Base);
    Free(Base);
    End = Path + wcslen(Path);
    Ptr = Input;
    while (*Ptr)
    {
        if (*Ptr == L'/')
        {
            ++Ptr;
            continue;
        }
        Start = Ptr;
        while (*Ptr && *Ptr != L'/')
            ++Ptr;
        if (Ptr == Start + 1 && *Start == L'.')
            continue;
        if (Ptr == Start + 2 && *Start == L'.' && Start[1] == L'.')
        {
            while (End > Path && *--End != L'/')
                ;
            continue;
        }
        *End++ = L'/';
        RtlCopyMemory(End, Start, (Ptr - Start) * sizeof(WCHAR));
        End += Ptr - Start;
        if (*Ptr && Path[1] == 's')
        {
            WCHAR Target[LX_INPUT_LINK_SIZE];
            *End = 0;
            if (DeviceLink(Path, Target, TRUE))
            {
                wcscpy(Path, Target);
                End = Path + wcslen(Path);
            }
        }
    }
    if (End == Path)
        *End++ = L'/';
    *End = 0;
    Free(Input);
    if (!wcsncmp(Path, L"/proc/", 6))
    {
        WCHAR Id[16];
        ULONG Length = _snwprintf(Id, RTL_NUMBER_OF(Id), L"%lu", LxGetPid());
        if (!wcsncmp(Path + 6, Id, Length) && Path[6 + Length] == '/')
        {
            PWSTR Canonical = Allocate((wcslen(Path) + 5) * sizeof(WCHAR));
            if (!Canonical)
            {
                Free(Path);
                return -12;
            }
            wcscpy(Canonical, L"/proc/self");
            wcscat(Canonical, Path + 6 + Length);
            Free(Path);
            Path = Canonical;
        }
    }
    *Result = Path;
    return 0;
}

static NTSTATUS
NtPath(PCWSTR Path, PUNICODE_STRING Name)
{
    WCHAR Mount[] = L"C:\\";
    PCWSTR Base = UnixRoot.Buffer;
    PWSTR Text, Ptr;
    SIZE_T Length;

    /* A colon belongs to virtual device numbers, never an NT stream. */
    if (wcschr(Path, L':'))
        return LxVirtualFs(Path) ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_INVALID_PARAMETER;
    if (!wcscmp(Path, L"/mnt"))
        return STATUS_FILE_IS_A_DIRECTORY;
    if (LxTmpMount(Path))
        return STATUS_OBJECT_NAME_NOT_FOUND;
    if (MountedDrive(Path))
    {
        Mount[0] = RtlUpcaseUnicodeChar(Path[5]);
        Base = Mount;
        Path += 6;
    }
    else
    {
        PCWSTR Apps = LxApplicationRoot(Path);
        if (Apps)
            Base = Apps;
    }
    Length = 4 + wcslen(Base) + wcslen(Path) + 1;
    if (Length > UNICODE_STRING_MAX_CHARS)
        return STATUS_NAME_TOO_LONG;
    Text = Allocate(Length * sizeof(WCHAR));
    if (!Text)
        return STATUS_NO_MEMORY;
    wcscpy(Text, L"\\??\\");
    wcscat(Text, Base);
    Ptr = Text + wcslen(Text);
    if (Ptr[-1] == L'\\' && *Path == L'/')
        ++Path;
    while (*Path)
    {
        *Ptr++ = *Path == L'/' ? L'\\' : *Path;
        ++Path;
    }
    RtlInitUnicodeString(Name, Text);
    return STATUS_SUCCESS;
}

LONG
LxSocketPath(PCSTR User, PUNICODE_STRING Name, BOOLEAN Bind, PULONGLONG Marker, ULONGLONG Id)
{
    PWSTR Path;
    LONG Result = Resolve(LX_AT_FDCWD, User, &Path);
    if (Result)
        return Result;
    Name->Buffer = NULL;
    if (LxTmpMount(Path))
    {
        *Marker = Id;
        Result = LxTmpSocket(Path, Bind, Marker);
    }
    else
        Result = Error(NtPath(Path, Name));
    Free(Path);
    return Result;
}

LONG_PTR
LxResolvePath(LONG Dir, PCSTR User, PUNICODE_STRING NtName)
{
    PWSTR Path;
    LONG Result = Resolve(Dir, User, &Path);
    NTSTATUS Status;

    if (Result)
        return Result;
    Status = NtPath(Path, NtName);
    Free(Path);
    return Error(Status);
}

static ULONG VolumeId(HANDLE Handle);

static NTSTATUS
FileKey(HANDLE Handle, LX_FILE_KEY *Key)
{
    FILE_INTERNAL_INFORMATION Internal;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    Status = NtQueryInformationFile(Handle, &Io, &Internal, sizeof(Internal), FileInternalInformation);
    if (NT_SUCCESS(Status))
    {
        Key->Inode = Internal.IndexNumber.QuadPart;
        Key->Volume = VolumeId(Handle);
    }
    return Status;
}

static BOOLEAN
SameKey(LX_FILE_KEY *Left, LX_FILE_KEY *Right)
{
    return Left->Inode == Right->Inode && Left->Volume == Right->Volume;
}

/* File IDs survive aliases and open handles. Include the creation time
 * because directory slots on FAT can be reused after an unlink. */
static LX_FILE_MODE *
FindMode(LX_FILE_KEY *Key, LONGLONG Created)
{
    ULONG i;
    for (i = 0; i < LxSessionFiles->Modes; ++i)
    {
        LX_FILE_MODE *Entry = &LxSessionFiles->Mode[i];
        if (SameKey(Key, &Entry->Key) && Entry->Created == Created)
            return Entry;
    }
    if (ModeKey && LxSessionFiles->Modes < RTL_NUMBER_OF(LxSessionFiles->Mode))
    {
        WCHAR Buffer[32];
        UNICODE_STRING Name;
        ULONG Bytes;
        ULONG Data[(sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(LX_FILE_MODE)) / sizeof(ULONG)];
        PKEY_VALUE_PARTIAL_INFORMATION Value = (PKEY_VALUE_PARTIAL_INFORMATION)Data;
        LX_FILE_MODE *Entry = &LxSessionFiles->Mode[LxSessionFiles->Modes];

        ModeName(Key, &Name, Buffer);
        if (NT_SUCCESS(NtQueryValueKey(ModeKey, &Name, KeyValuePartialInformation, Data, sizeof(Data), &Bytes)) &&
            Value->Type == REG_BINARY && Value->DataLength == sizeof(*Entry))
        {
            RtlCopyMemory(Entry, Value->Data, sizeof(*Entry));
            if (SameKey(Key, &Entry->Key) && Entry->Created == Created && !(Entry->Mode & ~07777))
            {
                ++LxSessionFiles->Modes;
                return Entry;
            }
        }
    }
    return NULL;
}

static NTSTATUS
SetMode(HANDLE Handle, ULONG Mode, ULONG Uid, ULONG Gid, BOOLEAN Create)
{
    FILE_BASIC_INFORMATION Basic;
    LX_FILE_KEY Key = {0};
    IO_STATUS_BLOCK Io;
    LX_FILE_MODE *Entry;
    NTSTATUS Status = FileKey(Handle, &Key);

    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
    if (!NT_SUCCESS(Status))
        return Status;
    LxIpcLock();
    Entry = FindMode(&Key, Basic.CreationTime.QuadPart);
    if (!Entry && LxSessionFiles->Modes < RTL_NUMBER_OF(LxSessionFiles->Mode))
    {
        Entry = &LxSessionFiles->Mode[LxSessionFiles->Modes++];
        Entry->Key = Key;
        Entry->Created = Basic.CreationTime.QuadPart;
        Entry->Mode = Basic.FileAttributes & FILE_ATTRIBUTE_READONLY ? 0555 : 0777;
        Entry->Uid = LxUserId;
        Entry->Gid = LxGroupId;
    }
    if (!Entry)
        Status = STATUS_DISK_FULL;
    else
    {
        if (Mode != MAXULONG)
            Entry->Mode = Mode & (Create ? ~CreationMask : MAXULONG) & 07777;
        if (Uid != MAXULONG)
            Entry->Uid = Uid;
        if (Gid != MAXULONG)
            Entry->Gid = Gid;
        if (ModeKey)
        {
            WCHAR Buffer[32];
            UNICODE_STRING Name;
            ModeName(&Key, &Name, Buffer);
            NtSetValueKey(ModeKey, &Name, 0, REG_BINARY, Entry, sizeof(*Entry));
        }
    }
    LxIpcUnlock();
    return Status;
}

static VOID
ForgetMode(HANDLE Handle)
{
    LX_FILE_KEY Key;
    ULONG i;

    if (!NT_SUCCESS(FileKey(Handle, &Key)))
        return;
    LxIpcLock();
    if (ModeKey)
    {
        WCHAR Buffer[32];
        UNICODE_STRING Name;
        ModeName(&Key, &Name, Buffer);
        NtDeleteValueKey(ModeKey, &Name);
    }
    for (i = LxSessionFiles->Modes; i--;)
        if (SameKey(&Key, &LxSessionFiles->Mode[i].Key))
            LxSessionFiles->Mode[i] = LxSessionFiles->Mode[--LxSessionFiles->Modes];
    LxIpcUnlock();
}

/* A named object tracks the open description independently of native file
 * handles held by mappings. Fork, exec and descriptor passing duplicate it. */
NTSTATUS
LxDescription(ULONGLONG Id, PHANDLE Handle, BOOLEAN Create)
{
    WCHAR Buffer[64];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;

    _snwprintf(Buffer, RTL_NUMBER_OF(Buffer), L"\\RPC Control\\LxFile-%08lx%08lx", (ULONG)(Id >> 32), (ULONG)Id);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, Create ? OBJ_INHERIT : 0, NULL, NULL);
    if (Create)
    {
        LARGE_INTEGER Size;
        Size.QuadPart = sizeof(LX_STATE);
        return NtCreateSection(Handle, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
    }
    return NtOpenSection(Handle, SECTION_QUERY, &Attributes);
}

#define LX_LOCK_SH 1
#define LX_LOCK_EX 2
#define LX_LOCK_NB 4
#define LX_LOCK_UN 8

static LONG
Flock(ULONG Fd, ULONG Operation)
{
    LX_FILE *File = LxLookup(Fd);
    LX_FILE_KEY Key;
    LX_FILE_LOCK *Lock;
    LX_WAIT_SET Set;
    ULONG i, Kind = Operation & ~LX_LOCK_NB;
    HANDLE Reference;
    BOOLEAN Conflict;
    LONG Result;

    if (!File)
        return -9;
    if (File->Flags & LX_O_PATH)
        Result = -9;
    else if (Kind != LX_LOCK_SH && Kind != LX_LOCK_EX && Kind != LX_LOCK_UN)
        Result = -22;
    else if (LX_TMP_FILE(File))
    {
        Key.Volume = LX_FILE_NODE(File)->Mount;
        Key.Inode = LX_FILE_NODE(File)->Id;
        Result = 0;
    }
    else if (File->Inode)
    {
        Key.Volume = 0;
        Key.Inode = LX_MEM_ID(File);
        Result = 0;
    }
    else if ((File->Type != LxRegular && File->Type != LxDirectory) || !File->Shared)
        Result = -95;
    else
        Result = LxError(FileKey(File->Handle, &Key));
    while (!Result)
    {
        LxIpcLock();
        Conflict = FALSE;
        for (i = LxSessionFiles->Locks; i--;)
        {
            Lock = &LxSessionFiles->Lock[i];
            if (Lock->Owner == File->Id)
            {
                if (Kind != LX_LOCK_UN && Lock->Exclusive == (Kind == LX_LOCK_EX))
                    goto Done;
                /* Conversion drops the old lock before waiting. */
                *Lock = LxSessionFiles->Lock[--LxSessionFiles->Locks];
                LxNotify();
                continue;
            }
            Reference = NULL;
            if (LxDescription(Lock->Owner, &Reference, FALSE) == STATUS_OBJECT_NAME_NOT_FOUND)
            {
                *Lock = LxSessionFiles->Lock[--LxSessionFiles->Locks];
                continue;
            }
            if (Reference)
                NtClose(Reference);
            if (SameKey(&Lock->Key, &Key) && (Lock->Exclusive || Kind == LX_LOCK_EX))
                Conflict = TRUE;
        }
        if (Kind == LX_LOCK_UN)
            goto Done;
        if (!Conflict)
        {
            if (LxSessionFiles->Locks == RTL_NUMBER_OF(LxSessionFiles->Lock))
                Result = -37;
            else
            {
                Lock = &LxSessionFiles->Lock[LxSessionFiles->Locks++];
                Lock->Owner = File->Id;
                Lock->Key = Key;
                Lock->Exclusive = Kind == LX_LOCK_EX;
            }
            goto Done;
        }
        if (Operation & LX_LOCK_NB)
        {
            Result = -11;
            goto Done;
        }
        LxBeginWait(&Set, TRUE);
        LxIpcUnlock();
        /* An abnormal process exit closes handles without a notification. */
        Result = LxWaitSet(&Set, 1000000);
        continue;
Done:
        LxIpcUnlock();
        break;
    }
    LxRelease(File);
    return Result;
}

static NTSTATUS
OpenRaw(PHANDLE Handle, PCWSTR Path, ACCESS_MASK Access, ULONG Disposition, ULONG Options, ULONG Attributes, PBOOLEAN Created)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Object;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status = NtPath(Path, &Name);

    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Object, &Name, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Status = NtCreateFile(
        Handle, Access | SYNCHRONIZE, &Object, &Io, NULL, Attributes, LX_SHARE, Disposition,
        Options | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (NT_SUCCESS(Status) && Created)
        *Created = Io.Information == FILE_CREATED;
    Free(Name.Buffer);
    return Status;
}

/* FAT has no reparse points. Use the Cygwin system-file representation,
 * with a UTF-16LE byte order mark and a terminated Linux link target. */
#define LX_LINK_MAGIC "!<symlink>\xff\xfe"
#define LX_LINK_PREFIX (sizeof(LX_LINK_MAGIC) - 1)

static LONG
PortableTarget(PCWSTR Path, PWSTR *Target)
{
    HANDLE Handle;
    IO_STATUS_BLOCK Io;
    FILE_BASIC_INFORMATION Basic;
    FILE_STANDARD_INFORMATION Standard;
    NTSTATUS Status;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Object;
    ULONG Size;
    PUCHAR Data;
    LONG Result = -22;

    if (!MountedDrive(Path) || !Path[6] || !NT_SUCCESS(NtPath(Path, &Name)))
        return -22;
    InitializeObjectAttributes(&Object, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtQueryAttributesFile(&Object, &Basic);
    Free(Name.Buffer);
    if (!NT_SUCCESS(Status) || !(Basic.FileAttributes & FILE_ATTRIBUTE_SYSTEM) ||
        (Basic.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return -22;
    Status = OpenRaw(&Handle, Path, FILE_READ_DATA | FILE_READ_ATTRIBUTES, FILE_OPEN,
                     FILE_OPEN_REPARSE_POINT | FILE_NON_DIRECTORY_FILE, 0, NULL);
    if (!NT_SUCCESS(Status))
        return -22;
    Status = NtQueryInformationFile(Handle, &Io, &Standard, sizeof(Standard), FileStandardInformation);
    if (!NT_SUCCESS(Status) || Standard.EndOfFile.QuadPart < LX_LINK_PREFIX + 2 * sizeof(WCHAR) ||
        Standard.EndOfFile.QuadPart > LX_LINK_PREFIX + LX_PATH_MAX * sizeof(WCHAR) ||
        (Standard.EndOfFile.LowPart & 1))
        goto Done;
    Size = Standard.EndOfFile.LowPart;
    Data = Allocate(Size);
    if (!Data)
    {
        Result = -12;
        goto Done;
    }
    Status = NtReadFile(Handle, NULL, NULL, NULL, &Io, Data, Size, NULL, NULL);
    if (NT_SUCCESS(Status) && Io.Information == Size && RtlEqualMemory(Data, LX_LINK_MAGIC, LX_LINK_PREFIX) &&
        !*(PWSTR)(Data + Size - sizeof(WCHAR)) &&
        (wcslen((PWSTR)(Data + LX_LINK_PREFIX)) + 1) * sizeof(WCHAR) == Size - LX_LINK_PREFIX)
    {
        if (Target)
        {
            RtlMoveMemory(Data, Data + LX_LINK_PREFIX, Size - LX_LINK_PREFIX);
            *Target = (PWSTR)Data;
            Data = NULL;
        }
        Result = 0;
    }
    Free(Data);
Done:
    NtClose(Handle);
    return Result;
}

static NTSTATUS
WritePortableLink(HANDLE Handle, PCWSTR Target)
{
    ULONG Size = LX_LINK_PREFIX + (wcslen(Target) + 1) * sizeof(WCHAR);
    PUCHAR Data = Allocate(Size);
    FILE_BASIC_INFORMATION Basic = {0};
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (!Data)
        return STATUS_NO_MEMORY;
    RtlCopyMemory(Data, LX_LINK_MAGIC, LX_LINK_PREFIX);
    RtlCopyMemory(Data + LX_LINK_PREFIX, Target, Size - LX_LINK_PREFIX);
    Status = NtWriteFile(Handle, NULL, NULL, NULL, &Io, Data, Size, NULL, NULL);
    Free(Data);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Io.Information != Size)
        return STATUS_DISK_FULL;
    Basic.FileAttributes = FILE_ATTRIBUTE_SYSTEM;
    return NtSetInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
}

static LONG
ReparseTarget(HANDLE Handle, PWSTR *Target);

/* The NT I/O manager can return an unhandled tag for symbolic links.
 * Resolve the component in the Linux namespace, including relative links. */
static NTSTATUS
ExpandLink(PCWSTR Path, BOOLEAN Final, PWSTR *Result)
{
    PWSTR Copy, End, Target = NULL, Joined;
    PCHAR Bytes;
    HANDLE Handle;
    NTSTATUS Status;
    SIZE_T Prefix, Length;
    ULONG Count;
    WCHAR Separator;
    LONG ErrorCode;

    Copy = Allocate((wcslen(Path) + 1) * sizeof(WCHAR));
    if (!Copy)
        return STATUS_NO_MEMORY;
    wcscpy(Copy, Path);
    for (End = Copy + 1;; ++End)
    {
        if (*End && *End != '/')
            continue;
        if (!*End && !Final)
            break;
        Separator = *End;
        *End = 0;
        if (LxTmpMount(Copy))
        {
            ErrorCode = LxTmpReadLink(Copy, &Target);
            *End = Separator;
            if (ErrorCode == -12)
            {
                Free(Copy);
                return STATUS_NO_MEMORY;
            }
            if (Target || !Separator)
                break;
            continue;
        }
        if (MountedDrive(Copy) && !PortableTarget(Copy, &Target))
        {
            *End = Separator;
            break;
        }
        if (LxTmpMount(Path))
        {
            *End = Separator;
            continue;
        }
        Status = OpenRaw(&Handle, Copy, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0, NULL);
        *End = Separator;
        if (NT_SUCCESS(Status))
        {
            FILE_BASIC_INFORMATION Basic;
            IO_STATUS_BLOCK Io;
            Status = NtQueryInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
            if (NT_SUCCESS(Status) && (Basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                ReparseTarget(Handle, &Target);
            NtClose(Handle);
        }
        if (Target || !Separator)
            break;
    }
    if (!Target)
    {
        Free(Copy);
        return STATUS_IO_REPARSE_TAG_NOT_HANDLED;
    }
    Prefix = End - Copy;
    while (Prefix && Copy[Prefix - 1] != '/')
        --Prefix;
    if (*Target == '/')
        Prefix = 0;
    Length = Prefix + wcslen(Target) + wcslen(End);
    Joined = Allocate((Length + 1) * sizeof(WCHAR));
    Bytes = Allocate(Length * 3 + 1);
    Status = STATUS_NO_MEMORY;
    if (Bytes && Joined)
    {
        RtlCopyMemory(Joined, Copy, Prefix * sizeof(WCHAR));
        wcscpy(Joined + Prefix, Target);
        wcscat(Joined, End);
        Status = RtlUnicodeToUTF8N(Bytes, Length * 3, &Count, Joined, Length * sizeof(WCHAR));
        if (NT_SUCCESS(Status))
        {
            ErrorCode = Resolve(LX_AT_FDCWD, Bytes, Result);
            if (ErrorCode)
                Status = ErrorCode == -36 ? STATUS_NAME_TOO_LONG : STATUS_OBJECT_PATH_NOT_FOUND;
        }
    }
    Free(Joined);
    Free(Bytes);
    Free(Copy);
    Free(Target);
    return Status;
}

static NTSTATUS
CreateNative(PHANDLE Handle, PCWSTR Path, ACCESS_MASK Access, ULONG Disposition, ULONG Options, ULONG Attributes, PBOOLEAN Created)
{
    NTSTATUS Status;
    PWSTR Expanded = NULL, Next;
    ULONG Depth;

    for (Depth = 0; ; ++Depth)
    {
        Status = OpenRaw(Handle, Path, Access, Disposition, Options, Attributes, Created);
        if (Status != STATUS_IO_REPARSE_TAG_NOT_HANDLED)
            break;
        if (Depth == 40)
        {
            Status = STATUS_REPARSE_POINT_NOT_RESOLVED;
            break;
        }
        Status = ExpandLink(Path, !(Options & FILE_OPEN_REPARSE_POINT), &Next);
        if (!NT_SUCCESS(Status))
            break;
        Free(Expanded);
        Path = Expanded = Next;
    }
    Free(Expanded);
    return Status;
}

static NTSTATUS
OpenNative(PHANDLE Handle, PCWSTR Path, ACCESS_MASK Access, ULONG Disposition, ULONG Options, ULONG Attributes)
{
    return CreateNative(Handle, Path, Access, Disposition, Options, Attributes, NULL);
}

static LONG
SpecialFd(PCWSTR Path)
{
    ULONG Value = 0;

    if (!wcscmp(Path, L"/dev/stdin"))
        return 0;
    if (!wcscmp(Path, L"/dev/stdout"))
        return 1;
    if (!wcscmp(Path, L"/dev/stderr"))
        return 2;
    if (!wcsncmp(Path, L"/proc/self/fd/", 14))
        Path += 14;
    else if (!wcsncmp(Path, L"/dev/fd/", 8))
        Path += 8;
    else
        return -1;
    if (!*Path)
        return -1;
    while (*Path)
    {
        ULONG Digit = *Path++ - L'0';
        if (Digit > 9 || Value > (MAXLONG - Digit) / 10)
            return -1;
        Value = Value * 10 + Digit;
    }
    return Value;
}

static LX_TYPE
DevicePath(PCWSTR Path)
{
    if (!wcscmp(Path, L"/mnt"))
        return LxDirectory;
    if (!wcscmp(Path, L"/dev/null"))
        return LxNull;
    if (!wcscmp(Path, L"/dev/zero"))
        return LxZero;
    if (!wcscmp(Path, L"/dev/random"))
        return LxRandom;
    if (!wcscmp(Path, L"/dev/urandom"))
        return LxUrandom;
    if (!wcscmp(Path, L"/dev/tty"))
        return LxTerminalId() ? LxPtySlave : LxTerminal;
    return LxVirtualType(Path);
}

static BOOLEAN
VirtualLink(PCWSTR Path)
{
    return (LxTmpMount(Path) && !LxTmpReadLink(Path, NULL)) || !PortableTarget(Path, NULL) ||
           DeviceLink(Path, NULL, FALSE) || SpecialFd(Path) >= 0 || !wcscmp(Path, L"/dev/fd") ||
           !wcscmp(Path, L"/proc/self") || !wcscmp(Path, L"/proc/self/cwd") || !wcscmp(Path, L"/proc/self/exe");
}

static LONG
FollowVirtual(PWSTR *Path)
{
    PWSTR Target;
    WCHAR Input[LX_INPUT_LINK_SIZE];
    for (ULONG Depth = 0; LxTmpMount(*Path) || !PortableTarget(*Path, NULL); ++Depth)
    {
        NTSTATUS Status = ExpandLink(*Path, TRUE, &Target);
        if (Status == STATUS_IO_REPARSE_TAG_NOT_HANDLED)
            return 0;
        Free(*Path);
        if (!NT_SUCCESS(Status))
            return Error(Status);
        if (Depth == 40)
        {
            Free(Target);
            return -40;
        }
        *Path = Target;
    }
    if (DeviceLink(*Path, Input, TRUE))
    {
        Target = Allocate((wcslen(Input) + 1) * sizeof(WCHAR));
        if (Target)
            wcscpy(Target, Input);
    }
    else if (!wcscmp(*Path, L"/proc/self/exe"))
        Target = LxImagePath();
    else if (!wcscmp(*Path, L"/proc/self/cwd"))
        Target = CurrentPath();
    else
        return 0;
    Free(*Path);
    *Path = Target;
    return Target ? 0 : -12;
}

static LONG
Open(LONG Dir, PCSTR User, ULONG Flags, ULONG Mode)
{
    PWSTR Path;
    BOOLEAN Created = FALSE, Link;
    ULONG Disposition, Options = 0, Attributes = FILE_ATTRIBUTE_NORMAL;
    ACCESS_MASK Access = FILE_READ_ATTRIBUTES;
    LX_TYPE Type;
    HANDLE Handle = NULL;
    LX_FILE *File;
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    LONG Fd;
    LONG Result = Resolve(Dir, User, &Path);

    if (Result)
        return Result;
    if (Flags & LX_O_PATH)
        Flags &= LX_O_PATH | LX_O_DIRECTORY | LX_O_CLOEXEC | LX_O_NOFOLLOW;
    if (Flags & LX_O_TMPFILE)
    {
        Free(Path);
        return -95;
    }
    if ((Flags & (LX_O_CREAT | LX_O_EXCL)) == (LX_O_CREAT | LX_O_EXCL) && VirtualLink(Path))
    {
        Free(Path);
        return -17;
    }
    if ((Flags & LX_O_NOFOLLOW) && VirtualLink(Path) && !(Flags & LX_O_PATH))
    {
        Free(Path);
        return -40;
    }
    Link = (Flags & LX_O_NOFOLLOW) && DeviceLink(Path, NULL, FALSE);
    if (!Link)
    {
        Result = FollowVirtual(&Path);
        if (Result)
            return Result;
    }
    Fd = SpecialFd(Path);
    if (Fd >= 0)
    {
        LX_FILE *Source = LxLookup(Fd);
        Free(Path);
        if (!Source)
            return -9;
        if (LX_TMP_FILE(Source))
        {
            /* The directory entry may have been unlinked or replaced. */
            Path = FilePath(Source);
            Result = Path ? LxTmpOpen(Path, Flags, Mode, Source) : -12;
            LxRelease(Source);
            return Result;
        }
        if (Source->Inode)
        {
            Result = LxReopenMemfd(Source, Flags);
            LxRelease(Source);
            return Result;
        }
        /* Reopening a virtual O_PATH descriptor through procfs creates
         * a readable description with its own offset and status flags. */
        if (!LxVirtualFs(Source->Path) || Source->Type == LxPtyMaster || Source->Type == LxPtySlave)
        {
            LxRelease(Source);
            return Dup(Fd, 0, FALSE, Flags & LX_O_CLOEXEC);
        }
        Path = FilePath(Source);
        LxRelease(Source);
        if (!Path)
            return -12;
        Result = FollowVirtual(&Path);
        if (Result)
            return Result;
    }
    if (LxTmpMount(Path))
        return LxTmpOpen(Path, Flags, Mode & ~CreationMask, NULL);
    if (!wcscmp(Path, LX_DRM_CARD) && LxDrmProbe() == -16)
    {
        Free(Path);
        return -16;
    }
    Type = Link ? LxVirtualFile : DevicePath(Path);
    if (Type == LxVirtualFile && (Flags & LX_O_ACCMODE) && !LxInputTrigger(Path))
    {
        Free(Path);
        return -13;
    }
    if (Type != LxRegular && (Flags & (LX_O_CREAT | LX_O_EXCL)) == (LX_O_CREAT | LX_O_EXCL))
    {
        Free(Path);
        return -17;
    }

    if (Flags & LX_O_DIRECTORY)
    {
        if ((Type != LxRegular && Type != LxDirectory) || (Flags & LX_O_CREAT))
        {
            Free(Path);
            return (Flags & LX_O_CREAT) ? -22 : -20;
        }
        Options |= FILE_DIRECTORY_FILE;
    }
    if (Type == LxDirectory && (Flags & (LX_O_ACCMODE | LX_O_TRUNC | LX_O_CREAT)))
    {
        Free(Path);
        return -21;
    }
    if (Type == LxRegular)
    {
        if ((Flags & LX_O_DIRECTORY) && ((Flags & LX_O_ACCMODE) || (Flags & LX_O_TRUNC)))
        {
            Free(Path);
            return -21;
        }
        if (!(Flags & LX_O_PATH))
        {
            if ((Flags & LX_O_ACCMODE) != LX_O_WRONLY)
                Access |= FILE_READ_DATA;
            if ((Flags & LX_O_ACCMODE) || (Flags & LX_O_TRUNC))
            {
                Access |= FILE_WRITE_DATA | FILE_APPEND_DATA;
                Options |= FILE_NON_DIRECTORY_FILE;
            }
        }
        if (Flags & LX_O_NOFOLLOW)
            Options |= FILE_OPEN_REPARSE_POINT;
        if (Flags & LX_O_DSYNC)
            Options |= FILE_WRITE_THROUGH;
        if (Flags & LX_O_CREAT)
        {
            if (!(Mode & ~CreationMask & 0222))
                Attributes = FILE_ATTRIBUTE_READONLY;
            Disposition = (Flags & LX_O_EXCL) ? FILE_CREATE : (Flags & LX_O_TRUNC) ? FILE_OVERWRITE_IF : FILE_OPEN_IF;
        }
        else
            Disposition = (Flags & LX_O_TRUNC) ? FILE_OVERWRITE : FILE_OPEN;

        Status = CreateNative(&Handle, Path, Access | READ_CONTROL, Disposition, Options, Attributes, &Created);
        if (Status == STATUS_ACCESS_DENIED)
            Status = CreateNative(&Handle, Path, Access, Disposition, Options, Attributes, &Created);
        if (!NT_SUCCESS(Status))
        {
            Free(Path);
            return Error(Status);
        }
        if ((Flags & LX_O_NOFOLLOW) && !(Flags & LX_O_PATH))
        {
            FILE_BASIC_INFORMATION Basic;
            if (NT_SUCCESS(NtQueryInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation)) &&
                (Basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            {
                NtClose(Handle);
                Free(Path);
                return -40;
            }
        }
        if (NT_SUCCESS(NtQueryInformationFile(Handle, &Io, &Info, sizeof(Info), FileStandardInformation)) &&
            Info.Directory)
            Type = LxDirectory;
    }
    else if (Type == LxRandom || Type == LxUrandom)
    {
        UNICODE_STRING Device = RTL_CONSTANT_STRING(L"\\Device\\KsecDD");
        OBJECT_ATTRIBUTES Attributes;

        InitializeObjectAttributes(&Attributes, &Device, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
        Status = NtOpenFile(
            &Handle, SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
        if (!NT_SUCCESS(Status))
        {
            Free(Path);
            return Error(Status);
        }
    }
    else if (Type == LxTerminal)
    {
        HANDLE Terminal = (Flags & LX_O_WRONLY) ? ConsoleOutput : ConsoleInput;
        DEVICE_TYPE Device = DeviceType(Terminal);

        if ((Device != FILE_DEVICE_KEYBOARD && Device != FILE_DEVICE_SERIAL_PORT && Device != FILE_DEVICE_SCREEN) ||
            !NT_SUCCESS(Duplicate(Terminal, &Handle)))
        {
            Free(Path);
            return -6;
        }
    }

#ifdef _WIN64
    if (!(Flags & LX_O_PATH))
        Flags |= LX_O_LARGEFILE;
#endif
    File = LxNewFile(Handle, Flags, Type, Path);
    if (!File)
    {
        Free(Path);
        if (Handle)
            NtClose(Handle);
        return -12;
    }
    if ((Type == LxRegular || Type == LxDirectory) && Handle)
    {
        Status = LxDescription(File->Id, &File->Shared, TRUE);
        if (NT_SUCCESS(Status) && Created)
            Status = SetMode(Handle, Mode & 07777, LxUserId, LxGroupId, TRUE);
        if (!NT_SUCCESS(Status))
        {
            LxRelease(File);
            return Error(Status);
        }
    }
    if (Type == LxTerminal)
        File->Device = DeviceType(Handle);
    if (Type == LxTerminal && LxVtNumber(Path) >= 0 && !(Flags & LX_O_PATH))
    {
        Result = LxVtOpen(File, LxVtNumber(Path));
        if (Result)
        {
            LxRelease(File);
            return Result;
        }
    }
    if (LX_PTY(File) || Type == LxEvdev || Type == LxDrmCard)
    {
        Result = Type == LxDrmCard ? LxDrmOpen(File) : Type == LxEvdev ? LxInputOpen(File) : LxPtyOpen(File);
        if (Result)
        {
            LxRelease(File);
            return Result;
        }
    }
    if ((Type == LxRegular || Type == LxDirectory) && !(Flags & LX_O_PATH))
    {
        if (Created)
            LxFileEvent(Path, LX_IN_CREATE, Type == LxDirectory, NULL);
        if (Flags & LX_O_TRUNC)
            LxFileEvent(Path, LX_IN_MODIFY, FALSE, NULL);
        LxFileEvent(Path, LX_IN_OPEN, Type == LxDirectory, NULL);
    }
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

static LONG
SetFlags(LX_FILE *File, ULONG Flags)
{
    IO_STATUS_BLOCK Io;
    FILE_PIPE_INFORMATION PipeInfo;
    NTSTATUS Status;
    ULONG Mask = LX_O_APPEND | LX_O_NONBLOCK;

    if (File->Type == LxPipe)
    {
        PipeInfo.ReadMode = FILE_PIPE_BYTE_STREAM_MODE;
        PipeInfo.CompletionMode = (Flags & LX_O_NONBLOCK) ? FILE_PIPE_COMPLETE_OPERATION : FILE_PIPE_QUEUE_OPERATION;
        Status = NtSetInformationFile(File->Handle, &Io, &PipeInfo, sizeof(PipeInfo), FilePipeInformation);
        if (!NT_SUCCESS(Status))
            return Error(Status);
    }
    File->Flags = (File->Flags & ~Mask) | (Flags & Mask);
    if (File->State && !LX_PTY(File))
        File->State->Flags = File->Flags;
    return 0;
}

static LONG
Pipe(PLONG Pair, ULONG Flags)
{
    static LONG Sequence;
    WCHAR Text[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Timeout;
    HANDLE Handles[2];
    LONG Fds[2], Index;
    LX_FILE *File;
    NTSTATUS Status;

    if (Flags & ~(LX_O_CLOEXEC | LX_O_NONBLOCK))
        return -22;
    _snwprintf(
        Text, RTL_NUMBER_OF(Text), L"\\Device\\NamedPipe\\lx.%p.%lu", NtCurrentTeb()->ClientId.UniqueProcess,
        InterlockedIncrement(&Sequence));
    RtlInitUnicodeString(&Name, Text);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Timeout.QuadPart = -1200000000;
    Status = NtCreateNamedPipeFile(
        &Handles[0], FILE_GENERIC_READ | FILE_WRITE_ATTRIBUTES, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_CREATE, FILE_SYNCHRONOUS_IO_ALERT, FILE_PIPE_BYTE_STREAM_TYPE, FILE_PIPE_BYTE_STREAM_MODE,
        FILE_PIPE_QUEUE_OPERATION, 1, 65536, 65536, &Timeout);
    if (!NT_SUCCESS(Status))
        return Error(Status);
    Status = NtOpenFile(
        &Handles[1], FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES, &Attributes, &Io, FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_ALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Handles[0]);
        return Error(Status);
    }
    for (Index = 0; Index < 2; ++Index)
    {
        File = LxNewFile(Handles[Index], Flags | Index, LxPipe, NULL);
        if (!File)
        {
            NtClose(Handles[Index]);
            Fds[Index] = -12;
        }
        else
        {
            Fds[Index] = (Flags & LX_O_NONBLOCK) ? SetFlags(File, Flags) : 0;
            if (Fds[Index] < 0)
                LxRelease(File);
            else
                Fds[Index] = LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
        }
        if (Fds[Index] < 0)
        {
            if (Index)
                LxClose(Fds[0]);
            else
                NtClose(Handles[1]);
            return Fds[Index];
        }
    }
    if (FileCopyOut(Pair, Fds, sizeof(Fds)))
    {
        LxClose(Fds[0]);
        LxClose(Fds[1]);
        return -14;
    }
    return 0;
}

#define LX_READ_LOCK 0
#define LX_WRITE_LOCK 1
#define LX_UNLOCK_RANGE 2

#ifdef _M_IX86
#include <pshpack4.h>
typedef struct
{
    SHORT Type, Whence;
    LONG Start, Length, Pid;
} LX_FLOCK32;
#endif
typedef struct
{
    SHORT Type, Whence;
    LONGLONG Start, Length;
    LONG Pid;
} LX_FLOCK;
#ifdef _M_IX86
#include <poppack.h>
#endif

static LONG
LockKey(LX_FILE *File, LX_FILE_KEY *Key)
{
    if (File->Type == LxMemfd)
    {
        Key->Volume = LX_TMP_FILE(File) ? LX_FILE_NODE(File)->Mount : 0;
        Key->Inode = LX_TMP_FILE(File) ? LX_FILE_NODE(File)->Id : LX_MEM_ID(File);
        return 0;
    }
    if (File->Type != LxRegular || !File->Handle)
        return -9;
    return LxError(FileKey(File->Handle, Key));
}

VOID
LxUnlockProcess(ULONG Pid, LX_FILE_KEY *Key)
{
    ULONG i;

    LxIpcLock();
    for (i = LxSessionFiles->Records; i--;)
    {
        LX_RECORD *Entry = &LxSessionFiles->Record[i];
        if (Entry->Pid == Pid && (!Key || SameKey(Key, &Entry->Key)))
        {
            *Entry = LxSessionFiles->Record[--LxSessionFiles->Records];
            LxNotify();
        }
    }
    LxIpcUnlock();
}

static VOID
CloseDescriptor(LX_FILE *File)
{
    LX_FILE_KEY Key;
    if (File && LxSessionFiles->Records && !LockKey(File, &Key))
        LxUnlockProcess(LxGetPid(), &Key);
    LxRelease(File);
}

static BOOLEAN
SameOwner(LX_RECORD *Left, LX_RECORD *Right)
{
    return Left->Pid == Right->Pid && Left->Description == Right->Description;
}

/* Keep one disjoint set of inclusive intervals per owner. Check capacity
 * before cutting out the old range so ENOLCK leaves every lock intact. */
static LONG
ReplaceRecord(LX_RECORD *Request)
{
    ULONG i, Count = LxSessionFiles->Records;
    LX_RECORD *Entry;

    for (i = 0; i < LxSessionFiles->Records; ++i)
    {
        Entry = &LxSessionFiles->Record[i];
        if (!SameKey(&Entry->Key, &Request->Key) || !SameOwner(Entry, Request))
            continue;
        if (Entry->Type == Request->Type && Entry->Start - 1 <= Request->End &&
            Request->Start - 1 <= Entry->End)
        {
            Request->Start = min(Request->Start, Entry->Start);
            Request->End = max(Request->End, Entry->End);
        }
    }
    for (i = 0; i < LxSessionFiles->Records; ++i)
    {
        Entry = &LxSessionFiles->Record[i];
        if (SameKey(&Entry->Key, &Request->Key) && SameOwner(Entry, Request) &&
            Entry->Start <= Request->End && Request->Start <= Entry->End)
            Count += (Entry->Start < Request->Start) + (Entry->End > Request->End) - 1;
    }
    if (Count + (Request->Type != LX_UNLOCK_RANGE) > RTL_NUMBER_OF(LxSessionFiles->Record))
        return -37;
    for (i = LxSessionFiles->Records; i--;)
    {
        Entry = &LxSessionFiles->Record[i];
        if (!SameKey(&Entry->Key, &Request->Key) || !SameOwner(Entry, Request) ||
            Entry->Start > Request->End || Request->Start > Entry->End)
            continue;
        if (Entry->Start < Request->Start)
        {
            if (Entry->End > Request->End)
            {
                LX_RECORD *Tail = &LxSessionFiles->Record[LxSessionFiles->Records++];
                *Tail = *Entry;
                Tail->Start = Request->End + 1;
            }
            Entry->End = Request->Start - 1;
        }
        else if (Entry->End > Request->End)
            Entry->Start = Request->End + 1;
        else
            *Entry = LxSessionFiles->Record[--LxSessionFiles->Records];
    }
    if (Request->Type != LX_UNLOCK_RANGE)
        LxSessionFiles->Record[LxSessionFiles->Records++] = *Request;
    LxNotify();
    return 0;
}

static LONG
RecordLock(LX_FILE *File, ULONG Command, PVOID User)
{
    LX_RECORD Request = {0}, Conflict;
    LX_FLOCK Lock;
    LX_WAIT_SET Set;
    LARGE_INTEGER Base = {0};
    BOOLEAN Ofd = Command >= 36, Query, Block;
    LONG Result;
    ULONG i;
#ifdef _M_IX86
    LX_FLOCK32 Narrow;
    BOOLEAN Legacy = Command < 12;
    if (Legacy)
    {
        if (!FileCopyIn(&Narrow, User, sizeof(Narrow)))
            return -14;
        Lock.Type = Narrow.Type;
        Lock.Whence = Narrow.Whence;
        Lock.Start = Narrow.Start;
        Lock.Length = Narrow.Length;
        Lock.Pid = Narrow.Pid;
    }
    else
#endif
    if (!FileCopyIn(&Lock, User, sizeof(Lock)))
        return -14;
    Query = Command == 5 || Command == 12 || Command == 36;
    Block = Command == 7 || Command == 14 || Command == 38;
    if ((Ofd && Lock.Pid) || Lock.Type < 0 || Lock.Type > (Query ? LX_WRITE_LOCK : LX_UNLOCK_RANGE) ||
        Lock.Whence < 0 || Lock.Whence > 2)
        return -22;
    if ((File->Flags & LX_O_PATH) ||
        (!Query && ((Lock.Type == LX_WRITE_LOCK && !(File->Flags & LX_O_ACCMODE)) ||
                    (Lock.Type == LX_READ_LOCK && (File->Flags & LX_O_WRONLY)))))
        return -9;
    Result = LockKey(File, &Request.Key);
    if (Result)
        return Result;
    if (Lock.Whence)
    {
        if (File->Type == LxMemfd)
            Base.QuadPart = Lock.Whence == 1 ? File->State->Offset : LX_FILE_SIZE(File);
        else
        {
            Result = LxError(QueryPosition(File, Lock.Whence, &Base));
            if (Result)
                return Result;
        }
    }
    if (Lock.Start > MAXLONGLONG - Base.QuadPart)
        return -75;
    Request.Start = Base.QuadPart + Lock.Start;
    if (Request.Start < 0 || Lock.Length < -Request.Start)
        return -22;
    if (Lock.Length < 0)
    {
        Request.End = Request.Start - 1;
        Request.Start += Lock.Length;
    }
    else
    {
        if (Lock.Length - 1 > MAXLONGLONG - Request.Start)
            return -75;
        Request.End = Lock.Length ? Request.Start + (Lock.Length - 1) : MAXLONGLONG;
    }
    Request.Type = Lock.Type;
    Request.Pid = Ofd ? -1 : (LONG)LxGetPid();
    Request.Description = Ofd ? File->Id : 0;
    for (;;)
    {
        LxIpcLock();
        Conflict.Type = LX_UNLOCK_RANGE;
        for (i = LxSessionFiles->Records; i--;)
        {
            LX_RECORD *Entry = &LxSessionFiles->Record[i];
            if (Entry->Description && Entry->Description != File->Id)
            {
                HANDLE Reference = NULL;
                if (LxDescription(Entry->Description, &Reference, FALSE) == STATUS_OBJECT_NAME_NOT_FOUND)
                {
                    *Entry = LxSessionFiles->Record[--LxSessionFiles->Records];
                    continue;
                }
                if (Reference)
                    NtClose(Reference);
            }
            if (Lock.Type != LX_UNLOCK_RANGE && SameKey(&Request.Key, &Entry->Key) &&
                !SameOwner(&Request, Entry) && (Request.Type || Entry->Type) &&
                Request.Start <= Entry->End && Entry->Start <= Request.End &&
                (Conflict.Type == LX_UNLOCK_RANGE || Conflict.Start > Entry->Start))
                Conflict = *Entry;
        }
        if (Query)
        {
            LxIpcUnlock();
            Lock.Type = Conflict.Type;
            if (Lock.Type != LX_UNLOCK_RANGE)
            {
                Lock.Whence = 0;
                Lock.Start = Conflict.Start;
                Lock.Length = Conflict.End == MAXLONGLONG ? 0 : Conflict.End - Conflict.Start + 1;
                Lock.Pid = Conflict.Pid;
            }
#ifdef _M_IX86
            if (Legacy)
            {
                if (Lock.Start > MAXLONG || Lock.Length > MAXLONG)
                    return -75;
                Narrow.Type = Lock.Type;
                Narrow.Whence = Lock.Whence;
                Narrow.Start = Lock.Start;
                Narrow.Length = Lock.Length;
                Narrow.Pid = Lock.Pid;
                return FileCopyOut(User, &Narrow, sizeof(Narrow));
            }
#endif
            return FileCopyOut(User, &Lock, sizeof(Lock));
        }
        if (Conflict.Type == LX_UNLOCK_RANGE || !Block)
        {
            Result = Conflict.Type == LX_UNLOCK_RANGE ? ReplaceRecord(&Request) : -11;
            LxIpcUnlock();
            return Result;
        }
        LxBeginWait(&Set, TRUE);
        LxIpcUnlock();
        Result = LxWaitSet(&Set, 1000000);
        if (Result)
            return Result;
    }
}

static LONG
Fcntl(ULONG Fd, ULONG Command, ULONG_PTR Value)
{
    LONG Result = -9;
    LX_FILE *File;

    if (Command == 0 || Command == 1030)
        return Dup(Fd, Value, FALSE, Command ? LX_O_CLOEXEC : 0);
    if (Command == 1 || Command == 2)
    {
        LX_LOCK(TableLock);
        if (Fd < Capacity && Table[Fd].File)
        {
            if (Command == 2)
                Table[Fd].CloseOnExec = Value & 1;
            Result = Command == 1 ? Table[Fd].CloseOnExec : 0;
        }
        LX_UNLOCK(TableLock);
        return Result;
    }
    File = LxLookup(Fd);
    if (!File)
        return -9;
    switch (Command)
    {
        case 3:
            Result = File->State && !LX_PTY(File) ? File->State->Flags : File->Flags;
            break;
        case 4:
            Result = SetFlags(File, Value);
            break;
        case 5:
        case 6:
        case 7:
#ifdef _M_IX86
        case 12:
        case 13:
        case 14:
#endif
        case 36:
        case 37:
        case 38:
            Result = RecordLock(File, Command, (PVOID)Value);
            break;
        case 1033:
        case 1034:
            Result = LxSeals(File, Command, Value);
            break;
        case 1032:
        {
            FILE_PIPE_LOCAL_INFORMATION Info;
            IO_STATUS_BLOCK Io;
            NTSTATUS Status;

            if (File->Type != LxPipe)
                break;
            Status = NtQueryInformationFile(File->Handle, &Io, &Info, sizeof(Info), FilePipeLocalInformation);
            Result = NT_SUCCESS(Status) ? Info.InboundQuota : Error(Status);
            break;
        }
        default:
            Result = -22;
    }
    LxRelease(File);
    return Result;
}

static NTSTATUS
QueryPosition(LX_FILE *File, ULONG Whence, PLARGE_INTEGER Offset)
{
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Info;
    NTSTATUS Status;

    if (Whence == 1)
        return NtQueryInformationFile(File->Handle, &Io, Offset, sizeof(*Offset), FilePositionInformation);
    if (Whence == 2)
    {
        Status = NtQueryInformationFile(File->Handle, &Io, &Info, sizeof(Info), FileStandardInformation);
        if (NT_SUCCESS(Status))
            *Offset = Info.EndOfFile;
        return Status;
    }
    Offset->QuadPart = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS
SetPosition(LX_FILE *File, PLARGE_INTEGER Offset)
{
    IO_STATUS_BLOCK Io;
    return NtSetInformationFile(File->Handle, &Io, Offset, sizeof(*Offset), FilePositionInformation);
}

static NTSTATUS
MountEntry(LX_FILE *File, PCWSTR Name, ULONG Inode)
{
    LX_DIRECTORY_ENTRY *Entry = File->Entry;

    Entry->FileNameLength = wcslen(Name) * sizeof(WCHAR);
    RtlCopyMemory(Entry->FileName, Name, Entry->FileNameLength);
    Entry->FileId.QuadPart = Inode;
    Entry->FileAttributes = FILE_ATTRIBUTE_DIRECTORY;
    File->Pending = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS
NextDrive(LX_FILE *File)
{
    PROCESS_DEVICEMAP_INFORMATION Map;
    ULONG Letter, Index = 2;
    WCHAR Name[] = L"a";
    NTSTATUS Status;

    if (!File->Position)
        return MountEntry(File, L".", 2);
    if (File->Position == 1)
        return MountEntry(File, L"..", 1);

    /* The per-process DOS device map accounts for local drive mappings. */
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessDeviceMap, &Map, sizeof(Map.Query), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Letter = 0; Letter < 26; ++Letter)
    {
        if (!(Map.Query.DriveMap & (1UL << Letter)))
            continue;
        if (Index++ == File->Position)
        {
            Name[0] += Letter;
            return MountEntry(File, Name, Letter + 3);
        }
    }
    return STATUS_NO_MORE_FILES;
}

static NTSTATUS
NextEntry(LX_FILE *File)
{
    static PCWSTR const Mounts[] = {L"mnt", L"proc", L"sys", L"dev", L"run", L"tmp"};
    BOOLEAN IsRoot = File->Path && !wcscmp(File->Path, L"/");
    BOOLEAN Restart = File->Position == (IsRoot ? RTL_NUMBER_OF(Mounts) : 0);
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (File->Pending)
        return STATUS_SUCCESS;
    if (!File->Entry)
    {
        File->Entry = Allocate(LX_ENTRY_SIZE);
        if (!File->Entry)
            return STATUS_NO_MEMORY;
    }
    if (LX_TMP_FILE(File))
    {
        WCHAR Name[256];
        ULONGLONG Id;
        ULONG Type;
        Status = LxTmpEntry(File, Name, &Type, &Id);
        if (!NT_SUCCESS(Status))
            return Status;
        MountEntry(File, Name, Id);
        File->Entry->FileId.QuadPart = Id;
        File->Entry->FileIndex = Type;
        return STATUS_SUCCESS;
    }
    if (!File->Handle && LxVirtualFs(File->Path))
    {
        WCHAR Name[64];
        ULONG Type;
        Status = LxVirtualEntry(File, Name, &Type);
        if (!NT_SUCCESS(Status))
            return Status;
        MountEntry(File, Name, File->Position + 1);
        File->Entry->FileIndex = Type;
        return STATUS_SUCCESS;
    }
    if (!File->Handle)
        return NextDrive(File);
    if (IsRoot && File->Position < RTL_NUMBER_OF(Mounts))
        return MountEntry(File, Mounts[File->Position], File->Position + 2);
Next:
    if (!File->BasicEntries)
    {
        Status = NtQueryDirectoryFile(
            File->Handle, NULL, NULL, NULL, &Io, File->Entry, LX_ENTRY_SIZE, FileIdFullDirectoryInformation, TRUE, NULL,
            Restart);
        Status = Finish(File->Handle, Status, &Io);
        File->BasicEntries = Status == STATUS_INVALID_INFO_CLASS || Status == STATUS_NOT_IMPLEMENTED ||
                             Status == STATUS_INVALID_PARAMETER || Status == STATUS_NOT_SUPPORTED;
    }
    if (File->BasicEntries)
    {
        PFILE_DIRECTORY_INFORMATION Basic = (PFILE_DIRECTORY_INFORMATION)File->Entry;
        Status = NtQueryDirectoryFile(
            File->Handle, NULL, NULL, NULL, &Io, Basic, LX_ENTRY_SIZE, FileDirectoryInformation, TRUE, NULL, Restart);
        Status = Finish(File->Handle, Status, &Io);
        if (NT_SUCCESS(Status))
        {
            if (Basic->FileNameLength > LX_ENTRY_SIZE - FIELD_OFFSET(LX_DIRECTORY_ENTRY, FileName))
                return STATUS_NAME_TOO_LONG;
            RtlMoveMemory(File->Entry->FileName, Basic->FileName, Basic->FileNameLength);
            File->Entry->FileId.QuadPart = Basic->FileIndex ? Basic->FileIndex : File->Position + 1;
        }
    }
    if (IsRoot && NT_SUCCESS(Status))
    {
        for (ULONG i = 0; i < RTL_NUMBER_OF(Mounts); ++i)
        {
            ULONG Length = wcslen(Mounts[i]);
            if (File->Entry->FileNameLength == Length * sizeof(WCHAR) &&
                !wcsncmp(File->Entry->FileName, Mounts[i], Length))
            {
                Restart = FALSE;
                goto Next;
            }
        }
    }
    File->Pending = NT_SUCCESS(Status);
    return Status;
}

static LONG_PTR
Seek(ULONG Fd, LONGLONG Offset, ULONG Whence, PLONGLONG Result)
{
    LX_FILE *File = LxLookup(Fd);
    LARGE_INTEGER Base;
    NTSTATUS Status = STATUS_SUCCESS;
    LONG_PTR Value;

    if (!File)
        return -9;
    if (File->Type >= LxSocket && File->Type <= LxPtySlave)
    {
        Value = File->Type == LxMemfd ? LxMemSeek(File, Offset, Whence, Result) : -29;
        LxRelease(File);
        return Value;
    }
    LX_LOCK(File->Lock);
    if (File->Flags & LX_O_PATH)
        Value = -9;
    else if (File->Type == LxPipe || File->Type == LxTerminal || File->Type == LxEvdev || File->Type == LxDrmCard || File->Type == LxSurface)
        Value = -29;
    else if (Whence > 2 || (File->Type == LxDirectory && Whence == 2))
        Value = -22;
    else
    {
        Base.QuadPart = 0;
        if (File->Type == LxRegular)
            Status = QueryPosition(File, Whence, &Base);
        else if (File->Type == LxVirtualFile)
            Base.QuadPart = Whence == 1 ? File->Position : 0;
        else if (File->Type == LxDirectory && Whence == 1)
            Base.QuadPart = File->Position;
        else if (File->Type != LxDirectory)
            Offset = 0;
        if (!NT_SUCCESS(Status))
            Value = Error(Status);
        else if (Offset < -Base.QuadPart || Offset > MAXLONGLONG - Base.QuadPart)
            Value = -22;
        else if (!Result && Offset + Base.QuadPart > MAXLONG_PTR)
            Value = -75;
        else
        {
            Base.QuadPart += Offset;
            if (File->Type == LxDirectory)
            {
                if ((ULONGLONG)Base.QuadPart < File->Position || Base.QuadPart == 0)
                {
                    File->Position = 0;
                    File->Pending = FALSE;
                }
                while (File->Position < (ULONGLONG)Base.QuadPart)
                {
                    Status = NextEntry(File);
                    if (!NT_SUCCESS(Status))
                        break;
                    File->Pending = FALSE;
                    ++File->Position;
                }
            }
            else if (File->Type == LxRegular)
                Status = SetPosition(File, &Base);
            else if (File->Type == LxVirtualFile)
                File->Position = Base.QuadPart;
            Value = !NT_SUCCESS(Status) ? Error(Status)
                    : Result            ? FileCopyOut(Result, &Base, sizeof(Base))
                                        : (LONG_PTR)Base.QuadPart;
        }
    }
    LX_UNLOCK(File->Lock);
    LxRelease(File);
    return Value;
}

static LONG_PTR
GetDents(ULONG Fd, PUCHAR Buffer, ULONG Size, BOOLEAN Wide)
{
    LX_FILE *File = LxLookup(Fd);
    LX_DIRECTORY_ENTRY *Entry;
    PUCHAR Record;
    ULONG Used = 0, Length, NameOffset, Alignment, Type;
    LONG ErrorCode = 0;
    ULONGLONG Inode;
    NTSTATUS Status;

    if (!File)
        return -9;
    if (File->Type != LxDirectory || (File->Flags & LX_O_PATH))
    {
        ErrorCode = File->Flags & LX_O_PATH ? -9 : -20;
        LxRelease(File);
        return ErrorCode;
    }
    NameOffset = Wide ? 19 : 2 * sizeof(ULONG_PTR) + 2;
    Alignment = Wide ? 8 : sizeof(ULONG_PTR);
    Record = Allocate(32 + 3 * LX_PATH_MAX);
    if (!Record)
    {
        LxRelease(File);
        return -12;
    }
    LX_LOCK(File->Lock);
    while (Used < Size || !Used)
    {
        Status = NextEntry(File);
        if (Status == STATUS_NO_MORE_FILES || Status == STATUS_NO_SUCH_FILE)
            break;
        if (!NT_SUCCESS(Status))
        {
            ErrorCode = Error(Status);
            break;
        }
        Entry = File->Entry;
        Status = RtlUnicodeToUTF8N(
            (PCHAR)Record + NameOffset, 3 * LX_PATH_MAX, &Length, Entry->FileName, Entry->FileNameLength);
        if (!NT_SUCCESS(Status))
        {
            ErrorCode = Error(Status);
            break;
        }
        Length += NameOffset;
        RtlZeroMemory(Record + Length, Alignment + 1);
        Length = (Length + (Wide ? 1 : 2) + Alignment - 1) & ~(Alignment - 1);
        if (Length > Size - Used)
        {
            ErrorCode = -22;
            break;
        }
        /* FAT uses zero for its root. Linux directory readers skip inode zero. */
        Inode = Entry->FileId.QuadPart ? Entry->FileId.QuadPart : 1;
        Type = !File->Handle && (LX_TMP_FILE(File) || LxVirtualFs(File->Path)) ? Entry->FileIndex :
               Entry->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? 10 :
               Entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY ? 4 : 8;
        if (Wide)
        {
            ((PULONGLONG)Record)[0] = Inode;
            ((PULONGLONG)Record)[1] = File->Position + 1;
            *(PUSHORT)(Record + 16) = Length;
            Record[18] = Type;
        }
        else
        {
            ((PULONG_PTR)Record)[0] = Inode;
            ((PULONG_PTR)Record)[1] = File->Position + 1;
            *(PUSHORT)(Record + 2 * sizeof(ULONG_PTR)) = Length;
            Record[Length - 1] = Type;
        }
        ErrorCode = FileCopyOut(Buffer + Used, Record, Length);
        if (ErrorCode)
            break;
        Used += Length;
        File->Pending = FALSE;
        ++File->Position;
    }
    LX_UNLOCK(File->Lock);
    LxRelease(File);
    Free(Record);
    return Used ? (LONG_PTR)Used : ErrorCode;
}

static NTSTATUS
DeviceControl(HANDLE Handle, ULONG Code, PVOID Input, ULONG InSize, PVOID Output, ULONG OutSize)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status = NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, Code, Input, InSize, Output, OutSize);
    return Finish(Handle, Status, &Io);
}

static LONG
WriteTerminal(HANDLE Handle, DEVICE_TYPE Device, PCSTR Buffer, ULONG Size)
{
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Offset = {0};
    WCHAR Wide[512];
    CHAR Bytes[512];
    ULONG Length, Count, Used = 0, Index, Source;
    NTSTATUS Status;

    while (Used < Size)
    {
        Count = min(Size - Used, sizeof(Bytes) / 2);
        if (!FileCopyIn(Bytes, Buffer + Used, Count))
            return Used ? (LONG)Used : -14;
        if (Device == FILE_DEVICE_SCREEN && Count < Size - Used)
        {
            Index = Count - 1;
            while (Index && (Bytes[Index] & 0xc0) == 0x80)
                --Index;
            if (Index && (UCHAR)Bytes[Index] >= 0xc0 &&
                Count - Index < ((UCHAR)Bytes[Index] < 0xe0   ? 2
                                 : (UCHAR)Bytes[Index] < 0xf0 ? 3
                                                              : 4))
                Count = Index;
        }
        Length = Count;
        if ((Termios.Output & 5) == 5)
        {
            for (Index = 0; Index < Count; ++Index)
                if (Bytes[Index] == '\n')
                    ++Length;
            Index = Length;
            Source = Count;
            while (Source)
            {
                Bytes[--Index] = Bytes[--Source];
                if (Bytes[Source] == '\n')
                    Bytes[--Index] = '\r';
            }
        }
        if (Device == FILE_DEVICE_SCREEN)
        {
            Status = RtlUTF8ToUnicodeN(Wide, sizeof(Wide), &Length, Bytes, Length);
            if (NT_SUCCESS(Status))
                Status = DeviceControl(Handle, IOCTL_CONSOLE_WRITE_UNICODE, Wide, Length, NULL, 0);
        }
        else
        {
            Status = STATUS_SUCCESS;
            Index = 0;
            while (Index < Length)
            {
                Status = NtWriteFile(Handle, NULL, NULL, NULL, &Io, Bytes + Index, Length - Index, &Offset, NULL);
                Status = Finish(Handle, Status, &Io);
                if (!NT_SUCCESS(Status) || !Io.Information)
                {
                    if (NT_SUCCESS(Status))
                        Status = STATUS_IO_DEVICE_ERROR;
                    break;
                }
                Index += Io.Information;
            }
        }
        if (!NT_SUCCESS(Status))
            return Used ? (LONG)Used : Error(Status);
        Used += Count;
    }
    return Used;
}

/* Keyboard class handles are synchronous. Keep at most one key read pending
 * across timed waits so polling does not discard a translated key. */

static WCHAR Key;
static NTSTATUS KeyStatus;
static CHAR InputLine[4096];
static ULONG InputLength, ReadyBytes;
static BOOLEAN EndOfInput;

static ULONG NTAPI
ReadKey(PVOID Context)
{
    KeyStatus = NtConReadKey(&Key);
    return KeyStatus;
}

static LONG
ReadTerminalByte(BOOLEAN Wait, PCHAR Bytes)
{
    static const PCSTR Escape[] = {"\033[D", "\033[C", "\033[A", "\033[B", "\033[H", "\033[F", "\033[3~"};
    NTSTATUS Status;
    LARGE_INTEGER Zero = {0};
    SERIAL_STATUS State;
    IO_STATUS_BLOCK Io;
    ULONG Length;

    if (DeviceType(ConsoleInput) == FILE_DEVICE_SERIAL_PORT)
    {
        do
        {
            if (!Wait)
            {
                Status = DeviceControl(ConsoleInput, IOCTL_SERIAL_GET_COMMSTATUS, NULL, 0, &State, sizeof(State));
                if (!NT_SUCCESS(Status))
                    return Error(Status);
                if (!State.AmountInInQueue)
                    return -11;
            }
            Status = NtReadFile(ConsoleInput, NULL, NULL, NULL, &Io, Bytes, 1, &Zero, NULL);
            Status = Finish(ConsoleInput, Status, &Io);
            if (!NT_SUCCESS(Status))
                return Error(Status);
        } while (Status == STATUS_TIMEOUT || !Io.Information);
        return 1;
    }
    if (!KeyThread && Wait)
        KeyStatus = NtConReadKey(&Key);
    else
    {
        if (!KeyThread)
        {
            Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, ReadKey, NULL, &KeyThread, NULL);
            if (!NT_SUCCESS(Status))
                return Error(Status);
        }
        do
        {
            Status = NtWaitForSingleObject(KeyThread, TRUE, Wait ? NULL : &Zero);
            if ((Status == STATUS_ALERTED || Status == STATUS_USER_APC) && LxInterrupted())
                return -4;
        } while (Status == STATUS_ALERTED || Status == STATUS_USER_APC);
        if (Status == STATUS_TIMEOUT)
            return -11;
        if (!NT_SUCCESS(Status))
            return Error(Status);
        NtClose(KeyThread);
        KeyThread = NULL;
    }
    if (!NT_SUCCESS(KeyStatus))
        return Error(KeyStatus);
    if (Key >= NTCON_KEY_LEFT && Key <= NTCON_KEY_DELETE)
    {
        PCSTR Sequence = Escape[Key - NTCON_KEY_LEFT];
        Length = strlen(Sequence);
        RtlCopyMemory(Bytes, Sequence, Length);
    }
    else
    {
        Status = RtlUnicodeToUTF8N(Bytes, 4, &Length, &Key, sizeof(Key));
        if (!NT_SUCCESS(Status))
            return Error(Status);
    }
    return Length;
}

LONGLONG
LxMonotonicTime(VOID)
{
    LARGE_INTEGER Time;

    do
    {
        Time.HighPart = SharedUserData->InterruptTime.High1Time;
        Time.LowPart = SharedUserData->InterruptTime.LowPart;
    } while (Time.HighPart != SharedUserData->InterruptTime.High2Time);
    return Time.QuadPart;
}

static LONG
FillInput(BOOLEAN Wait, ULONG Size)
{
    CHAR Bytes[4];
    LONG Count;
    BOOLEAN Canonical = !!(Termios.Local & 2);
    BOOLEAN Echo = !!(Termios.Local & 8);
    DEVICE_TYPE Device = DeviceType(ConsoleOutput);
    ULONG Minimum = min(Size, Termios.Chars[6]);
    BOOLEAN Timed = !Canonical && Termios.Chars[5];
    LARGE_INTEGER Delay, Now;
    LONGLONG End = 0;

    if (Device != FILE_DEVICE_SCREEN && Device != FILE_DEVICE_SERIAL_PORT)
        Echo = FALSE;
    Delay.QuadPart = -100000;
    if (!Canonical && InputLength)
        ReadyBytes = InputLength;
    while (!ReadyBytes && !EndOfInput)
    {
        BOOLEAN Timeout = Timed && (!Minimum || InputLength);
        Count = ReadTerminalByte(Wait && !Timeout && (Canonical || InputLength < Minimum), Bytes);
        if (Count <= 0)
        {
            if (Count == -11 && Wait && Timeout)
            {
                Now.QuadPart = LxMonotonicTime();
                if (!End)
                    End = Now.QuadPart + Termios.Chars[5] * 1000000;
                if (Now.QuadPart < End)
                {
                    NtDelayExecution(FALSE, &Delay);
                    continue;
                }
            }
            if (Canonical || Count != -11)
                return Count;
            ReadyBytes = InputLength;
            return !InputLength && !Wait ? -11 : 0;
        }
        End = 0;
        if (Bytes[0] == '\r' && (Termios.Input & 0x80))
            continue;
        if (Bytes[0] == '\r' && (Termios.Input & 0x100))
            Bytes[0] = '\n';
        else if (Bytes[0] == '\n' && (Termios.Input & 0x40))
            Bytes[0] = '\r';
        if (Canonical)
        {
            if (Bytes[0] && Bytes[0] == Termios.Chars[4])
            {
                EndOfInput = !InputLength;
                ReadyBytes = InputLength;
                break;
            }
            if (Bytes[0] == '\b' || Bytes[0] == Termios.Chars[2] || Bytes[0] == Termios.Chars[3])
            {
                while (InputLength)
                {
                    while (--InputLength && (InputLine[InputLength] & 0xc0) == 0x80)
                        ;
                    if (Echo)
                        WriteTerminal(ConsoleOutput, Device, "\b \b", 3);
                    if (Bytes[0] != Termios.Chars[3])
                        break;
                }
                continue;
            }
            if (InputLength + Count >= sizeof(InputLine) && Bytes[0] != '\n')
                continue;
        }
        if (Echo)
            WriteTerminal(ConsoleOutput, Device, Bytes, Count);
        RtlCopyMemory(InputLine + InputLength, Bytes, Count);
        InputLength += Count;
        if ((Canonical && (Bytes[0] == '\n' || (Bytes[0] && Bytes[0] == Termios.Chars[11]))) ||
            (!Canonical && (InputLength >= Minimum || !Wait)))
            ReadyBytes = InputLength;
    }
    return 0;
}

static LONG
ReadTerminal(PVOID Buffer, ULONG Size, BOOLEAN Wait)
{
    LONG Result;
    ULONG Count;

    LX_LOCK(InputLock);
    Result = FillInput(Wait, Size);
    if (!Result)
    {
        Count = min(Size, ReadyBytes);
        if (Count && FileCopyOut(Buffer, InputLine, Count))
            Result = -14;
        else
        {
            EndOfInput = FALSE;
            InputLength -= Count;
            ReadyBytes -= Count;
            RtlMoveMemory(InputLine, InputLine + Count, InputLength);
            Result = Count;
        }
    }
    LX_UNLOCK(InputLock);
    return Result;
}

static LONG
Transfer(LX_FILE *File, PVOID Buffer, ULONG Count, BOOLEAN Write, PLARGE_INTEGER Offset)
{
    LARGE_INTEGER End;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Done;
    static const UCHAR Zeros[PAGE_SIZE];

    if (!Count)
        return 0;
    /* NtReadFile already probes the entire destination for write access. */
    if (File->Type != LxNull && (Write || File->Type != LxRegular) &&
        !LxAccessible(Buffer, Count, !Write))
        return -14;
    if (File->Type == LxTerminal)
    {
        if (Write)
        {
            HANDLE Output = File->Device == FILE_DEVICE_KEYBOARD ? ConsoleOutput : File->Handle;
            return WriteTerminal(Output, DeviceType(Output), Buffer, Count);
        }
        return ReadTerminal(Buffer, Count, !(File->Flags & LX_O_NONBLOCK));
    }
    if (File->Type == LxRandom || File->Type == LxUrandom)
    {
        if (Write)
            return -95;
        Status = NtDeviceIoControlFile(
            File->Handle, NULL, NULL, NULL, &Io, IOCTL_KSEC_RANDOM_FILL_BUFFER, NULL, 0, Buffer, Count);
        Status = Finish(File->Handle, Status, &Io);
        return NT_SUCCESS(Status) ? (LONG)Io.Information : Error(Status);
    }
    if (LX_PTY(File))
        return LxPtyTransfer(File, Buffer, Count, Write);
    if (File->Type == LxSurface)
        return Write ? -22 : LxSurfaceRead(File, Buffer, Count);
    if (File->Type == LxDrmCard)
        return Write ? -22 : LxDrmRead(File, Buffer, Count);
    if (File->Type == LxEvdev)
        return Write ? -22 : LxInputRead(File, Buffer, Count);
    if (File->Type == LxVirtualFile)
        return Write ? LxInputWrite(File->Path, Buffer, Count) : LxVirtualRead(File, Buffer, Count, Offset);
    if (File->Type == LxFull && Write)
        return -28;
    if (File->Type == LxNull || File->Type == LxZero || File->Type == LxFull)
    {
        if (Write)
            return Count;
        if (File->Type == LxNull)
            return 0;
        for (Done = 0; Done < Count; Done += sizeof(Zeros))
            if (FileCopyOut((PUCHAR)Buffer + Done, Zeros, min(Count - Done, sizeof(Zeros))))
                return Done ? (LONG)Done : -14;
        return Count;
    }

    if (Write && (File->Flags & LX_O_APPEND) && File->Type == LxRegular)
    {
        End.QuadPart = -1;
        Offset = &End;
    }
    for (;;)
    {
        if (File->Type == LxPipe && LxInterrupted())
            return -4;
        if (Write)
            Status = NtWriteFile(File->Handle, NULL, NULL, NULL, &Io, Buffer, Count, Offset, NULL);
        else
            Status = NtReadFile(File->Handle, NULL, NULL, NULL, &Io, Buffer, Count, Offset, NULL);
        Status = Finish(File->Handle, Status, &Io);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC || Status == STATUS_CANCELLED)
        {
            if (LxInterrupted())
                return -4;
            continue;
        }
        break;
    }
    if (!Write && (Status == STATUS_PIPE_BROKEN || Status == STATUS_PIPE_CLOSING || Status == STATUS_PIPE_DISCONNECTED))
        return 0;
    if (!NT_SUCCESS(Status))
        return Error(Status);
    if (Write && !Io.Information && File->Type == LxPipe && (File->Flags & LX_O_NONBLOCK))
        return -11;
    return Io.Information;
}

/* Submit a pipe or terminal vector as one request. A short read ending on
 * an iovec boundary must not start another blocking read. */
static LONG
StreamVector(LX_FILE *File, LX_IOVEC *User, ULONG Count, BOOLEAN Write)
{
    LX_IOVEC *Vector;
    PUCHAR Data;
    LONG Result;
    ULONG Total = 0, Index, Done = 0;

    Vector = Allocate(Count * sizeof(*Vector));
    if (!Vector)
        return -12;
    if (!FileCopyIn(Vector, User, Count * sizeof(*Vector)))
    {
        Free(Vector);
        return -14;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        if (Vector[Index].Length > MAXLONG_PTR)
        {
            Free(Vector);
            return -22;
        }
        Vector[Index].Length = min(Vector[Index].Length, LX_MAX_RW_COUNT - Total);
        Total += Vector[Index].Length;
    }
    if (!Total)
    {
        Free(Vector);
        return 0;
    }
    Data = Allocate(Total);
    if (!Data)
    {
        Free(Vector);
        return -12;
    }
    if (Write)
    {
        for (Index = 0; Index < Count; ++Index)
        {
            if (Vector[Index].Length && !FileCopyIn(Data + Done, Vector[Index].Base, Vector[Index].Length))
            {
                Result = -14;
                goto Done;
            }
            Done += Vector[Index].Length;
        }
    }
    Result = Transfer(File, Data, Total, Write, NULL);
    if (!Write && Result > 0)
    {
        for (Index = 0; Index < Count && Done < (ULONG)Result; ++Index)
        {
            ULONG Size = min(Vector[Index].Length, Result - Done);
            if (Size && FileCopyOut(Vector[Index].Base, Data + Done, Size))
            {
                Result = Done ? (LONG)Done : -14;
                break;
            }
            Done += Size;
        }
    }
Done:
    Free(Data);
    Free(Vector);
    return Result;
}

static LONG
ReadWrite(ULONG Fd, PVOID Buffer, SIZE_T Size, BOOLEAN Write, BOOLEAN Vector, BOOLEAN Positioned, LONGLONG Offset)
{
    LX_FILE *File = LxLookup(Fd);
    LX_IOVEC Io = {Buffer, Size};
    LARGE_INTEGER Save, Position;
    NTSTATUS Status;
    ULONG Index, Count;
    LONG Total = 0, Result = 0;

    if (!File)
        return -9;
    if ((File->Flags & LX_O_PATH) || (File->Flags & LX_O_ACCMODE) == (Write ? 0 : LX_O_WRONLY))
        Result = -9;
    else if (File->Type == LxDirectory)
        Result = -21;
    else if (Positioned && (File->Type == LxPipe || File->Type == LxTerminal || LX_PTY(File) ||
                            File->Type == LxEvdev || File->Type == LxDrmCard || File->Type == LxSurface))
        Result = -29;
    else if ((Positioned && Offset < 0) || (Vector && Size > 1024))
        Result = -22;
    if (Result)
        goto Done;
    if (File->Type >= LxSocket && File->Type <= LxEpoll)
    {
        Result = LxIpcIo(File, Vector ? Buffer : &Io, Vector ? Size : 1, Write, Positioned, Offset);
        goto Done;
    }
    if (!LX_PTY(File) && File->Type != LxEvdev && File->Type != LxDrmCard)
        LX_LOCK(File->Lock);
    if (Vector && Size > 1 && (File->Type == LxPipe || File->Type == LxTerminal))
    {
        Result = StreamVector(File, Buffer, Size, Write);
        goto Unlock;
    }
    if (Positioned && File->Type == LxRegular)
    {
        Status = QueryPosition(File, 1, &Save);
        if (!NT_SUCCESS(Status))
        {
            Result = Error(Status);
            goto Unlock;
        }
    }
    for (Index = 0; Index < (Vector ? Size : 1); ++Index)
    {
        if (Vector && !FileCopyIn(&Io, (LX_IOVEC *)Buffer + Index, sizeof(Io)))
        {
            Result = -14;
            break;
        }
        Count = min(Io.Length, LX_MAX_RW_COUNT - Total);
        if (Positioned && Offset > MAXLONGLONG - Total)
        {
            Result = -75;
            break;
        }
        Position.QuadPart = Offset + Total;
        Result = Transfer(File, Io.Base, Count, Write, Positioned ? &Position : NULL);
        if (Result < 0)
            break;
        Total += Result;
        if (Result != Count || Total == LX_MAX_RW_COUNT ||
            (Total && (File->Type == LxEvdev || File->Type == LxDrmCard || File->Type == LxSurface)))
            break;
    }
    if (Positioned && File->Type == LxRegular)
        SetPosition(File, &Save);
Unlock:
    if (!LX_PTY(File) && File->Type != LxEvdev && File->Type != LxDrmCard)
        LX_UNLOCK(File->Lock);
    if (Total && File->Type == LxRegular)
        LxFileEvent(File->Path, Write ? LX_IN_MODIFY : LX_IN_ACCESS, FALSE, NULL);
    if (File->Type == LxPipe && Write && Result == -32 && !Total)
        LxBrokenPipe();
    if (File->Type == LxPipe && (Total || Result > 0))
    {
        InterlockedIncrement((PLONG)&File->Sequence);
        LxNotify();
    }
Done:
    LxRelease(File);
    return Total ? Total : Result;
}

static LONG
PipeStatus(LX_FILE *File, PULONG Available)
{
    IO_STATUS_BLOCK Io;
    FILE_PIPE_LOCAL_INFORMATION Info;
    NTSTATUS Status;
    LONG Events = 0;

    Status = NtQueryInformationFile(File->Handle, &Io, &Info, sizeof(Info), FilePipeLocalInformation);
    if (!NT_SUCCESS(Status))
        return File->Flags & LX_O_WRONLY ? LX_POLLERR : LX_POLLHUP;
    *Available = Info.ReadDataAvailable;
    if (File->Flags & LX_O_WRONLY)
    {
        if (Info.NamedPipeState != FILE_PIPE_CONNECTED_STATE)
            Events |= LX_POLLERR;
        if (Info.WriteQuotaAvailable)
            Events |= LX_POLLOUT | LX_POLLWRNORM;
    }
    else
    {
        if (Info.NamedPipeState != FILE_PIPE_CONNECTED_STATE)
            Events |= LX_POLLHUP;
        if (*Available)
            Events |= LX_POLLIN | LX_POLLRDNORM;
    }
    return Events;
}

static LONG
InputStatus(PULONG Available)
{
    LONG Result;

    if (!RtlTryEnterCriticalSection(&InputLock))
        return 0;
    Result = FillInput(FALSE, 1);
    *Available = ReadyBytes;
    Result = Result && Result != -11 ? LX_POLLERR : (ReadyBytes || EndOfInput) ? LX_POLLIN | LX_POLLRDNORM : 0;
    LX_UNLOCK(InputLock);
    return Result;
}

static LONG
Ioctl(ULONG Fd, ULONG Code, PVOID Data)
{
    LX_FILE *File = LxLookup(Fd);
    LONG Result = -25;
    ULONG Value = 0;
    CONSOLE_SCREEN_BUFFER_INFO Info;

    if (!File)
        return -9;
    if (File->Flags & LX_O_PATH)
        Result = -9;
    else if (File->Type == LxTerminal && File->Socket && ((Code >> 8) == 0x56 || (Code >> 8) == 0x4b))
        Result = LxVtControl(File, Code, Data);
    else if (Code == 0x5450 || Code == 0x5451)
        Result = Fcntl(Fd, 2, Code == 0x5451);
    else if (Code == 0x5421)
        Result = !FileCopyIn(&Value, Data, sizeof(Value))
                     ? -14
                     : SetFlags(File, Value ? File->Flags | LX_O_NONBLOCK : File->Flags & ~LX_O_NONBLOCK);
    else if (File->Type == LxMemfd && File->State->DmaBuf && Code == 0x40086200)
    {
        ULONGLONG Flags;
        /* DMA_BUF_IOCTL_SYNC on a coherent, CPU-only section. */
        if (!FileCopyIn(&Flags, Data, sizeof(Flags)))
            Result = -14;
        else if (!(Flags & 3) || (Flags & ~7ULL))
            Result = -22;
        else
        {
            __sync_synchronize();
            Result = 0;
        }
    }
    else if (File->Type == LxSurface)
        Result = LxSurfaceControl(File, Code, Data);
    else if (File->Type == LxDrmCard)
        Result = File->State ? LxDrmControl(File, Code, Data) : -9;
    else if (File->Type == LxEvdev)
        Result = File->State ? LxInputControl(File, Code, Data) : -9;
    else if (LX_PTY(File))
        Result = LxPtyControl(File, Code, Data);
    else if (Code == 0x541b)
    {
        if (File->Type == LxInotify)
            Value = LxInotifyBytes(File, NULL);
        else if (File->Type == LxSocket)
            LxSocketEvents(File, &Value, NULL, NULL);
        else if (File->Type == LxPipe)
            PipeStatus(File, &Value);
        else if (File->Type == LxTerminal)
            InputStatus(&Value);
        else if (File->Type == LxRegular)
        {
            LARGE_INTEGER Position, End;
            if (NT_SUCCESS(QueryPosition(File, 1, &Position)) && NT_SUCCESS(QueryPosition(File, 2, &End)))
                Value = End.QuadPart - Position.QuadPart;
        }
        Result = FileCopyOut(Data, &Value, sizeof(Value));
    }
    else if (File->Type == LxTerminal)
    {
        switch (Code)
        {
            case 0x5401: /* TCGETS */
            case LX_TCGETS2:
                Result = LxReadTermios(&Termios, Code, Data);
                break;
            case 0x5402: /* TCSETS */
            case 0x5403: /* TCSETSW */
            case 0x5404: /* TCSETSF */
            case LX_TCSETS2:
            case LX_TCSETSW2:
            case LX_TCSETSF2:
                LX_LOCK(InputLock);
                Result = LxWriteTermios(&Termios, Code, Data);
                if (!Result && (Code == 0x5404 || Code == LX_TCSETSF2))
                {
                    InputLength = ReadyBytes = 0;
                    EndOfInput = FALSE;
                }
                LX_UNLOCK(InputLock);
                break;
            case 0x5413: /* TIOCGWINSZ */
                if (DeviceType(ConsoleOutput) == FILE_DEVICE_SCREEN &&
                    NT_SUCCESS(DeviceControl(
                        ConsoleOutput, IOCTL_CONSOLE_GET_SCREEN_BUFFER_INFO, NULL, 0, &Info, sizeof(Info))))
                {
                    Window.Rows = Info.dwSize.Y;
                    Window.Columns = Info.dwSize.X;
                }
                Result = FileCopyOut(Data, &Window, sizeof(Window));
                break;
            case 0x5414: /* TIOCSWINSZ */
                Result = FileCopyIn(&Window, Data, sizeof(Window)) ? 0 : -14;
                break;
        }
    }
    LxRelease(File);
    return Result;
}

SHORT
LxReadyEvents(LONG Fd, SHORT Events, LX_WAIT_SET *Set, ULONGLONG Id, PULONG Sequence)
{
    LX_FILE *File;
    ULONG Available;
    SHORT Result;

    if (Fd < 0)
        return 0;
    File = LxLookup(Fd);
    if (Id && (!File || File->Id != Id))
    {
        ULONG Index;

        /* An epoll interest survives closing the registered descriptor
         * while a duplicate still refers to the same open file. */
        LxRelease(File);
        File = NULL;
        LX_LOCK(TableLock);
        for (Index = 0; Index < Capacity; ++Index)
            if (Table[Index].File && Table[Index].File->Id == Id)
            {
                File = Table[Index].File;
                InterlockedIncrement(&File->References);
                break;
            }
        LX_UNLOCK(TableLock);
    }
    if (!File)
        return LX_POLLNVAL;
    if (Sequence)
        *Sequence = File->Sequence;
    if (File->Flags & LX_O_PATH)
        Result = LX_POLLNVAL;
    else if (File->Type == LxSurface)
        Result = LxSurfaceEvents(File, Set);
    else if (File->Type == LxDrmCard)
        Result = LxDrmEvents(File, Sequence);
    else if (File->Type == LxEvdev)
        Result = LxInputEvents(File, Set, Sequence);
    else if (LX_PTY(File))
        Result = LxPtyEvents(File, Sequence);
    else if (File->Type == LxSocket)
        Result = LxSocketEvents(File, &Available, Sequence, Set);
    else if (File->Type == LxInotify)
        Result = LxInotifyBytes(File, Sequence) ? LX_POLLIN | LX_POLLRDNORM : 0;
    else if (File->Type == LxSignal)
        Result = LxSignalEvents(File, Sequence);
    else if (File->Type == LxEpoll)
        Result = LxEpollEvents(File, Set, Sequence);
    else if (File->Type == LxTimer || File->Type == LxEvent)
    {
        Result = LxIpcEvents(File, Sequence, Events & (LX_POLLIN | LX_POLLRDNORM) ? Set : NULL);
    }
    else if (File->Type == LxPipe)
    {
        Set->Rescan = TRUE;
        Result = PipeStatus(File, &Available);
    }
    else if (File->Type == LxTerminal)
    {
        Set->Rescan = TRUE;
        Result = LX_POLLOUT | LX_POLLWRNORM;
        if ((Events & (LX_POLLIN | LX_POLLRDNORM)) && !(File->Flags & LX_O_WRONLY))
            Result |= InputStatus(&Available);
    }
    else
        Result = LX_POLLIN | LX_POLLOUT | LX_POLLRDNORM | LX_POLLWRNORM;
    LxRelease(File);
    return Result & (Events | LX_POLLERR | LX_POLLHUP | LX_POLLNVAL);
}

LONG
LxReadTimeout(PVOID Buffer, BOOLEAN Wide, BOOLEAN Nano, PLONGLONG Timeout)
{
    LONGLONG Values[2];
    LONG Small[2];

    if (!Buffer)
    {
        *Timeout = -1;
        return 0;
    }
    if (Wide)
    {
        if (!FileCopyIn(Values, Buffer, sizeof(Values)))
            return -14;
    }
    else
    {
        if (!FileCopyIn(Small, Buffer, sizeof(Small)))
            return -14;
        Values[0] = Small[0];
        Values[1] = Small[1];
    }
    if (Values[0] < 0 || Values[1] < 0 || Values[1] >= (Nano ? 1000000000 : 1000000))
        return -22;
    *Timeout = Values[0] >= MAXLONGLONG / 10000000
                   ? MAXLONGLONG
                   : Values[0] * 10000000 + (Nano ? (Values[1] + 99) / 100 : Values[1] * 10);
    return 0;
}

static LONG
SelectFiles(LONG Count, PUCHAR ReadSet, PUCHAR WriteSet, PUCHAR ExceptSet, PVOID Time, BOOLEAN Wide, BOOLEAN Nano)
{
    PUCHAR Sets[] = {ReadSet, WriteSet, ExceptSet};
    SHORT Masks[] = {LX_POLLIN | LX_POLLHUP | LX_POLLERR, LX_POLLOUT | LX_POLLERR, 2};
    LONG Result;
    ULONG Fd, Index, Size;
    LONGLONG Start, Timeout, Remaining;
    LX_WAIT_SET Set;
    PUCHAR Input, Output;

    if (Count < 0)
        return -22;
    Result = LxReadTimeout(Time, Wide, Nano, &Timeout);
    if (Result)
        return Result;
    Size = (((ULONG)Count + 8 * sizeof(ULONG_PTR) - 1) / (8 * sizeof(ULONG_PTR))) * sizeof(ULONG_PTR);
    Input = Allocate(max(6 * Size, 1));
    if (!Input)
        return -12;
    Output = Input + 3 * Size;
    for (Index = 0; Index < 3; ++Index)
    {
        if (Sets[Index] && !FileCopyIn(Input + Index * Size, Sets[Index], Size))
        {
            Free(Input);
            return -14;
        }
    }
    Start = LxMonotonicTime();
    for (;;)
    {
        LxBeginWait(&Set, Timeout != 0);
        for (Fd = 0; Fd < (ULONG)Count; ++Fd)
        {
            UCHAR Bit = 1 << (Fd & 7);
            SHORT Events = 0;
            ULONG Byte = Fd / 8;

            for (Index = 0; Index < 3; ++Index)
                if (Input[Byte + Index * Size] & Bit)
                    Events |= Masks[Index];
            if (!Events)
                continue;
            Events = LxReadyEvents(Fd, Events, &Set, 0, NULL);
            if (Events & LX_POLLNVAL)
            {
                LxWaitSet(&Set, 0);
                Free(Input);
                return -9;
            }
            for (Index = 0; Index < 3; ++Index)
            {
                if ((Events & Masks[Index]) && (Input[Byte + Index * Size] & Bit))
                {
                    Output[Byte + Index * Size] |= Bit;
                    ++Result;
                }
            }
        }
        Remaining = Timeout < 0 ? MAXLONGLONG : Timeout - (LxMonotonicTime() - Start);
        if (Result || Remaining <= 0)
        {
            LxWaitSet(&Set, 0);
            break;
        }
        if (LxWaitSet(&Set, Remaining))
        {
            Result = -4;
            break;
        }
    }
    for (Index = 0; Index < 3 && Result >= 0; ++Index)
        if (Sets[Index] && FileCopyOut(Sets[Index], Output + Index * Size, Size))
            Result = -14;
    Free(Input);
    if (Time)
    {
        LONGLONG Values[2];
        Remaining = max(Remaining, 0);
        Values[0] = Remaining / 10000000;
        Values[1] = (Remaining % 10000000) * 100 / (Nano ? 1 : 1000);
        if (Wide)
            FileCopyOut(Time, Values, sizeof(Values));
        else
        {
            LONG Small[] = {(LONG)Values[0], (LONG)Values[1]};
            FileCopyOut(Time, Small, sizeof(Small));
        }
    }
    return Result;
}

static LONG
Poll(LX_POLLFD *User, ULONG Count, LONGLONG Timeout)
{
    LX_POLLFD Item;
    LX_WAIT_SET Set;
    LONGLONG Start = LxMonotonicTime(), Remaining;
    ULONG Index;
    LONG Result = 0, Status;

    for (;;)
    {
        LxBeginWait(&Set, Timeout != 0);
        for (Index = 0; Index < Count; ++Index)
        {
            if (!FileCopyIn(&Item, User + Index, sizeof(Item)))
            {
                Result = -14;
                break;
            }
            Item.Returned = LxReadyEvents(Item.Fd, Item.Events, &Set, 0, NULL);
            if (FileCopyOut(&User[Index].Returned, &Item.Returned, sizeof(Item.Returned)))
            {
                Result = -14;
                break;
            }
            if (Item.Returned)
                ++Result;
        }
        Remaining = Timeout < 0 ? MAXLONGLONG : Timeout - (LxMonotonicTime() - Start);
        Status = LxWaitSet(&Set, Result ? 0 : Remaining);
        if (Result || Remaining <= 0 || Status)
            return Result ? Result : Status;
    }
}

static LONG
MaskedWait(ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F, BOOLEAN Select, BOOLEAN Wide)
{
    ULONG_PTR Mask[2] = {D, E};
    ULONGLONG Old;
    LONGLONG Timeout;
    LONG Result;

    if (Select)
    {
        Mask[0] = 0;
        if (F && !FileCopyIn(Mask, (PVOID)F, sizeof(Mask)))
            return -14;
    }
    if (Mask[0])
    {
        Result = LxSignalMask(2, (PVOID)Mask[0], &Old, Mask[1]);
        if (Result)
            return Result;
    }
    if (Select)
        Result = SelectFiles(A, (PUCHAR)B, (PUCHAR)C, (PUCHAR)D, (PVOID)E, Wide, TRUE);
    else
    {
        Result = LxReadTimeout((PVOID)C, Wide, TRUE, &Timeout);
        if (!Result)
            Result = Poll((LX_POLLFD *)A, B, Timeout);
    }
    if (Mask[0])
        LxRestoreWaitMask(Old, Result);
    return Result;
}

static LONG
GetPath(PWSTR Path, PCHAR Buffer, SIZE_T Size, BOOLEAN Terminate)
{
    NTSTATUS Status;
    PCHAR Bytes;
    ULONG Length;
    LONG Result;

    if (!Path)
        return -12;
    Bytes = Allocate(wcslen(Path) * 3 + 1);
    if (!Bytes)
    {
        Free(Path);
        return -12;
    }
    Status = RtlUnicodeToUTF8N(Bytes, wcslen(Path) * 3, &Length, Path, wcslen(Path) * sizeof(WCHAR));
    Free(Path);
    Length += Terminate;
    if (!NT_SUCCESS(Status))
        Result = Error(Status);
    else if (Terminate && Size < Length)
        Result = -34;
    else
    {
        Length = min(Size, Length);
        Result = FileCopyOut(Buffer, Bytes, Length);
        if (!Result)
            Result = Length;
    }
    Free(Bytes);
    return Result;
}

static LONG
ChangeDirectory(LONG Dir, PCSTR User)
{
    LX_FILE *File;
    PWSTR Path;
    UNICODE_STRING Name, Dos;
    NTSTATUS Status;
    LONG Result;

    if (User)
    {
        Result = Resolve(Dir, User, &Path);
        if (Result)
            return Result;
    }
    else
    {
        File = LxLookup(Dir);
        if (!File)
            return -9;
        if (File->Type != LxDirectory)
        {
            LxRelease(File);
            return -20;
        }
        Path = FilePath(File);
        LxRelease(File);
        if (!Path)
            return -12;
    }
    /* Virtual directories have no DOS path. Keep the NT working directory
     * and pass the Linux view to a replacement image with its descriptors. */
    if (LxTmpMount(Path))
    {
        LX_STATX Info = {0};
        Result = LxTmpStat(Path, NULL, &Info);
        Free(Path);
        if (Result)
            return Result;
        if ((Info.Mode & 0170000) != LX_S_IFDIR)
            return -20;
        RtlAcquirePebLock();
        TmpDirectory = Info.Inode;
        InMounts = FALSE;
        RtlReleasePebLock();
        return 0;
    }
    RtlAcquirePebLock();
    if (!wcscmp(Path, L"/mnt"))
    {
        TmpDirectory = 0;
        InMounts = TRUE;
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = NtPath(Path, &Name);
        if (NT_SUCCESS(Status))
        {
            RtlInitUnicodeString(&Dos, Name.Buffer + 4);
            Status = RtlSetCurrentDirectory_U(&Dos);
            if (NT_SUCCESS(Status))
            {
                TmpDirectory = 0;
                InMounts = FALSE;
                UseDrivePath = MountedDrive(Path);
            }
            Free(Name.Buffer);
        }
    }
    RtlReleasePebLock();
    Free(Path);
    return Error(Status);
}

static LONG
PathOperation(LONG Dir, PCSTR User, ULONG Disposition, ULONG Options, ACCESS_MASK Access, ULONG Mode)
{
    PWSTR Path;
    HANDLE Handle;
    NTSTATUS Status;
    LONG Result = Resolve(Dir, User, &Path);

    if (Result)
        return Result;
    if (LxTmpMount(Path))
    {
        Result = LxTmpPath(Path, Disposition == FILE_CREATE, !!(Access & DELETE),
                           !!(Options & FILE_DIRECTORY_FILE), Mode & ~CreationMask);
        Free(Path);
        return Result;
    }
    if (DevicePath(Path) == LxDirectory || !wcscmp(Path, L"/"))
    {
        Free(Path);
        if (Disposition == FILE_CREATE)
            return -17;
        if (Access & DELETE)
            return -16;
        return Access & FILE_WRITE_DATA ? -13 : 0;
    }
    if (DevicePath(Path) != LxRegular)
    {
        Free(Path);
        return Disposition == FILE_CREATE ? -17 : Access & DELETE ? -1 : 0;
    }
    /* NT rejects FILE_CREATE on a volume root even if it already exists. */
    if (Disposition == FILE_CREATE && MountedDrive(Path) && !Path[6])
    {
        Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES, FILE_OPEN,
                            FILE_DIRECTORY_FILE, FILE_ATTRIBUTE_NORMAL);
        Free(Path);
        if (!NT_SUCCESS(Status))
            return Error(Status);
        NtClose(Handle);
        return -17;
    }
    Status = OpenNative(&Handle, Path, Access, Disposition, Options, FILE_ATTRIBUTE_NORMAL);
    if (NT_SUCCESS(Status))
    {
        if (Disposition == FILE_CREATE)
            Status = SetMode(Handle, Mode & 07777, LxUserId, LxGroupId, TRUE);
        if (Access & DELETE)
        {
            FILE_DISPOSITION_INFORMATION Remove = {TRUE};
            IO_STATUS_BLOCK Io;
            Status = NtSetInformationFile(Handle, &Io, &Remove, sizeof(Remove), FileDispositionInformation);
            if (NT_SUCCESS(Status))
                ForgetMode(Handle);
        }
        NtClose(Handle);
        if (NT_SUCCESS(Status) && (Disposition == FILE_CREATE || (Access & DELETE)))
            LxFileEvent(Path, Disposition == FILE_CREATE ? LX_IN_CREATE : LX_IN_DELETE,
                        !!(Options & FILE_DIRECTORY_FILE), NULL);
    }
    Free(Path);
    return Error(Status);
}

static LONG
AccessPath(LONG Dir, PCSTR User, ULONG Mode, ULONG Flags)
{
    ACCESS_MASK Access = 0;

    if ((Mode & ~7) || (Flags & ~(LX_AT_NOFOLLOW | 0x200 | LX_AT_EMPTY_PATH)))
        return -22;
    if (Mode & 4)
        Access |= FILE_READ_DATA;
    if (Mode & 2)
        Access |= FILE_WRITE_DATA;
    if (Mode & 1)
        Access |= FILE_EXECUTE;
    return PathOperation(Dir, User, FILE_OPEN, Flags & LX_AT_NOFOLLOW ? FILE_OPEN_REPARSE_POINT : 0, Access, 0);
}

static LONG
Unlink(LONG Dir, PCSTR User, ULONG Flags)
{
    if (Flags & ~LX_AT_REMOVEDIR)
        return -22;
    return PathOperation(
        Dir, User, FILE_OPEN, FILE_OPEN_REPARSE_POINT | (Flags ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE),
        DELETE | FILE_READ_ATTRIBUTES, 0);
}

static LONG
Rename(LONG OldDir, PCSTR Old, LONG NewDir, PCSTR New, ULONG Flags, BOOLEAN Link)
{
    PWSTR Source, Destination;
    HANDLE Handle;
    UNICODE_STRING Name;
    PFILE_RENAME_INFORMATION RenameInfo;
    FILE_STANDARD_INFORMATION Info;
    BOOLEAN Directory = FALSE;
    IO_STATUS_BLOCK Io;
    ULONG Size;
    NTSTATUS Status;
    LONG Result;

    if (Flags & ~1)
        return -22;
    Result = Resolve(OldDir, Old, &Source);
    if (Result)
        return Result;
    Result = Resolve(NewDir, New, &Destination);
    if (Result)
    {
        Free(Source);
        return Result;
    }
    if (LxTmpMount(Source) || LxTmpMount(Destination))
    {
        Result = Link ? -95 : LxTmpRename(Source, Destination, !!Flags);
        Free(Source);
        Free(Destination);
        return Result;
    }
    Status = OpenNative(&Handle, Source, Link ? FILE_WRITE_ATTRIBUTES : DELETE, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
    if (NT_SUCCESS(Status))
    {
        if (LxSessionFiles->Watches &&
            NT_SUCCESS(NtQueryInformationFile(Handle, &Io, &Info, sizeof(Info), FileStandardInformation)))
            Directory = Info.Directory;
        Status = NtPath(Destination, &Name);
        if (NT_SUCCESS(Status))
        {
            Size = FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + Name.Length;
            RenameInfo = Allocate(Size);
            if (RenameInfo)
            {
                RenameInfo->ReplaceIfExists = !Flags && !Link;
                RenameInfo->FileNameLength = Name.Length;
                RtlCopyMemory(RenameInfo->FileName, Name.Buffer, Name.Length);
                Status = NtSetInformationFile(
                    Handle, &Io, RenameInfo, Size, Link ? FileLinkInformation : FileRenameInformation);
                Free(RenameInfo);
            }
            else
                Status = STATUS_NO_MEMORY;
            Free(Name.Buffer);
        }
        NtClose(Handle);
    }
    if (NT_SUCCESS(Status))
    {
        if (Link)
            LxFileEvent(Destination, LX_IN_CREATE, FALSE, NULL);
        else
            LxFileEvent(Source, LX_IN_MOVE_FROM, Directory, Destination);
    }
    Free(Source);
    Free(Destination);
    return Error(Status);
}

static LONG
AllocateRange(ULONG Fd, ULONG Mode, LONGLONG Offset, LONGLONG Length)
{
    LX_FILE *File = LxLookup(Fd);
    LONG Result = 0;
    LONGLONG End;

    if (!File)
        return -9;
    if (Offset < 0 || Length <= 0)
        Result = -22;
    else if (Mode & ~1U)
        Result = -95;
    else if (Length > MAXLONGLONG - Offset)
        Result = -27;
    else if ((File->Flags & LX_O_PATH) || !(File->Flags & LX_O_ACCMODE))
        Result = -9;
    else if (File->Type == LxMemfd)
    {
        End = Offset + Length;
        LxIpcLock();
        if (End > LX_MEM_LIMIT)
            Result = -27;
        else if (!Mode && End > LX_FILE_SIZE(File))
            Result = LxMemTruncate(File, End);
        LxIpcUnlock();
    }
    else if (File->Type == LxRegular)
    {
        FILE_STANDARD_INFORMATION Info;
        FILE_ALLOCATION_INFORMATION Allocation;
        FILE_END_OF_FILE_INFORMATION Eof;
        IO_STATUS_BLOCK Io;
        NTSTATUS Status;

        End = Offset + Length;
        LX_LOCK(File->Lock);
        Status = NtQueryInformationFile(File->Handle, &Io, &Info, sizeof(Info), FileStandardInformation);
        if (NT_SUCCESS(Status) && End > Info.AllocationSize.QuadPart)
        {
            Allocation.AllocationSize.QuadPart = End;
            Status = NtSetInformationFile(File->Handle, &Io, &Allocation, sizeof(Allocation), FileAllocationInformation);
        }
        if (NT_SUCCESS(Status) && !Mode && End > Info.EndOfFile.QuadPart)
        {
            Eof.EndOfFile.QuadPart = End;
            Status = NtSetInformationFile(File->Handle, &Io, &Eof, sizeof(Eof), FileEndOfFileInformation);
        }
        LX_UNLOCK(File->Lock);
        Result = Error(Status);
        if (!Result)
            LxFileEvent(File->Path, LX_IN_MODIFY, FALSE, NULL);
    }
    else
        Result = File->Type == LxPipe ? -29 : -19;
    LxRelease(File);
    return Result;
}

static LONG
FileControl(LONG Fd, PCSTR User, BOOLEAN Flush, LONGLONG Length)
{
    LX_FILE *File = NULL;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER End;
    NTSTATUS Status;
    HANDLE Handle;
    LONG Result;
    PWSTR Path;

    if (User)
    {
        Result = Resolve(LX_AT_FDCWD, User, &Path);
        if (Result)
            return Result;
        if (LxTmpMount(Path))
        {
            Result = LxTmpOpen(Path, LX_O_WRONLY, 0, NULL);
            if (Result < 0)
                return Result;
            Fd = Result;
            Result = FileControl(Fd, NULL, Flush, Length);
            LxClose(Fd);
            return Result;
        }
        Status = OpenNative(&Handle, Path, FILE_WRITE_DATA, FILE_OPEN, FILE_NON_DIRECTORY_FILE, 0);
        if (!NT_SUCCESS(Status))
        {
            Free(Path);
            return Error(Status);
        }
    }
    else
    {
        File = LxLookup(Fd);
        if (!File)
            return -9;
        if (File->Type == LxMemfd)
        {
            Result = Flush ? 0 : !(File->Flags & LX_O_ACCMODE) ? -22 : LxMemTruncate(File, Length);
            LxRelease(File);
            return Result;
        }
        if (Flush && File->Type == LxDirectory && File->Handle && !(File->Flags & LX_O_PATH))
        {
            LX_FILE_KEY Original, Reopened;
            /* NtFlushBuffersFile requires write access even for directories.
             * Reopen only for the flush and verify identity across renames. */
            Status = FileKey(File->Handle, &Original);
            if (NT_SUCCESS(Status))
                Status = OpenNative(&Handle, File->Path, FILE_ADD_FILE | FILE_READ_ATTRIBUTES,
                                    FILE_OPEN, FILE_DIRECTORY_FILE, 0);
            if (NT_SUCCESS(Status))
            {
                Status = FileKey(Handle, &Reopened);
                if (NT_SUCCESS(Status))
                    Status = SameKey(&Original, &Reopened) ? NtFlushBuffersFile(Handle, &Io) : STATUS_FILE_DELETED;
                NtClose(Handle);
            }
            LxRelease(File);
            return Error(Status);
        }
        if (File->Type != LxRegular || (File->Flags & LX_O_PATH) || (!Flush && !(File->Flags & LX_O_ACCMODE)))
        {
            LxRelease(File);
            return -22;
        }
        Handle = File->Handle;
    }
    if (Flush)
        Status = NtFlushBuffersFile(Handle, &Io);
    else if (Length < 0)
        Status = STATUS_INVALID_PARAMETER;
    else
    {
        End.QuadPart = Length;
        Status = NtSetInformationFile(Handle, &Io, &End, sizeof(End), FileEndOfFileInformation);
    }
    if (!Flush && NT_SUCCESS(Status))
        LxFileEvent(File ? File->Path : Path, LX_IN_MODIFY, FALSE, NULL);
    if (File)
        LxRelease(File);
    else
    {
        Free(Path);
        NtClose(Handle);
    }
    return Error(Status);
}

#define LX_REPARSE_HEADER FIELD_OFFSET(REPARSE_DATA_BUFFER, SymbolicLinkReparseBuffer.PathBuffer)

static LONG
SymbolicLink(PCSTR Target, LONG Dir, PCSTR User)
{
    PWSTR Path, Text, Substitute;
    PREPARSE_DATA_BUFFER Data;
    UNICODE_STRING Name = {0};
    ULONG PrintBytes, SubBytes, Size;
    NTSTATUS Status;
    LONG Result;
    HANDLE Handle;
    IO_STATUS_BLOCK Io;

    Result = ReadPath(Target, &Text);
    if (Result)
        return Result;
    Result = Resolve(Dir, User, &Path);
    if (Result)
    {
        Free(Text);
        return Result;
    }
    if (LxTmpMount(Path))
    {
        Result = LxTmpSymlink(Path, Text);
        goto Done;
    }
    if (wcschr(Text, L':'))
    {
        Result = -22;
        goto Done;
    }
    if (!*Text)
    {
        Result = -2;
        goto Done;
    }
    if (*Text == L'/')
    {
        Result = LxResolvePath(LX_AT_FDCWD, Target, &Name);
        if (Result && !(MountedDrive(Path) && LxTmpMount(Text)))
            goto Done;
    }
    Substitute = Name.Buffer ? Name.Buffer : Text;
    PrintBytes = wcslen(Text) * sizeof(WCHAR);
    SubBytes = wcslen(Substitute) * sizeof(WCHAR);
    Size = LX_REPARSE_HEADER + PrintBytes + SubBytes + 2 * sizeof(WCHAR);
    if (Size > MAXIMUM_REPARSE_DATA_BUFFER_SIZE)
    {
        Result = -36;
        goto Done;
    }
    Data = Allocate(Size);
    if (!Data)
    {
        Result = -12;
        goto Done;
    }
    Data->ReparseTag = IO_REPARSE_TAG_SYMLINK;
    Data->ReparseDataLength = Size - 8;
    Data->SymbolicLinkReparseBuffer.SubstituteNameLength = SubBytes;
    Data->SymbolicLinkReparseBuffer.PrintNameOffset = SubBytes + sizeof(WCHAR);
    Data->SymbolicLinkReparseBuffer.PrintNameLength = PrintBytes;
    Data->SymbolicLinkReparseBuffer.Flags = Name.Buffer ? 0 : 1;
    RtlCopyMemory(Data->SymbolicLinkReparseBuffer.PathBuffer, Substitute, SubBytes);
    for (ULONG i = 0; i < SubBytes / sizeof(WCHAR); ++i)
        if (Data->SymbolicLinkReparseBuffer.PathBuffer[i] == '/')
            Data->SymbolicLinkReparseBuffer.PathBuffer[i] = '\\';
    RtlCopyMemory((PUCHAR)Data + LX_REPARSE_HEADER + SubBytes + sizeof(WCHAR), Text, PrintBytes);
    Status = OpenNative(&Handle, Path, FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | DELETE, FILE_CREATE,
                        FILE_OPEN_REPARSE_POINT | FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_NORMAL);
    if (NT_SUCCESS(Status))
    {
        if (MountedDrive(Path) && LxTmpMount(Text))
            Status = STATUS_NOT_SUPPORTED;
        else
        {
            Status = NtFsControlFile(Handle, NULL, NULL, NULL, &Io, FSCTL_SET_REPARSE_POINT, Data, Size, NULL, 0);
            Status = Finish(Handle, Status, &Io);
        }
        if (MountedDrive(Path) && (Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_IMPLEMENTED ||
                                   Status == STATUS_NOT_SUPPORTED || Status == STATUS_INVALID_PARAMETER))
            Status = WritePortableLink(Handle, Text);
        if (!NT_SUCCESS(Status))
        {
            FILE_DISPOSITION_INFORMATION Delete = {TRUE};
            NtSetInformationFile(Handle, &Io, &Delete, sizeof(Delete), FileDispositionInformation);
        }
        NtClose(Handle);
    }
    Free(Data);
    Result = Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_IMPLEMENTED ||
             Status == STATUS_MEDIA_WRITE_PROTECTED || Status == STATUS_INVALID_PARAMETER ? -95 : Error(Status);
Done:
    RtlFreeUnicodeString(&Name);
    Free(Text);
    Free(Path);
    return Result;
}

static LONG
ReparseTarget(HANDLE Handle, PWSTR *Target)
{
    PREPARSE_DATA_BUFFER Data;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Offset, Length;
    PWSTR Text;
    LONG Result = -22;

    Data = Allocate(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    if (!Data)
        return -12;
    Status = NtFsControlFile(Handle, NULL, NULL, NULL, &Io, FSCTL_GET_REPARSE_POINT, NULL, 0,
                             Data, MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    Status = Finish(Handle, Status, &Io);
    if (NT_SUCCESS(Status) && Io.Information >= LX_REPARSE_HEADER && Data->ReparseTag == IO_REPARSE_TAG_SYMLINK)
    {
        Offset = Data->SymbolicLinkReparseBuffer.PrintNameOffset;
        Length = Data->SymbolicLinkReparseBuffer.PrintNameLength;
        if (!Length)
        {
            Offset = Data->SymbolicLinkReparseBuffer.SubstituteNameOffset;
            Length = Data->SymbolicLinkReparseBuffer.SubstituteNameLength;
        }
        if (!((Offset | Length) & 1) && LX_REPARSE_HEADER + Offset + Length <= Io.Information)
        {
            Text = Allocate(Length + sizeof(WCHAR));
            if (!Text)
                Result = -12;
            else
            {
                RtlCopyMemory(Text, (PUCHAR)Data + LX_REPARSE_HEADER + Offset, Length);
                if (!wcsncmp(Text, L"\\??\\", 4) || (Text[0] && Text[1] == ':'))
                {
                    *Target = FromDos(Text + (Text[0] == '\\' ? 4 : 0));
                    Free(Text);
                }
                else
                {
                    for (PWSTR p = Text; *p; ++p)
                        if (*p == '\\')
                            *p = '/';
                    *Target = Text;
                }
                Result = *Target ? 0 : -12;
            }
        }
    }
    Free(Data);
    return Result;
}

static LONG
ReadLink(LONG Dir, PCSTR User, PCHAR Buffer, SIZE_T Size)
{
    PWSTR Path, Target = NULL;
    LONG Result, Fd;
    LX_FILE *File;
    CHAR First;

    if (!Size)
        return -22;
    if (FileCopyIn(&First, User, 1) && !First)
    {
        File = LxLookup(Dir);
        if (!File)
            return -9;
        Path = FilePath(File);
        LxRelease(File);
        if (!Path)
            return -12;
        Result = 0;
    }
    else
    {
        Result = Resolve(Dir, User, &Path);
        if (Result)
            return Result;
    }
    Fd = SpecialFd(Path);
    if (DeviceLink(Path, NULL, FALSE))
    {
        Target = Allocate(LX_INPUT_LINK_SIZE * sizeof(WCHAR));
        if (Target && !DeviceLink(Path, Target, FALSE))
        {
            Free(Target);
            Target = NULL;
            Result = -2;
        }
    }
    else if (!wcscmp(Path, L"/proc/self") || !wcscmp(Path, L"/dev/fd") || (Fd >= 0 && !wcsncmp(Path, L"/dev/std", 8)))
    {
        Target = Allocate(64 * sizeof(WCHAR));
        if (Target)
        {
            if (!wcscmp(Path, L"/proc/self"))
                _snwprintf(Target, 64, L"%lu", LxGetPid());
            else if (Fd >= 0)
                _snwprintf(Target, 64, L"/proc/self/fd/%ld", Fd);
            else
                wcscpy(Target, L"/proc/self/fd");
        }
    }
    else if (!wcscmp(Path, L"/proc/self/exe"))
        Target = LxImagePath();
    else if (!wcscmp(Path, L"/proc/self/cwd"))
        Target = CurrentPath();
    else if (Fd >= 0)
    {
        File = LxLookup(Fd);
        if (!File)
            Result = -2;
        else
        {
            Target = FilePath(File);
            if (!Target && File->Type == LxTerminal)
            {
                Target = Allocate(sizeof(L"/dev/tty"));
                if (Target)
                    wcscpy(Target, L"/dev/tty");
            }
            LxRelease(File);
        }
    }
    else if (LxTmpMount(Path))
        Result = LxTmpReadLink(Path, &Target);
    else if (MountedDrive(Path) && !PortableTarget(Path, &Target))
        Result = 0;
    else if (DevicePath(Path) != LxRegular)
        Result = -22;
    else
    {
        HANDLE Handle;
        NTSTATUS Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
        Result = Error(Status);
        if (NT_SUCCESS(Status))
        {
            Result = ReparseTarget(Handle, &Target);
            NtClose(Handle);
        }
    }
    Free(Path);
    if (Result)
        return Result;
    return GetPath(Target, Buffer, Size, FALSE);
}

static VOID
Timestamp(LARGE_INTEGER Time, LX_TIMESTAMP *Stamp)
{
    LONGLONG Ticks = Time.QuadPart - 116444736000000000LL;
    LONG Remainder = Ticks % 10000000;

    if (!Time.QuadPart)
        return;
    Stamp->Seconds = Ticks / 10000000;
    if (Remainder < 0)
    {
        --Stamp->Seconds;
        Remainder += 10000000;
    }
    Stamp->Nanoseconds = Remainder * 100;
}

static VOID
Owner(HANDLE Handle, LX_STATX *Info)
{
    SECURITY_INFORMATION Fields = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION;
    PSECURITY_DESCRIPTOR Descriptor;
    ULONG Size;
    BOOLEAN Defaulted;
    PSID Sid;

    Info->Uid = Info->Gid = RTL_UNIX_UNMAPPED_ID;
    if (!Handle || NtQuerySecurityObject(Handle, Fields, NULL, 0, &Size) != STATUS_BUFFER_TOO_SMALL)
        return;
    Descriptor = Allocate(Size);
    if (!Descriptor)
        return;
    if (NT_SUCCESS(NtQuerySecurityObject(Handle, Fields, Descriptor, Size, &Size)))
    {
        if (NT_SUCCESS(RtlGetOwnerSecurityDescriptor(Descriptor, &Sid, &Defaulted)) && Sid)
            RtlQueryUnixId(L"Linux", Sid, FALSE, &Info->Uid);
        if (NT_SUCCESS(RtlGetGroupSecurityDescriptor(Descriptor, &Sid, &Defaulted)) && Sid)
            RtlQueryUnixId(L"Linux", Sid, TRUE, &Info->Gid);
    }
    Free(Descriptor);
}

static LONG
CloseRange(ULONG First, ULONG Last, ULONG Flags)
{
    ULONG Fd;

    if (First > Last || Flags & ~6)
        return -22;
    LxIpcLock();
    LX_LOCK(TableLock);
    for (Fd = First; Fd < Capacity && Fd <= Last; ++Fd)
    {
        if (Flags & 4)
            Table[Fd].CloseOnExec = TRUE;
        else
        {
            CloseDescriptor(Table[Fd].File);
            Table[Fd].File = NULL;
        }
    }
    LX_UNLOCK(TableLock);
    LxIpcUnlock();
    return 0;
}

static ULONG
VolumeId(HANDLE Handle)
{
    UCHAR Buffer[sizeof(FILE_FS_VOLUME_INFORMATION) + 256 * sizeof(WCHAR)];
    PFILE_FS_VOLUME_INFORMATION Info = (PFILE_FS_VOLUME_INFORMATION)Buffer;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    Status = NtQueryVolumeInformationFile(Handle, &Io, Info, sizeof(Buffer), FileFsVolumeInformation);
    return NT_SUCCESS(Status) || Status == STATUS_BUFFER_OVERFLOW ? Info->VolumeSerialNumber : 0;
}

static LONG
StatFs(LONG Fd, PCSTR User, PVOID Buffer, BOOLEAN Wide)
{
    LX_STATFS Stat = {0};
    LX_FILE *File = NULL;
    FILE_FS_SIZE_INFORMATION Size;
    UCHAR Data[sizeof(FILE_FS_ATTRIBUTE_INFORMATION) + 256 * sizeof(WCHAR)] = {0};
    PFILE_FS_ATTRIBUTE_INFORMATION Attr = (PFILE_FS_ATTRIBUTE_INFORMATION)Data;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    HANDLE Handle;
    PWSTR Path;
    LONG Result;

    if (User)
    {
        Result = Resolve(LX_AT_FDCWD, User, &Path);
        if (Result)
            return Result;
        Stat.Type = LxVirtualFs(Path);
        if (Stat.Type)
        {
            Free(Path);
            goto Virtual;
        }
        Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0, 0);
        Free(Path);
        if (!NT_SUCCESS(Status))
            return Error(Status);
    }
    else
    {
        File = LxLookup(Fd);
        if (!File)
            return -9;
        Stat.Type = LxVirtualFs(File->Path);
        if (Stat.Type)
        {
            LxRelease(File);
            goto Virtual;
        }
        Handle = File->Handle;
    }
    Status = NtQueryVolumeInformationFile(Handle, &Io, &Size, sizeof(Size), FileFsSizeInformation);
    if (NT_SUCCESS(Status))
        Status =
            NtQueryVolumeInformationFile(Handle, &Io, Attr, sizeof(Data) - sizeof(WCHAR), FileFsAttributeInformation);
    if (NT_SUCCESS(Status))
        Stat.Id = VolumeId(Handle);
    if (File)
        LxRelease(File);
    else
        NtClose(Handle);
    if (!NT_SUCCESS(Status))
        return Error(Status);
    if (!_wcsicmp(Attr->FileSystemName, L"NTFS"))
        Stat.Type = 0x5346544e;
    else if (!_wcsicmp(Attr->FileSystemName, L"Btrfs"))
        Stat.Type = 0x9123683e;
    else if (!_wcsnicmp(Attr->FileSystemName, L"FAT", 3))
        Stat.Type = 0x4d44;
    else if (!_wcsicmp(Attr->FileSystemName, L"exFAT"))
        Stat.Type = 0x2011bab0;
    else if (!_wcsicmp(Attr->FileSystemName, L"CDFS"))
        Stat.Type = 0x9660;
    Stat.FragmentSize = Stat.BlockSize = Size.SectorsPerAllocationUnit * Size.BytesPerSector;
    Stat.Blocks = Size.TotalAllocationUnits.QuadPart;
    Stat.Available = Stat.FreeBlocks = Size.AvailableAllocationUnits.QuadPart;
    Stat.NameLength = Attr->MaximumComponentNameLength;
    Stat.Flags = 0x20 | !!(Attr->FileSystemAttributes & FILE_READ_ONLY_VOLUME);
    goto Store;
Virtual:
    Stat.FragmentSize = Stat.BlockSize = PAGE_SIZE;
    Stat.NameLength = 255;
Store:
    (void)0;
#ifndef _WIN64
    if (!Wide)
    {
        LX_STATFS32 Small = {0};
        if (Stat.Blocks > MAXULONG || Stat.FreeBlocks > MAXULONG)
            return -75;
        Small.Type = Stat.Type;
        Small.BlockSize = Stat.BlockSize;
        Small.Blocks = Stat.Blocks;
        Small.Available = Small.FreeBlocks = Stat.FreeBlocks;
        Small.Id = Stat.Id;
        Small.NameLength = Stat.NameLength;
        Small.FragmentSize = Stat.FragmentSize;
        Small.Flags = Stat.Flags;
        return FileCopyOut(Buffer, &Small, sizeof(Small));
    }
#endif
    return FileCopyOut(Buffer, &Stat, sizeof(Stat));
}

static LONG
UnixFileTime(PVOID Values, ULONG Index, ULONG Scale, BOOLEAN Wide, PLARGE_INTEGER Time)
{
    LONGLONG Pair[2] = {0};
    LONG Small[2] = {0};
    ULONG Count = Scale == 1 ? 1 : 2;

    if (Values)
    {
        if (Wide)
        {
            if (!FileCopyIn(Pair, (PLONGLONG)Values + Count * Index, Count * sizeof(LONGLONG)))
                return -14;
        }
        else
        {
            if (!FileCopyIn(Small, (PLONG)Values + Count * Index, Count * sizeof(LONG)))
                return -14;
            Pair[0] = Small[0];
            Pair[1] = Small[1];
        }
    }
    if (!Values || (Scale == 1000000000 && Pair[1] == 0x3fffffff))
        return Error(NtQuerySystemTime(Time));
    if (Scale == 1000000000 && Pair[1] == 0x3ffffffe)
        return 0;
    if (Pair[1] < 0 || Pair[1] >= Scale)
        return -22;
    if (Pair[0] < -11644473600LL || Pair[0] >= MAXLONGLONG / 10000000 - 11644473600LL)
        return -75;
    Time->QuadPart = (Pair[0] + 11644473600LL) * 10000000 + Pair[1] * 10000000 / Scale;
    return 0;
}

static LONG
SetTimes(LONG Dir, PCSTR User, PVOID Values, ULONG Flags, ULONG Scale, BOOLEAN Wide)
{
    FILE_BASIC_INFORMATION Basic = {0};
    LX_FILE *File = NULL;
    IO_STATUS_BLOCK Io;
    HANDLE Handle;
    PWSTR Path;
    NTSTATUS Status;
    LONG Result;

    if (Flags & ~LX_AT_NOFOLLOW)
        return -22;
    Result = UnixFileTime(Values, 0, Scale, Wide, &Basic.LastAccessTime);
    if (!Result)
        Result = UnixFileTime(Values, 1, Scale, Wide, &Basic.LastWriteTime);
    if (Result || (!Basic.LastAccessTime.QuadPart && !Basic.LastWriteTime.QuadPart))
        return Result;
    if (User)
    {
        Result = Resolve(Dir, User, &Path);
        if (Result)
            return Result;
    }
    else
    {
        File = LxLookup(Dir);
        if (!File)
            return -9;
        Path = FilePath(File);
        if (!Path)
        {
            LxRelease(File);
            return -95;
        }
    }
    Status = OpenNative(
        &Handle, Path, FILE_WRITE_ATTRIBUTES, FILE_OPEN, Flags & LX_AT_NOFOLLOW ? FILE_OPEN_REPARSE_POINT : 0, 0);
    Free(Path);
    LxRelease(File);
    if (NT_SUCCESS(Status))
    {
        Status = NtSetInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
        NtClose(Handle);
    }
    return Error(Status);
}

static LONG
Metadata(HANDLE Handle, LX_TYPE Type, LX_STATX *Info)
{
    FILE_BASIC_INFORMATION Basic;
    FILE_STANDARD_INFORMATION Standard;
    LX_FILE_KEY Key;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    Info->Mask = 0x7ff;
    Info->BlockSize = PAGE_SIZE;
    Info->Links = 1;
    if (Type == LxDirectory && !Handle)
    {
        Info->Mode = LX_S_IFDIR | 0555;
        Info->Inode = 2;
        Info->Links = 2;
        return 0;
    }
    if (Type == LxVirtualFile)
    {
        Info->Mode = LX_S_IFREG | 0444;
        Info->Inode = 3;
        return 0;
    }
    if (Type == LxSurface || Type == LxEvdev || Type == LxDrmCard)
    {
        Info->Uid = LxUserId;
        Info->Gid = LxGroupId;
        Info->Mode = LX_S_IFCHR | 0600;
        Info->RdevMajor = Type == LxSurface ? 240 : Type == LxDrmCard ? 226 : 13;
        return 0;
    }
    Owner(Handle, Info);
    if (Type == LxPipe)
    {
        Info->Mode = LX_S_IFIFO | 0600;
        return 0;
    }
    if (Type != LxRegular && Type != LxDirectory)
    {
        Info->Mode = LX_S_IFCHR | 0666;
        Info->RdevMajor = Type == LxPtySlave ? 136 :
                          Type == LxTerminal || Type == LxPtyMaster ? 5 : 1;
        Info->RdevMinor = Type == LxNull ? 3 : Type == LxZero ? 5 : Type == LxFull ? 7 : Type == LxRandom ? 8 :
                          Type == LxUrandom ? 9 : Type == LxPtyMaster ? 2 : 0;
        return 0;
    }
    Status = NtQueryInformationFile(Handle, &Io, &Standard, sizeof(Standard), FileStandardInformation);
    if (!NT_SUCCESS(Status))
        return Error(Status);
    Status = NtQueryInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
    if (!NT_SUCCESS(Status))
        return Error(Status);
    if (NT_SUCCESS(FileKey(Handle, &Key)))
    {
        Info->Inode = Key.Inode ? Key.Inode : 1;
        Info->Minor = Key.Volume & 0xfffff;
    }
    else
        Info->Minor = VolumeId(Handle) & 0xfffff;
    Info->Links = Standard.NumberOfLinks;
    Info->Mode = Standard.Directory ? LX_S_IFDIR | 0777 : LX_S_IFREG | 0777;
    if (Basic.FileAttributes & FILE_ATTRIBUTE_READONLY)
        Info->Mode &= ~0222;
    if (Info->Inode)
    {
        LX_FILE_MODE *Entry;
        LxIpcLock();
        Entry = FindMode(&Key, Basic.CreationTime.QuadPart);
        if (Entry)
        {
            Info->Mode = (Info->Mode & 0170000) | Entry->Mode;
            Info->Uid = Entry->Uid;
            Info->Gid = Entry->Gid;
        }
        LxIpcUnlock();
    }
    Info->Size = Standard.Directory ? 0 : Standard.EndOfFile.QuadPart;
    if (Basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
    {
        PWSTR Target;
        if (!ReparseTarget(Handle, &Target))
        {
            ULONG Bytes;
            Info->Mode = 0120777;
            if (NT_SUCCESS(RtlUnicodeToUTF8N(NULL, 0, &Bytes, Target, wcslen(Target) * sizeof(WCHAR))))
                Info->Size = Bytes;
            Free(Target);
        }
    }
    Info->Blocks = Standard.Directory ? 0 : (Standard.AllocationSize.QuadPart + 511) >> 9;
    Timestamp(Basic.LastAccessTime, &Info->Access);
    Timestamp(Basic.LastWriteTime, &Info->Write);
    Timestamp(Basic.ChangeTime.QuadPart ? Basic.ChangeTime : Basic.LastWriteTime, &Info->Change);
    if (Basic.CreationTime.QuadPart)
    {
        Timestamp(Basic.CreationTime, &Info->Birth);
        Info->Mask |= 0x800;
    }
    return 0;
}

static VOID
VirtualMetadata(PCWSTR Path, LX_STATX *Info)
{
    ULONG Hash = 0;
    PCWSTR Ptr;
    WCHAR Target[LX_INPUT_LINK_SIZE];

    if (!LxVirtualFs(Path))
    {
        if (Path && !MountedDrive(Path))
            Info->MountId = 5;
        return;
    }
    for (Ptr = Path; *Ptr; ++Ptr)
        Hash = Hash * 31 + *Ptr;
    Info->Inode = Hash ? Hash : 1;
    Info->Minor = Path[1] == 's' ? 1 : Path[1] == 'p' ? 2 : Path[1] == 'r' ? 3 : 4;
    Info->MountId = Info->Minor;
    if (!wcscmp(Path, L"/proc/self/task"))
        Info->Links = 2 + LxThreadCount();
    if (LxVtNumber(Path) >= 0)
    {
        Info->RdevMajor = 4;
        Info->RdevMinor = LxVtNumber(Path);
    }
    if (DeviceLink(Path, Target, FALSE))
    {
        Info->Mode = 0120777;
        Info->Size = wcslen(Target);
    }
    else if (LxInputTrigger(Path))
        Info->Mode |= 0200;
}

static LONG
StoreStat(LX_STATX *Info, PVOID Buffer, ULONG Format)
{
    LX_STAT Stat = {0};

    if (Format == 2)
    {
        Info->Mask |= 0x1000;
        if (!Info->MountId)
            Info->MountId = 5 + Info->Minor;
        return FileCopyOut(Buffer, Info, sizeof(*Info));
    }
#ifndef _WIN64
    if (!Format)
    {
        LX_STAT32 Small = {0};
        if (Info->Size > MAXLONG || Info->Inode > MAXULONG || Info->Blocks > MAXULONG)
            return -75;
        Small.Device = (Info->Minor & 0xff) | ((Info->Minor & 0xfff00) << 12);
        Small.Inode = Info->Inode;
        Small.Links = Info->Links;
        Small.Mode = Info->Mode;
        Small.Uid = Info->Uid <= MAXUSHORT ? Info->Uid : RTL_UNIX_UNMAPPED_ID;
        Small.Gid = Info->Gid <= MAXUSHORT ? Info->Gid : RTL_UNIX_UNMAPPED_ID;
        Small.Rdev = (Info->RdevMajor << 8) | Info->RdevMinor;
        Small.Size = Info->Size;
        Small.BlockSize = Info->BlockSize;
        Small.Blocks = Info->Blocks;
        Small.Access = Info->Access.Seconds;
        Small.AccessNs = Info->Access.Nanoseconds;
        Small.Write = Info->Write.Seconds;
        Small.WriteNs = Info->Write.Nanoseconds;
        Small.Change = Info->Change.Seconds;
        Small.ChangeNs = Info->Change.Nanoseconds;
        return FileCopyOut(Buffer, &Small, sizeof(Small));
    }
    Stat.OldInode = Info->Inode;
    Stat.Access = Info->Access.Seconds;
    Stat.AccessNs = Info->Access.Nanoseconds;
    Stat.Write = Info->Write.Seconds;
    Stat.WriteNs = Info->Write.Nanoseconds;
    Stat.Change = Info->Change.Seconds;
    Stat.ChangeNs = Info->Change.Nanoseconds;
#else
    Stat.Access = Info->Access;
    Stat.Write = Info->Write;
    Stat.Change = Info->Change;
#endif
    Stat.Device = (Info->Minor & 0xff) | ((Info->Minor & 0xfff00) << 12);
    Stat.Inode = Info->Inode;
    Stat.Links = Info->Links;
    Stat.Mode = Info->Mode;
    Stat.Uid = Info->Uid;
    Stat.Gid = Info->Gid;
    Stat.Rdev = (Info->RdevMajor << 8) | Info->RdevMinor;
    Stat.Size = Info->Size;
    Stat.BlockSize = Info->BlockSize;
    Stat.Blocks = Info->Blocks;
    return FileCopyOut(Buffer, &Stat, sizeof(Stat));
}

static LONG
StatAt(LONG Dir, PCSTR User, PVOID Buffer, ULONG Flags, ULONG Format)
{
    LX_STATX Info = {0};
    LX_FILE *File;
    PWSTR Path;
    LX_TYPE Type;
    NTSTATUS Status;
    HANDLE Handle = NULL;
    LONG Result;
    CHAR First;

    if (Flags & ~(LX_AT_EMPTY_PATH | LX_AT_NOFOLLOW | 0x800 | 0x6000))
        return -22;
    if ((Flags & LX_AT_EMPTY_PATH) && (!User || (FileCopyIn(&First, User, 1) && !First)))
    {
        if (Dir != LX_AT_FDCWD)
        {
            File = LxLookup(Dir);
            if (!File)
                return -9;
            if (LX_TMP_FILE(File))
                Result = LxTmpStat(NULL, File, &Info);
            else if (File->Type >= LxSocket && File->Type <= LxEpoll)
            {
                Info.Mask = 0x7ff;
                Info.Inode = File->Id;
                Info.BlockSize = PAGE_SIZE;
                Info.Uid = LxUserId;
                Info.Gid = LxGroupId;
                Info.Mode = 0600;
                if (File->Type == LxSocket)
                    Info.Mode |= 0140000;
                if (File->Type == LxMemfd)
                {
                    Info.Inode = LX_MEM_ID(File);
                    Info.Mode |= LX_S_IFREG | (LX_MEM_STATE(File)->NoExec ? 0066 : 0177);
                    LxIpcLock();
                    Info.Size = LX_MEM_STATE(File)->Size;
                    LxIpcUnlock();
                    Info.Blocks = (Info.Size + 511) / 512;
                }
                Result = 0;
            }
            else
            {
                Result = Metadata(File->Handle, File->Type, &Info);
                VirtualMetadata(File->Path, &Info);
                if (File->Type == LxEvdev)
                {
                    Info.RdevMajor = 13;
                    Info.RdevMinor = 64 + File->Socket;
                }
                if (File->Type == LxPtySlave)
                    Info.RdevMinor = File->Socket;
            }
            LxRelease(File);
            return Result ? Result : StoreStat(&Info, Buffer, Format);
        }
        User = ".";
    }
    Result = Resolve(Dir, User, &Path);
    if (Result)
        return Result;
    if ((Flags & LX_AT_NOFOLLOW) && VirtualLink(Path))
    {
        CHAR Target[LX_PATH_MAX];
        Result = ReadLink(Dir, User, Target, sizeof(Target));
        VirtualMetadata(Path, &Info);
        Free(Path);
        if (Result < 0)
            return Result;
        Info.Mask = 0x7ff;
        Info.Mode = 0120777;
        Info.Size = Result;
        Info.Links = 1;
        Info.BlockSize = PAGE_SIZE;
        return StoreStat(&Info, Buffer, Format);
    }
    if (SpecialFd(Path) >= 0)
    {
        LONG Fd = SpecialFd(Path);
        Free(Path);
        return StatAt(Fd, NULL, Buffer, LX_AT_EMPTY_PATH, Format);
    }
    Result = FollowVirtual(&Path);
    if (Result)
        return Result;
    if (LxTmpMount(Path))
    {
        Result = LxTmpStat(Path, NULL, &Info);
        Free(Path);
        return Result ? Result : StoreStat(&Info, Buffer, Format);
    }
    Type = DevicePath(Path);
    if (Type == LxRegular)
    {
        ULONG Options = Flags & LX_AT_NOFOLLOW ? FILE_OPEN_REPARSE_POINT : 0;
        Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_OPEN, Options, 0);
        if (Status == STATUS_ACCESS_DENIED)
            Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES, FILE_OPEN, Options, 0);
        if (!NT_SUCCESS(Status))
            Result = Error(Status);
    }
    if (!Result)
    {
        Result = Metadata(Handle, Type, &Info);
        VirtualMetadata(Path, &Info);
        if (Type == LxEvdev)
        {
            Info.RdevMajor = 13;
            Info.RdevMinor = 64 + _wtoi(Path + RTL_NUMBER_OF(L"/dev/input/event") - 1);
        }
        if (Type == LxPtySlave)
            Info.RdevMinor = !wcscmp(Path, L"/dev/tty") ? LxTerminalId() - 1 : _wtoi(Path + 9);
    }
    Free(Path);
    if (Handle)
        NtClose(Handle);
    return Result ? Result : StoreStat(&Info, Buffer, Format);
}

#ifdef _WIN64
#define LX_OFFSET(Low, High) ((LONGLONG)(Low))
#else
#define LX_OFFSET(Low, High) ((LONGLONG)(((ULONGLONG)(High) << 32) | (Low)))
#endif

static NTSTATUS
ChangeOwner(HANDLE Handle, ULONG Uid, ULONG Gid)
{
    SECURITY_DESCRIPTOR Descriptor;
    SECURITY_INFORMATION Fields = 0;
    HANDLE Token;
    NTSTATUS Status;
    UCHAR User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    UCHAR Group[sizeof(TOKEN_PRIMARY_GROUP) + SECURITY_MAX_SID_SIZE];
    ULONG Size;
    SID System = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_LOCAL_SYSTEM_RID}};
    PSID Sid;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;
    RtlCreateSecurityDescriptor(&Descriptor, SECURITY_DESCRIPTOR_REVISION);
    if (Uid != MAXULONG)
    {
        Status = NtQueryInformationToken(Token, TokenUser, User, sizeof(User), &Size);
        if (NT_SUCCESS(Status))
        {
            Sid = Uid ? ((PTOKEN_USER)User)->User.Sid : &System;
            Status = Uid && Uid != LxUserId ? STATUS_PRIVILEGE_NOT_HELD :
                     RtlSetOwnerSecurityDescriptor(&Descriptor, Sid, FALSE);
            Fields |= OWNER_SECURITY_INFORMATION;
        }
    }
    if (NT_SUCCESS(Status) && Gid != MAXULONG)
    {
        Status = NtQueryInformationToken(Token, TokenPrimaryGroup, Group, sizeof(Group), &Size);
        if (NT_SUCCESS(Status))
        {
            Sid = Gid ? ((PTOKEN_PRIMARY_GROUP)Group)->PrimaryGroup : &System;
            Status = Gid && Gid != LxGroupId ? STATUS_PRIVILEGE_NOT_HELD :
                     RtlSetGroupSecurityDescriptor(&Descriptor, Sid, FALSE);
            Fields |= GROUP_SECURITY_INFORMATION;
        }
    }
    NtClose(Token);
    if (NT_SUCCESS(Status) && Fields)
    {
        UCHAR Buffer[sizeof(SECURITY_DESCRIPTOR_RELATIVE) + 2 * SECURITY_MAX_SID_SIZE];
        Size = sizeof(Buffer);
        Status = RtlAbsoluteToSelfRelativeSD(&Descriptor, (PSECURITY_DESCRIPTOR)Buffer, &Size);
        if (NT_SUCCESS(Status))
            Status = NtSetSecurityObject(Handle, Fields, (PSECURITY_DESCRIPTOR)Buffer);
    }
    return Status;
}

static LONG
ChangeAttributes(LONG Dir, PCSTR User, ULONG Flags, BOOLEAN OwnerChange, ULONG Mode, ULONG Gid)
{
    LX_FILE *File;
    HANDLE Handle;
    PWSTR Path;
    LONG Result;
    NTSTATUS Status;
    FILE_BASIC_INFORMATION Basic;
    IO_STATUS_BLOCK Io;
    CHAR First;

    if (Flags & ~(LX_AT_NOFOLLOW | LX_AT_EMPTY_PATH))
        return -22;
    if ((Flags & LX_AT_EMPTY_PATH) && (!User || (FileCopyIn(&First, User, 1) && !First)))
    {
        File = LxLookup(Dir);
        if (!File)
            return -9;
        if (LX_TMP_FILE(File))
        {
            Result = LxTmpAttributes(NULL, File, OwnerChange ? MAXULONG : Mode,
                                     OwnerChange ? Mode : MAXULONG, OwnerChange ? Gid : MAXULONG);
            LxRelease(File);
            return Result;
        }
        Path = FilePath(File);
        LxRelease(File);
        if (!Path)
            return -12;
    }
    else
    {
        Result = Resolve(Dir, User, &Path);
        if (Result)
            return Result;
    }
    if (LxTmpMount(Path))
    {
        Result = LxTmpAttributes(Path, NULL, OwnerChange ? MAXULONG : Mode,
                                 OwnerChange ? Mode : MAXULONG, OwnerChange ? Gid : MAXULONG);
        Free(Path);
        return Result;
    }
    Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES | (OwnerChange ? WRITE_OWNER : FILE_WRITE_ATTRIBUTES),
                        FILE_OPEN, Flags & LX_AT_NOFOLLOW ? FILE_OPEN_REPARSE_POINT : 0, 0);
    if (!NT_SUCCESS(Status))
    {
        Free(Path);
        return Error(Status);
    }
    if (OwnerChange)
        Status = ChangeOwner(Handle, Mode, Gid);
    else
    {
        Status = NtQueryInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
        if (NT_SUCCESS(Status))
        {
            Basic.FileAttributes &= ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_NORMAL);
            if (!(Mode & 0222))
                Basic.FileAttributes |= FILE_ATTRIBUTE_READONLY;
            if (!Basic.FileAttributes)
                Basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
            Status = NtSetInformationFile(Handle, &Io, &Basic, sizeof(Basic), FileBasicInformation);
        }
    }
    if (NT_SUCCESS(Status))
        Status = OwnerChange ? SetMode(Handle, MAXULONG, Mode, Gid, FALSE)
                             : SetMode(Handle, Mode & 07777, MAXULONG, MAXULONG, FALSE);
    if (NT_SUCCESS(Status))
    {
        FILE_STANDARD_INFORMATION Info;
        BOOLEAN Directory = NT_SUCCESS(NtQueryInformationFile(Handle, &Io, &Info, sizeof(Info),
                                                               FileStandardInformation)) && Info.Directory;
        LxFileEvent(Path, LX_IN_ATTRIB, Directory, NULL);
    }
    Free(Path);
    NtClose(Handle);
    return Error(Status);
}

static LONG
InotifyWatch(ULONG Fd, PCSTR User, ULONG Mask, LONG Id)
{
    LX_FILE *File = LxLookup(Fd);
    PWSTR Path = NULL;
    LONG Result = 0;

    if (!File)
        return -9;
    if (File->Type != LxInotify)
        Result = -22;
    else if (User)
    {
        Result = Resolve(LX_AT_FDCWD, User, &Path);
        if (!Result && !(Mask & 0x02000000))
            Result = FollowVirtual(&Path);
        if (!Result)
        {
            LX_TYPE Type = DevicePath(Path);
            if (LxTmpMount(Path))
                Result = LxTmpPath(Path, FALSE, FALSE, !!(Mask & 0x01000000), 0);
            else if (Type == LxRegular)
            {
                HANDLE Handle;
                ULONG Options = (Mask & 0x01000000) ? FILE_DIRECTORY_FILE : 0;
                NTSTATUS Status;
                if (Mask & 0x02000000)
                    Options |= FILE_OPEN_REPARSE_POINT;
                Status = OpenNative(&Handle, Path, FILE_READ_ATTRIBUTES | FILE_READ_DATA, FILE_OPEN, Options, 0);
                if (NT_SUCCESS(Status))
                    NtClose(Handle);
                else
                    Result = Error(Status);
            }
            else if ((Mask & 0x01000000) && Type != LxDirectory)
                Result = -20;
        }
    }
    if (!Result)
        Result = LxInotifyWatch(File, Path, Mask, Id);
    Free(Path);
    LxRelease(File);
    return Result;
}

LONG_PTR
LxFileSystemCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F)
{
    switch (Number)
    {
#ifdef LX_LEGACY_NR
        case LX_LEGACY_NR(291, 253, 1277):
            return LxInotifyInit(0);
#endif
        case LX_NR(332, 294, 26, 1318):
            return LxInotifyInit(A);
        case LX_NR(292, 254, 27, 1278):
            return B ? InotifyWatch(A, (PCSTR)B, C, 0) : -14;
        case LX_NR(293, 255, 28, 1279):
            return InotifyWatch(A, NULL, 0, B);
        case LX_NR(324, 285, 47, 1303):
#ifdef _M_IX86
            return AllocateRange(A, B, LX_OFFSET(C, D), LX_OFFSET(E, F));
#else
            return AllocateRange(A, B, C, D);
#endif
        case LX_NR(143, 73, 32, 1145):
            return Flock(A, B);
        case LX_NR(3, 0, 63, 1026):
            return ReadWrite(A, (PVOID)B, C, FALSE, FALSE, FALSE, 0);
        case LX_NR(4, 1, 64, 1027):
            return ReadWrite(A, (PVOID)B, C, TRUE, FALSE, FALSE, 0);
        case LX_NR(6, 3, 57, 1029):
            return LxClose(A);
        case LX_NR(108, 5, 80, 1212):
            return StatAt(A, NULL, (PVOID)B, LX_AT_EMPTY_PATH, 0);
        case LX_NR(19, 8, 62, 1040):
            return Seek(A, (LONG_PTR)B, C, NULL);
        case LX_NR(54, 16, 29, 1065):
            return Ioctl(A, B, (PVOID)C);
        case LX_NR(180, 17, 67, 1148):
            return ReadWrite(A, (PVOID)B, C, FALSE, FALSE, TRUE, LX_OFFSET(D, E));
        case LX_NR(181, 18, 68, 1149):
            return ReadWrite(A, (PVOID)B, C, TRUE, FALSE, TRUE, LX_OFFSET(D, E));
        case LX_NR(145, 19, 65, 1146):
            return ReadWrite(A, (PVOID)B, C, FALSE, TRUE, FALSE, 0);
        case LX_NR(146, 20, 66, 1147):
            return ReadWrite(A, (PVOID)B, C, TRUE, TRUE, FALSE, 0);
        case LX_NR(308, 270, 72, 1294):
            return MaskedWait(A, B, C, D, E, F, TRUE, sizeof(A) == 8);
        case LX_NR(41, 32, 23, 1057):
            return Dup(A, 0, FALSE, 0);
        case LX_NR(55, 72, 25, 1066):
            return Fcntl(A, B, C);
        case LX_NR(118, 74, 82, 1051):
        case LX_NR(148, 75, 83, 1052):
            return FileControl(A, NULL, TRUE, 0);
        case LX_NR(92, 76, 45, 1097):
            return FileControl(-1, (PCSTR)A, FALSE, (LONG_PTR)B);
        case LX_NR(93, 77, 46, 1098):
            return FileControl(A, NULL, FALSE, (LONG_PTR)B);
        case LX_NR(183, 79, 17, 1184):
            return GetPath(CurrentPath(), (PCHAR)A, B, TRUE);
        case LX_NR(12, 80, 49, 1034):
            return ChangeDirectory(LX_AT_FDCWD, (PCSTR)A);
        case LX_NR(133, 81, 50, 1035):
            return ChangeDirectory(A, NULL);
        case LX_NR(60, 95, 166, 1067):
            return InterlockedExchange((PLONG)&CreationMask, A & 0777);
        case LX_NR(220, 217, 61, 1214):
            return GetDents(A, (PUCHAR)B, C, TRUE);
        case LX_NR(295, 257, 56, 1281):
            return Open(A, (PCSTR)B, C, D);
        case LX_NR(296, 258, 34, 1282):
            return PathOperation(A, (PCSTR)B, FILE_CREATE, FILE_DIRECTORY_FILE, FILE_READ_ATTRIBUTES, C);
        case LX_NR(300, 262, 79, 1286):
            return StatAt(A, (PCSTR)B, (PVOID)C, D, 1);
        case LX_NR(301, 263, 35, 1287):
            return Unlink(A, (PCSTR)B, C);
        case LX_NR(302, 264, 38, 1288):
            return Rename(A, (PCSTR)B, C, (PCSTR)D, 0, FALSE);
        case LX_NR(303, 265, 37, 1289):
            return Rename(A, (PCSTR)B, C, (PCSTR)D, E, TRUE);
        case LX_NR(304, 266, 36, 1290):
            return SymbolicLink((PCSTR)A, B, (PCSTR)C);
        case LX_NR(94, 91, 52, 1099):
            return ChangeAttributes(A, NULL, LX_AT_EMPTY_PATH, FALSE, B, 0);
        case LX_NR(306, 268, 53, 1292):
            return ChangeAttributes(A, (PCSTR)B, 0, FALSE, C, 0);
        case LX_NR(452, 452, 452, 1476):
            return ChangeAttributes(A, (PCSTR)B, D, FALSE, C, 0);
        case LX_NR(207, 93, 55, 1100):
            return ChangeAttributes(A, NULL, LX_AT_EMPTY_PATH, TRUE, B, C);
        case LX_NR(298, 260, 54, 1284):
            return ChangeAttributes(A, (PCSTR)B, E, TRUE, C, D);
        case LX_NR(305, 267, 78, 1291):
            return ReadLink(A, (PCSTR)B, (PCHAR)C, D);
        case LX_NR(307, 269, 48, 1293):
            return AccessPath(A, (PCSTR)B, C, 0);
        case LX_NR(309, 271, 73, 1295):
            return MaskedWait(A, B, C, D, E, F, FALSE, sizeof(A) == 8);
        case LX_NR(330, 292, 24, 1316):
            return (LONG)A == (LONG)B ? -22 : Dup(A, B, TRUE, C);
        case LX_NR(331, 293, 59, 1317):
            return Pipe((PLONG)A, B);
        case LX_NR(333, 295, 69, 1319):
            return ReadWrite(A, (PVOID)B, C, FALSE, TRUE, TRUE, LX_OFFSET(D, E));
        case LX_NR(334, 296, 70, 1320):
            return ReadWrite(A, (PVOID)B, C, TRUE, TRUE, TRUE, LX_OFFSET(D, E));
        case LX_NR(353, 316, 276, 1338):
            return Rename(A, (PCSTR)B, C, (PCSTR)D, E, FALSE);
        case LX_NR(383, 332, 291, 1350):
            return StatAt(A, (PCSTR)B, (PVOID)E, C, 2);
        case LX_NR(99, 137, 43, 1103):
            return StatFs(-1, (PCSTR)A, (PVOID)B, FALSE);
        case LX_NR(100, 138, 44, 1104):
            return StatFs(A, NULL, (PVOID)B, FALSE);
        case LX_NR(320, 280, 88, 1306):
            return SetTimes(A, (PCSTR)B, (PVOID)C, D, 1000000000, sizeof(A) == 8);
#ifndef _M_ARM64
        case LX_LEGACY_NR(83, 88, 1091):
            return SymbolicLink((PCSTR)A, LX_AT_FDCWD, (PCSTR)B);
        case LX_LEGACY_NR(15, 90, 1038):
            return ChangeAttributes(LX_AT_FDCWD, (PCSTR)A, 0, FALSE, B, 0);
        case LX_LEGACY_NR(212, 92, 1039):
            return ChangeAttributes(LX_AT_FDCWD, (PCSTR)A, 0, TRUE, B, C);
        case LX_LEGACY_NR(198, 94, 1124):
            return ChangeAttributes(LX_AT_FDCWD, (PCSTR)A, LX_AT_NOFOLLOW, TRUE, B, C);
#ifdef _M_IX86
        case 16:
        case 95:
        case 182:
            return ChangeAttributes(Number == 95 ? A : LX_AT_FDCWD, Number == 95 ? NULL : (PCSTR)A,
                                    Number == 95 ? LX_AT_EMPTY_PATH : Number == 16 ? LX_AT_NOFOLLOW : 0,
                                    TRUE, (USHORT)B == 65535 ? MAXULONG : (USHORT)B,
                                    (USHORT)C == 65535 ? MAXULONG : (USHORT)C);
#endif
        case LX_LEGACY_NR(5, 2, 1028):
            return Open(LX_AT_FDCWD, (PCSTR)A, B, C);
        case LX_LEGACY_NR(106, 4, 1210):
            return StatAt(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, 0, 0);
        case LX_LEGACY_NR(107, 6, 1211):
            return StatAt(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, LX_AT_NOFOLLOW, 0);
        case LX_LEGACY_NR(168, 7, 1090):
            return Poll((LX_POLLFD *)A, B, (LONG)C * 10000LL);
        case LX_LEGACY_NR(33, 21, 1049):
            return AccessPath(LX_AT_FDCWD, (PCSTR)A, B, 0);
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(42, 22):
            return Pipe((PLONG)A, 0);
#endif
        case LX_LEGACY_NR(142, 23, 1089):
            return SelectFiles(A, (PUCHAR)B, (PUCHAR)C, (PUCHAR)D, (PVOID)E, sizeof(A) == 8, FALSE);
        case LX_LEGACY_NR(63, 33, 1070):
            return Dup(A, B, TRUE, 0);
        case LX_LEGACY_NR(141, 78, 1144):
            return GetDents(A, (PUCHAR)B, C, FALSE);
        case LX_LEGACY_NR(38, 82, 1054):
            return Rename(LX_AT_FDCWD, (PCSTR)A, LX_AT_FDCWD, (PCSTR)B, 0, FALSE);
        case LX_LEGACY_NR(39, 83, 1055):
            return PathOperation(LX_AT_FDCWD, (PCSTR)A, FILE_CREATE, FILE_DIRECTORY_FILE, FILE_READ_ATTRIBUTES, B);
        case LX_LEGACY_NR(40, 84, 1056):
            return Unlink(LX_AT_FDCWD, (PCSTR)A, LX_AT_REMOVEDIR);
        case LX_LEGACY_NR(8, 85, 1030):
            return Open(LX_AT_FDCWD, (PCSTR)A, LX_O_CREAT | LX_O_WRONLY | LX_O_TRUNC, B);
        case LX_LEGACY_NR(9, 86, 1031):
            return Rename(LX_AT_FDCWD, (PCSTR)A, LX_AT_FDCWD, (PCSTR)B, 0, TRUE);
        case LX_LEGACY_NR(10, 87, 1032):
            return Unlink(LX_AT_FDCWD, (PCSTR)A, 0);
        case LX_LEGACY_NR(85, 89, 1092):
            return ReadLink(LX_AT_FDCWD, (PCSTR)A, (PCHAR)B, C);
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(30, 132):
            return SetTimes(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, 0, 1, sizeof(A) == 8);
#endif
        case LX_LEGACY_NR(271, 235, 1036):
            return SetTimes(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, 0, 1000000, sizeof(A) == 8);
        case LX_LEGACY_NR(299, 261, 1285):
            return SetTimes(A, (PCSTR)B, (PVOID)C, 0, 1000000, sizeof(A) == 8);
#endif
        case LX_NR(436, 436, 436, 1460):
            return CloseRange(A, B, C);
        case LX_NR(439, 439, 439, 1463):
            return AccessPath(A, (PCSTR)B, C, D);
#ifndef _WIN64
        case 140:
            return Seek(A, LX_OFFSET(C, B), E, (PLONGLONG)D);
        case 193:
            return FileControl(-1, (PCSTR)A, FALSE, LX_OFFSET(B, C));
        case 194:
            return FileControl(A, NULL, FALSE, LX_OFFSET(B, C));
        case 195:
            return StatAt(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, 0, 1);
        case 196:
            return StatAt(LX_AT_FDCWD, (PCSTR)A, (PVOID)B, LX_AT_NOFOLLOW, 1);
        case 197:
            return StatAt(A, NULL, (PVOID)B, LX_AT_EMPTY_PATH, 1);
        case 221:
            return Fcntl(A, B, C);
        case 268:
            return B == sizeof(LX_STATFS) ? StatFs(-1, (PCSTR)A, (PVOID)C, TRUE) : -22;
        case 269:
            return B == sizeof(LX_STATFS) ? StatFs(A, NULL, (PVOID)C, TRUE) : -22;
        case 412:
            return SetTimes(A, (PCSTR)B, (PVOID)C, D, 1000000000, TRUE);
        case 413:
            return MaskedWait(A, B, C, D, E, F, TRUE, TRUE);
        case 414:
            return MaskedWait(A, B, C, D, E, F, FALSE, TRUE);
#endif
        default:
            return LxIpcSystemCall(Number, A, B, C, D, E, F);
    }
}

LONG
LxExecPath(LONG Dir, PCSTR User, ULONG Flags, PCHAR Buffer, ULONG Size)
{
    LX_FILE *File;
    PWSTR Path;
    LONG Result;
    CHAR First;
    LX_STATX Stat;

    if (!FileCopyIn(&First, User, 1))
        return -14;
    if (!First && (Flags & LX_AT_EMPTY_PATH))
    {
        File = LxLookup(Dir);
        if (!File)
            return -9;
        Path = FilePath(File);
        LxRelease(File);
        if (!Path)
            return -12;
    }
    else
    {
        if (Flags & LX_AT_NOFOLLOW)
        {
            Result = StatAt(Dir, User, &Stat, LX_AT_NOFOLLOW, 2);
            if (Result)
                return Result;
            if ((Stat.Mode & 0170000) == 0120000)
                return -40;
        }
        Result = Resolve(Dir, User, &Path);
        if (Result)
            return Result;
        Result = FollowVirtual(&Path);
        if (Result)
            return Result;
    }
    Result = GetPath(Path, Buffer, Size, TRUE);
    return Result < 0 ? Result : 0;
}
