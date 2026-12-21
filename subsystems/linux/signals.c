/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Signal queues, job control and real-time interval timers
 */

#define _NTSYSTEM_
#include <stdio.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "signals.h"
#include <ndk/kefuncs.h>

typedef struct
{
    ULONG Pid, Parent, Group, Session, Native;
    ULONG Terminal;
    LONGLONG Due, Interval;
    ULONG StopSignal, WaitStatus;
} LX_JOB;

typedef struct
{
    ULONG Pid, Tid;
    LX_SIGINFO Info;
} LX_MESSAGE;

typedef struct
{
    LX_JOB Jobs[512];
    struct
    {
        ULONG Pid, Tid;
    } Threads[4096];
    LX_MESSAGE Queue[2048];
    ULONG Count;
} LX_MAILBOX;

static LX_MAILBOX *Box;
static LX_JOB *Self;
static LX_SIGNAL_THREAD *Threads;
static HANDLE ParentHandle;
static BOOLEAN SignalRunning;
LX_ACTION LxActions[65];
ULONG LxDeathSignal;

static LX_JOB *
FindJob(ULONG Pid, BOOLEAN Create)
{
    ULONG i;
    LX_JOB *Free = NULL;
    for (i = 0; i < RTL_NUMBER_OF(Box->Jobs); ++i)
    {
        LX_JOB *Job = &Box->Jobs[i];
        if (Job->Pid == Pid)
            return Job;
        if (!Job->Pid && !Free)
            Free = Job;
    }
    return Create ? Free : NULL;
}

ULONG
LxGroup(VOID)
{
    return Self->Group;
}

ULONG
LxSession(VOID)
{
    return Self->Session;
}

ULONG
LxThreadCount(VOID)
{
    LX_SIGNAL_THREAD *Thread;
    ULONG Count = 0;
    LxIpcLock();
    for (Thread = Threads; Thread; Thread = Thread->Next)
        ++Count;
    LxIpcUnlock();
    return Count;
}

ULONG
LxTaskId(ULONG Index)
{
    LX_SIGNAL_THREAD *Thread;
    ULONG Tid = 0;

    LxIpcLock();
    for (Thread = Threads; Thread; Thread = Thread->Next)
    {
        if (!Index--)
        {
            Tid = Thread->Tid;
            break;
        }
    }
    LxIpcUnlock();
    return Tid;
}

ULONG
LxTerminalId(VOID)
{
    return Self->Terminal;
}

VOID
LxSetTerminal(ULONG Session, ULONG Terminal)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(Box->Jobs); ++i)
        if (Box->Jobs[i].Pid && Box->Jobs[i].Session == Session)
            Box->Jobs[i].Terminal = Terminal;
}

BOOLEAN
LxSessionGroup(ULONG Group)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(Box->Jobs); ++i)
        if (Box->Jobs[i].Group == Group && Box->Jobs[i].Session == Self->Session)
            return TRUE;
    return FALSE;
}

VOID
LxRegisterChild(ULONG Id)
{
    LX_JOB *Child = FindJob(Id, TRUE);
    if (Child)
    {
        *Child = *Self;
        Child->Pid = Child->Native = Id;
        Child->Parent = Self->Pid;
        Child->StopSignal = Child->WaitStatus = 0;
        Child->Due = Child->Interval = 0;
    }
}

static VOID
RemoveMessage(ULONG Index)
{
    --Box->Count;
    RtlMoveMemory(Box->Queue + Index, Box->Queue + Index + 1, (Box->Count - Index) * sizeof(LX_MESSAGE));
}

VOID
LxForgetChild(ULONG Id)
{
    LX_JOB *Job;
    ULONG i;
    LxIpcLock();
    LxUnlockProcess(Id, NULL);
    Job = FindJob(Id, FALSE);
    if (Job)
        RtlZeroMemory(Job, sizeof(*Job));
    for (i = 0; i < RTL_NUMBER_OF(Box->Threads); ++i)
        if (Box->Threads[i].Pid == Id)
            Box->Threads[i].Pid = Box->Threads[i].Tid = 0;
    for (i = Box->Count; i--;)
        if (Box->Queue[i].Pid == Id)
            RemoveMessage(i);
    LxIpcUnlock();
}

LONG
LxJobStatus(ULONG Id, BOOLEAN Stops, BOOLEAN Continues, BOOLEAN Peek)
{
    LONG Status = 0;
    LX_JOB *Job;

    LxIpcLock();
    Job = FindJob(Id, FALSE);
    if (Job && (Job->WaitStatus == 0xffff ? Continues : Stops))
    {
        Status = Job->WaitStatus;
        if (!Peek)
            Job->WaitStatus = 0;
    }
    LxIpcUnlock();
    return Status;
}

