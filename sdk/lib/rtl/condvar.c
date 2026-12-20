/*
 * COPYRIGHT:         See COPYING in the top level directory
 * PROJECT:           ReactOS system libraries
 * PURPOSE:           Condition Variable Routines
 * PROGRAMMERS:       Thomas Weidenmueller <w3seek@reactos.com>
 *                    Stephan A. R�ger
 */

#include <rtl_vista.h>

#define NDEBUG
#include <debug.h>

typedef struct _COND_VAR_WAIT_ENTRY
{
    LIST_ENTRY Link;
    HANDLE Event;
    HANDLE KeyedEvent;
    BOOLEAN Waking;
} COND_VAR_WAIT_ENTRY, *PCOND_VAR_WAIT_ENTRY;

static HANDLE CondVarKeyedEventHandle;

/* The unlocked value is the oldest entry of a circular list, or NULL.
 * Only list manipulation takes place while the lock bit is set. */
#define COND_VAR_LOCKED ((PVOID)1)

static PLIST_ENTRY
InternalLockCondVar(_Inout_ PRTL_CONDITION_VARIABLE ConditionVariable)
{
    PVOID Head;

    for (;;)
    {
        Head = *(PVOID volatile *)&ConditionVariable->Ptr;
        if (Head != COND_VAR_LOCKED &&
            InterlockedCompareExchangePointer(&ConditionVariable->Ptr, COND_VAR_LOCKED, Head) == Head)
        {
            return Head;
        }
        YieldProcessor();
    }
}

static VOID
InternalUnlockCondVar(
    _Inout_ PRTL_CONDITION_VARIABLE ConditionVariable,
    _In_opt_ PLIST_ENTRY Head)
{
    InterlockedExchangePointer(&ConditionVariable->Ptr, Head);
}

static PLIST_ENTRY
InternalRemoveWaiter(
    _In_ PLIST_ENTRY Head,
    _In_ PLIST_ENTRY Entry)
{
    if (Head == Entry)
        Head = IsListEmpty(Entry) ? NULL : Entry->Flink;
    RemoveEntryList(Entry);
    return Head;
}

static VOID
InternalWake(
    _Inout_ PRTL_CONDITION_VARIABLE ConditionVariable,
    _In_ BOOLEAN ReleaseAll)
{
    LIST_ENTRY WakeList;
    PLIST_ENTRY Head;
    PCOND_VAR_WAIT_ENTRY Waiter;

    InitializeListHead(&WakeList);
    Head = InternalLockCondVar(ConditionVariable);
    while (Head)
    {
        Waiter = CONTAINING_RECORD(Head, COND_VAR_WAIT_ENTRY, Link);
        Head = InternalRemoveWaiter(Head, &Waiter->Link);
        Waiter->Waking = TRUE;
        InsertTailList(&WakeList, &Waiter->Link);
        if (!ReleaseAll)
            break;
    }
    InternalUnlockCondVar(ConditionVariable, Head);

    /* A sleeper can still be releasing its lock. A keyed release must
     * rendezvous with the wait even when it reaches the kernel first. */
    while (!IsListEmpty(&WakeList))
    {
        Head = RemoveHeadList(&WakeList);
        Waiter = CONTAINING_RECORD(Head, COND_VAR_WAIT_ENTRY, Link);
        if (Waiter->Event)
            NtSetEvent(Waiter->Event, NULL);
        else
            NtReleaseKeyedEvent(Waiter->KeyedEvent, Waiter, FALSE, NULL);
    }
}

