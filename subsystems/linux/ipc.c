/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux memory files, event counters and interval timers
 */

#define _NTSYSTEM_
#include <stdio.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "tmpfs.h"
#include <ndk/kefuncs.h>

#define LX_SECOND 10000000LL
#define LX_EPOCH 116444736000000000LL
#define LX_SEAL_SHRINK 2
#define LX_SEAL_GROW 4
#define LX_SEAL_WRITE 8
#define LX_SEAL_FUTURE_WRITE 16
#define LX_SEAL_EXEC 32

NTSTATUS
LxAttachState(LX_FILE *File, HANDLE Section)
{
    SIZE_T Bytes = 0;

    File->Shared = Section;
    if (File->Backing)
    {
        NTSTATUS Status = NtMapViewOfSection(File->Backing, NtCurrentProcess(), (PVOID *)&File->Inode,
                                             0, 0, NULL, &Bytes, ViewShare, 0, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
        Bytes = 0;
    }
    if (File->Type == LxRegular || File->Type == LxDirectory)
        return STATUS_SUCCESS;
    return NtMapViewOfSection(
        Section, NtCurrentProcess(), (PVOID *)&File->State, 0, 0, NULL, &Bytes, ViewShare, 0, PAGE_READWRITE);
}

/* The control page belongs to the open file description. Its handles and
 * the data object are always transferred together, including across exec. */
NTSTATUS
LxCreateState(LX_FILE *File, ULONG Extra)
{
    HANDLE Section;
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Size.QuadPart = sizeof(LX_STATE) + Extra;
    if (File->Type == LxMemfd && !Extra)
        Status = LxDescription(File->Id, &Section, TRUE);
    else
        Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (NT_SUCCESS(Status))
        Status = LxAttachState(File, Section);
    return Status;
}

LONG
LxNewIpcFile(LX_TYPE Type, ULONG Flags, ULONG Extra, LX_FILE **Result)
{
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    LX_FILE *File;
    NTSTATUS Status;

    File = LxNewFile(NULL, LX_O_RDWR | Flags, Type, NULL);
    if (!File)
        return -12;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Status = STATUS_SUCCESS;
    if (Type == LxMemfd)
    {
        /* Size and seals belong to the inode. Reopening through procfs
         * shares them while allocating an independent file description. */
        Size.QuadPart = sizeof(LX_STATE);
        Status = NtCreateSection(&File->Backing, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE,
                                 SEC_COMMIT, NULL);
    }
    if (NT_SUCCESS(Status))
        Status = LxCreateState(File, Extra);
    if (NT_SUCCESS(Status))
    {
        File->State->Flags = File->Flags;
        switch (Type)
        {
            case LxMemfd:
                File->Inode->InodeId = File->Id;
                break;
            case LxTimer:
                Status = NtCreateTimer(&File->Handle, TIMER_ALL_ACCESS, &Attributes, NotificationTimer);
                break;
            case LxEvent:
            case LxSocket:
                Status = NtCreateEvent(&File->Handle, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE);
                break;
            default:
                break;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        LxRelease(File);
        return LxError(Status);
    }
    *Result = File;
    return 0;
}

/* A dma-buf has a fixed extent. Each export or import owns a section
 * handle independently of the fd table and its per-process refcounts. */
LONG
LxDmaBuffer(LX_FILE *Source, ULONG Bytes, ULONG Flags, LX_FILE **Result)
{
    LX_FILE *File = LxNewFile(NULL, Flags, LxMemfd, NULL);
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    NTSTATUS Status;

    if (!File)
        return -12;
    Status = LxCreateState(File, 0);
    if (NT_SUCCESS(Status))
    {
        if (Source)
        {
            File->Id = Source->Id;
            Bytes = Source->State->Size;
            Status = NtDuplicateObject(NtCurrentProcess(), Source->Handle, NtCurrentProcess(),
                                       &File->Handle, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
        }
        else
        {
            InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
            Size.QuadPart = Bytes;
            Status = NtCreateSection(&File->Handle, SECTION_ALL_ACCESS, &Attributes, &Size,
                                     PAGE_READWRITE, SEC_COMMIT, NULL);
        }
    }
    if (!NT_SUCCESS(Status))
    {
        LxRelease(File);
        return LxError(Status);
    }
    File->State->Flags = File->Flags;
    File->State->DmaBuf = TRUE;
    File->State->Size = Bytes;
    File->State->Seals = LX_SEAL_SEAL | LX_SEAL_SHRINK | LX_SEAL_GROW;
    *Result = File;
    return 0;
}

static LONG
MemCreate(PCSTR Name, ULONG Flags)
{
    LX_FILE *File;
    CHAR Byte;
    LONG Result;
    ULONG i;

    if ((Flags & ~0x1b) || (Flags & 0x18) == 0x18)
        return -22;
    for (i = 0; i <= 249; ++i)
    {
        if (!FileCopyIn(&Byte, Name + i, 1))
            return -14;
        if (!Byte)
            break;
    }
    if (i > 249)
        return -22;
    Result = LxNewIpcFile(LxMemfd, 0, 0, &File);
    if (Result)
        return Result;
    File->Inode->NoExec = !!(Flags & 8);
    File->Inode->Seals = File->Inode->NoExec ? LX_SEAL_EXEC : Flags & 2 ? 0 : LX_SEAL_SEAL;
    return LxInstall(File, 0, FALSE, Flags & 1);
}

/* A pagefile section charges prototype PTEs for its entire capacity.
 * Defer creation until the first access or export so F_SEAL_GROW can
 * bound that charge. Hold the IPC lock until the handle is published. */
NTSTATUS
LxEnsureMemfd(LX_FILE *File)
{
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    HANDLE Section;
    NTSTATUS Status;

    if (File->Type != LxMemfd || File->Handle)
        return STATUS_SUCCESS;
    Size.QuadPart = (LX_MEM_STATE(File)->Seals & LX_SEAL_GROW) ?
                    max(PAGE_SIZE, LX_FILE_SIZE(File)) : LX_MEM_LIMIT;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (NT_SUCCESS(Status))
        File->Handle = Section;
    return Status;
}

LONG
LxReopenMemfd(LX_FILE *Source, ULONG Flags)
{
    LX_FILE *File;
    NTSTATUS Status;
    LONG Result;

    if (Flags & LX_O_DIRECTORY)
        return -20;
    File = LxNewFile(NULL, Flags, LxMemfd, NULL);
    if (!File)
        return -12;
    LxIpcLock();
    Status = LxEnsureMemfd(Source);
    LxIpcUnlock();
    if (NT_SUCCESS(Status))
        Status = NtDuplicateObject(NtCurrentProcess(), Source->Handle, NtCurrentProcess(),
                                   &File->Handle, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
    if (NT_SUCCESS(Status))
        Status = NtDuplicateObject(NtCurrentProcess(), Source->Backing, NtCurrentProcess(),
                                   &File->Backing, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
    if (NT_SUCCESS(Status))
        Status = LxCreateState(File, 0);
    Result = LxError(Status);
    if (!Result)
    {
        File->State->Flags = File->Flags;
        if (Flags & LX_O_TRUNC)
            Result = LxMemTruncate(File, 0);
    }
    if (Result)
    {
        LxRelease(File);
        return Result;
    }
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

/* A shared mapping may outlive every descriptor. Keep one handle per
 * writable view so fork, munmap and process exit update the count in NT. */
static NTSTATUS
MemWriters(ULONGLONG Id, PHANDLE Writer, BOOLEAN Create)
{
    WCHAR Buffer[64];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;

    _snwprintf(Buffer, RTL_NUMBER_OF(Buffer), L"\\RPC Control\\LxMem-%08lx%08lx", (ULONG)(Id >> 32), (ULONG)Id);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, Create ? OBJ_OPENIF | OBJ_INHERIT : 0, NULL, NULL);
    if (Create)
        return NtCreateEvent(Writer, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
    return NtOpenEvent(Writer, SYNCHRONIZE, &Attributes);
}

BOOLEAN
LxMemMapped(ULONGLONG Id)
{
    HANDLE Writer;
    if (!NT_SUCCESS(MemWriters(Id, &Writer, FALSE)))
        return FALSE;
    NtClose(Writer);
    return TRUE;
}

NTSTATUS
LxMemMapping(LX_FILE *File, PHANDLE Writer, BOOLEAN Writable)
{
    NTSTATUS Status = LxEnsureMemfd(File);
    if (!NT_SUCCESS(Status) || !Writer)
        return Status;
    if ((File->State->DmaBuf && !(File->Flags & LX_O_RDWR)) ||
        (LX_MEM_STATE(File)->Seals & (LX_SEAL_WRITE | LX_SEAL_FUTURE_WRITE)))
        return Writable ? STATUS_PRIVILEGE_NOT_HELD : STATUS_SUCCESS;
    if (!(File->Flags & LX_O_RDWR))
        return Writable ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
    return MemWriters(LX_TMP_FILE(File) ? LX_FILE_NODE(File)->Id : LX_MEM_ID(File), Writer, TRUE);
}

LONG
LxSeals(LX_FILE *File, ULONG Command, ULONG Value)
{
    LONG Result = 0;
    HANDLE Writer;

    if (File->Type != LxMemfd)
        return -22;
    LxIpcLock();
    if (Command == 1034)
        Result = LX_MEM_STATE(File)->Seals;
    else if (!(File->Flags & LX_O_ACCMODE))
        Result = -1;
    else if (Value & ~63)
        Result = -22;
    else if (LX_MEM_STATE(File)->Seals & LX_SEAL_SEAL)
        Result = -1;
    else if (((Value & LX_SEAL_WRITE) || ((Value & LX_SEAL_EXEC) && !LX_MEM_STATE(File)->NoExec)) &&
             NT_SUCCESS(MemWriters(LX_MEM_ID(File), &Writer, FALSE)))
    {
        NtClose(Writer);
        Result = -16;
    }
    else
    {
        if ((Value & LX_SEAL_EXEC) && !LX_MEM_STATE(File)->NoExec)
            Value |= LX_SEAL_SHRINK | LX_SEAL_GROW | LX_SEAL_WRITE | LX_SEAL_FUTURE_WRITE;
        LX_MEM_STATE(File)->Seals |= Value;
    }
    LxIpcUnlock();
    return Result;
}

static LONG
MemCopy(LX_FILE *File, PVOID Buffer, ULONG Length, BOOLEAN Write, LONGLONG Offset)
{
    PVOID View = NULL;
    SIZE_T Prefix = Offset & (MM_ALLOCATION_GRANULARITY - 1);
    SIZE_T Bytes = Length + Prefix;
    LARGE_INTEGER Start;
    NTSTATUS Status;
    LONG Result = 0;

    if (!Length)
        return 0;
    Status = LxEnsureMemfd(File);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Start.QuadPart = Offset - Prefix;
    Status =
        NtMapViewOfSection(File->Handle, NtCurrentProcess(), &View, 0, 0, &Start, &Bytes, ViewUnmap, 0, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    if (!Buffer && Write)
        RtlZeroMemory((PUCHAR)View + Prefix, Length);
    else if (Write)
        Result = FileCopyIn((PUCHAR)View + Prefix, Buffer, Length) ? 0 : -14;
    else
        Result = FileCopyOut(Buffer, (PUCHAR)View + Prefix, Length);
    NtUnmapViewOfSection(NtCurrentProcess(), View);
    return Result;
}

/* Limit transient mappings in fragmented 32-bit address spaces. */
static LONG
ZeroRange(LX_FILE *File, LONGLONG Start, LONGLONG End)
{
    LONG Result = 0;
    while (!Result && End > Start)
    {
        ULONG Bytes = min(End - Start, 1024 * 1024);
        Result = MemCopy(File, NULL, Bytes, TRUE, Start);
        Start += Bytes;
    }
    return Result;
}

LONG
LxMemTruncate(LX_FILE *File, LONGLONG Size)
{
    LX_STATE *State = LX_MEM_STATE(File);
    LONG Result = 0;

    LxIpcLock();
    if (Size < 0)
        Result = -22;
    else if (Size > (LX_TMP_FILE(File) ? LX_TMP_LIMIT : LX_MEM_LIMIT))
        Result = -27;
    else if (
        (Size < LX_FILE_SIZE(File) && (State->Seals & LX_SEAL_SHRINK)) ||
        (Size > LX_FILE_SIZE(File) && (State->Seals & LX_SEAL_GROW)))
        Result = -1;
    else if (File->Handle && Size < LX_FILE_SIZE(File))
        Result = ZeroRange(File, Size, LX_FILE_SIZE(File));
    else if (LX_TMP_FILE(File))
        Result = ZeroRange(File, LX_FILE_SIZE(File), Size);
    else if (File->Handle && Size > LX_FILE_SIZE(File) && (LX_FILE_SIZE(File) & (PAGE_SIZE - 1)))
    {
        /* A shared writer can dirty the last page beyond the logical EOF. */
        LONGLONG End = min(Size, (LX_FILE_SIZE(File) + PAGE_SIZE - 1) & ~(LONGLONG)(PAGE_SIZE - 1));
        Result = MemCopy(File, NULL, End - LX_FILE_SIZE(File), TRUE, LX_FILE_SIZE(File));
    }
    if (!Result)
        LX_FILE_SIZE(File) = Size;
    LxIpcUnlock();
    return Result;
}

LONG_PTR
LxMemSeek(LX_FILE *File, LONGLONG Offset, ULONG Whence, PLONGLONG Result)
{
    LONGLONG Base;
    LONG_PTR Value;

    LxIpcLock();
    Base = Whence == 2 ? LX_FILE_SIZE(File) : Whence == 1 ? File->State->Offset : 0;
    if (Whence > 2 || Offset < -Base || Offset > MAXLONGLONG - Base)
        Value = -22;
    else if (!Result && Base + Offset > MAXLONG_PTR)
        Value = -75;
    else
    {
        File->State->Offset = Base + Offset;
        Value = Result ? FileCopyOut(Result, &File->State->Offset, sizeof(*Result)) : (LONG_PTR)(Base + Offset);
    }
    LxIpcUnlock();
    return Value;
}

static LONG
MemIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write, BOOLEAN Positioned, LONGLONG Offset)
{
    LX_STATE *State = File->State;
    LONG Total = 0, Result = 0;
    ULONG Length, i;
    LX_IOVEC Io;
    LONGLONG Limit;

    LxIpcLock();
    if (!Positioned)
        Offset = State->Offset;
    if (Write && (State->Flags & LX_O_APPEND))
        Offset = LX_FILE_SIZE(File);
    Limit = Write ? (LX_TMP_FILE(File) ? LX_TMP_LIMIT : LX_MEM_LIMIT) : LX_FILE_SIZE(File);
    for (i = 0; i < Count; ++i)
    {
        if (!FileCopyIn(&Io, Vector + i, sizeof(Io)))
        {
            Result = -14;
            break;
        }
        if (!Io.Length)
            continue;
        if (Offset >= Limit)
        {
            Result = Write ? -27 : 0;
            break;
        }
        Length = min(Io.Length, (SIZE_T)(Limit - Offset));
        if (Write && ((LX_MEM_STATE(File)->Seals & (LX_SEAL_WRITE | LX_SEAL_FUTURE_WRITE)) ||
                      ((LX_MEM_STATE(File)->Seals & LX_SEAL_GROW) && Offset + Length > LX_FILE_SIZE(File))))
        {
            Result = -1;
            break;
        }
        if (Write && LX_TMP_FILE(File) && Offset > LX_FILE_SIZE(File))
        {
            Result = ZeroRange(File, LX_FILE_SIZE(File), Offset);
            if (Result)
                break;
        }
        Result = Io.Base ? MemCopy(File, Io.Base, Length, Write, Offset) : -14;
        if (Result)
            break;
        Offset += Length;
        Total += Length;
        if (Write)
            LX_FILE_SIZE(File) = max(LX_FILE_SIZE(File), Offset);
    }
    if (!Positioned && Total)
        State->Offset = Offset;
    LxIpcUnlock();
    return Total ? Total : Result;
}

static LONG
CounterCreate(LX_TYPE Type, ULONG Initial, ULONG Flags)
{
    LX_FILE *File;
    LONG Result;

    if (Flags & ~(LX_FD_FLAGS | (Type == LxEvent ? 1 : 0)))
        return -22;
    if (Type == LxTimer && Initial != 0 && Initial != 1 && Initial != 7)
        return -22;
    Result = LxNewIpcFile(Type, Flags & LX_O_NONBLOCK, 0, &File);
    if (Result)
        return Result;
    if (Type == LxEvent)
    {
        File->State->Counter = Initial;
        File->State->Semaphore = Flags & 1;
        if (Initial)
            NtSetEvent(File->Handle, NULL);
    }
    else
        File->State->Clock = Initial;
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

static LONGLONG
TimerNow(LX_STATE *State)
{
    LARGE_INTEGER Now;
    if (State->Clock || State->Relative)
        return LxMonotonicTime();
    NtQuerySystemTime(&Now);
    return Now.QuadPart - LX_EPOCH;
}

/* Use the original deadline to count missed ticks without rounding a
 * sub-millisecond period to the native timer's millisecond period. */
static NTSTATUS
ArmTimer(LX_FILE *File)
{
    LX_STATE *State = File->State;
    LARGE_INTEGER Due;
    if (!State->Due)
    {
        /* Cancelling a signalled notification timer leaves it signalled.
         * Setting it first clears the signal for the next blocking read. */
        Due.QuadPart = MAXLONGLONG;
        NtSetTimer(File->Handle, &Due, NULL, NULL, FALSE, 0, NULL);
        return NtCancelTimer(File->Handle, NULL);
    }
    if (State->Clock || State->Relative)
    {
        Due.QuadPart = TimerNow(State) - State->Due;
        Due.QuadPart = min(-1, Due.QuadPart);
    }
    else
        Due.QuadPart = State->Due + LX_EPOCH;
    return NtSetTimer(File->Handle, &Due, NULL, NULL, FALSE, 0, NULL);
}

static LONG
TimerControl(ULONG Fd, ULONG Flags, PUCHAR Set, PVOID Get, BOOLEAN Wide)
{
    LX_FILE *File = LxLookup(Fd);
    LX_STATE *State;
    LONGLONG Initial = 0, Period = 0, Values[4], Remaining, Now;
    LONG Result = 0;

    if (!File)
        return -9;
    if (File->Type != LxTimer || (Flags & ~1))
    {
        Result = -22;
        goto Done;
    }
    if (Set)
    {
        Result = LxReadTimeout(Set, Wide, TRUE, &Period);
        if (!Result)
            Result = LxReadTimeout(Set + (Wide ? 16 : 8), Wide, TRUE, &Initial);
        if (Result)
            goto Done;
    }
    LxIpcLock();
    State = File->State;
    Now = TimerNow(State);
    if (Get)
    {
        Remaining = State->Due - Now;
        if (State->Due && Remaining <= 0 && State->Interval)
            Remaining = State->Interval + Remaining % State->Interval;
        Remaining = max(Remaining, 0);
        Values[0] = State->Interval / LX_SECOND;
        Values[1] = State->Interval % LX_SECOND * 100;
        Values[2] = Remaining / LX_SECOND;
        Values[3] = Remaining % LX_SECOND * 100;
        if (Wide)
            Result = FileCopyOut(Get, Values, sizeof(Values));
        else
        {
            LONG Small[] = {Values[0], Values[1], Values[2], Values[3]};
            Result = FileCopyOut(Get, Small, sizeof(Small));
        }
    }
    if (Set && !Result)
    {
        /* Relative CLOCK_REALTIME timers must ignore wall clock changes. */
        State->Relative = !(Flags & 1);
        if (Initial && State->Relative)
        {
            Now = LxMonotonicTime();
            Initial = min(Initial, MAXLONGLONG - Now) + Now;
        }
        State->Due = min(Initial, MAXLONGLONG - LX_EPOCH);
        State->Interval = Period;
        State->Sequence++;
        Result = LxError(ArmTimer(File));
        LxNotify();
    }
    LxIpcUnlock();
Done:
    LxRelease(File);
    return Result;
}

LONG
LxIpcEvents(LX_FILE *File, PULONG Sequence, LX_WAIT_SET *Set)
{
    LX_STATE *State = File->State;
    LONG Events = 0;

    LxIpcLock();
    if (File->Type == LxEvent)
    {
        if (State->Counter)
            Events |= LX_POLLIN | LX_POLLRDNORM;
        if (State->Counter < (~0ULL) - 1)
            Events |= LX_POLLOUT | LX_POLLWRNORM;
    }
    else if (File->Type == LxTimer && State->Due)
    {
        /* Only the first deadline in each clock domain can wake us.
         * Rearming a timer and changing an eventfd counter both signal
         * the change event acquired by LxBeginWait before the scan. */
        ULONG Clock = State->Clock || State->Relative;
        if (TimerNow(State) >= State->Due)
            Events = LX_POLLIN | LX_POLLRDNORM;
        else if (Set && Set->Count && (!Set->Due[Clock] || State->Due < Set->Due[Clock]))
        {
            ULONG Index = Set->Due[Clock] ? Set->TimerIndex[Clock] : Set->Count;
            HANDLE Copy;

            if (Index >= RTL_NUMBER_OF(Set->Handles) ||
                !NT_SUCCESS(NtDuplicateObject(NtCurrentProcess(), File->Handle, NtCurrentProcess(),
                                              &Copy, SYNCHRONIZE, 0, 0)))
                Set->Rescan = TRUE;
            else
            {
                if (Index == Set->Count)
                    ++Set->Count;
                else
                    NtClose(Set->Handles[Index]);
                Set->Handles[Index] = Copy;
                Set->TimerIndex[Clock] = Index;
                Set->Due[Clock] = State->Due;
            }
        }
    }
    if (Sequence)
        *Sequence = State->Sequence;
    LxIpcUnlock();
    return Events;
}

static LONG
CounterIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write)
{
    LX_STATE *State = File->State;
    ULONGLONG Value = 0;
    LX_IOVEC Io;
    LONG Result;
    HANDLE Wait;
    LONGLONG Now;

    if (!Count)
        return 0;
    if (!FileCopyIn(&Io, Vector, sizeof(Io)))
        return -14;
    if (Io.Length < sizeof(Value) || (Write && (Io.Length != sizeof(Value) || File->Type == LxTimer)))
        return -22;
    if (Write && !FileCopyIn(&Value, Io.Base, sizeof(Value)))
        return -14;
    if (Value == (~0ULL))
        return -22;
    for (;;)
    {
        Result = -11;
        LxIpcLock();
        if (File->Type == LxTimer)
        {
            Now = TimerNow(State);
            if (State->Due && State->Due <= Now)
            {
                Value = 1 + (State->Interval ? (Now - State->Due) / State->Interval : 0);
                Result = FileCopyOut(Io.Base, &Value, sizeof(Value));
                if (!Result)
                {
                    if (State->Interval)
                    {
                        LONGLONG Next = State->Interval - (Now - State->Due) % State->Interval;
                        State->Due = Now + min(Next, MAXLONGLONG - LX_EPOCH - Now);
                    }
                    else
                        State->Due = 0;
                    ArmTimer(File);
                }
            }
        }
        else if (Write)
        {
            if (Value < (~0ULL) - State->Counter)
            {
                State->Counter += Value;
                if (State->Counter)
                    NtSetEvent(File->Handle, NULL);
                Result = 0;
            }
        }
        else if (State->Counter)
        {
            Value = State->Semaphore ? 1 : State->Counter;
            Result = FileCopyOut(Io.Base, &Value, sizeof(Value));
            if (!Result && !(State->Counter -= Value))
                NtClearEvent(File->Handle);
        }
        if (!Result)
        {
            if (File->Type == LxTimer || Write || !State->Counter)
                State->Sequence++;
            LxNotify();
            Result = sizeof(Value);
        }
        if (Result != -11 || (State->Flags & LX_O_NONBLOCK))
        {
            LxIpcUnlock();
            return Result;
        }
        Wait = Write ? LxWatchChanges() : File->Handle;
        LxIpcUnlock();
        if (!Wait)
            return -12;
        Result = LxError(NtWaitForSingleObject(Wait, TRUE, NULL));
        if (LxInterrupted())
            Result = -4;
        if (Write)
            NtClose(Wait);
        if (Result)
            return Result;
    }
}

LONG
LxIpcIo(LX_FILE *File, LX_IOVEC *Vector, ULONG Count, BOOLEAN Write, BOOLEAN Positioned, LONGLONG Offset)
{
    if (File->Type == LxMemfd)
        return MemIo(File, Vector, Count, Write, Positioned, Offset);
    if (Positioned)
        return -29;
    if (File->Type == LxSocket)
        return LxSocketIo(File, Vector, Count, Write);
    if (File->Type == LxInotify)
        return Write ? -9 : LxInotifyRead(File, Vector, Count);
    if (File->Type == LxSignal)
        return Write ? -22 : LxSignalRead(File, Vector, Count);
    if (File->Type == LxEpoll)
        return -22;
    return CounterIo(File, Vector, Count, Write);
}

LONG_PTR
LxIpcSystemCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F)
{
    LONG_PTR Result;
    switch (Number)
    {
#ifndef _M_ARM64
        case LX_LEGACY_NR(321, 282, 1307):
            return LxSignalFd(A, (PVOID)B, C, 0);
#endif
        case LX_NR(327, 289, 74, 1313):
            return LxSignalFd(A, (PVOID)B, C, D);
        case LX_NR(356, 319, 279, 1340):
            return MemCreate((PCSTR)A, B);
#ifndef _M_ARM64
        case LX_LEGACY_NR(323, 284, 1309):
            return CounterCreate(LxEvent, A, 0);
#endif
        case LX_NR(328, 290, 19, 1314):
            return CounterCreate(LxEvent, A, B);
        case LX_NR(322, 283, 85, 1310):
            return CounterCreate(LxTimer, A, B);
#ifdef _M_IX86
        case 411:
            return C ? TimerControl(A, B, (PUCHAR)C, (PVOID)D, TRUE) : -14;
        case 410:
            return B ? TimerControl(A, 0, NULL, (PVOID)B, TRUE) : -14;
#endif
        case LX_NR(325, 286, 86, 1311):
            return C ? TimerControl(A, B, (PUCHAR)C, (PVOID)D, sizeof(A) == 8) : -14;
        case LX_NR(326, 287, 87, 1312):
            return B ? TimerControl(A, 0, NULL, (PVOID)B, sizeof(A) == 8) : -14;
        default:
            Result = LxEpollCall(Number, A, B, C, D, E, F);
            return Result == -38 ? LxSocketCall(Number, A, B, C, D, E, F) : Result;
    }
}