LONG
LxJobControl(ULONG Number, LONG Pid, LONG Group)
{
    LONG Result;
    LX_JOB *Job, *Leader;

    LxIpcLock();
    Job = Pid ? FindJob(Pid, FALSE) : Self;
    if (Number == LX_NR(66, 112, 157, 1081))
    {
        if (Self->Group == Self->Pid)
            Result = -1;
        else
        {
            Self->Terminal = 0;
            Result = Self->Session = Self->Group = Self->Pid;
        }
    }
    else if (!Job)
        Result = -3;
    else if (Number == LX_NR(147, 124, 156, 1082))
        Result = Job->Session;
    else if (Number == LX_NR(132, 121, 155, 1079))
        Result = Job->Group;
    else
    {
        if (!Group)
            Group = Job->Pid;
        Leader = FindJob(Group, FALSE);
        if (Group < 0)
            Result = -22;
        else if (Job != Self && Job->Parent != Self->Pid)
            Result = -3;
        else if (Job->Session == Job->Pid || Job->Session != Self->Session ||
                 (Group != Job->Pid && (!Leader || Leader->Session != Job->Session || Leader->Group != Group)))
            Result = -1;
        else
        {
            Job->Group = Group;
            Result = 0;
        }
    }
    LxIpcUnlock();
    return Result;
}

static BOOLEAN
Ignored(ULONG Signal)
{
    return LxActions[Signal].Handler == 1 ||
           (!LxActions[Signal].Handler && (Signal == 17 || Signal == 18 || Signal == 23 || Signal == 28));
}

static LONG
Queue(LX_JOB *Job, ULONG Tid, LX_SIGINFO *Info)
{
    ULONG i, Signal = Info->Signal;
    LX_MESSAGE *Message;

    if (!Signal)
        return 0;
    if (Signal == 18 || Signal == 19)
    {
        for (i = Box->Count; i--;)
        {
            ULONG Other = Box->Queue[i].Info.Signal;
            if (Box->Queue[i].Pid == Job->Pid && (Signal == 18 ? Other >= 19 && Other <= 22 : Other == 18))
                RemoveMessage(i);
        }
    }
    if (Signal == 18 || Signal == 9)
        Job->StopSignal = 0;
    if (Signal == 19)
    {
        Job->StopSignal = Signal;
        return 0;
    }
    if (Signal < 32)
        for (i = 0; i < Box->Count; ++i)
        {
            Message = &Box->Queue[i];
            if (Message->Pid == Job->Pid && Message->Tid == Tid && Message->Info.Signal == Signal)
                return 0;
        }
    if (Box->Count == RTL_NUMBER_OF(Box->Queue))
        return -11;
    Message = &Box->Queue[Box->Count++];
    Message->Pid = Job->Pid;
    Message->Tid = Tid;
    Message->Info = *Info;
    return 0;
}

static LONG
Send(LONG Pid, ULONG Tid, ULONG Signal, LX_SIGINFO *User)
{
    LX_SIGINFO Info = {0};
    LONG Result = -3;
    ULONG i;

    if (Signal > 64)
        return -22;
    if (User)
    {
        if (LxCopyIn(&Info, User, sizeof(Info)))
            return -14;
        if (Pid != LxGetPid() && (Info.Code >= 0 || Info.Code == -6))
            return -1;
    }
    else
    {
        Info.Sender.Pid = LxGetPid();
        Info.Sender.Uid = LxUserId;
        Info.Code = Tid ? -6 : 0;
    }
    Info.Signal = Signal;
    LxIpcLock();
    if (Tid)
    {
        for (i = 0; i < RTL_NUMBER_OF(Box->Threads); ++i)
        {
            if (Box->Threads[i].Tid == Tid && (!Pid || Pid == Box->Threads[i].Pid))
            {
                LX_JOB *Job = FindJob(Box->Threads[i].Pid, FALSE);
                if (Job)
                    Result = Queue(Job, Tid, &Info);
                break;
            }
        }
    }
    else
    {
        for (i = 0; i < RTL_NUMBER_OF(Box->Jobs); ++i)
        {
            LX_JOB *Job = &Box->Jobs[i];
            if (!Job->Pid)
                continue;
            if (Pid > 0 ? Job->Pid != Pid : Pid == -1 ? Job == Self : Job->Group != (Pid ? 0UL - Pid : Self->Group))
                continue;
            Result = Queue(Job, 0, &Info);
        }
    }
    if (!Result && Signal)
        LxNotify();
    LxIpcUnlock();
    return Result;
}

