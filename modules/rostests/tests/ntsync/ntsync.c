/*
 * PROJECT:     ReactOS Tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native synchronization under contention
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntsync_test failed at %u: %s\n", __LINE__, #Expression); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static HANDLE ReadyEvent, Proceed;
static LARGE_INTEGER Limit;
static RTL_SRWLOCK Lock = RTL_SRWLOCK_INIT;
static RTL_CRITICAL_SECTION Cs;
static RTL_CONDITION_VARIABLE Condition = RTL_CONDITION_VARIABLE_INIT;
static RTL_RUN_ONCE Once = RTL_RUN_ONCE_INIT;

static VOID
Wait(HANDLE Handle)
{
    Check(NtWaitForSingleObject(Handle, FALSE, &Limit) == STATUS_SUCCESS);
}

static VOID
CheckBlocked(HANDLE Thread)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -300000;
    Check(NtWaitForSingleObject(Thread, FALSE, &Timeout) == STATUS_TIMEOUT);
}

static HANDLE
Start(PUSER_THREAD_START_ROUTINE Routine, PVOID Context)
{
    HANDLE Thread;

    Check(NT_SUCCESS(NtCreateThreadEx(
        &Thread, SYNCHRONIZE | THREAD_QUERY_INFORMATION, NULL, NtCurrentProcess(), Routine, Context, 0, 0, 0, 0,
        NULL)));
    Wait(ReadyEvent);
    return Thread;
}

static VOID
Join(HANDLE Thread)
{
    THREAD_BASIC_INFORMATION Info;

    Wait(Thread);
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), NULL)));
    Check(Info.ExitStatus == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtClose(Thread)));
}

typedef struct _ADDRESS_WAIT
{
    PVOID Address;
    SIZE_T Size;
    PLARGE_INTEGER Timeout;
} ADDRESS_WAIT;

static NTSTATUS NTAPI
WaitAddress(PVOID Context)
{
    ADDRESS_WAIT *Waiter = Context;
    ULONGLONG Compare = 0;

    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    return RtlWaitOnAddress(Waiter->Address, &Compare, Waiter->Size, Waiter->Timeout);
}

static NTSTATUS NTAPI
RaceTimeout(PVOID Address)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    ULONG i, Compare = 0;

    for (i = 0; i < 64; i++)
    {
        Timeout.QuadPart = (i & 1) ? -10000 : -1;
        Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
        Status = RtlWaitOnAddress(Address, &Compare, sizeof(Compare), &Timeout);
        Check(Status == STATUS_TIMEOUT || Status == STATUS_SUCCESS);
        Wait(Proceed);
    }
    return STATUS_SUCCESS;
}

static VOID
TestAddress(VOID)
{
    HANDLE First, Second, Third, Other;
    LARGE_INTEGER StartTime, EndTime, Timeout;
    ULONGLONG Value = 0, Compare;
    ULONG Size, i;
    ADDRESS_WAIT Waiters[] =
        {{&Value, 2, &Limit}, {&Value, 4, NULL}, {&Value, 8, &Limit}, {(PUCHAR)&Value + 1, 1, NULL}};

    Timeout.QuadPart = 0;
    for (Size = 0; Size <= 16; Size++)
    {
        if (Size != 1 && Size != 2 && Size != 4 && Size != 8)
        {
            Check(RtlWaitOnAddress(&Value, &Value, Size, &Timeout) == STATUS_INVALID_PARAMETER);
            continue;
        }
        Compare = 1ULL << (8 * Size - 1);
        Check(RtlWaitOnAddress(&Value, &Compare, Size, &Timeout) == STATUS_SUCCESS);
        Compare <<= 1;
        Check(RtlWaitOnAddress(&Value, &Compare, Size, &Timeout) == STATUS_TIMEOUT);
    }
    RtlWakeAddressSingle(&Value);
    RtlWakeAddressAll(&Value);
    Check(NT_SUCCESS(NtQuerySystemTime(&StartTime)));
    Timeout.QuadPart = StartTime.QuadPart + 500000;
    Check(RtlWaitOnAddress(&Value, &Value, 8, &Timeout) == STATUS_TIMEOUT);
    Check(NT_SUCCESS(NtQuerySystemTime(&EndTime)));
    Check(EndTime.QuadPart >= StartTime.QuadPart + 300000);

    First = Start(WaitAddress, &Waiters[0]);
    CheckBlocked(First);
    Other = Start(WaitAddress, &Waiters[3]);
    CheckBlocked(Other);
    Second = Start(WaitAddress, &Waiters[1]);
    CheckBlocked(Second);
    Third = Start(WaitAddress, &Waiters[2]);
    CheckBlocked(Third);
    RtlWakeAddressSingle(&Value);
    Join(First);
    CheckBlocked(Second);
    CheckBlocked(Third);
    Value = 1;
    RtlWakeAddressAll(&Value);
    Join(Second);
    Join(Third);
    CheckBlocked(Other);
    RtlWakeAddressSingle((PUCHAR)&Value + 1);
    Join(Other);

    Value = 0;
    First = Start(RaceTimeout, &Value);
    for (i = 0; i < 64; i++)
    {
        if (i)
            Wait(ReadyEvent);
        RtlWakeAddressSingle(&Value);
        Check(NT_SUCCESS(NtSetEvent(Proceed, NULL)));
    }
    Join(First);
    Timeout.QuadPart = 0;
    Check(RtlWaitOnAddress(&Value, &Value, 4, &Timeout) == STATUS_TIMEOUT);
}

static ULONG Writes;

static NTSTATUS NTAPI
Contend(PVOID Context)
{
    ULONG i, Snapshot;

    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    for (i = 0; i < 32; i++)
    {
        if (Context)
        {
            RtlAcquireSRWLockExclusive(&Lock);
            Snapshot = Writes;
            NtYieldExecution();
            Writes = Snapshot + 1;
            RtlReleaseSRWLockExclusive(&Lock);
        }
        else
        {
            RtlAcquireSRWLockShared(&Lock);
            Snapshot = Writes;
            NtYieldExecution();
            Check(Writes == Snapshot);
            RtlReleaseSRWLockShared(&Lock);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
TryReader(PVOID Context)
{
    Check(RtlTryAcquireSRWLockShared(&Lock));
    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    Wait(Proceed);
    RtlReleaseSRWLockShared(&Lock);
    return STATUS_SUCCESS;
}

static VOID
TestLock(VOID)
{
    HANDLE Threads[6];
    ULONG i;

    RtlInitializeSRWLock(&Lock);
    Check(RtlTryAcquireSRWLockExclusive(&Lock));
    Check(!RtlTryAcquireSRWLockExclusive(&Lock));
    Check(!RtlTryAcquireSRWLockShared(&Lock));
    RtlReleaseSRWLockExclusive(&Lock);
    Check(RtlTryAcquireSRWLockShared(&Lock));
    Threads[0] = Start(TryReader, NULL);
    RtlReleaseSRWLockShared(&Lock);
    Check(!RtlTryAcquireSRWLockExclusive(&Lock));
    Check(NT_SUCCESS(NtSetEvent(Proceed, NULL)));
    Join(Threads[0]);

    Check(RtlTryAcquireSRWLockExclusive(&Lock));
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
    {
        Threads[i] = Start(Contend, i % 3 ? NULL : &Writes);
        CheckBlocked(Threads[i]);
    }
    RtlReleaseSRWLockExclusive(&Lock);
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        Join(Threads[i]);
    Check(Writes == 64);
}

enum LOCK_MODE
{
    Critical,
    Exclusive,
    Shared
};
static enum LOCK_MODE Mode;

static VOID
Acquire(VOID)
{
    if (Mode == Critical)
        Check(NT_SUCCESS(RtlEnterCriticalSection(&Cs)));
    else if (Mode == Shared)
        RtlAcquireSRWLockShared(&Lock);
    else
        RtlAcquireSRWLockExclusive(&Lock);
}

static VOID
Release(VOID)
{
    if (Mode == Critical)
        Check(NT_SUCCESS(RtlLeaveCriticalSection(&Cs)));
    else if (Mode == Shared)
        RtlReleaseSRWLockShared(&Lock);
    else
        RtlReleaseSRWLockExclusive(&Lock);
}

static NTSTATUS
SleepCondition(PLARGE_INTEGER Timeout)
{
    if (Mode == Critical)
        return RtlSleepConditionVariableCS(&Condition, &Cs, Timeout);
    return RtlSleepConditionVariableSRW(
        &Condition, &Lock, Timeout, Mode == Shared ? RTL_CONDITION_VARIABLE_LOCKMODE_SHARED : 0);
}

static NTSTATUS NTAPI
SleepWorker(PVOID Timeout)
{
    Acquire();
    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    Check(SleepCondition(Timeout) == STATUS_SUCCESS);
    Release();
    return STATUS_SUCCESS;
}

static VOID
TestCondition(VOID)
{
    HANDLE Threads[3];
    ULONG i, Index;
    LARGE_INTEGER Zero;

    Zero.QuadPart = 0;
    Check(NT_SUCCESS(RtlInitializeCriticalSection(&Cs)));
    RtlInitializeConditionVariable(&Condition);
    for (Mode = Critical; Mode <= Shared; Mode++)
    {
        Acquire();
        Check(SleepCondition(&Zero) == STATUS_TIMEOUT);
        Release();
        for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
            Threads[i] = Start(SleepWorker, i == 0 ? NULL : &Limit);

        /* Taking the lock exclusively ensures all three sleepers released it. */
        if (Mode == Critical)
            Acquire();
        else
            RtlAcquireSRWLockExclusive(&Lock);
        RtlWakeConditionVariable(&Condition);
        for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
            CheckBlocked(Threads[i]);
        if (Mode == Critical)
            Release();
        else
            RtlReleaseSRWLockExclusive(&Lock);
        Index = NtWaitForMultipleObjects(RTL_NUMBER_OF(Threads), Threads, WaitAny, FALSE, &Limit);
        Check(Index < RTL_NUMBER_OF(Threads));
        for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
            if (i != Index)
                CheckBlocked(Threads[i]);
        RtlWakeAllConditionVariable(&Condition);
        for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
            Join(Threads[i]);
    }
    Check(NT_SUCCESS(RtlDeleteCriticalSection(&Cs)));
}

