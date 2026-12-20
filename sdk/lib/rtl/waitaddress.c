/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Process-local address waits
 */

#include <rtl_vista.h>

typedef struct _RTL_ADDRESS_WAITER
{
    LIST_ENTRY Entry;
    const volatile VOID *Address;
    HANDLE ThreadId;
} RTL_ADDRESS_WAITER, *PRTL_ADDRESS_WAITER;

typedef struct _RTL_ADDRESS_BUCKET
{
    LONG Lock;
    LIST_ENTRY Waiters;
} RTL_ADDRESS_BUCKET, *PRTL_ADDRESS_BUCKET;

static RTL_ADDRESS_BUCKET RtlpAddressTable[128];

/* A slot is either empty or owns one non-inheritable synchronization event.
 * Exchanging the handle transfers exclusive ownership to the waiter. */
static HANDLE RtlpWaitEvents[64];

NTSTATUS
RtlpAcquireWaitEvent(_Out_ PHANDLE Event)
{
    ULONG i;
    HANDLE Cached;

    for (i = 0; i < RTL_NUMBER_OF(RtlpWaitEvents); ++i)
    {
        if (!RtlpWaitEvents[i])
            continue;
        Cached = InterlockedExchangePointer(&RtlpWaitEvents[i], NULL);
        if (Cached)
        {
            *Event = Cached;
            return STATUS_SUCCESS;
        }
    }
    return NtCreateEvent(Event, EVENT_MODIFY_STATE | SYNCHRONIZE, NULL, SynchronizationEvent, FALSE);
}

VOID
RtlpReleaseWaitEvent(_In_ HANDLE Event)
{
    ULONG i;

    /* A successful synchronization wait consumes its signal. */
    for (i = 0; i < RTL_NUMBER_OF(RtlpWaitEvents); ++i)
    {
        if (!InterlockedCompareExchangePointer(&RtlpWaitEvents[i], Event, NULL))
            return;
    }
    NtClose(Event);
}

VOID
RtlpResetAddressWaits(VOID)
{
    /* The parent owns both the private handles and the stacked wait entries. */
    RtlZeroMemory(RtlpWaitEvents, sizeof(RtlpWaitEvents));
    RtlZeroMemory(RtlpAddressTable, sizeof(RtlpAddressTable));
}

static PRTL_ADDRESS_BUCKET
RtlpAddressBucket(_In_ const volatile VOID *Address)
{
    ULONG_PTR Index = (ULONG_PTR)Address >> 2;

    return &RtlpAddressTable[Index % RTL_NUMBER_OF(RtlpAddressTable)];
}

static VOID
RtlpLockAddressBucket(_Inout_ PRTL_ADDRESS_BUCKET Bucket)
{
    while (InterlockedCompareExchange(&Bucket->Lock, 1, 0))
        NtYieldExecution();
}

static ULONGLONG
RtlpAddressInterruptTime(VOID)
{
    LARGE_INTEGER Time;

    do
    {
        Time.HighPart = SharedUserData->InterruptTime.High1Time;
        Time.LowPart = SharedUserData->InterruptTime.LowPart;
    } while (Time.HighPart != SharedUserData->InterruptTime.High2Time);
    return Time.QuadPart;
}

static BOOLEAN
RtlpAddressEqual(
    _In_ const volatile VOID *Address,
    _In_ PVOID CompareAddress,
    _In_ SIZE_T Size)
{
    switch (Size)
    {
        case 1:
            return *(const volatile UCHAR *)Address == *(UCHAR *)CompareAddress;
        case 2:
            return *(const volatile USHORT UNALIGNED *)Address == *(USHORT UNALIGNED *)CompareAddress;
        case 4:
            return *(const volatile ULONG UNALIGNED *)Address == *(ULONG UNALIGNED *)CompareAddress;
        default:
            return *(const volatile ULONGLONG UNALIGNED *)Address == *(ULONGLONG UNALIGNED *)CompareAddress;
    }
}

