/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux readiness waits and epoll interest lists
 */

#define _NTSYSTEM_
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include <ndk/kefuncs.h>

#define LX_EPOLLONESHOT 0x40000000
#define LX_EPOLLET 0x80000000

#if defined(_M_AMD64) || defined(_M_IX86)
#include <pshpack4.h>
#endif
typedef struct
{
    ULONG Events;
    ULONGLONG Data;
} LX_EPOLL_EVENT;
#if defined(_M_AMD64) || defined(_M_IX86)
#include <poppack.h>
#endif

typedef struct
{
    ULONGLONG Id, Data;
    LONG Fd;
    ULONG Events, Last, Sequence;
    BOOLEAN Disabled, Nested;
} LX_INTEREST;

typedef struct
{
    ULONGLONG Id;
    ULONG Count, Cursor;
    LX_INTEREST Items[4096];
} LX_EPOLL;

VOID
LxAddWait(LX_WAIT_SET *Set, HANDLE Handle)
{
    HANDLE Copy;

    if (Set->Count >= RTL_NUMBER_OF(Set->Handles) ||
        !NT_SUCCESS(NtDuplicateObject(NtCurrentProcess(), Handle, NtCurrentProcess(), &Copy, SYNCHRONIZE, 0, 0)))
        Set->Rescan = TRUE;
    else
        Set->Handles[Set->Count++] = Copy;
}

LONG
LxWaitSet(LX_WAIT_SET *Set, LONGLONG Remaining)
{
    LARGE_INTEGER Delay;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Remaining > 0 && !LxInterrupted())
    {
        /* NPFS and console handles do not signal all readiness changes. */
        if (Set->Rescan)
            Remaining = min(Remaining, 100000);
        Delay.QuadPart = -Remaining;
        if (Set->Count)
            Status = NtWaitForMultipleObjects(
                Set->Count, Set->Handles, WaitAny, TRUE, Remaining == MAXLONGLONG ? NULL : &Delay);
        else
            Status = NtDelayExecution(TRUE, &Delay);
    }
    while (Set->Count)
        NtClose(Set->Handles[--Set->Count]);
    if (Remaining > 0 && LxInterrupted())
        return -4;
    return LxError(Status);
}

VOID
LxBeginWait(LX_WAIT_SET *Set, BOOLEAN Wait)
{
    Set->Count = Set->Depth = 0;
    Set->Due[0] = Set->Due[1] = 0;
    Set->Rescan = FALSE;
    if (Wait)
    {
        HANDLE Change = LxWatchChanges();
        if (Change)
            Set->Handles[Set->Count++] = Change;
        else
            Set->Rescan = TRUE;
    }
}

static LONG
EpollCreate(ULONG Flags)
{
    LX_FILE *File;
    LONG Result;
    if (Flags & ~LX_O_CLOEXEC)
        return -22;
    Result = LxNewIpcFile(LxEpoll, 0, sizeof(LX_EPOLL), &File);
    if (Result)
        return Result;
    ((LX_EPOLL *)(File->State + 1))->Id = File->Id;
    return LxInstall(File, 0, FALSE, !!Flags);
}

#define LX_MAX_NESTING 4

/* The graph is shared because an inherited epoll instance can acquire
 * parents and children in different processes. Serialize it with epoll_ctl. */
static LONG
GraphDepth(ULONGLONG Node, ULONGLONG Stop, BOOLEAN Reverse, ULONG Depth)
{
    ULONG i;
    LONG Length = Depth, Next;

    if (Node == Stop)
        return -40;
    if (Depth > LX_MAX_NESTING)
        return -22;
    for (i = 0; i < LxSessionFiles->Edges; ++i)
    {
        LX_EDGE *Edge = &LxSessionFiles->Graph[i];
        if ((Reverse ? Edge->Child : Edge->Parent) != Node)
            continue;
        Next = GraphDepth(Reverse ? Edge->Parent : Edge->Child, Stop, Reverse, Depth + 1);
        if (Next < 0)
            return Next;
        Length = max(Length, Next);
    }
    return Length;
}

