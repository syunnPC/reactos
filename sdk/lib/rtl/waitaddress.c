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
    HANDLE Event;
} RTL_ADDRESS_WAITER, *PRTL_ADDRESS_WAITER;

typedef struct _RTL_ADDRESS_BUCKET
{
    RTL_SRWLOCK Lock;
    LIST_ENTRY Waiters;
} RTL_ADDRESS_BUCKET, *PRTL_ADDRESS_BUCKET;

static RTL_ADDRESS_BUCKET RtlpAddressTable[128];

static PRTL_ADDRESS_BUCKET
RtlpAddressBucket(_In_ const volatile VOID *Address)
{
    ULONG_PTR Index = (ULONG_PTR)Address >> 2;

    return &RtlpAddressTable[Index % RTL_NUMBER_OF(RtlpAddressTable)];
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
    NTSTATUS Status;

    if (AddressSize != 1 && AddressSize != 2 && AddressSize != 4 && AddressSize != 8)
        return STATUS_INVALID_PARAMETER;

    if (!RtlpAddressEqual(Address, CompareAddress, AddressSize))
        return STATUS_SUCCESS;
    if (Timeout && !Timeout->QuadPart)
        return STATUS_TIMEOUT;

    Status = NtCreateEvent(&Waiter.Event, EVENT_MODIFY_STATE | SYNCHRONIZE, NULL, SynchronizationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    Waiter.Address = Address;
    Bucket = RtlpAddressBucket(Address);
    RtlAcquireSRWLockExclusive(&Bucket->Lock);

    /* Serialize the final comparison and insertion with wakeups. */
    if (!RtlpAddressEqual(Address, CompareAddress, AddressSize))
    {
        RtlReleaseSRWLockExclusive(&Bucket->Lock);
        NtClose(Waiter.Event);
        return STATUS_SUCCESS;
    }

    if (!Bucket->Waiters.Flink)
        InitializeListHead(&Bucket->Waiters);
    InsertTailList(&Bucket->Waiters, &Waiter.Entry);
    RtlReleaseSRWLockExclusive(&Bucket->Lock);

    Status = NtWaitForSingleObject(Waiter.Event, FALSE, Timeout);

    /* The thread that unlinks the entry wins a timeout/wakeup race.
     * The event stays valid until the waker has finished signaling it. */
    RtlAcquireSRWLockExclusive(&Bucket->Lock);
    if (Waiter.Entry.Flink)
        RemoveEntryList(&Waiter.Entry);
    else
        Status = STATUS_SUCCESS;
    RtlReleaseSRWLockExclusive(&Bucket->Lock);

    NtClose(Waiter.Event);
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

    RtlAcquireSRWLockExclusive(&Bucket->Lock);
    for (Entry = Bucket->Waiters.Flink; Entry && Entry != &Bucket->Waiters; Entry = Next)
    {
        Next = Entry->Flink;
        Waiter = CONTAINING_RECORD(Entry, RTL_ADDRESS_WAITER, Entry);
        if (Waiter->Address != Address)
            continue;

        RemoveEntryList(Entry);
        Entry->Flink = NULL;
        NtSetEvent(Waiter->Event, NULL);
        if (!WakeAll)
            break;
    }
    RtlReleaseSRWLockExclusive(&Bucket->Lock);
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
