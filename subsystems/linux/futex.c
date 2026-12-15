/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux futex queues on native NT synchronization objects
 */

#define _NTSYSTEM_
#include <wchar.h>
#include "lx.h"
#include "futex.h"
#include <ndk/kefuncs.h>
#include <pseh/pseh2.h>

#define LX_WAIT             0
#define LX_WAKE             1
#define LX_REQUEUE          3
#define LX_CMP_REQUEUE      4
#define LX_WAKE_OP          5
#define LX_WAIT_BITSET      9
#define LX_WAKE_BITSET     10
#define LX_PRIVATE        128
#define LX_REALTIME       256

#define LX_SECOND 10000000LL
#define LX_EPOCH 116444736000000000LL

typedef struct
{
    LX_FUTEX_KEY Key;
    LUID Id;
    ULONG Mask;
} LX_WAITER;

typedef struct _LX_PAGE
{
    struct _LX_PAGE *Next;
    HANDLE Section;
    LX_WAITER *Slots;
} LX_PAGE;

typedef struct
{
    LUID Logon;
    ULONG Process;
    HANDLE Lock;
    LX_PAGE *Pages;
} LX_QUEUE;

static LONGLONG
InterruptTime(VOID)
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
Deadline(PVOID Buffer, BOOLEAN Wide, BOOLEAN Relative, BOOLEAN Realtime, PLARGE_INTEGER Time)
{
    LONGLONG Pair[2], Base, Fraction;
    LONG Small[2];

    if (Wide)
    {
        if (LxCopyIn(Pair, Buffer, sizeof(Pair)))
            return -14;
    }
    else
    {
        if (LxCopyIn(Small, Buffer, sizeof(Small)))
            return -14;
        Pair[0] = Small[0];
        Pair[1] = Small[1];
    }
    if (Pair[0] < 0 || (ULONGLONG)Pair[1] >= 1000000000)
        return -22;
    Base = Relative ? InterruptTime() : (Realtime ? LX_EPOCH : 0);
    Fraction = (Pair[1] + 99) / 100;
    if (Pair[0] > (MAXLONGLONG - Base - Fraction) / LX_SECOND)
        Time->QuadPart = MAXLONGLONG;
    else
        Time->QuadPart = Base + Pair[0] * LX_SECOND + Fraction;
    return 0;
}

/* The NT logon session scopes named objects. Private operations additionally
 * use the NT process ID so a cloned address space starts with empty queues. */
static NTSTATUS
LockQueue(LX_QUEUE *Queue, BOOLEAN Private, BOOLEAN Wake)
{
    TOKEN_STATISTICS Stats;
    HANDLE Token;
    ULONG Size;
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    NTSTATUS Status;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryInformationToken(Token, TokenStatistics, &Stats, sizeof(Stats), &Size);
    NtClose(Token);
    if (!NT_SUCCESS(Status))
        return Status;
    Queue->Logon = Stats.AuthenticationId;
    Queue->Process = Private ? HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess) : 0;
    Queue->Pages = NULL;
    _snwprintf(
        Buffer, RTL_NUMBER_OF(Buffer), L"\\RPC Control\\LxFutex-%08lx%08lx-%08lx", Queue->Logon.HighPart,
        Queue->Logon.LowPart, Queue->Process);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, Wake ? 0 : OBJ_OPENIF, NULL, NULL);
    if (Wake)
        Status = NtOpenMutant(&Queue->Lock, SYNCHRONIZE, &Attributes);
    else
        Status = NtCreateMutant(&Queue->Lock, SYNCHRONIZE, &Attributes, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtWaitForSingleObject(Queue->Lock, FALSE, NULL);
    if (!NT_SUCCESS(Status))
        NtClose(Queue->Lock);
    return Status;
}

static VOID
CloseQueue(LX_QUEUE *Queue)
{
    LX_PAGE *Page;
    while ((Page = Queue->Pages))
    {
        Queue->Pages = Page->Next;
        NtUnmapViewOfSection(NtCurrentProcess(), Page->Slots);
        NtClose(Page->Section);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Page);
    }
    NtReleaseMutant(Queue->Lock, NULL);
    NtClose(Queue->Lock);
}