static LONG WaitValue, Finished;

static NTSTATUS NTAPI
WaitWorker(PVOID Argument)
{
    LARGE_INTEGER Timeout;
    ULONG i;
    LONG Compare = 0;
    NTSTATUS Status;

    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    for (i = 0; i < 64; ++i)
    {
        Timeout.QuadPart = (i & 1) ? -1 : -10000;
        Status = RtlWaitOnAddress(&WaitValue, &Compare, sizeof(Compare), &Timeout);
        Check(Status == STATUS_SUCCESS || Status == STATUS_TIMEOUT);
        Acquire();
        Status = SleepCondition(&Timeout);
        Check(Status == STATUS_SUCCESS || Status == STATUS_TIMEOUT);
        Release();
    }
    InterlockedIncrement(&Finished);
    return STATUS_SUCCESS;
}

static VOID
TestWaitReuse(VOID)
{
    HANDLE Threads[8];
    ULONG i;
    RTL_USER_PROCESS_INFORMATION Child;
    PROCESS_BASIC_INFORMATION Info;
    LARGE_INTEGER Timeout;
    LONG Compare = 0;
    NTSTATUS Status;

    Check(NT_SUCCESS(RtlInitializeCriticalSection(&Cs)));
    for (Mode = Critical; Mode <= Shared; ++Mode)
    {
        Finished = 0;
        for (i = 0; i < RTL_NUMBER_OF(Threads); ++i)
            Threads[i] = Start(WaitWorker, NULL);
        while (InterlockedCompareExchange(&Finished, 0, 0) != RTL_NUMBER_OF(Threads))
        {
            RtlWakeAddressSingle(&WaitValue);
            RtlWakeConditionVariable(&Condition);
            RtlWakeAddressAll(&WaitValue);
            RtlWakeAllConditionVariable(&Condition);
            NtYieldExecution();
        }
        for (i = 0; i < RTL_NUMBER_OF(Threads); ++i)
            Join(Threads[i]);
        Timeout.QuadPart = -1;
        Check(RtlWaitOnAddress(&WaitValue, &Compare, sizeof(Compare), &Timeout) == STATUS_TIMEOUT);
        Acquire();
        Check(SleepCondition(&Timeout) == STATUS_TIMEOUT);
        Release();
    }
    Check(NT_SUCCESS(RtlDeleteCriticalSection(&Cs)));

    /* The child must discard the parent's cached, non-inheritable events. */
    Status = RtlCloneUserProcess(RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES, NULL, NULL, NULL, &Child);
    if (Status == STATUS_PROCESS_CLONED)
    {
        Check(RtlWaitOnAddress(&WaitValue, &Compare, sizeof(Compare), &Timeout) == STATUS_TIMEOUT);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    Check(Status == STATUS_SUCCESS);
    Wait(Child.ProcessHandle);
    Check(NT_SUCCESS(NtQueryInformationProcess(Child.ProcessHandle, ProcessBasicInformation, &Info, sizeof(Info), NULL)));
    Check(Info.ExitStatus == STATUS_SUCCESS);
    NtClose(Child.ThreadHandle);
    NtClose(Child.ProcessHandle);
}

static VOID NTAPI
CompletionApc(PVOID Context, PVOID Argument1, PVOID Argument2)
{
    *(PBOOLEAN)Context = TRUE;
}

static NTSTATUS NTAPI
PostCompletion(PVOID Port)
{
    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    Wait(Proceed);
    return NtSetIoCompletion(Port, Port, NULL, STATUS_SUCCESS, 42);
}

static NTSTATUS NTAPI
AlertableWorker(PVOID Port)
{
    FILE_IO_COMPLETION_INFORMATION Entry;
    ULONG Count;

    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    Check(NtRemoveIoCompletionEx(Port, &Entry, 1, &Count, &Limit, TRUE) == STATUS_USER_APC);
    Check(Count == 0);
    return STATUS_SUCCESS;
}

static VOID
TestCompletion(VOID)
{
    FILE_IO_COMPLETION_INFORMATION Entries[33];
    LARGE_INTEGER Poll = {{0}};
#ifdef _M_AMD64
    LARGE_INTEGER Unaligned[2] = {{{0}}};
#endif
    HANDLE Port, Thread;
    ULONG i, Count;
    BOOLEAN Called = FALSE;

    Check(NtCreateIoCompletion(&Port, IO_COMPLETION_ALL_ACCESS, NULL, 1) == STATUS_SUCCESS);
    Check(NtRemoveIoCompletionEx(Port, Entries, 0, &Count, &Poll, FALSE) == STATUS_INVALID_PARAMETER);
    for (i = 0; i < RTL_NUMBER_OF(Entries) + 1; ++i)
        Check(NtSetIoCompletion(Port, UlongToPtr(i), Port, STATUS_CANCELLED, i + 10) == STATUS_SUCCESS);
    Check(NtRemoveIoCompletionEx(Port, (PVOID)((PUCHAR)Entries + 1), 1, &Count, &Poll, FALSE) == STATUS_DATATYPE_MISALIGNMENT);
    Check(NtRemoveIoCompletionEx(Port, (PVOID)(ULONG_PTR)-PAGE_SIZE, 1, &Count, &Poll, FALSE) == STATUS_ACCESS_VIOLATION);
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, (PVOID)(ULONG_PTR)-PAGE_SIZE, &Poll, FALSE) == STATUS_ACCESS_VIOLATION);
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, &Count, (PVOID)(ULONG_PTR)-PAGE_SIZE, FALSE) == STATUS_ACCESS_VIOLATION);
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, NULL, &Poll, FALSE) == STATUS_ACCESS_VIOLATION);
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, &Count, (PVOID)(ULONG_PTR)8, FALSE) == STATUS_ACCESS_VIOLATION);
    Check(NtRemoveIoCompletionEx(Port, Entries, RTL_NUMBER_OF(Entries), &Count, &Poll, FALSE) == STATUS_SUCCESS);
    Check(Count == RTL_NUMBER_OF(Entries));
    for (i = 0; i < Count; ++i)
    {
        Check(Entries[i].KeyContext == UlongToPtr(i) && Entries[i].ApcContext == Port);
        Check(Entries[i].IoStatusBlock.Status == STATUS_CANCELLED && Entries[i].IoStatusBlock.Information == i + 10);
    }
    Check(ZwRemoveIoCompletionEx(Port, Entries, 3, &Count, NULL, TRUE) == STATUS_SUCCESS);
    Check(Count == 1 && Entries[0].KeyContext == UlongToPtr(RTL_NUMBER_OF(Entries)));
    Check(NtRemoveIoCompletionEx(Port, Entries, 3, &Count, &Poll, FALSE) == STATUS_TIMEOUT && Count == 0);
