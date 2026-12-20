/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Signal dispositions, per-thread masks and interruptible waits
 */

#include "psx.h"

#define BIT(n) (1U << (n))
#define UNMASKABLE (BIT(SIGKILL) | BIT(SIGSTOP))
static struct sigaction Actions[NSIG];
static sigset_t Pending;
static LONGLONG AlarmTime;
static HANDLE SignalThread;

LONGLONG
PsxTicks(void)
{
    LARGE_INTEGER Time;
    do
    {
        Time.HighPart = SharedUserData->InterruptTime.High1Time;
        Time.LowPart = SharedUserData->InterruptTime.LowPart;
    } while (Time.HighPart != SharedUserData->InterruptTime.High2Time);
    return Time.QuadPart;
}

int
clock_gettime(int Clock, struct timespec *Value)
{
    LARGE_INTEGER Time;
    if (Clock == CLOCK_MONOTONIC)
        Time.QuadPart = PsxTicks();
    else if (Clock == CLOCK_REALTIME)
    {
        NtQuerySystemTime(&Time);
        Time.QuadPart -= 116444736000000000LL;
    }
    else
        return PsxFail(EINVAL);
    Value->tv_sec = Time.QuadPart / 10000000;
    Value->tv_nsec = (Time.QuadPart % 10000000) * 100;
    return 0;
}

void
PsxResetSignals(void)
{
    AlarmTime = 0;
    SignalThread = NULL;
    Pending = 0;
}

static BOOLEAN
Valid(int Number)
{
    return Number > 0 && Number < NSIG;
}

int
sigemptyset(sigset_t *Set)
{
    *Set = 0;
    return 0;
}

int
sigfillset(sigset_t *Set)
{
    *Set = ~1U;
    return 0;
}

int
sigaddset(sigset_t *Set, int Number)
{
    if (!Valid(Number))
        return PsxFail(EINVAL);
    *Set |= BIT(Number);
    return 0;
}

int
sigdelset(sigset_t *Set, int Number)
{
    if (!Valid(Number))
        return PsxFail(EINVAL);
    *Set &= ~BIT(Number);
    return 0;
}

int
sigismember(const sigset_t *Set, int Number)
{
    return Valid(Number) ? !!(*Set & BIT(Number)) : PsxFail(EINVAL);
}

static BOOLEAN
Ignored(int Number)
{
    sighandler_t Handler = Actions[Number].sa_handler;
    return Handler == SIG_IGN ||
           (Handler == SIG_DFL && (Number == SIGCHLD || Number == SIGURG || Number == SIGWINCH || Number == SIGCONT));
}

int
sigaction(int Number, const struct sigaction *Action, struct sigaction *Old)
{
    pthread_t Thread;
    struct sigaction Previous;

    if (!Valid(Number) || (Action && ((UNMASKABLE & BIT(Number)) || Action->sa_handler == SIG_ERR)))
        return PsxFail(EINVAL);
    PsxEnter();
    Previous = Actions[Number];
    if (Action)
    {
        Actions[Number] = *Action;
        if (Number == SIGCHLD)
            PsxWatchChildren();
        if (Ignored(Number))
        {
            Pending &= ~BIT(Number);
            for (Thread = PsxThreads; Thread; Thread = Thread->Next)
                Thread->Pending &= ~BIT(Number);
        }
    }
    if (Old)
        *Old = Previous;
    PsxLeave();
    return 0;
}

sighandler_t
signal(int Number, sighandler_t Handler)
{
    struct sigaction Action = {Handler, 0, SA_RESTART}, Old;
    return sigaction(Number, &Action, &Old) < 0 ? SIG_ERR : Old.sa_handler;
}

/* Callers hold PsxLock. A process signal stays pending until an eligible
 * thread accepts it, even if the thread alerted here changes its mask. */