/* Each waiter holds the pages through its slot, keeping their names contiguous.
 * A page disappears when the last such waiter releases it. */
static NTSTATUS
OpenPage(LX_QUEUE *Queue, ULONG Index, BOOLEAN Create, LX_PAGE **Result)
{
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;
    LARGE_INTEGER Length;
    SIZE_T Size = PAGE_SIZE;
    LX_PAGE *Page;

    _snwprintf(
        Buffer, RTL_NUMBER_OF(Buffer), L"\\RPC Control\\LxFutex-%08lx%08lx-%08lx-%08lx", Queue->Logon.HighPart,
        Queue->Logon.LowPart, Queue->Process, Index);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    Page = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Page));
    if (!Page)
        return STATUS_NO_MEMORY;
    Status = NtOpenSection(&Page->Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &Attributes);
    if (Create && Status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        Length.QuadPart = PAGE_SIZE;
        Status = NtCreateSection(
            &Page->Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &Attributes, &Length, PAGE_READWRITE, SEC_COMMIT,
            NULL);
    }
    if (NT_SUCCESS(Status))
    {
        Status = NtMapViewOfSection(
            Page->Section, NtCurrentProcess(), (PVOID *)&Page->Slots, 0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READWRITE);
        if (NT_SUCCESS(Status))
        {
            Page->Next = Queue->Pages;
            Queue->Pages = *Result = Page;
            return Status;
        }
        NtClose(Page->Section);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Page);
    return Status;
}

