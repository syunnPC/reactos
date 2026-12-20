/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native thread lifecycle and synchronization
 */

#include "psx.h"

pthread_t PsxThreads;
pthread_mutex_t PsxLock = {NULL, NULL, 0, PTHREAD_MUTEX_RECURSIVE};

static struct
{
    BOOLEAN Active;
    void (*Destructor)(void *);
} Keys[PTHREAD_KEYS_MAX];

pthread_t
pthread_self(void)
{
    return NtCurrentTeb()->NtTib.SubSystemTib;
}

int
pthread_equal(pthread_t Left, pthread_t Right)
{
    return Left == Right;
}

static int
Attach(pthread_t Thread)
{
    NTSTATUS Status;

    Status = NtDuplicateObject(
        NtCurrentProcess(), NtCurrentThread(), NtCurrentProcess(), &Thread->Handle, 0, 0, DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    NtCurrentTeb()->NtTib.SubSystemTib = Thread;
    PsxThreads = Thread;
    return 0;
}

int
PsxInitializeThreads(void)
{
    pthread_t Thread = calloc(1, sizeof(*Thread));
    return Thread ? Attach(Thread) : -1;
}

void
PsxAfterFork(pthread_t Self)
{
    pthread_t Next;

    pthread_mutex_init(&PsxLock, NULL);
    PsxLock.Type = PTHREAD_MUTEX_RECURSIVE;
    while (PsxThreads)
    {
        Next = PsxThreads->Next;
        if (PsxThreads != Self)
            free(PsxThreads);
        PsxThreads = Next;
    }
    Self->Joining = FALSE;
    Self->Pending = 0;
    Self->Next = NULL;
    if (Attach(Self) < 0)
        _exit(127);
    PsxResetSignals();
    PsxResetStreams();
    PsxResetTerminal();
}

int
pthread_attr_init(pthread_attr_t *Attr)
{
    Attr->Detach = PTHREAD_CREATE_JOINABLE;
    Attr->StackSize = 1024 * 1024;
    return 0;
}

int
pthread_attr_destroy(pthread_attr_t *Attr)
{
    return pthread_attr_init(Attr);
}

int
pthread_attr_setdetachstate(pthread_attr_t *Attr, int State)
{
    if (State != PTHREAD_CREATE_JOINABLE && State != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    Attr->Detach = State;
    return 0;
}

int
pthread_attr_getdetachstate(const pthread_attr_t *Attr, int *State)
{
    *State = Attr->Detach;
    return 0;
}

int
pthread_attr_setstacksize(pthread_attr_t *Attr, size_t Size)
{
    if (Size < 16384)
        return EINVAL;
    Attr->StackSize = Size;
    return 0;
}

int
pthread_attr_getstacksize(const pthread_attr_t *Attr, size_t *Size)
{
    *Size = Attr->StackSize;
    return 0;
}

static NTSTATUS NTAPI
ThreadStart(void *Parameter)
{
    pthread_t Thread = Parameter;
    NtCurrentTeb()->NtTib.SubSystemTib = Thread;
    PsxDispatch();
    pthread_exit(Thread->Start(Thread->Argument));
    return STATUS_SUCCESS;
}

int
pthread_create(pthread_t *Id, const pthread_attr_t *Attr, void *(*Start)(void *), void *Argument)
{
    pthread_t Thread = calloc(1, sizeof(*Thread));
    NTSTATUS Status;

    if (!Thread)
        return EAGAIN;
    Thread->Start = Start;
    Thread->Argument = Argument;
    Thread->Detached = Attr && Attr->Detach == PTHREAD_CREATE_DETACHED;
    Thread->Mask = pthread_self()->Mask;
    PsxEnter();
    Status = NtCreateThreadEx(
        &Thread->Handle, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), ThreadStart, Thread,
        THREAD_CREATE_FLAGS_CREATE_SUSPENDED, 0, 0, Attr ? Attr->StackSize : 0, NULL);
    if (NT_SUCCESS(Status))
    {
        Thread->Next = PsxThreads;
        PsxThreads = Thread;
        *Id = Thread;
        Status = NtResumeThread(Thread->Handle, NULL);
        if (!NT_SUCCESS(Status))
        {
            PsxThreads = Thread->Next;
            NtTerminateThread(Thread->Handle, Status);
            NtClose(Thread->Handle);
        }
    }
    PsxLeave();
    if (NT_SUCCESS(Status))
        return 0;
    free(Thread);
    return EAGAIN;
}

static pthread_t *
FindThread(pthread_t Thread)
{
    pthread_t *Link = &PsxThreads;
    while (*Link && *Link != Thread)
        Link = &(*Link)->Next;
    return Link;
}

static void
RemoveThread(pthread_t Thread)
{
    *FindThread(Thread) = Thread->Next;
    NtClose(Thread->Handle);
    free(Thread);
}

static void
RunDestructors(pthread_t Thread)
{
    unsigned Pass, i;
    BOOLEAN Called;
    void (*Destructor)(void *);
    void *Value;

    for (Pass = 0; Pass < PTHREAD_DESTRUCTOR_ITERATIONS; ++Pass)
    {
        Called = FALSE;
        for (i = 0; i < PTHREAD_KEYS_MAX; ++i)
        {
            PsxEnter();
            Value = Thread->Values[i];
            Destructor = Keys[i].Destructor;
            Thread->Values[i] = NULL;
            PsxLeave();
            if (Value && Destructor)
            {
                Destructor(Value);
                Called = TRUE;
            }
        }
        if (!Called)
            break;
    }
}

void
pthread_exit(void *Result)
{
    pthread_t Thread = pthread_self(), Other;
    RunDestructors(Thread);
    PsxEnter();
    Thread->Result = Result;
    Thread->Exited = TRUE;
    if (Thread->Detached)
        RemoveThread(Thread);
    for (Other = PsxThreads; Other && Other->Exited; Other = Other->Next)
        ;
    if (!Other)
        _exit(0);
    NtCurrentTeb()->NtTib.SubSystemTib = NULL;
    PsxLeave();
    RtlExitUserThread(STATUS_SUCCESS);
}

static int
ClaimThread(pthread_t Thread, BOOLEAN Detach)
{
    int Error = 0;
    PsxEnter();
    if (!*FindThread(Thread))
        Error = ESRCH;
    else if (Thread->Detached || Thread->Joining)
        Error = EINVAL;
    else if (!Detach)
        Thread->Joining = TRUE;
    else if (Thread->Exited)
        RemoveThread(Thread);
    else
        Thread->Detached = TRUE;
    PsxLeave();
    return Error;
}

int
pthread_detach(pthread_t Thread)
{
    return ClaimThread(Thread, TRUE);
}

int
pthread_join(pthread_t Thread, void **Result)
{
    int Error;
    NTSTATUS Status;

    if (Thread == pthread_self())
        return EDEADLK;
    Error = ClaimThread(Thread, FALSE);
    if (Error)
        return Error;
    do
    {
        Status = NtWaitForSingleObject(Thread->Handle, TRUE, NULL);
        if (Status == STATUS_USER_APC || Status == STATUS_ALERTED)
            PsxDispatch();
    } while (Status == STATUS_USER_APC || Status == STATUS_ALERTED);
    PsxEnter();
    if (NT_SUCCESS(Status))
    {
        if (Result)
            *Result = Thread->Result;
        RemoveThread(Thread);
    }
    else
    {
        Thread->Joining = FALSE;
        Error = ESRCH;
    }
    PsxLeave();
    return Error;
}

int
pthread_key_create(pthread_key_t *Key, void (*Destructor)(void *))
{
    unsigned i;

    PsxEnter();
    for (i = 0; i < PTHREAD_KEYS_MAX; ++i)
    {
        if (!Keys[i].Active)
        {
            Keys[i].Active = TRUE;
            Keys[i].Destructor = Destructor;
            *Key = i;
            break;
        }
    }
    PsxLeave();
    return i < PTHREAD_KEYS_MAX ? 0 : EAGAIN;
}

int
pthread_key_delete(pthread_key_t Key)
{
    pthread_t Thread;
    int Error = EINVAL;
    PsxEnter();
    if (Key < PTHREAD_KEYS_MAX && Keys[Key].Active)
    {
        Keys[Key].Active = FALSE;
        Keys[Key].Destructor = NULL;
        for (Thread = PsxThreads; Thread; Thread = Thread->Next)
            Thread->Values[Key] = NULL;
        Error = 0;
    }
    PsxLeave();
    return Error;
}

void *
pthread_getspecific(pthread_key_t Key)
{
    void *Value = NULL;
    PsxEnter();
    if (Key < PTHREAD_KEYS_MAX)
        Value = pthread_self()->Values[Key];
    PsxLeave();
    return Value;
}

int
pthread_setspecific(pthread_key_t Key, const void *Value)
{
    int Error = EINVAL;
    PsxEnter();
    if (Key < PTHREAD_KEYS_MAX && Keys[Key].Active)
    {
        pthread_self()->Values[Key] = (void *)Value;
        Error = 0;
    }
    PsxLeave();
    return Error;
}

int
pthread_once(pthread_once_t *Once, void (*Init)(void))
{
    NTSTATUS Status = RtlRunOnceBeginInitialize((PRTL_RUN_ONCE)Once, 0, NULL);
    if (Status == STATUS_PENDING)
    {
        Init();
        Status = RtlRunOnceComplete((PRTL_RUN_ONCE)Once, 0, NULL);
    }
    return NT_SUCCESS(Status) ? 0 : EINVAL;
}

int
pthread_mutexattr_init(pthread_mutexattr_t *Attr)
{
    Attr->Type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int
pthread_mutexattr_destroy(pthread_mutexattr_t *Attr)
{
    return pthread_mutexattr_init(Attr);
}

int
pthread_mutexattr_settype(pthread_mutexattr_t *Attr, int Type)
{
    if (Type < PTHREAD_MUTEX_NORMAL || Type > PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    Attr->Type = Type;
    return 0;
}

int
pthread_mutexattr_gettype(const pthread_mutexattr_t *Attr, int *Type)
{
    *Type = Attr->Type;
    return 0;
}

int
pthread_mutexattr_setpshared(pthread_mutexattr_t *Attr, int Shared)
{
    /* An SRW lock contains process-local waiter addresses. */
    if (Shared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    return Shared == PTHREAD_PROCESS_PRIVATE ? 0 : EINVAL;
}

int
pthread_mutexattr_getpshared(const pthread_mutexattr_t *Attr, int *Shared)
{
    *Shared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int
pthread_mutex_init(pthread_mutex_t *Mutex, const pthread_mutexattr_t *Attr)
{
    memset(Mutex, 0, sizeof(*Mutex));
    if (Attr)
        Mutex->Type = Attr->Type;
    return 0;
}

int
pthread_mutex_destroy(pthread_mutex_t *Mutex)
{
    return Mutex->Lock ? EBUSY : 0;
}

static int
LockMutex(pthread_mutex_t *Mutex, BOOLEAN Try)
{
    HANDLE Self = NtCurrentTeb()->ClientId.UniqueThread;
    PRTL_SRWLOCK Lock = (PRTL_SRWLOCK)&Mutex->Lock;

    if (Mutex->Owner == Self)
    {
        if (Mutex->Type == PTHREAD_MUTEX_RECURSIVE)
        {
            if (Mutex->Depth == MAXULONG)
                return EAGAIN;
            ++Mutex->Depth;
            return 0;
        }
        if (!Try && Mutex->Type == PTHREAD_MUTEX_ERRORCHECK)
            return EDEADLK;
    }
    if (!Try)
        RtlAcquireSRWLockExclusive(Lock);
    else if (!RtlTryAcquireSRWLockExclusive(Lock))
        return EBUSY;
    Mutex->Owner = Self;
    Mutex->Depth = 1;
    return 0;
}

int
pthread_mutex_lock(pthread_mutex_t *Mutex)
{
    return LockMutex(Mutex, FALSE);
}

int
pthread_mutex_trylock(pthread_mutex_t *Mutex)
{
    return LockMutex(Mutex, TRUE);
}

int
pthread_mutex_unlock(pthread_mutex_t *Mutex)
{
    if (Mutex->Owner != NtCurrentTeb()->ClientId.UniqueThread)
        return EPERM;
    if (!--Mutex->Depth)
    {
        Mutex->Owner = NULL;
        RtlReleaseSRWLockExclusive((PRTL_SRWLOCK)&Mutex->Lock);
    }
    return 0;
}

int
pthread_cond_init(pthread_cond_t *Cond, const pthread_condattr_t *Attr)
{
    RtlInitializeConditionVariable((PRTL_CONDITION_VARIABLE)Cond);
    return 0;
}

int
pthread_cond_destroy(pthread_cond_t *Cond)
{
    return Cond->Queue ? EBUSY : 0;
}

static int
WaitCondition(pthread_cond_t *Cond, pthread_mutex_t *Mutex, PLARGE_INTEGER Timeout)
{
    HANDLE Self = NtCurrentTeb()->ClientId.UniqueThread;
    NTSTATUS Status;

    if (Mutex->Owner != Self)
        return EPERM;
    if (Mutex->Depth != 1)
        return EINVAL;
    Mutex->Owner = NULL;
    Status = RtlSleepConditionVariableSRW((PRTL_CONDITION_VARIABLE)Cond, (PRTL_SRWLOCK)&Mutex->Lock, Timeout, 0);
    Mutex->Owner = Self;
    Mutex->Depth = 1;
    if (Status == STATUS_TIMEOUT)
        return ETIMEDOUT;
    return NT_SUCCESS(Status) ? 0 : EINVAL;
}

int
pthread_cond_wait(pthread_cond_t *Cond, pthread_mutex_t *Mutex)
{
    return WaitCondition(Cond, Mutex, NULL);
}

int
pthread_cond_timedwait(pthread_cond_t *Cond, pthread_mutex_t *Mutex, const struct timespec *Time)
{
    LARGE_INTEGER Deadline;
    if (Time->tv_nsec < 0 || Time->tv_nsec >= 1000000000)
        return EINVAL;
    if (Time->tv_sec < 0)
        Deadline.QuadPart = 0;
    else if (Time->tv_sec >= MAXLONGLONG / 10000000 - 11644473600LL)
        Deadline.QuadPart = MAXLONGLONG;
    else
        Deadline.QuadPart = (Time->tv_sec + 11644473600LL) * 10000000 + (Time->tv_nsec + 99) / 100;
    return WaitCondition(Cond, Mutex, &Deadline);
}

int
pthread_cond_signal(pthread_cond_t *Cond)
{
    RtlWakeConditionVariable((PRTL_CONDITION_VARIABLE)Cond);
    return 0;
}

int
pthread_cond_broadcast(pthread_cond_t *Cond)
{
    RtlWakeAllConditionVariable((PRTL_CONDITION_VARIABLE)Cond);
    return 0;
}

int
pthread_rwlock_init(pthread_rwlock_t *Lock, const pthread_rwlockattr_t *Attr)
{
    memset(Lock, 0, sizeof(*Lock));
    return 0;
}

int
pthread_rwlock_destroy(pthread_rwlock_t *Lock)
{
    return Lock->Lock ? EBUSY : 0;
}

int
pthread_rwlock_rdlock(pthread_rwlock_t *Lock)
{
    RtlAcquireSRWLockShared((PRTL_SRWLOCK)&Lock->Lock);
    return 0;
}

int
pthread_rwlock_tryrdlock(pthread_rwlock_t *Lock)
{
    return RtlTryAcquireSRWLockShared((PRTL_SRWLOCK)&Lock->Lock) ? 0 : EBUSY;
}

int
pthread_rwlock_wrlock(pthread_rwlock_t *Lock)
{
    RtlAcquireSRWLockExclusive((PRTL_SRWLOCK)&Lock->Lock);
    Lock->Writer = NtCurrentTeb()->ClientId.UniqueThread;
    return 0;
}

int
pthread_rwlock_trywrlock(pthread_rwlock_t *Lock)
{
    if (!RtlTryAcquireSRWLockExclusive((PRTL_SRWLOCK)&Lock->Lock))
        return EBUSY;
    Lock->Writer = NtCurrentTeb()->ClientId.UniqueThread;
    return 0;
}

int
pthread_rwlock_unlock(pthread_rwlock_t *Lock)
{
    if (Lock->Writer)
    {
        if (Lock->Writer != NtCurrentTeb()->ClientId.UniqueThread)
            return EPERM;
        Lock->Writer = NULL;
        RtlReleaseSRWLockExclusive((PRTL_SRWLOCK)&Lock->Lock);
    }
    else
        RtlReleaseSRWLockShared((PRTL_SRWLOCK)&Lock->Lock);
    return 0;
}