static NTSTATUS
InternalSleep(
    _Inout_ PRTL_CONDITION_VARIABLE ConditionVariable,
    _Inout_opt_ PRTL_CRITICAL_SECTION CriticalSection,
    _Inout_opt_ PRTL_SRWLOCK SRWLock,
    _In_ ULONG SRWFlags,
    _In_opt_ PLARGE_INTEGER TimeOut)
{
    COND_VAR_WAIT_ENTRY Waiter;
    PLIST_ENTRY Head;
    NTSTATUS Status;
    BOOLEAN Shared = (SRWFlags & RTL_CONDITION_VARIABLE_LOCKMODE_SHARED) != 0;

    Waiter.Waking = FALSE;
    Waiter.Event = NULL;
    Waiter.KeyedEvent = CondVarKeyedEventHandle;

    /* A timed wait needs a persistent signal if it expires concurrently
     * with the release. A keyed event alone cannot retain that signal. */
    if (TimeOut)
    {
        Status = RtlpAcquireWaitEvent(&Waiter.Event);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Head = InternalLockCondVar(ConditionVariable);
    if (Head)
    {
        InsertTailList(Head, &Waiter.Link);
    }
    else
    {
        Head = &Waiter.Link;
        InitializeListHead(Head);
    }
    InternalUnlockCondVar(ConditionVariable, Head);

    if (CriticalSection)
        RtlLeaveCriticalSection(CriticalSection);
    else if (Shared)
        RtlReleaseSRWLockShared(SRWLock);
    else
        RtlReleaseSRWLockExclusive(SRWLock);

    if (Waiter.Event)
    {
        Status = NtWaitForSingleObject(Waiter.Event, FALSE, TimeOut);
        if (Status != STATUS_SUCCESS)
        {
            Head = InternalLockCondVar(ConditionVariable);
            if (!Waiter.Waking)
                Head = InternalRemoveWaiter(Head, &Waiter.Link);
            InternalUnlockCondVar(ConditionVariable, Head);

            /* A waker that detached our entry owns it until it signals. */
            if (Waiter.Waking)
                Status = NtWaitForSingleObject(Waiter.Event, FALSE, NULL);
        }
        RtlpReleaseWaitEvent(Waiter.Event);
    }
    else
    {
        Status = NtWaitForKeyedEvent(Waiter.KeyedEvent, &Waiter, FALSE, NULL);
    }

    if (CriticalSection)
        RtlEnterCriticalSection(CriticalSection);
    else if (Shared)
        RtlAcquireSRWLockShared(SRWLock);
    else
        RtlAcquireSRWLockExclusive(SRWLock);

    return Status;
}

VOID
NTAPI
RtlpInitializeKeyedEvent(VOID)
{
    /* A cloned address space still contains the parent's private handle. */
    if (NtCurrentPeb()->InheritedAddressSpace)
        RtlpResetAddressWaits();
    ASSERT(!CondVarKeyedEventHandle || NtCurrentPeb()->InheritedAddressSpace);
    CondVarKeyedEventHandle = NULL;
    NtCreateKeyedEvent(&CondVarKeyedEventHandle, KEYEDEVENT_ALL_ACCESS, NULL, 0);
}

VOID
NTAPI
RtlpCloseKeyedEvent(VOID)
{
    if (CondVarKeyedEventHandle)
        NtClose(CondVarKeyedEventHandle);
    CondVarKeyedEventHandle = NULL;
}

/* EXPORTED FUNCTIONS ********************************************************/

VOID
NTAPI
RtlInitializeConditionVariable(OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    ConditionVariable->Ptr = NULL;
}

VOID
NTAPI
RtlWakeConditionVariable(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    InternalWake(ConditionVariable, FALSE);
}

VOID
NTAPI
RtlWakeAllConditionVariable(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable)
{
    InternalWake(ConditionVariable, TRUE);
}

NTSTATUS
NTAPI
RtlSleepConditionVariableCS(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                            IN OUT PRTL_CRITICAL_SECTION CriticalSection,
                            IN PLARGE_INTEGER TimeOut OPTIONAL)
{
    return InternalSleep(ConditionVariable,
                         CriticalSection,
                         (PRTL_SRWLOCK)NULL,
                         0,
                         TimeOut);
}

NTSTATUS
NTAPI
RtlSleepConditionVariableSRW(IN OUT PRTL_CONDITION_VARIABLE ConditionVariable,
                             IN OUT PRTL_SRWLOCK SRWLock,
                             IN PLARGE_INTEGER TimeOut OPTIONAL,
                             IN ULONG Flags)
{
    return InternalSleep(ConditionVariable,
                         (PRTL_CRITICAL_SECTION)NULL,
                         SRWLock,
                         Flags,
                         TimeOut);
}

/* EOF */