VOID
LxBrokenPipe(VOID)
{
    Send(LxGetPid(), LxCurrentSignals()->Tid, 13, NULL);
}

LONG
LxKill(LONG Pid, ULONG Signal)
{
    return Send(Pid, 0, Signal, NULL);
}

VOID
LxChildSignal(ULONG Id, LONG Code)
{
    LX_SIGINFO Info = {0};
    Info.Signal = 17;
    Info.Code = (Code & 127) ? 2 : 1;
    Info.Sender.Pid = Id;
    Info.Sender.Uid = LxUserId;
    Info.Sender.Status = (Code & 127) ? Code & 127 : Code >> 8;
    LxIpcLock();
    Queue(Self, 0, &Info);
    LxNotify();
    LxIpcUnlock();
}

static BOOLEAN
Take(LX_SIGNAL_THREAD *Thread, ULONGLONG Set, LX_SIGINFO *Info, BOOLEAN Waiting)
{
    ULONG i;
    for (i = 0; i < Box->Count; ++i)
    {
        LX_MESSAGE *Message = &Box->Queue[i];
        if (Message->Pid != Self->Pid || (Message->Tid && Message->Tid != Thread->Tid) ||
            !(Set & LX_BIT(Message->Info.Signal)))
            continue;
        if (!Waiting && Ignored(Message->Info.Signal))
        {
            RemoveMessage(i--);
            continue;
        }
        if (Info)
        {
            *Info = Message->Info;
            RemoveMessage(i);
        }
        return TRUE;
    }
    return FALSE;
}

typedef struct
{
    LONG Signal, Error, Code;
    ULONG Pid, Uid;
    LONG Fd;
    ULONG Tid, Band, Overrun, Trap;
    LONG Status, Integer;
    ULONGLONG Pointer, UserTime, SystemTime, Address;
    USHORT AddressLsb, Pad;
    LONG Syscall;
    ULONGLONG CallAddress;
    ULONG Architecture;
    UCHAR Reserved[28];
} LX_SIGNAL_RECORD;
C_ASSERT(sizeof(LX_SIGNAL_RECORD) == 128);

LONG
LxSignalFd(LONG Fd, PVOID User, SIZE_T Size, ULONG Flags)
{
    LX_FILE *File;
    ULONGLONG Mask;
    LONG Result;

    if (Size != sizeof(Mask) || (Flags & ~LX_FD_FLAGS))
        return -22;
    if (!FileCopyIn(&Mask, User, sizeof(Mask)))
        return -14;
    if (Fd == -1)
    {
        Result = LxNewIpcFile(LxSignal, Flags & LX_O_NONBLOCK, 0, &File);
        if (Result)
            return Result;
    }
    else
    {
        File = LxLookup(Fd);
        if (!File)
            return -9;
        if (File->Type != LxSignal)
        {
            LxRelease(File);
            return -22;
        }
    }
    LxIpcLock();
    File->State->Counter = Mask & ~LX_UNBLOCKABLE;
    ++File->State->Sequence;
    LxNotify();
    LxIpcUnlock();
    if (Fd == -1)
        return LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
    LxRelease(File);
    return Fd;
}

LONG
LxSignalEvents(LX_FILE *File, PULONG Sequence)
{
    BOOLEAN Ready;

    LxIpcLock();
    Ready = Take(LxCurrentSignals(), File->State->Counter, NULL, TRUE);
    if (Sequence)
        *Sequence = File->State->Sequence;
    LxIpcUnlock();
    return Ready ? LX_POLLIN | LX_POLLRDNORM : 0;
}