void
PsxPostSignal(int Number)
{
    pthread_t Thread;

    if (Ignored(Number))
        return;
    Pending |= BIT(Number);
    for (Thread = PsxThreads; Thread; Thread = Thread->Next)
    {
        if (!Thread->Exited && !(Thread->Mask & BIT(Number)))
        {
            if (Number == SIGALRM && Actions[Number].sa_handler == SIG_DFL)
                NtTerminateProcess(NtCurrentProcess(), PSX_SIGNAL_STATUS(Number));
            if (Thread != pthread_self())
                NtAlertThread(Thread->Handle);
            break;
        }
    }
}

int
PsxDispatch(void)
{
    pthread_t Thread = pthread_self();
    struct sigaction Action;
    sigset_t Ready, Saved;
    int Number, Delivered = 0;

    PsxEnter();
    if (!Ignored(SIGCHLD))
        PsxCheckChildren();
    while ((Ready = (Pending | Thread->Pending) & ~Thread->Mask))
    {
        for (Number = 1; !(Ready & BIT(Number)); ++Number)
            ;
        if (Thread->Pending & BIT(Number))
            Thread->Pending &= ~BIT(Number);
        else
            Pending &= ~BIT(Number);
        if (Ignored(Number))
            continue;
        Action = Actions[Number];
        if (Action.sa_handler == SIG_DFL)
        {
            PsxLeave();
            if (Number == SIGSTOP || Number == SIGTSTP || Number == SIGTTIN || Number == SIGTTOU)
                NtSuspendProcess(NtCurrentProcess());
            else
                NtTerminateProcess(NtCurrentProcess(), PSX_SIGNAL_STATUS(Number));
            PsxEnter();
            continue;
        }
        if (Action.sa_flags & SA_RESETHAND)
            memset(&Actions[Number], 0, sizeof(Action));
        Saved = Thread->Mask;
        Thread->Mask |= Action.sa_mask & ~UNMASKABLE;
        if (!(Action.sa_flags & SA_NODEFER))
            Thread->Mask |= BIT(Number);
        PsxLeave();
        Action.sa_handler(Number);
        Thread->Restart = !!(Action.sa_flags & SA_RESTART);
        Delivered = Number;
        PsxEnter();
        Thread->Mask = Saved;
    }
    PsxLeave();
    return Delivered;
}

int
pthread_sigmask(int How, const sigset_t *Set, sigset_t *Old)
{
    pthread_t Thread = pthread_self();
    sigset_t Mask = Thread->Mask;
    if (Set)
    {
        PsxEnter();
        switch (How)
        {
            case SIG_BLOCK:
                Thread->Mask |= *Set;
                break;
            case SIG_UNBLOCK:
                Thread->Mask &= ~*Set;
                break;
            case SIG_SETMASK:
                Thread->Mask = *Set;
                break;
            default:
                PsxLeave();
                return EINVAL;
        }
        Thread->Mask &= ~UNMASKABLE;
        PsxLeave();
    }
    if (Old)
        *Old = Mask;
    if (Set)
        PsxDispatch();
    return 0;
}

int
sigprocmask(int How, const sigset_t *Set, sigset_t *Old)
{
    int Error = pthread_sigmask(How, Set, Old);
    return Error ? PsxFail(Error) : 0;
}

int
sigpending(sigset_t *Set)
{
    pthread_t Thread = pthread_self();
    PsxEnter();
    PsxCheckChildren();
    *Set = (Thread->Pending | Pending) & Thread->Mask;
    PsxLeave();
    return 0;
}

/* NT alerts persist across the interval between checking the pending set
 * and entering the wait. Bound each sleep for devices without wait queues. */
int
PsxPause(LONGLONG Ticks)
{
    LARGE_INTEGER Delay;
    int Number = PsxDispatch();
    if (Number)
        return Number;
    Delay.QuadPart = -min(Ticks, 100000);
    NtDelayExecution(TRUE, &Delay);
    return PsxDispatch();
}

