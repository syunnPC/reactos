/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File event subscriptions and per-description notification queues
 */

#define _NTSYSTEM_
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"

#define IN_MASK_CREATE 0x10000000
#define IN_MASK_ADD    0x20000000
#define IN_ISDIR       0x40000000
#define IN_ONESHOT     0x80000000
#define IN_IGNORED     0x8000
#define IN_OVERFLOW    0x4000

typedef struct
{
    LONG Watch;
    ULONG Mask, Cookie, Length;
} LX_NOTIFY_EVENT;

C_ASSERT(sizeof(LX_NOTIFY_EVENT) == 16);

static LX_NOTIFY_QUEUE *
GetQueue(LX_FILE *File)
{
    return &LxSessionFiles->Queues[File->Socket - 1];
}

LONG
LxInotifyInit(ULONG Flags)
{
    LX_FILE *File;
    ULONG i;
    LONG Result;

    if (Flags & ~LX_FD_FLAGS)
        return -22;
    Result = LxNewIpcFile(LxInotify, Flags, 0, &File);
    if (Result)
        return Result;
    File->Flags &= ~LX_O_ACCMODE;
    File->State->Flags = File->Flags;
    LxIpcLock();
    for (i = 0; i < RTL_NUMBER_OF(LxSessionFiles->Queues); ++i)
    {
        if (!LxSessionFiles->Queues[i].Used)
        {
            File->Socket = i + 1;
            GetQueue(File)->Used = TRUE;
            break;
        }
    }
    LxIpcUnlock();
    if (!File->Socket)
    {
        LxRelease(File);
        return -24;
    }
    return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

static VOID
Remove(LX_WATCH *Watch)
{
    Watch->Queue = 0;
    --LxSessionFiles->Watches;
}

VOID
LxInotifyClose(LX_FILE *File)
{
    OBJECT_BASIC_INFORMATION Info;
    ULONG i;

    LxIpcLock();
    if (NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
        Info.HandleCount == 1)
    {
        for (i = 0; i < RTL_NUMBER_OF(LxSessionFiles->Watch); ++i)
            if (LxSessionFiles->Watch[i].Queue == File->Socket)
                Remove(&LxSessionFiles->Watch[i]);
        RtlZeroMemory(GetQueue(File), sizeof(LX_NOTIFY_QUEUE));
    }
    NtClose(File->Shared);
    File->Shared = NULL;
    LxIpcUnlock();
}

static VOID
Enqueue(LX_WATCH *Watch, ULONG Mask, ULONG Cookie, PCWSTR Name)
{
    LX_NOTIFY_QUEUE *Queue = &LxSessionFiles->Queues[Watch->Queue - 1];
    LX_NOTIFY_EVENT Event = {Watch->Id, Mask, Cookie, 0};
    CHAR Bytes[1024] = {0};
    ULONG Length, Size;

    if (Name)
    {
        if (!NT_SUCCESS(RtlUnicodeToUTF8N(Bytes, sizeof(Bytes) - 1, &Length, Name, wcslen(Name) * sizeof(WCHAR))))
            return;
        Event.Length = ALIGN_UP_BY(Length + 1, sizeof(Event));
    }
    Size = sizeof(Event) + Event.Length;
    if (Queue->Length + Size + sizeof(Event) > sizeof(Queue->Data))
    {
        if (Queue->Overflow)
            return;
        Queue->Overflow = TRUE;
        Event.Watch = -1;
        Event.Mask = IN_OVERFLOW;
        Event.Length = Event.Cookie = 0;
        Size = sizeof(Event);
    }
    if (Queue->Length && Queue->Last + Size == Queue->Length &&
        !memcmp(Queue->Data + Queue->Last, &Event, sizeof(Event)) &&
        !memcmp(Queue->Data + Queue->Last + sizeof(Event), Bytes, Event.Length))
        return;
    Queue->Last = Queue->Length;
    RtlCopyMemory(Queue->Data + Queue->Length, &Event, sizeof(Event));
    RtlCopyMemory(Queue->Data + Queue->Length + sizeof(Event), Bytes, Event.Length);
    Queue->Length += Size;
    ++Queue->Sequence;
    LxNotify();
}

LONG
LxInotifyWatch(LX_FILE *File, PCWSTR Path, ULONG Mask, LONG Id)
{
    LX_WATCH *Free = NULL, *Watch;
    ULONG i;
    LONG Result = Path ? -28 : -22;

    if (File->Type != LxInotify)
        return -22;
    if (Path && (!(Mask & 0xfff) || (Mask & ~0xf700efffU) ||
                 ((Mask & IN_MASK_ADD) && (Mask & IN_MASK_CREATE))))
        return -22;
    LxIpcLock();
    for (i = 0; i < RTL_NUMBER_OF(LxSessionFiles->Watch); ++i)
    {
        Watch = &LxSessionFiles->Watch[i];
        if (!Watch->Queue)
            Free = Watch;
        if (Watch->Queue != File->Socket || (Path ? wcscmp(Watch->Path, Path) : Watch->Id != Id))
            continue;
        if (!Path)
        {
            Enqueue(Watch, IN_IGNORED, 0, NULL);
            Remove(Watch);
            Result = 0;
        }
        else if (Mask & IN_MASK_CREATE)
            Result = -17;
        else
        {
            Watch->Mask = (Mask & IN_MASK_ADD) ? Watch->Mask | Mask : Mask;
            Result = Watch->Id;
        }
        goto Done;
    }
    if (Path && Free)
    {
        if (wcslen(Path) >= RTL_NUMBER_OF(Free->Path))
        {
            Result = -36;
            goto Done;
        }
        Free->Queue = File->Socket;
        Free->Mask = Mask;
        wcscpy(Free->Path, Path);
        Result = Free->Id = ++GetQueue(File)->Next;
        ++LxSessionFiles->Watches;
    }
Done:
    LxIpcUnlock();
    return Result;
}

static VOID
NotifyPath(PCWSTR Path, ULONG Mask, BOOLEAN Directory, PCWSTR Destination, ULONG Cookie)
{
    PCWSTR Name = wcsrchr(Path, '/');
    ULONG i, Parent;

    if (!Name)
        return;
    Parent = Name == Path ? 1 : Name - Path;
    for (i = 0; i < RTL_NUMBER_OF(LxSessionFiles->Watch); ++i)
    {
        LX_WATCH *Watch = &LxSessionFiles->Watch[i];
        ULONG Event = Mask;
        BOOLEAN Self, Deleted, Sent;

        if (!Watch->Queue)
            continue;
        Self = !wcscmp(Watch->Path, Path);
        if (Self)
        {
            if (Mask == LX_IN_CREATE || Mask == LX_IN_MOVE_TO)
                continue;
            if (Mask == LX_IN_DELETE)
                Event = LX_IN_DELETE_SELF;
            if (Destination)
            {
                Event = LX_IN_MOVE_SELF;
                if (wcslen(Destination) < RTL_NUMBER_OF(Watch->Path))
                    wcscpy(Watch->Path, Destination);
            }
        }
        else if (wcslen(Watch->Path) != Parent || wcsncmp(Watch->Path, Path, Parent))
            continue;
        Deleted = Self && Mask == LX_IN_DELETE;
        Sent = !!(Event & Watch->Mask);
        if (Sent)
            Enqueue(Watch, Event | (Directory && !Deleted ? IN_ISDIR : 0), Self ? 0 : Cookie, Self ? NULL : Name + 1);
        if (Deleted || (Sent && (Watch->Mask & IN_ONESHOT)))
        {
            Enqueue(Watch, IN_IGNORED, 0, NULL);
            Remove(Watch);
        }
    }
}

VOID
LxFileEvent(PCWSTR Path, ULONG Mask, BOOLEAN Directory, PCWSTR Destination)
{
    ULONG Cookie = 0;

    if (!Path || !LxSessionFiles || !LxSessionFiles->Watches)
        return;
    LxIpcLock();
    if (Destination)
        Cookie = ++LxSessionFiles->Cookie;
    NotifyPath(Path, Mask, Directory, Destination, Cookie);
    if (Destination)
        NotifyPath(Destination, LX_IN_MOVE_TO, Directory, NULL, Cookie);
    LxIpcUnlock();
}

ULONG
LxInotifyBytes(LX_FILE *File, PULONG Sequence)
{
    ULONG Length;
    LxIpcLock();
    Length = GetQueue(File)->Length;
    if (Sequence)
        *Sequence = GetQueue(File)->Sequence;
    LxIpcUnlock();
    return Length;
}

LONG
LxInotifyRead(LX_FILE *File, LX_IOVEC *Vector, ULONG Count)
{
    LX_NOTIFY_QUEUE *Queue = GetQueue(File);
    LX_WAIT_SET Set;
    LX_IOVEC Io;
    LX_NOTIFY_EVENT Event;
    ULONG i, Done = 0, Size;
    LONG Result;

    if (!Count)
        return 0;
    for (;;)
    {
        LxBeginWait(&Set, !(File->State->Flags & LX_O_NONBLOCK));
        LxIpcLock();
        if (Queue->Length || (File->State->Flags & LX_O_NONBLOCK))
            break;
        LxIpcUnlock();
        Result = LxWaitSet(&Set, MAXLONGLONG);
        if (Result)
            return Result;
    }
    LxWaitSet(&Set, 0);
    Result = Queue->Length ? -22 : -11;
    for (i = 0; i < Count && Done < Queue->Length; ++i)
    {
        if (!FileCopyIn(&Io, Vector + i, sizeof(Io)))
        {
            Result = -14;
            break;
        }
        while (Done < Queue->Length)
        {
            RtlCopyMemory(&Event, Queue->Data + Done, sizeof(Event));
            Size = sizeof(Event) + Event.Length;
            if (Io.Length < Size)
                goto Finish;
            if (FileCopyOut(Io.Base, Queue->Data + Done, Size))
            {
                Result = -14;
                goto Finish;
            }
            if (Event.Mask == IN_OVERFLOW)
                Queue->Overflow = FALSE;
            Done += Size;
            Io.Base = (PUCHAR)Io.Base + Size;
            Io.Length -= Size;
        }
    }
Finish:
    if (Done)
    {
        Queue->Length -= Done;
        Queue->Last = Queue->Length ? Queue->Last - Done : 0;
        RtlMoveMemory(Queue->Data, Queue->Data + Done, Queue->Length);
        Result = Done;
    }
    LxIpcUnlock();
    return Result;
}