LONG
LxSignalRead(LX_FILE *File, LX_IOVEC *Vector, ULONG Count)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    LX_SIGNAL_RECORD Record;
    LX_SIGINFO Info;
    LX_IOVEC Io;
    LX_WAIT_SET Set;
    LONG Total = 0, Result;
    ULONG i;

    for (i = 0; i < Count; ++i)
    {
        if (!FileCopyIn(&Io, &Vector[i], sizeof(Io)))
            return Total ? Total : -14;
        while (Io.Length >= sizeof(Record))
        {
            if (!LxAccessible(Io.Base, sizeof(Record), TRUE))
                return Total ? Total : -14;
            LxIpcLock();
            if (!Take(Thread, File->State->Counter, &Info, TRUE))
            {
                if (Total || (File->State->Flags & LX_O_NONBLOCK))
                {
                    LxIpcUnlock();
                    return Total ? Total : -11;
                }
                LxBeginWait(&Set, TRUE);
                LxIpcUnlock();
                Result = LxWaitSet(&Set, MAXLONGLONG);
                if (Result)
                    return Result;
                continue;
            }
            ++File->State->Sequence;
            LxNotify();
            LxIpcUnlock();
            RtlZeroMemory(&Record, sizeof(Record));
            Record.Signal = Info.Signal;
            Record.Error = Info.Error;
            Record.Code = Info.Code;
            Record.Pid = Info.Sender.Pid;
            Record.Uid = Info.Sender.Uid;
            if (Info.Code < 0)
            {
                ULONG_PTR Value;
                RtlCopyMemory(&Value, Info.Data + 8, sizeof(Value));
                Record.Integer = (LONG)Value;
                Record.Pointer = Value;
            }
            else if (Info.Signal == LX_SIGCHLD)
                Record.Status = Info.Sender.Status;
            if (FileCopyOut(Io.Base, &Record, sizeof(Record)))
                return Total ? Total : -14;
            Io.Base = (PUCHAR)Io.Base + sizeof(Record);
            Io.Length -= sizeof(Record);
            Total += sizeof(Record);
        }
    }
    return Total ? Total : -22;
}

BOOLEAN
LxInterrupted(VOID)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    BOOLEAN Pending;
    if (!Thread || !Box || !Box->Count)
        return FALSE;
    LxIpcLock();
    Pending = Take(Thread, ~Thread->Mask, NULL, FALSE);
    LxIpcUnlock();
    return Pending;
}

VOID
LxSignalExit(ULONG Signal)
{
    LxCloseFiles();
    LxForgetChild(Self->Pid);
    NtTerminateProcess(NtCurrentProcess(), LX_SIGEXIT | Signal);
}

static BOOLEAN
Restartable(ULONG Number)
{
    switch (Number)
    {
        case LX_NR(3, 0, 63, 1026):      /* read */
        case LX_NR(4, 1, 64, 1027):      /* write */
        case LX_NR(145, 19, 65, 1146):   /* readv */
        case LX_NR(146, 20, 66, 1147):   /* writev */
        case LX_NR(114, 61, 260, 1126):  /* wait4 */
        case LX_NR(240, 202, 98, 1230):  /* futex */
#ifdef _M_IX86
        case 7:                          /* waitpid */
        case 102:                        /* socketcall */
        case 422:                        /* futex_time64 */
#else
        case LX_NR(0, 43, 202, 1194):    /* accept */
#endif
        case LX_NR(364, 288, 242, 1334): /* accept4 */
        case LX_NR(362, 42, 203, 1192):  /* connect */
        case LX_NR(369, 44, 206, 1199):  /* sendto */
        case LX_NR(371, 45, 207, 1201):  /* recvfrom */
        case LX_NR(370, 46, 211, 1205):  /* sendmsg */
        case LX_NR(372, 47, 212, 1206):  /* recvmsg */
            return TRUE;
        default:
            return FALSE;
    }
}

static BOOLEAN
Deliver(LX_SIGNAL_THREAD *Thread, PCONTEXT Context, PULONG_PTR Args, LONG_PTR Result)
{
    LX_SIGINFO Info;
    LX_ACTION Action;
    ULONG Signal;
    BOOLEAN Restart;

    if (!Take(Thread, ~Thread->Mask, &Info, FALSE))
        return FALSE;
    Signal = Info.Signal;
    Action = LxActions[Signal];
    if (!Action.Handler)
    {
        if (Signal >= 20 && Signal <= 22)
        {
            Self->StopSignal = Signal;
            LxNotify();
            return FALSE;
        }
        LxIpcUnlock();
        LxSignalExit(Signal);
        return FALSE;
    }
    if (Args)
    {
        Restart = Result == -4 && (Action.Flags & LX_SA_RESTART) && Restartable(Args[0]);
        LxSignalContext(Context, Args, Result, Restart);
    }
    if (!LxBuildFrame(Thread, Context, &Action, &Info))
    {
        LxIpcUnlock();
        LxSignalExit(11);
    }
    return TRUE;
}