static LONG
AddEdge(ULONGLONG Parent, ULONGLONG Child)
{
    LONG Above, Below;
    LX_EDGE *Edge;

    Below = GraphDepth(Child, Parent, FALSE, 0);
    if (Below < 0)
        return Below;
    Above = GraphDepth(Parent, Child, TRUE, 0);
    if (Above < 0 || Above + Below + 1 > LX_MAX_NESTING)
        return -22;
    if (LxSessionFiles->Edges == RTL_NUMBER_OF(LxSessionFiles->Graph))
        return -28;
    Edge = &LxSessionFiles->Graph[LxSessionFiles->Edges++];
    Edge->Parent = Parent;
    Edge->Child = Child;
    return 0;
}

static VOID
RemoveEdge(ULONGLONG Parent, ULONGLONG Child)
{
    ULONG i;
    LX_EDGE *Edge;

    for (i = LxSessionFiles->Edges; i--;)
    {
        Edge = &LxSessionFiles->Graph[i];
        if (Child ? (Parent == Edge->Parent && Child == Edge->Child)
                  : (Parent == Edge->Parent || Parent == Edge->Child))
        {
            *Edge = LxSessionFiles->Graph[--LxSessionFiles->Edges];
            if (Child)
                break;
        }
    }
}

VOID
LxCloseEpoll(LX_FILE *File)
{
    OBJECT_BASIC_INFORMATION Info;

    LxIpcLock();
    if (NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
        Info.HandleCount == 1)
        RemoveEdge(File->Id, 0);
    NtClose(File->Shared);
    File->Shared = NULL;
    LxNotify();
    LxIpcUnlock();
}

/* Probe an inner list without consuming edges, one-shot registrations or
 * round-robin position. Add leaf waits to the caller's native wait set. */
LONG
LxEpollEvents(LX_FILE *File, LX_WAIT_SET *Set, PULONG Sequence)
{
    LX_EPOLL *Poll = (LX_EPOLL *)(File->State + 1);
    ULONG i, Ready, Current, Generation = 0;
    LONG Result = 0;

    if (Set->Depth >= LX_MAX_NESTING + 1)
        return 0;
    ++Set->Depth;
    LxIpcLock();
    for (i = 0; i < Poll->Count; ++i)
    {
        LX_INTEREST *Item = &Poll->Items[i];
        if (Item->Disabled)
            continue;
        Current = 0;
        Ready = LxReadyEvents(Item->Fd, (SHORT)Item->Events, Set, Item->Id, &Current);
        if (Ready & LX_POLLNVAL)
            continue;
        if ((Item->Events & LX_EPOLLET) && Current == Item->Sequence)
            Ready &= ~Item->Last;
        if (Ready)
        {
            Result = LX_POLLIN | LX_POLLRDNORM;
            Generation += Current + (ULONG)Item->Id;
        }
    }
    if (Sequence)
        *Sequence = Generation;
    LxIpcUnlock();
    --Set->Depth;
    return Result;
}

static LONG
EpollControl(LX_EPOLL *Poll, ULONG Op, LONG Fd, LX_EPOLL_EVENT *User)
{
    LX_EPOLL_EVENT Event;
    LX_FILE *File;
    LX_INTEREST *Item;
    ULONG i;
    LONG Result = 0;

    if (Op < 1 || Op > 3)
        return -22;
    if (Op != 2 && !FileCopyIn(&Event, User, sizeof(Event)))
        return -14;
    File = LxLookup(Fd);
    if (!File)
        return -9;
    LxIpcLock();
    for (i = 0; i < Poll->Count; ++i)
        if (Poll->Items[i].Fd == Fd && Poll->Items[i].Id == File->Id)
            break;
    if (File->Id == Poll->Id)
        Result = -22;
    else if (i == Poll->Count && Op != 1)
        Result = -2;
    else if (Op == 2)
    {
        if (Poll->Items[i].Nested)
            RemoveEdge(Poll->Id, File->Id);
        Poll->Items[i] = Poll->Items[--Poll->Count];
    }
    else if (Op == 1 && i < Poll->Count)
        Result = -17;
    else if (i >= RTL_NUMBER_OF(Poll->Items))
        Result = -28;
    else
    {
        if (Op == 1)
        {
            if (File->Type == LxEpoll)
            {
                Result = AddEdge(Poll->Id, File->Id);
                if (Result)
                    goto Done;
            }
            Poll->Count++;
        }
        Item = &Poll->Items[i];
        RtlZeroMemory(Item, sizeof(*Item));
        Item->Nested = File->Type == LxEpoll;
        Item->Fd = Fd;
        Item->Id = File->Id;
        Item->Events = Event.Events;
        Item->Data = Event.Data;
    }
Done:
    if (!Result)
        LxNotify();
    LxIpcUnlock();
    LxRelease(File);
    return Result;
}