int
sigsuspend(const sigset_t *Mask)
{
    pthread_t Thread = pthread_self();
    sigset_t Saved;

    PsxEnter();
    Saved = Thread->Mask;
    Thread->Mask = *Mask & ~UNMASKABLE;
    PsxLeave();
    while (!PsxPause(100000))
        ;
    PsxEnter();
    Thread->Mask = Saved;
    PsxLeave();
    return PsxFail(EINTR);
}

int
pthread_kill(pthread_t Id, int Number)
{
    pthread_t Thread;
    if (Number && !Valid(Number))
        return EINVAL;
    PsxEnter();
    for (Thread = PsxThreads; Thread && Thread != Id; Thread = Thread->Next)
        ;
    if (!Thread || Thread->Exited)
    {
        PsxLeave();
        return ESRCH;
    }
    if (Number && !Ignored(Number))
    {
        if (Actions[Number].sa_handler == SIG_DFL && !(Thread->Mask & BIT(Number)) && Number != SIGSTOP &&
            Number != SIGTSTP && Number != SIGTTIN && Number != SIGTTOU)
        {
            PsxLeave();
            NtTerminateProcess(NtCurrentProcess(), PSX_SIGNAL_STATUS(Number));
            return 0;
        }
        Thread->Pending |= BIT(Number);
        if (Thread != pthread_self() && !(Thread->Mask & BIT(Number)))
            NtAlertThread(Thread->Handle);
    }
    PsxLeave();
    if (Id == pthread_self() && Number)
        PsxDispatch();
    return 0;
}

int
raise(int Number)
{
    int Error = pthread_kill(pthread_self(), Number);
    return Error ? PsxFail(Error) : 0;
}

int
kill(pid_t Id, int Number)
{
    if (Number && !Valid(Number))
        return PsxFail(EINVAL);
    if (Id != getpid())
        return PsxKillChild(Id, Number);
    if (Number)
    {
        PsxEnter();
        PsxPostSignal(Number);
        PsxLeave();
        PsxDispatch();
    }
    return 0;
}

/* Child handles are owned by waitpid. Probe them under the same lock so
 * concurrent reaping cannot recycle a handle in a native wait set. */
static NTSTATUS NTAPI
SignalWait(void *Context)
{
    LARGE_INTEGER Delay;
    BOOLEAN Watching;
    for (;;)
    {
        PsxEnter();
        Watching = !Ignored(SIGCHLD) && PsxCheckChildren();
        Delay.QuadPart = PsxTicks() - AlarmTime;
        if (AlarmTime && Delay.QuadPart >= 0)
        {
            AlarmTime = 0;
            PsxPostSignal(SIGALRM);
        }
        if (!AlarmTime && !Watching)
        {
            NtClose(SignalThread);
            SignalThread = NULL;
            PsxLeave();
            return STATUS_SUCCESS;
        }
        if (Watching && (!AlarmTime || Delay.QuadPart < -100000))
            Delay.QuadPart = -100000;
        PsxLeave();
        NtDelayExecution(TRUE, &Delay);
    }
}

static NTSTATUS
WakeMonitor(void)
{
    if (SignalThread)
        return NtAlertThread(SignalThread);
    return NtCreateThreadEx(
        &SignalThread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), SignalWait, NULL, 0, 0, 0, 0, NULL);
}

void
PsxWatchChildren(void)
{
    if (!Ignored(SIGCHLD) && PsxCheckChildren())
        WakeMonitor();
}

unsigned
alarm(unsigned Seconds)
{
    LONGLONG Now, Left;
    NTSTATUS Status;

    PsxEnter();
    Now = PsxTicks();
    Left = AlarmTime - Now;
    AlarmTime = Seconds ? Now + Seconds * 10000000LL : 0;
    if (SignalThread || Seconds)
    {
        Status = WakeMonitor();
        if (!NT_SUCCESS(Status))
        {
            AlarmTime = 0;
            PsxError(Status);
        }
    }
    PsxLeave();
    return Left > 0 ? (unsigned)((Left + 9999999) / 10000000) : 0;
}