VOID
LxDispatchSignals(PULONG_PTR Args, LONG_PTR Result)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    CONTEXT Context;
    BOOLEAN Resume = FALSE;

    if (Box->Count || Self->StopSignal || Thread->Restore)
    {
        LxIpcLock();
        if (SignalRunning)
            Resume = Deliver(Thread, &Context, Args, Result);
        if (Thread->Restore)
        {
            Thread->Mask = Thread->RestoreMask;
            Thread->Restore = FALSE;
        }
        LxIpcUnlock();
    }
    Thread->Busy = 0;
    if (Resume)
        NtContinue(&Context, FALSE);
}

VOID
LxRegisterThread(LX_SIGNAL_THREAD *Thread)
{
    LxIpcLock();
    Thread->Suspended = FALSE;
    Thread->Tid = HandleToUlong(NtCurrentTeb()->ClientId.UniqueThread);
    Thread->Next = Threads;
    Threads = Thread;
    for (ULONG i = 0; i < RTL_NUMBER_OF(Box->Threads); ++i)
    {
        if (!Box->Threads[i].Tid)
        {
            Box->Threads[i].Pid = Self->Pid;
            Box->Threads[i].Tid = Thread->Tid;
            break;
        }
    }
    LxIpcUnlock();
}

VOID
LxRemoveThread(LX_SIGNAL_THREAD *Thread, BOOLEAN Group)
{
    LX_SIGNAL_THREAD **Link;
    LxIpcLock();
    for (Link = &Threads; *Link; Link = &(*Link)->Next)
        if (*Link == Thread)
        {
            *Link = Thread->Next;
            break;
        }
    for (ULONG i = 0; i < RTL_NUMBER_OF(Box->Threads); ++i)
        if (Box->Threads[i].Tid == Thread->Tid)
            Box->Threads[i].Pid = Box->Threads[i].Tid = 0;
    for (ULONG i = Box->Count; i--;)
        if (Box->Queue[i].Tid == Thread->Tid)
            RemoveMessage(i);
    if (Group || !Threads)
    {
        SignalRunning = FALSE;
        LxForgetChild(Self->Pid);
    }
    LxIpcUnlock();
}

static VOID
Interrupt(LX_SIGNAL_THREAD *Thread)
{
    CLIENT_ID Id = {NtCurrentTeb()->ClientId.UniqueProcess, UlongToHandle(Thread->Tid)};
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Handle;
    CONTEXT Context;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    if (!NT_SUCCESS(NtOpenThread(&Handle, THREAD_ALL_ACCESS, &Attributes, &Id)))
        return;
    if (Thread->Busy)
        NtAlertThread(Handle);
    else if (NT_SUCCESS(NtSuspendThread(Handle, NULL)))
    {
        Context.ContextFlags = CONTEXT_FULL | CONTEXT_FLOATING_POINT;
#ifdef _M_IX86
        Context.ContextFlags |= CONTEXT_EXTENDED_REGISTERS;
#endif
        Status = NtGetContextThread(Handle, &Context);
        if (!Thread->Busy && NT_SUCCESS(Status) && LxGuestContext(&Context) && Deliver(Thread, &Context, NULL, 0))
            NtSetContextThread(Handle, &Context);
        NtResumeThread(Handle, NULL);
    }
    NtClose(Handle);
}