#ifdef _M_AMD64
    /* Scalar probes allow unaligned accesses on AMD64. */
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, (PVOID)((PUCHAR)Unaligned + 1), &Poll, FALSE) == STATUS_TIMEOUT);
    Check(NtRemoveIoCompletionEx(Port, Entries, 1, &Count, (PVOID)((PUCHAR)Unaligned + 1), FALSE) == STATUS_TIMEOUT);
#endif
    Thread = Start(PostCompletion, Port);
    Check(NT_SUCCESS(NtSetEvent(Proceed, NULL)));
    Check(NtRemoveIoCompletionEx(Port, Entries, 3, &Count, &Limit, TRUE) == STATUS_SUCCESS);
    Check(Count == 1 && Entries[0].IoStatusBlock.Information == 42);
    Join(Thread);
    Check(NtQueueApcThread(NtCurrentThread(), CompletionApc, &Called, NULL, NULL) == STATUS_SUCCESS);
    Check(NtRemoveIoCompletionEx(Port, Entries, 3, &Count, &Poll, FALSE) == STATUS_TIMEOUT && !Called);
    Check(NtRemoveIoCompletionEx(Port, Entries, 3, &Count, &Limit, TRUE) == STATUS_USER_APC);
    Check(Count == 0 && Called);

    Called = FALSE;
    Check(NT_SUCCESS(NtCreateThreadEx(
        &Thread, SYNCHRONIZE | THREAD_QUERY_INFORMATION | THREAD_SET_CONTEXT, NULL, NtCurrentProcess(),
        AlertableWorker, Port, 0, 0, 0, 0, NULL)));
    Wait(ReadyEvent);
    CheckBlocked(Thread);
    Check(NtQueueApcThread(Thread, CompletionApc, &Called, NULL, NULL) == STATUS_SUCCESS);
    Join(Thread);
    Check(Called);
    NtClose(Port);
}