static NTSTATUS
WaiterEvent(LUID Id, PHANDLE Event, BOOLEAN Create)
{
    WCHAR Buffer[64];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;

    _snwprintf(Buffer, RTL_NUMBER_OF(Buffer), L"\\RPC Control\\LxWait-%08lx%08lx", Id.HighPart, Id.LowPart);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    if (Create)
        return NtCreateEvent(Event, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
    return NtOpenEvent(Event, EVENT_MODIFY_STATE, &Attributes);
}

static LONG
CompareWord(PULONG Address, ULONG Value)
{
    LONG Result;

    /* The aligned load must observe the whole futex word in one access. */
    _SEH2_TRY
    {
        Result = *(volatile ULONG *)Address == Value ? 0 : -11;
    }
    _SEH2_EXCEPT(
        _SEH2_GetExceptionCode() == STATUS_ACCESS_VIOLATION || _SEH2_GetExceptionCode() == STATUS_IN_PAGE_ERROR
            ? EXCEPTION_EXECUTE_HANDLER
            : EXCEPTION_CONTINUE_SEARCH)
    {
        Result = -14;
    }
    _SEH2_END;
    return Result;
}

static LONG_PTR
Wait(
    LX_QUEUE *Queue,
    LX_FUTEX_KEY *Key,
    PULONG Address,
    ULONG Value,
    ULONG Mask,
    PLARGE_INTEGER Deadline,
    BOOLEAN Realtime)
{
    ULONG Index, i;
    LONG Result;
    LARGE_INTEGER Delay;
    NTSTATUS Status;
    LX_PAGE *Page;
    LX_WAITER *Waiter;
    HANDLE Event;
    LUID Id;

    /* The final comparison and publication share the waker's mutant. */
    Result = CompareWord(Address, Value);
    if (Result)
        return Result;

    for (Index = 0;; ++Index)
    {
        Status = OpenPage(Queue, Index, TRUE, &Page);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        for (i = 0; i < PAGE_SIZE / sizeof(*Waiter); ++i)
        {
            Waiter = &Page->Slots[i];
            if (!Waiter->Mask)
                goto Found;
        }
    }

Found:
    Status = NtAllocateLocallyUniqueId(&Id);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Status = WaiterEvent(Id, &Event, TRUE);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Waiter->Key = *Key;
    Waiter->Id = Id;
    Waiter->Mask = Mask;
    NtReleaseMutant(Queue->Lock, NULL);

    if (Deadline)
    {
        Delay = *Deadline;
        if (!Realtime)
        {
            Delay.QuadPart = InterruptTime() - Deadline->QuadPart;
            if (Delay.QuadPart > 0)
                Delay.QuadPart = 0;
        }
    }
    Status = NtWaitForSingleObject(Event, TRUE, Deadline ? &Delay : NULL);
    NtWaitForSingleObject(Queue->Lock, FALSE, NULL);
    /* The first side to remove the slot wins a simultaneous timeout and wake.
     * The waker may have allowed another thread to reuse the slot already. */
    if (Waiter->Mask && RtlEqualLuid(&Waiter->Id, &Id))
        Waiter->Mask = 0;
    else
        Status = STATUS_SUCCESS;
    NtClose(Event);
    if (Status == STATUS_TIMEOUT)
        return -110;
    if (Status == STATUS_USER_APC || Status == STATUS_ALERTED)
        return -4;
    return LxError(Status);
}

static LONG_PTR
Wake(LX_QUEUE *Queue, LX_FUTEX_KEY *Key, ULONG Mask, ULONG Count, LX_FUTEX_KEY *Destination, ULONG Move)
{
    ULONG Index, i, Done = 0;
    NTSTATUS Status;
    LX_PAGE *Page;
    LX_WAITER *Waiter;
    HANDLE Event;

    for (Index = 0; Count || Move; ++Index)
    {
        Status = OpenPage(Queue, Index, FALSE, &Page);
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
            break;
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        for (i = 0; i < PAGE_SIZE / sizeof(*Waiter); ++i)
        {
            Waiter = &Page->Slots[i];
            if (!(Waiter->Mask & Mask) || Waiter->Key.Type != Key->Type || Waiter->Key.Object != Key->Object ||
                Waiter->Key.Volume != Key->Volume || Waiter->Key.Offset != Key->Offset)
                continue;
            Status = WaiterEvent(Waiter->Id, &Event, FALSE);
            if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
            {
                Waiter->Mask = 0;
                continue;
            }
            if (!NT_SUCCESS(Status))
                return LxError(Status);
            if (Count)
            {
                Status = NtSetEvent(Event, NULL);
                if (NT_SUCCESS(Status))
                    Waiter->Mask = 0;
                --Count;
            }
            else
            {
                Waiter->Key = *Destination;
                --Move;
            }
            NtClose(Event);
            if (!NT_SUCCESS(Status))
                return LxError(Status);
            ++Done;
            if (!Count && !Move)
                break;
        }
    }
    return Done;
}

/* Keep the entire read-modify-write loop under a single protected call. */
static DECLSPEC_NOINLINE LONG
UpdateWord(PULONG Address, ULONG Op, ULONG Operand)
{
    LONG Old, New;

    do
    {
        Old = *(volatile LONG *)Address;
        switch (Op)
        {
            case 0:
                New = Operand;
                break;
            case 1:
                New = Old + Operand;
                break;
            case 2:
                New = Old | Operand;
                break;
            case 3:
                New = Old & ~Operand;
                break;
            default:
                New = Old ^ Operand;
                break;
        }
    } while (InterlockedCompareExchange((PLONG)Address, New, Old) != Old);
    return Old;
}

static LONG
WakeOperation(PULONG Address, ULONG Code)
{
    ULONG Op = Code >> 28;
    ULONG Operand = (LONG)(Code << 8) >> 20;
    LONG Argument = (LONG)(Code << 20) >> 20;
    LONG Old;

    if (Op & 8)
        Operand = 1UL << (Operand & 31);
    if ((Op & 7) > 4)
        return -38;

    _SEH2_TRY
    {
        Old = UpdateWord(Address, Op & 7, Operand);
    }
    _SEH2_EXCEPT(
        _SEH2_GetExceptionCode() == STATUS_ACCESS_VIOLATION || _SEH2_GetExceptionCode() == STATUS_IN_PAGE_ERROR
            ? EXCEPTION_EXECUTE_HANDLER
            : EXCEPTION_CONTINUE_SEARCH)
    {
        _SEH2_YIELD(return -14);
    }
    _SEH2_END;

    switch ((Code >> 24) & 15)
    {
        case 0:
            return Old == Argument;
        case 1:
            return Old != Argument;
        case 2:
            return Old < Argument;
        case 3:
            return Old <= Argument;
        case 4:
            return Old > Argument;
        case 5:
            return Old >= Argument;
        default:
            return -38;
    }
}

LONG_PTR
LxFutex(PULONG Address, ULONG Op, ULONG Value, ULONG_PTR Arg, PULONG Address2, ULONG Value3, BOOLEAN Wide)
{
    BOOLEAN Private = !!(Op & LX_PRIVATE);
    BOOLEAN Realtime = !!(Op & LX_REALTIME);
    ULONG Command = Op & ~(LX_PRIVATE | LX_REALTIME);
    ULONG Mask = MAXULONG;
    BOOLEAN Waking = Command == LX_WAKE || Command == LX_WAKE_BITSET;
    LX_FUTEX_KEY Key, Key2;
    LX_QUEUE Queue;
    LARGE_INTEGER Time;
    NTSTATUS Status;
    LONG_PTR Result, More;

    if (Realtime && Command != LX_WAIT_BITSET)
        return -38;
    switch (Command)
    {
        case LX_WAIT_BITSET:
        case LX_WAKE_BITSET:
            if (!Value3)
                return -22;
            Mask = Value3;
            break;
        case LX_WAIT:
        case LX_WAKE:
            break;
        case LX_REQUEUE:
        case LX_CMP_REQUEUE:
            if ((LONG)Value < 0 || (LONG)Arg < 0)
                return -22;
            /* fall through */
        case LX_WAKE_OP:
            if ((ULONG_PTR)Address2 & 3)
                return -22;
            if ((!Private || Command == LX_WAKE_OP) && !LxAccessible(Address2, sizeof(*Address2), FALSE))
                return -14;
            LxFutexKey(Address2, Private, &Key2);
            break;
        default:
            return -38;
    }
    if ((ULONG_PTR)Address & 3)
        return -22;
    if ((!Private || Command == LX_WAIT || Command == LX_WAIT_BITSET || Command == LX_CMP_REQUEUE) &&
        !LxAccessible(Address, sizeof(*Address), FALSE))
        return -14;
    if ((Command == LX_WAIT || Command == LX_WAIT_BITSET) && Arg)
    {
        Result = Deadline((PVOID)Arg, Wide, Command == LX_WAIT, Realtime, &Time);
        if (Result)
            return Result;
    }
    LxFutexKey(Address, Private, &Key);
    Status = LockQueue(&Queue, Private, Waking);
    if (Waking && Status == STATUS_OBJECT_NAME_NOT_FOUND)
        return 0;
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    switch (Command)
    {
        case LX_WAIT:
        case LX_WAIT_BITSET:
            Result = Wait(&Queue, &Key, Address, Value, Mask, Arg ? &Time : NULL, Realtime);
            break;
        case LX_REQUEUE:
        case LX_CMP_REQUEUE:
            if (Command == LX_CMP_REQUEUE)
            {
                Result = CompareWord(Address, Value3);
                if (Result)
                    break;
            }
            Result = Wake(&Queue, &Key, Mask, Value, &Key2, (ULONG)Arg);
            break;
        case LX_WAKE_OP:
            More = WakeOperation(Address2, Value3);
            if (More < 0)
            {
                Result = More;
                break;
            }
            Result = Wake(&Queue, &Key, Mask, Value, NULL, 0);
            if (Result >= 0 && More)
            {
                More = Wake(&Queue, &Key2, Mask, (ULONG)Arg, NULL, 0);
                Result = More < 0 ? More : Result + More;
            }
            break;
        default:
            Result = Wake(&Queue, &Key, Mask, Value, NULL, 0);
            break;
    }
    CloseQueue(&Queue);
    return Result;
}