static NTSTATUS NTAPI
SignalWorker(PVOID Parameter)
{
    LX_SIGNAL_THREAD *Thread;
    BOOLEAN CheckChildren, Stopped, Changed, Retry;
    LARGE_INTEGER Delay;
    LONGLONG Now, Due;
    HANDLE Events[2];

    for (;;)
    {
        LxIpcLock();
        if (!SignalRunning || Self->Native != HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess))
        {
            LxIpcUnlock();
            return STATUS_SUCCESS;
        }
        Now = LxMonotonicTime();
        if (Self->Due && Self->Due <= Now)
        {
            LX_SIGINFO Info = {0};
            Info.Signal = 14;
            Info.Code = 128;
            Queue(Self, 0, &Info);
            Self->Due = Self->Interval ? Now + Self->Interval - (Now - Self->Due) % Self->Interval : 0;
            LxNotify();
        }
        if (ParentHandle && LxDeathSignal)
        {
            LARGE_INTEGER Zero = {{0}};
            if (NtWaitForSingleObject(ParentHandle, FALSE, &Zero) == STATUS_SUCCESS)
            {
                LxKill(Self->Pid, LxDeathSignal);
                NtClose(ParentHandle);
                ParentHandle = NULL;
            }
        }
        Stopped = !!Self->StopSignal;
        Changed = Retry = FALSE;
        for (Thread = Threads; Thread; Thread = Thread->Next)
        {
            if (Stopped != Thread->Suspended)
            {
                CLIENT_ID Id = {NtCurrentTeb()->ClientId.UniqueProcess, UlongToHandle(Thread->Tid)};
                OBJECT_ATTRIBUTES Attributes;
                HANDLE Handle;
                InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
                if (NT_SUCCESS(NtOpenThread(&Handle, THREAD_SUSPEND_RESUME, &Attributes, &Id)))
                {
                    if (Stopped)
                        Thread->Suspended = NT_SUCCESS(NtSuspendThread(Handle, NULL));
                    else
                        Thread->Suspended = !NT_SUCCESS(NtResumeThread(Handle, NULL));
                    Changed |= Thread->Suspended == Stopped;
                    NtClose(Handle);
                }
            }
            if (!Self->StopSignal && Take(Thread, ~Thread->Mask, NULL, FALSE))
            {
                Interrupt(Thread);
                Retry = TRUE;
            }
        }
        if (Changed)
        {
            Self->WaitStatus = Stopped ? (Self->StopSignal << 8) | 127 : 0xffff;
            LxNotify();
        }
        CheckChildren = LxActions[17].Handler || (Threads && (Threads->Mask & LX_BIT(17)));
        Events[0] = LxWatchChanges();
        Events[1] = LxDeathSignal ? ParentHandle : NULL;
        Due = Self->Due;
        LxIpcUnlock();

        /* Subscribe before checking for children. A new fork or a changed
         * signal disposition wakes an otherwise idle process. */
        if (CheckChildren && LxCheckChildren())
            Retry = TRUE;
        Delay.QuadPart = Due ? -max(1LL, Due - LxMonotonicTime()) : -1000000;
        if (Retry || !Events[0])
            Delay.QuadPart = max(Delay.QuadPart, -1000000LL);
        if (Events[0])
        {
            NtWaitForMultipleObjects(Events[1] ? 2 : 1, Events, WaitAny, FALSE, Due || Retry ? &Delay : NULL);
            NtClose(Events[0]);
        }
        else
            NtDelayExecution(FALSE, &Delay);
    }
}

#ifdef _M_IA64
static HANDLE WorkerHandle;

/* Only the calling thread's register backing store stays writable across
 * clone. Quiesce the worker before its stack becomes copy-on-write. */
VOID
LxStopSignalWorker(VOID)
{
    LxIpcLock();
    SignalRunning = FALSE;
    LxNotify();
    LxIpcUnlock();
    NtWaitForSingleObject(WorkerHandle, FALSE, NULL);
    NtClose(WorkerHandle);
    WorkerHandle = NULL;
}
#endif

NTSTATUS
LxCreateSignalWorker(VOID)
{
    HANDLE Handle;
    LONG Priority = 2;
    NTSTATUS Status;

    SignalRunning = TRUE;
    Status = NtCreateThreadEx(&Handle, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), SignalWorker, NULL,
                              THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH, 0, 0, 0, NULL);
    if (NT_SUCCESS(Status))
    {
        NtSetInformationThread(Handle, ThreadBasePriority, &Priority, sizeof(Priority));
#ifdef _M_IA64
        WorkerHandle = Handle;
#else
        NtClose(Handle);
#endif
    }
    return Status;
}

NTSTATUS
LxStartSignals(BOOLEAN Fork)
{
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    LARGE_INTEGER Size;
    HANDLE Handle;
    SIZE_T Bytes = sizeof(*Box);
    NTSTATUS Status;
    CLIENT_ID Parent = {UlongToHandle(LxParent()), NULL};

    Threads = NULL;
    if (!Fork)
    {
        _snwprintf(Buffer, 80, L"\\RPC Control\\LxSignals-%08lx%08lx", LxLogon.HighPart, LxLogon.LowPart);
        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&Attributes, &Name, OBJ_OPENIF | OBJ_INHERIT, NULL, NULL);
        Size.QuadPart = Bytes;
        Status = NtCreateSection(&Handle, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = NtMapViewOfSection(Handle, NtCurrentProcess(), (PVOID *)&Box, 0, 0, NULL, &Bytes,
                                    ViewShare, 0, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!RtlAddVectoredExceptionHandler(1, LxException))
            return STATUS_NO_MEMORY;
    }
    else
        LxDeathSignal = 0;
    LxIpcLock();
    Self = FindJob(LxGetPid(), TRUE);
    if (Self && !Self->Pid)
    {
        Self->Pid = LxGetPid();
        Self->Group = Self->Session = LxParent() ? LxParent() : LxGetPid();
        Self->Parent = LxParent();
    }
    if (Self)
    {
        for (ULONG i = 0; i < RTL_NUMBER_OF(Box->Threads); ++i)
            if (Box->Threads[i].Pid == Self->Pid)
                Box->Threads[i].Pid = Box->Threads[i].Tid = 0;
        Self->Native = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
    }
    LxIpcUnlock();
    if (!Self)
        return STATUS_INSUFFICIENT_RESOURCES;
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    ParentHandle = NULL;
    NtOpenProcess(&ParentHandle, SYNCHRONIZE, &Attributes, &Parent);
    return LxCreateSignalWorker();
}