NTSTATUS
NTAPI
RtlWaitOnAddress(
    _In_ const volatile VOID *Address,
    _In_ PVOID CompareAddress,
    _In_ SIZE_T AddressSize,
    _In_opt_ PLARGE_INTEGER Timeout)
{
    PRTL_ADDRESS_BUCKET Bucket;
    RTL_ADDRESS_WAITER Waiter;
    LARGE_INTEGER Remaining, Poll = {{0}};
    ULONGLONG Start = 0, Elapsed;
    NTSTATUS Status;

    if (AddressSize != 1 && AddressSize != 2 && AddressSize != 4 && AddressSize != 8)
        return STATUS_INVALID_PARAMETER;

    if (!RtlpAddressEqual(Address, CompareAddress, AddressSize))
        return STATUS_SUCCESS;
    if (Timeout && !Timeout->QuadPart)
        return STATUS_TIMEOUT;

    if (Timeout)
    {
        Remaining = *Timeout;
        Timeout = &Remaining;
        if (Remaining.QuadPart < 0)
            Start = RtlpAddressInterruptTime();
    }

    Waiter.ThreadId = NtCurrentTeb()->ClientId.UniqueThread;
    Waiter.Address = Address;
    Bucket = RtlpAddressBucket(Address);
    RtlpLockAddressBucket(Bucket);

    /* Serialize the final comparison and insertion with wakeups. */
    if (!RtlpAddressEqual(Address, CompareAddress, AddressSize))
    {
        InterlockedExchange(&Bucket->Lock, 0);
        return STATUS_SUCCESS;
    }

    if (!Bucket->Waiters.Flink)
        InitializeListHead(&Bucket->Waiters);
    InsertTailList(&Bucket->Waiters, &Waiter.Entry);
    InterlockedExchange(&Bucket->Lock, 0);

    for (;;)
    {
        Status = NtWaitForAlertByThreadId((PVOID)Address, Timeout);
        RtlpLockAddressBucket(Bucket);
        if (!Waiter.Entry.Flink)
        {
            /* A wake that overtook a timeout left its alert pending. */
            if (Status != STATUS_ALERTED)
                NtWaitForAlertByThreadId(NULL, &Poll);
            Status = STATUS_SUCCESS;
            break;
        }
        if (Status != STATUS_ALERTED)
        {
            RemoveEntryList(&Waiter.Entry);
            break;
        }

        /* An unrelated alert must not restart a relative timeout. */
        InterlockedExchange(&Bucket->Lock, 0);
        if (Timeout && Remaining.QuadPart < 0)
        {
            Elapsed = RtlpAddressInterruptTime() - Start;
            Start += Elapsed;
            if (Elapsed >= 0ULL - (ULONGLONG)Remaining.QuadPart)
                Remaining.QuadPart = 0;
            else
                Remaining.QuadPart += Elapsed;
        }
    }
    InterlockedExchange(&Bucket->Lock, 0);
    return Status;
}

static VOID
RtlpWakeAddress(
    _In_ const volatile VOID *Address,
    _In_ BOOLEAN WakeAll)
{
    PRTL_ADDRESS_BUCKET Bucket = RtlpAddressBucket(Address);
    PRTL_ADDRESS_WAITER Waiter;
    PLIST_ENTRY Entry, Next;

    RtlpLockAddressBucket(Bucket);
    for (Entry = Bucket->Waiters.Flink; Entry && Entry != &Bucket->Waiters; Entry = Next)
    {
        Next = Entry->Flink;
        Waiter = CONTAINING_RECORD(Entry, RTL_ADDRESS_WAITER, Entry);
        if (Waiter->Address != Address)
            continue;

        RemoveEntryList(Entry);
        Entry->Flink = NULL;
        NtAlertThreadByThreadId(Waiter->ThreadId);
        if (!WakeAll)
            break;
    }
    InterlockedExchange(&Bucket->Lock, 0);
}

VOID
NTAPI
RtlWakeAddressAll(_In_ const volatile VOID *Address)
{
    RtlpWakeAddress(Address, TRUE);
}

VOID
NTAPI
RtlWakeAddressSingle(_In_ const volatile VOID *Address)
{
    RtlpWakeAddress(Address, FALSE);
}