static LONG Attempts;

static ULONG NTAPI
Initialize(PRTL_RUN_ONCE Block, PVOID Parameter, PVOID *Context)
{
    Check(Block == &Once && Parameter == &Attempts);
    if (InterlockedIncrement(&Attempts) == 1)
    {
        Wait(Proceed);
        return FALSE;
    }
    *Context = Parameter;
    return TRUE;
}

static NTSTATUS NTAPI
InitializeWorker(PVOID First)
{
    NTSTATUS Status;
    PVOID Context = NULL;

    Check(NT_SUCCESS(NtSetEvent(ReadyEvent, NULL)));
    Status = RtlRunOnceExecuteOnce(&Once, Initialize, &Attempts, &Context);
    if (First)
        Check(Status == STATUS_UNSUCCESSFUL);
    else
        Check(Status == STATUS_SUCCESS && Context == &Attempts);
    return STATUS_SUCCESS;
}

static VOID
TestOnce(VOID)
{
    HANDLE Threads[4];
    PVOID Context;
    ULONG i;

    RtlRunOnceInitialize(&Once);
    Check(RtlRunOnceBeginInitialize(&Once, RTL_RUN_ONCE_CHECK_ONLY, NULL) == STATUS_UNSUCCESSFUL);
    Check(RtlRunOnceBeginInitialize(&Once, 0, NULL) == STATUS_PENDING);
    Check(RtlRunOnceComplete(&Once, RTL_RUN_ONCE_ASYNC, NULL) == STATUS_INVALID_PARAMETER);
    Check(RtlRunOnceComplete(&Once, RTL_RUN_ONCE_INIT_FAILED, NULL) == STATUS_SUCCESS);
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
    {
        Threads[i] = Start(InitializeWorker, i ? NULL : &Once);
        CheckBlocked(Threads[i]);
        Check(Attempts == 1);
    }
    Check(NT_SUCCESS(NtSetEvent(Proceed, NULL)));
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        Join(Threads[i]);
    Check(Attempts == 2);
    Check(RtlRunOnceBeginInitialize(&Once, RTL_RUN_ONCE_CHECK_ONLY, &Context) == STATUS_SUCCESS);
    Check(Context == &Attempts);

    RtlRunOnceInitialize(&Once);
    Check(RtlRunOnceBeginInitialize(&Once, RTL_RUN_ONCE_ASYNC, NULL) == STATUS_PENDING);
    Check(RtlRunOnceBeginInitialize(&Once, RTL_RUN_ONCE_ASYNC, NULL) == STATUS_PENDING);
    Check(RtlRunOnceComplete(&Once, 0, NULL) == STATUS_INVALID_PARAMETER);
    Check(RtlRunOnceComplete(&Once, RTL_RUN_ONCE_ASYNC, (PVOID)1) == STATUS_INVALID_PARAMETER);
    Check(RtlRunOnceComplete(&Once, RTL_RUN_ONCE_ASYNC, &Attempts) == STATUS_SUCCESS);
    Check(RtlRunOnceBeginInitialize(&Once, 0, &Context) == STATUS_SUCCESS);
    Check(Context == &Attempts);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    Limit.QuadPart = -100000000;
    Check(NT_SUCCESS(NtCreateEvent(&ReadyEvent, EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE)));
    Check(NT_SUCCESS(NtCreateEvent(&Proceed, EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE)));
    TestAddress();
    TestLock();
    TestCondition();
    TestOnce();
    TestWaitReuse();
    TestCompletion();
    Check(NT_SUCCESS(NtClose(ReadyEvent)));
    Check(NT_SUCCESS(NtClose(Proceed)));
    DbgPrint("ntsync_test passed\n");
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