LONG
LxSignalMask(ULONG How, PVOID Set, PVOID Previous, SIZE_T Size)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    ULONGLONG Old = Thread->Mask, Mask;
    if (Size != sizeof(Old))
        return -22;
    if (Set)
    {
        if (How > 2)
            return -22;
        if (LxCopyIn(&Mask, Set, Size))
            return -14;
        Thread->Mask = (How == 0 ? Old | Mask : How == 1 ? Old & ~Mask : Mask) & ~LX_UNBLOCKABLE;
        if ((Old ^ Thread->Mask) & LX_BIT(17))
            LxNotify();
    }
    return Previous ? LxCopyOut(Previous, &Old, Size) : 0;
}

VOID
LxRestoreWaitMask(ULONGLONG Mask, LONG_PTR Result)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    if (Result == -4)
    {
        Thread->Restore = TRUE;
        Thread->RestoreMask = Mask;
    }
    else
        Thread->Mask = Mask;
}

static LONG
WaitSignal(PVOID Set, LX_SIGINFO *Output, PVOID Time, SIZE_T Size, BOOLEAN Suspend, BOOLEAN Wide)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    ULONGLONG Mask;
    LX_SIGINFO Info;
    LONGLONG Deadline = MAXLONGLONG;
    LX_WAIT_SET Wait;
    LONG Result;

    if (Size != sizeof(Mask))
        return -22;
    if (LxCopyIn(&Mask, Set, Size))
        return -14;
    if (Time)
    {
        Result = LxReadTimeout(Time, Wide, TRUE, &Deadline);
        if (Result)
            return Result;
        Deadline = min(Deadline, MAXLONGLONG - LxMonotonicTime()) + LxMonotonicTime();
    }
    if (Suspend)
    {
        Thread->Restore = TRUE;
        Thread->RestoreMask = Thread->Mask;
        Thread->Mask = Mask & ~LX_UNBLOCKABLE;
    }
    for (;;)
    {
        LxIpcLock();
        if (!Suspend && Take(Thread, Mask, &Info, TRUE))
        {
            LxIpcUnlock();
            return Output && LxCopyOut(Output, &Info, sizeof(Info)) ? -14 : Info.Signal;
        }
        if (Take(Thread, ~Thread->Mask, NULL, FALSE))
        {
            LxIpcUnlock();
            return -4;
        }
        if (Deadline <= LxMonotonicTime())
        {
            LxIpcUnlock();
            return -11;
        }
        LxBeginWait(&Wait, TRUE);
        LxIpcUnlock();
        Result = LxWaitSet(&Wait, Deadline - LxMonotonicTime());
        if (Result && Result != -4)
            return Result;
    }
}

static LONG
Timer(ULONG Which, LONG_PTR *Set, LONG_PTR *Get, BOOLEAN Alarm)
{
    LONG_PTR Values[4], Old[4];
    LONGLONG Remaining, Now, Period = 0, Delay = 0;
    ULONG i;

    if (Which)
        return -22;
    if (Set)
    {
        if (LxCopyIn(Values, Set, sizeof(Values)))
            return -14;
        for (i = 0; i < 4; i += 2)
            if (Values[i] < 0 || (ULONGLONG)Values[i] > MAXLONGLONG / 10000000 - 1 ||
                (ULONG_PTR)Values[i + 1] >= 1000000)
                return -22;
        Period = Values[0] * 10000000LL + Values[1] * 10;
        Delay = Values[2] * 10000000LL + Values[3] * 10;
    }
    LxIpcLock();
    Now = LxMonotonicTime();
    Remaining = max(0LL, Self->Due - Now);
    Old[0] = Self->Interval / 10000000;
    Old[1] = Self->Interval % 10000000 / 10;
    Old[2] = Remaining / 10000000;
    Old[3] = Remaining % 10000000 / 10;
    if (Set)
    {
        Self->Interval = Period;
        Self->Due = Delay ? Now + Delay : 0;
        LxNotify();
    }
    LxIpcUnlock();
    if (Alarm)
        return Old[2] + !!Old[3];
    return Get ? LxCopyOut(Get, Old, sizeof(Old)) : 0;
}