static LONG
EpollWait(LX_EPOLL *Poll, LX_EPOLL_EVENT *User, LONG MaxEvents, LONGLONG Timeout)
{
    LX_WAIT_SET Set;
    LX_INTEREST *Item;
    LX_EPOLL_EVENT Event;
    ULONG Index, Scanned, Sequence, Ready;
    LONGLONG Start = LxMonotonicTime(), Remaining;
    LONG Result = 0, Status;

    if (MaxEvents <= 0 || MaxEvents > MAXLONG / sizeof(Event))
        return -22;
    for (;;)
    {
        LxBeginWait(&Set, Timeout != 0);
        LxIpcLock();
        for (Scanned = 0; Scanned < Poll->Count && Result < MaxEvents;)
        {
            Index = Poll->Cursor % Poll->Count;
            Item = &Poll->Items[Index];
            Sequence = 0;
            Ready = LxReadyEvents(Item->Fd, (SHORT)Item->Events, &Set, Item->Id, &Sequence);
            if (Ready & LX_POLLNVAL)
            {
                if (Item->Nested)
                    RemoveEdge(Poll->Id, Item->Id);
                *Item = Poll->Items[--Poll->Count];
                continue;
            }
            Poll->Cursor = Index + 1;
            ++Scanned;
            if (Item->Disabled)
                continue;
            Event.Events = Ready;
            if ((Item->Events & LX_EPOLLET) && Sequence == Item->Sequence)
                Event.Events &= ~Item->Last;
            if (Event.Events)
            {
                Event.Data = Item->Data;
                if (FileCopyOut(&User[Result], &Event, sizeof(Event)))
                {
                    if (!Result)
                        Result = -14;
                    break;
                }
                Item->Disabled = !!(Item->Events & LX_EPOLLONESHOT);
                ++Result;
            }
            Item->Last = Ready;
            Item->Sequence = Sequence;
        }
        LxIpcUnlock();
        Remaining = Timeout < 0 ? MAXLONGLONG : Timeout - (LxMonotonicTime() - Start);
        Status = LxWaitSet(&Set, Result ? 0 : Remaining);
        if (Result || Remaining <= 0 || Status)
            return Result ? Result : Status;
    }
}

LONG_PTR
LxEpollCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F)
{
    LONG Result;
    LX_FILE *File;
    LONGLONG Timeout = (LONG)D < 0 ? -1 : (LONG)D * 10000LL;
    ULONGLONG OldMask;
    BOOLEAN Replace = FALSE;

    switch (Number)
    {
#ifndef _M_ARM64
        case LX_LEGACY_NR(254, 213, 1243):
            return (LONG)A > 0 ? EpollCreate(0) : -22;
        case LX_LEGACY_NR(256, 232, 1245):
            break;
#endif
        case LX_NR(329, 291, 20, 1315):
            return EpollCreate(A);
        case LX_NR(255, 233, 21, 1244):
            break;
        case LX_NR(441, 441, 441, 1465):
            Result = LxReadTimeout((PVOID)D, TRUE, TRUE, &Timeout);
            if (Result)
                return Result;
            /* fall through */
        case LX_NR(319, 281, 22, 1305):
            Replace = !!E;
            break;
        default:
            return -38;
    }
    File = LxLookup(A);
    if (!File)
        return -9;
    if (File->Type != LxEpoll)
        Result = -22;
    else if (Number == LX_NR(255, 233, 21, 1244))
        Result = EpollControl((LX_EPOLL *)(File->State + 1), B, C, (LX_EPOLL_EVENT *)D);
    else
    {
        Result = Replace ? LxSignalMask(2, (PVOID)E, &OldMask, F) : 0;
        if (!Result)
        {
            Result = EpollWait((LX_EPOLL *)(File->State + 1), (LX_EPOLL_EVENT *)B, C, Timeout);
            if (Replace)
                LxRestoreWaitMask(OldMask, Result);
        }
    }
    LxRelease(File);
    return Result;
}