LONG_PTR
LxSignalCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, PULONG_PTR Args)
{
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    LX_ACTION Action, Old;
    LX_STACK Stack, Previous;
    ULONGLONG Pending = 0;
    ULONG i;
    switch (Number)
    {
        case LX_NR(174, 13, 134, 1177):
            if (!A || A > 64 || (B && (LX_BIT(A) & LX_UNBLOCKABLE)) || D != 8)
                return -22;
            if (B && LxCopyIn(&Action, (PVOID)B, sizeof(Action)))
                return -14;
            LxIpcLock();
            Old = LxActions[A];
            if (B)
            {
                Action.Mask &= ~LX_UNBLOCKABLE;
                LxActions[A] = Action;
                if (A == LX_SIGCHLD)
                    LxNotify();
            }
            LxIpcUnlock();
            return C ? LxCopyOut((PVOID)C, &Old, sizeof(Old)) : 0;
        case LX_NR(175, 14, 135, 1179):
            return LxSignalMask(A, (PVOID)B, (PVOID)C, D);
        case LX_NR(176, 127, 136, 1178):
            if (!B || B > 8)
                return -22;
            LxIpcLock();
            for (i = 0; i < Box->Count; ++i)
                if (Box->Queue[i].Pid == Self->Pid && (!Box->Queue[i].Tid || Box->Queue[i].Tid == Thread->Tid))
                    Pending |= LX_BIT(Box->Queue[i].Info.Signal);
            LxIpcUnlock();
            Pending &= Thread->Mask;
            return LxCopyOut((PVOID)A, &Pending, B);
#ifdef LX_X86_NR
        case LX_X86_NR(29, 34):
            return WaitSignal(&Thread->Mask, NULL, NULL, 8, TRUE, FALSE);
#endif
        case LX_NR(179, 130, 133, 1182):
            return WaitSignal((PVOID)A, NULL, NULL, B, TRUE, FALSE);
#ifdef _M_IX86
        case 421:
            return WaitSignal((PVOID)A, (LX_SIGINFO *)B, (PVOID)C, D, FALSE, TRUE);
#endif
        case LX_NR(177, 128, 137, 1183):
            return WaitSignal((PVOID)A, (LX_SIGINFO *)B, (PVOID)C, D, FALSE, sizeof(A) == 8);
        case LX_NR(186, 131, 132, 1176):
            Previous = Thread->Stack;
            Previous.Flags = !Previous.Size ? 2 : LxSignalSp(Args) - Previous.Base < Previous.Size;
            if (A)
            {
                if (Previous.Flags == 1)
                    return -1;
                if (LxCopyIn(&Stack, (PVOID)A, sizeof(Stack)))
                    return -14;
                if (Stack.Flags == 2)
                    RtlZeroMemory(&Stack, sizeof(Stack));
                else if (Stack.Flags)
                    return -22;
                else if (Stack.Size < LX_NR(2048, 2048, 5120, 131027))
                    return -12;
                Thread->Stack = Stack;
            }
            return B ? LxCopyOut((PVOID)B, &Previous, sizeof(Previous)) : 0;
        case LX_NR(173, 15, 139, 1181):
            return LxReturnSignal(Args);
        case LX_NR(37, 62, 129, 1053):
            return LxKill(A, B);
        case LX_NR(238, 200, 130, 1229):
            return (LONG)A <= 0 ? -22 : Send(0, A, B, NULL);
        case LX_NR(270, 234, 131, 1235):
            return (LONG)A <= 0 || (LONG)B <= 0 ? -22 : Send(A, B, C, NULL);
        case LX_NR(178, 129, 138, 1180):
            return Send(A, 0, B, (LX_SIGINFO *)C);
        case LX_NR(335, 297, 240, 1321):
            return Send(A, B, C, (LX_SIGINFO *)D);
        case LX_NR(104, 38, 103, 1118):
            return Timer(A, (LONG_PTR *)B, (LONG_PTR *)C, FALSE);
        case LX_NR(105, 36, 102, 1119):
            return B ? Timer(A, NULL, (LONG_PTR *)B, FALSE) : -14;
#ifdef LX_X86_NR
        case LX_X86_NR(27, 37):
        {
            LONG_PTR Values[] = {0, 0, A, 0};
            return Timer(0, Values, NULL, TRUE);
        }
#endif
        default:
            return -38;
    }
}
