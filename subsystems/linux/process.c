/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux process creation, image replacement and child accounting
 */

#define _NTSYSTEM_
#include <string.h>
#include "lx.h"
#include "fileabi.h"
#include <ndk/kefuncs.h>
#include <ndk/lpcfuncs.h>
#include <reactos/subsys/sm/smmsg.h>
#include "../unix/process.h"

#include "file.h"
#include "signals.h"

#define ChildAction LxActions[17]

#define LX_CSIGNAL             0x000000ff
#define LX_CLONE_VFORK         0x00004000

typedef struct
{
    ULONGLONG Soft, Hard;
} LX_LIMIT;

typedef struct
{
    LX_LIMIT Limits[16];
    ULONG Dumpable, NoNewPrivileges, DeathSignal;
    ULONGLONG Ignored;
} LX_ATTRIBUTES;

static LX_ATTRIBUTES Attributes;

BOOLEAN
LxInitialNoNewPrivileges(VOID)
{
    return Attributes.NoNewPrivileges;
}

ULONG
LxFileLimit(VOID)
{
    return LxGetPid() ? min(Attributes.Limits[7].Soft, MAXLONG) : MAXLONG;
}

static LONG
Limit(ULONG Id, ULONG Resource, PVOID Input, PVOID Output, BOOLEAN Wide)
{
    LX_LIMIT Old, Value;
    ULONG_PTR Pair[2];

    if (Id && Id != LxGetPid())
        return -3;
    if (Resource >= RTL_NUMBER_OF(Attributes.Limits))
        return -22;
    Old = Attributes.Limits[Resource];
    if (Input)
    {
        if (Wide)
        {
            if (LxCopyIn(&Value, Input, sizeof(Value)))
                return -14;
        }
        else
        {
            if (LxCopyIn(Pair, Input, sizeof(Pair)))
                return -14;
            Value.Soft = Pair[0] == MAXULONG_PTR ? ~0ULL : Pair[0];
            Value.Hard = Pair[1] == MAXULONG_PTR ? ~0ULL : Pair[1];
        }
        if (Value.Soft > Value.Hard)
            return -22;
        if (Value.Hard > Old.Hard && LxUserId)
            return -1;
        Attributes.Limits[Resource] = Value;
    }
    if (!Output)
        return 0;
    if (Wide)
        return LxCopyOut(Output, &Old, sizeof(Old));
    Pair[0] = min(Old.Soft, MAXULONG_PTR);
    Pair[1] = min(Old.Hard, MAXULONG_PTR);
    return LxCopyOut(Output, Pair, sizeof(Pair));
}

static LONG
Control(ULONG Option, ULONG_PTR Value)
{
    CHAR Name[16] = {0};
    ULONG i;
    switch (Option)
    {
        case 1:
            if (Value > 64)
                return -22;
            LxIpcLock();
            LxDeathSignal = Value;
            LxNotify();
            LxIpcUnlock();
            return 0;
        case 2:
            return LxCopyOut((PVOID)Value, &LxDeathSignal, sizeof(LxDeathSignal));
        case 3:
            return Attributes.Dumpable;
        case 4:
            if (Value > 1)
                return -22;
            Attributes.Dumpable = Value;
            return 0;
        case 15:
            for (i = 0; i < sizeof(Name) - 1; ++i)
            {
                if (LxCopyIn(Name + i, (PCHAR)Value + i, 1))
                    return -14;
                if (!Name[i])
                    break;
            }
            RtlCopyMemory(LxCurrentSignals()->Name, Name, sizeof(Name));
            if (LxCurrentSignals()->Leader)
                RtlCopyMemory(LxName, Name, sizeof(Name));
            return 0;
        case 16:
            return LxCopyOut((PVOID)Value, LxCurrentSignals()->Name, sizeof(Name));
        case 38:
            if (Value != 1)
                return -22;
            LxCurrentSignals()->NoNewPrivileges = TRUE;
            return 0;
        case 39:
            return LxCurrentSignals()->NoNewPrivileges;
        default:
            return -22;
    }
}

#define LX_WNOHANG    1
#define LX_WUNTRACED  2
#define LX_WEXITED    4
#define LX_WCONTINUED 8
#define LX_WNOWAIT    0x01000000
#define LX_WNOTHREAD  0x20000000
#define LX_WALL       0x40000000
#define LX_WCLONE     0x80000000

typedef struct
{
    ULONG Handle;
    LONG Id;
    ULONG Clone, Notified;
} LX_CHILD_RECORD;

typedef struct
{
    HANDLE Files;
    ULONG Version;
    ULONG Pid, Parent, Group;
    ULONGLONG Mask;
    LX_ATTRIBUTES Attributes;
    LX_CHILD_RECORD Children[ANYSIZE_ARRAY];
} LX_STARTUP;

#define LX_HEADER FIELD_OFFSET(LX_STARTUP, Children)

typedef struct
{
    LONG_PTR UserSeconds, UserUsec, SystemSeconds, SystemUsec;
    LONG_PTR MaxRss, Shared, Data, Stack, Minor, Major, Swaps;
    LONG_PTR InBlock, OutBlock, Sent, Received, Signals, Voluntary, Involuntary;
} LX_RUSAGE;

static ULONG Pid, Parent;
static RTL_SRWLOCK ProcessLock;
static UNIX_CHILD *Children;
static HANDLE VforkEvent;
ULONG
LxParent(VOID)
{
    return Parent;
}

static VOID
ReleaseChild(UNIX_CHILD *Child)
{
    LxForgetChild(Child->Id);
    NtClose(Child->Handle);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
}

/* No child record may be retained across a blocking wait. A competing
 * waiter can reap it or exec can replace the table while we sleep. */
static NTSTATUS
WaitChild(LONG Id, ULONG Group, ULONG Flags, ULONG Options, UNIX_CHILD **Result, PLONG Change)
{
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    UNIX_CHILD *Child, **Link;
    ULONG Count;
    LARGE_INTEGER Delay, Zero = {{0}};
    NTSTATUS Status;

    for (;;)
    {
        Status = STATUS_NOT_FOUND;
        for (Link = &Children; (Child = *Link); Link = &Child->Next)
        {
            if ((Id != -1 && Child->Id != Id) ||
                (!(Flags & UNIX_WAIT_ALL) && !!(Flags & UNIX_WAIT_CLONE) != Child->Clone) ||
                (Group && LxJobControl(LX_NR(132, 121, 155, 1079), Child->Id, 0) != Group))
                continue;
            Status = STATUS_TIMEOUT;
            if (Options & (LX_WUNTRACED | LX_WCONTINUED))
            {
                *Change = LxJobStatus(Child->Id, Options & LX_WUNTRACED, Options & LX_WCONTINUED,
                                      !!(Options & LX_WNOWAIT));
                if (*Change)
                {
                    *Result = Child;
                    return STATUS_SUCCESS;
                }
            }
            if (!(Options & LX_WEXITED))
                continue;
            Status = NtWaitForSingleObject(Child->Handle, FALSE, &Zero);
            if (!NT_SUCCESS(Status))
                return Status;
            if (Status == STATUS_SUCCESS)
            {
                *Link = Child->Next;
                *Result = Child;
                return STATUS_SUCCESS;
            }
        }
        if (Status != STATUS_TIMEOUT || (Flags & UNIX_WAIT_NONBLOCK))
            return Status;
        Count = 0;
        for (Child = Children; Child && Count < RTL_NUMBER_OF(Handles); Child = Child->Next)
        {
            if (!(Options & LX_WEXITED))
                break;
            if ((Id != -1 && Id != Child->Id) ||
                (!(Flags & UNIX_WAIT_ALL) && !!(Flags & UNIX_WAIT_CLONE) != Child->Clone) ||
                (Group && LxJobControl(LX_NR(132, 121, 155, 1079), Child->Id, 0) != Group))
                continue;
            Status = NtDuplicateObject(NtCurrentProcess(), Child->Handle, NtCurrentProcess(),
                                       &Handles[Count], SYNCHRONIZE, 0, 0);
            if (!NT_SUCCESS(Status))
                break;
            Count++;
        }
        RtlReleaseSRWLockExclusive(&ProcessLock);
        Delay.QuadPart = -1000000;
        if (NT_SUCCESS(Status))
            Status = Count ? NtWaitForMultipleObjects(Count, Handles, WaitAny, TRUE, &Delay) :
                             NtDelayExecution(TRUE, &Delay);
        while (Count)
            NtClose(Handles[--Count]);
        RtlAcquireSRWLockExclusive(&ProcessLock);
        if (Status == STATUS_ALERTED && LxInterrupted())
            return STATUS_ALERTED;
        if (!NT_SUCCESS(Status))
            return Status;
    }
}

ULONG
LxGetPid(VOID)
{
    return Pid;
}

ULONG_PTR
LxTakeChildStack(VOID)
{
    ULONG_PTR Stack;
    RtlCopyMemory(&Stack, &NtCurrentTeb()->UserReserved[2], sizeof(Stack));
    RtlZeroMemory(&NtCurrentTeb()->UserReserved[2], sizeof(Stack));
    return Stack;
}

NTSTATUS
LxInitializeProcess(VOID)
{
    PUNICODE_STRING Runtime = &NtCurrentPeb()->ProcessParameters->RuntimeData;
    LX_STARTUP *Data = (LX_STARTUP *)Runtime->Buffer;
    PROCESS_BASIC_INFORMATION Basic;
    NTSTATUS Status;
    ULONG i, Count;

    if (Runtime->Length < LX_HEADER || Data->Version != LX_STARTUP_VERSION)
    {
        Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
        if (!NT_SUCCESS(Status))
            return Status;
        Pid = (ULONG)Basic.UniqueProcessId;
        Parent = (ULONG)Basic.InheritedFromUniqueProcessId;
        RtlFillMemory(Attributes.Limits, sizeof(Attributes.Limits), 0xff);
        Attributes.Limits[3].Soft = 8 * 1024 * 1024;
        Attributes.Limits[4].Soft = 0;
        Attributes.Limits[7].Soft = 1024;
        Attributes.Limits[7].Hard = 1048576;
        Attributes.Dumpable = 1;
        return STATUS_SUCCESS;
    }

    if ((Runtime->Length - LX_HEADER) % sizeof(LX_CHILD_RECORD))
        return STATUS_INVALID_PARAMETER;
    Pid = Data->Pid;
    Parent = Data->Parent;
    RtlCopyMemory(NtCurrentTeb()->UserReserved, &Data->Mask, sizeof(Data->Mask));
    Attributes = Data->Attributes;
    LxDeathSignal = Attributes.DeathSignal;
    for (i = 1; i <= 64; ++i)
        if (Attributes.Ignored & LX_BIT(i))
            LxActions[i].Handler = 1;
    Count = (Runtime->Length - LX_HEADER) / sizeof(LX_CHILD_RECORD);
    for (i = 0; i < Count; ++i)
    {
        LX_CHILD_RECORD *Record = &Data->Children[i];
        UNIX_CHILD *Child = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Child));
        if (!Child)
            return STATUS_NO_MEMORY;
        UnixTrackChild(&Children, Child, UlongToHandle(Record->Handle), Record->Id, Record->Clone);
        Child->Notified = Record->Notified;
    }
    return STATUS_SUCCESS;
}

static LONG_PTR
Clone(ULONG Flags, ULONG_PTR Stack, PULONG ParentTid, PULONG ChildTid)
{
    RTL_USER_PROCESS_INFORMATION Info;
    OBJECT_ATTRIBUTES Attributes;
    UNIX_CHILD *Child;
    HANDLE Event = NULL;
    ULONGLONG Mask = LxCurrentSignals()->Mask;
    PVOID Original = NtCurrentTeb()->SubProcessTag;
    NTSTATUS Status;

    if (Flags & ~(LX_CSIGNAL | LX_CLONE_VM | LX_CLONE_VFORK | LX_CLONE_PARENT_SETTID | LX_CLONE_CHILD_CLEARTID |
                  LX_CLONE_CHILD_SETTID))
        return -22;
    if ((Flags & LX_CLONE_VM) && !(Flags & LX_CLONE_VFORK))
        return -22;
    if ((Flags & LX_CSIGNAL) > 64)
        return -22;

    Child = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Child));
    if (!Child)
        return -12;
    if (Flags & LX_CLONE_VFORK)
    {
        InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
        Status = NtCreateEvent(&Event, EVENT_MODIFY_STATE | SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
        if (!NT_SUCCESS(Status))
        {
            RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
            return LxError(Status);
        }
    }
#ifdef _M_IA64
    LxStopSignalWorker();
#endif
    LxLockMemory();
    Status = LxLockFiles();
    if (NT_SUCCESS(Status))
        Status = RtlCloneUserProcess(RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES, NULL, NULL, NULL, &Info);
    LxUnlockMemory(Status == STATUS_PROCESS_CLONED);
    if (Status != STATUS_PROCESS_CLONED && NT_SUCCESS(Status))
        LxRegisterChild(HandleToUlong(Info.ClientId.UniqueProcess));
    if (Status != STATUS_PROCESS_CLONED)
    {
        LxUnlockFiles(NT_SUCCESS(Status) ? HandleToUlong(Info.ClientId.UniqueProcess) : 0);
#ifdef _M_IA64
        if (!NT_SUCCESS(LxCreateSignalWorker()))
            NtTerminateProcess(NtCurrentProcess(), STATUS_INSUFFICIENT_RESOURCES);
#endif
    }
    if (Status == STATUS_PROCESS_CLONED)
    {
        RtlInitializeSRWLock(&ProcessLock);
        RtlAcquireSRWLockExclusive(&ProcessLock);
        if (VforkEvent)
            NtClose(VforkEvent);
        VforkEvent = Event;
        RtlCopyMemory(NtCurrentTeb()->UserReserved, &Mask, sizeof(Mask));
        Parent = Pid;
        Pid = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
        UnixDiscardChildren(&Children);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
        LxAfterForkFiles();
        Status = LxStartSignals(TRUE);
        if (NT_SUCCESS(Status))
            Status = LxAfterForkThread(Original, Flags & LX_CLONE_CHILD_CLEARTID ? ChildTid : NULL);
        if (!NT_SUCCESS(Status))
            NtTerminateProcess(NtCurrentProcess(), Status);
        if (Flags & LX_CLONE_CHILD_SETTID)
            LxCopyOut(ChildTid, &Pid, sizeof(Pid));
        RtlCopyMemory(&NtCurrentTeb()->UserReserved[2], &Stack, sizeof(Stack));
        return 0;
    }
    if (!NT_SUCCESS(Status))
    {
        if (Event)
            NtClose(Event);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
        return LxError(Status);
    }
    NtClose(Info.ThreadHandle);
    UnixTrackChild(
        &Children, Child, Info.ProcessHandle, HandleToUlong(Info.ClientId.UniqueProcess),
        (Flags & LX_CSIGNAL) != LX_SIGCHLD);
    LxNotify();
    if (Flags & LX_CLONE_PARENT_SETTID)
        LxCopyOut(ParentTid, &Child->Id, sizeof(Child->Id));
    if (Event)
    {
        /* A successful exec resumes the caller before the new image exits. */
        HANDLE Handles[] = {Event, Child->Handle};
        Status = NtWaitForMultipleObjects(2, Handles, WaitAny, FALSE, NULL);
        NtClose(Event);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
    }
    return Child->Id;
}

static LONG
WaitStatus(NTSTATUS Status)
{
    if ((Status & ~255UL) == LX_SIGEXIT)
        return Status & 127;
    switch (Status)
    {
        case STATUS_ACCESS_VIOLATION:
        case STATUS_STACK_OVERFLOW:
            return 11;
        case STATUS_ILLEGAL_INSTRUCTION:
        case STATUS_PRIVILEGED_INSTRUCTION:
            return 4;
        case STATUS_BREAKPOINT:
        case STATUS_SINGLE_STEP:
            return 5;
        case STATUS_DATATYPE_MISALIGNMENT:
        case STATUS_IN_PAGE_ERROR:
            return 7;
        case STATUS_INTEGER_DIVIDE_BY_ZERO:
        case STATUS_INTEGER_OVERFLOW:
        case STATUS_FLOAT_DIVIDE_BY_ZERO:
            return 8;
        default:
            return NT_SUCCESS(Status) ? (Status & 255) << 8 : 9;
    }
}

BOOLEAN
LxCheckChildren(VOID)
{
    UNIX_CHILD *Child;
    BOOLEAN Pending;

    if (!RtlTryAcquireSRWLockExclusive(&ProcessLock))
        return TRUE;
    while (UnixWaitChild(&Children, -1, UNIX_WAIT_NONBLOCK | UNIX_WAIT_NOTIFY, &Child) == STATUS_SUCCESS)
    {
        if (ChildAction.Handler != 1)
            LxChildSignal(Child->Id, WaitStatus(UnixExitStatus(Child->Handle)));
        if (ChildAction.Handler == 1 || (ChildAction.Flags & LX_SA_NOCLDWAIT))
            ReleaseChild(Child);
        else
        {
            Child->Notified = TRUE;
            Child->Next = Children;
            Children = Child;
        }
    }
    Pending = Children != NULL;
    RtlReleaseSRWLockExclusive(&ProcessLock);
    return Pending;
}

static VOID
GetUsage(HANDLE Handle, LX_RUSAGE *Usage)
{
    KERNEL_USER_TIMES Times;
    VM_COUNTERS Memory;

    RtlZeroMemory(Usage, sizeof(*Usage));
    if (NT_SUCCESS(NtQueryInformationProcess(Handle, ProcessTimes, &Times, sizeof(Times), NULL)))
    {
        Usage->UserSeconds = Times.UserTime.QuadPart / 10000000;
        Usage->UserUsec = Times.UserTime.QuadPart % 10000000 / 10;
        Usage->SystemSeconds = Times.KernelTime.QuadPart / 10000000;
        Usage->SystemUsec = Times.KernelTime.QuadPart % 10000000 / 10;
    }
    if (NT_SUCCESS(NtQueryInformationProcess(Handle, ProcessVmCounters, &Memory, sizeof(Memory), NULL)))
    {
        Usage->MaxRss = Memory.PeakWorkingSetSize / 1024;
        Usage->Minor = Memory.PageFaultCount;
    }
}

static LONG_PTR
Wait(LONG Id, PVOID Output, ULONG Options, LX_RUSAGE *Usage, LONG IdType)
{
    UNIX_CHILD *Child;
    LX_RUSAGE Resources;
    NTSTATUS Status;
    LONG Result;
    BOOLEAN Discard;
    LONG Change = 0;
    ULONG Flags = 0, Group = 0;
    LX_SIGINFO Info = {0};
    BOOLEAN Extended = IdType != -1;

    if (Options & ~(LX_WNOHANG | LX_WUNTRACED | LX_WCONTINUED | LX_WNOTHREAD | LX_WALL | LX_WCLONE |
                    (Extended ? LX_WEXITED | LX_WNOWAIT : 0)))
        return -22;
    if (Extended)
    {
        if (!(Options & (LX_WEXITED | LX_WUNTRACED | LX_WCONTINUED)))
            return -22;
        if (IdType == 0) /* P_ALL */
            Id = -1;
        else if (IdType == 2 && Id >= 0) /* P_PGID */
        {
            Group = Id ? (ULONG)Id : LxGroup();
            Id = -1;
        }
        else if (IdType != 1 || Id <= 0)
            return IdType == 3 ? -9 : -22;
    }
    else
    {
        Options |= LX_WEXITED;
        if (!Id || Id < -1)
        {
            Group = Id ? 0u - (ULONG)Id : LxGroup();
            Id = -1;
        }
    }
    if (Options & LX_WNOHANG)
        Flags |= UNIX_WAIT_NONBLOCK;
    if (Options & LX_WCLONE)
        Flags |= UNIX_WAIT_CLONE;
    if (Options & LX_WALL)
        Flags |= UNIX_WAIT_ALL;

    for (;;)
    {
        Status = WaitChild(Id, Group, Flags, Options, &Child, &Change);
        if (Change)
            break;
        if (Status == STATUS_ALERTED)
            return -4;
        if (Status == STATUS_TIMEOUT)
            return Extended && Output ? LxCopyOut(Output, &Info, sizeof(Info)) : 0;
        if (Status == STATUS_NOT_FOUND)
            return -10;
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Discard = !Child->Clone && (ChildAction.Handler == 1 || (ChildAction.Flags & LX_SA_NOCLDWAIT));
        if (!Child->Clone && !Child->Notified && ChildAction.Handler != 1)
            LxChildSignal(Child->Id, WaitStatus(UnixExitStatus(Child->Handle)));
        if (!Discard)
            break;
        ReleaseChild(Child);
    }
    Id = Child->Id;
    Result = Change ? Change : WaitStatus(UnixExitStatus(Child->Handle));
    if (Extended)
    {
        Info.Signal = LX_SIGCHLD;
        Info.Sender.Pid = Id;
        Info.Sender.Uid = LxUserId;
        Info.Code = Change ? (Change == 0xffff ? 6 : 5) : (Result & 127 ? 2 : 1);
        Info.Sender.Status = Change == 0xffff ? 18 : Change || !(Result & 127) ? Result >> 8 : Result & 127;
        Id = Output ? LxCopyOut(Output, &Info, sizeof(Info)) : 0;
    }
    else if (Output && LxCopyOut(Output, &Result, sizeof(Result)))
        Id = -14;
    if (Usage)
    {
        GetUsage(Child->Handle, &Resources);
        if (LxCopyOut(Usage, &Resources, sizeof(Resources)))
            Id = -14;
    }
    if (!Change && (Options & LX_WNOWAIT))
    {
        Child->Notified = TRUE;
        Child->Next = Children;
        Children = Child;
    }
    else if (!Change)
        ReleaseChild(Child);
    return Id;
}

static LONG
CheckVector(char *const Vector[])
{
    PCHAR Text;
    SIZE_T Size;

    while (Vector)
    {
        if (LxCopyIn(&Text, Vector++, sizeof(Text)))
            return -14;
        if (!Text)
            break;
        for (;;)
        {
            Size = PAGE_SIZE - ((ULONG_PTR)Text & (PAGE_SIZE - 1));
            if (!LxAccessible(Text, Size, FALSE))
                return -14;
            if (memchr(Text, 0, Size))
                break;
            Text += Size;
        }
    }
    return 0;
}

static NTSTATUS
ExportChildren(HANDLE Process, PRTL_USER_PROCESS_PARAMETERS Params, LX_STARTUP *Data)
{
    PROCESS_BASIC_INFORMATION Basic;
    PRTL_USER_PROCESS_PARAMETERS Remote;
    UNIX_CHILD *Child;
    LX_CHILD_RECORD *Record = Data->Children;
    NTSTATUS Status;
    HANDLE Copy;

    for (Child = Children; Child; Child = Child->Next, ++Record)
    {
        Status = NtDuplicateObject(NtCurrentProcess(), Child->Handle, Process, &Copy, 0, 0, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            return Status;
        Record->Handle = HandleToUlong(Copy);
        Record->Id = Child->Id;
        Record->Clone = Child->Clone;
        Record->Notified = Child->Notified;
    }
    Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtReadVirtualMemory(Process, &Basic.PebBaseAddress->ProcessParameters, &Remote, sizeof(Remote), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    return NtWriteVirtualMemory(
        Process, (PUCHAR)Remote + (ULONG_PTR)Params->RuntimeData.Buffer + LX_HEADER, Data->Children,
        Params->RuntimeData.Length - LX_HEADER, NULL);
}

static NTSTATUS
CreateImage(PUNICODE_STRING Image, PWSTR Command, PWSTR Environment, BOOLEAN Linux, PRTL_USER_PROCESS_INFORMATION Info)
{
    UNICODE_STRING Line, Runtime;
    PRTL_USER_PROCESS_PARAMETERS Params;
    LX_STARTUP *Data;
    UNIX_CHILD *Child;
    SIZE_T Size = LX_HEADER;
    NTSTATUS Status;

    for (Child = Children; Child; Child = Child->Next)
        Size += sizeof(LX_CHILD_RECORD);
    if (Size > UNICODE_STRING_MAX_BYTES - sizeof(WCHAR) || !NT_SUCCESS(RtlInitUnicodeStringEx(&Line, Command)))
        return STATUS_INTEGER_OVERFLOW;
    Data = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (!Data)
        return STATUS_NO_MEMORY;
    Data->Version = LX_STARTUP_VERSION;
    Data->Pid = Pid;
    Data->Parent = Parent;
    Data->Group = LxGroup();
    Data->Mask = LxCurrentSignals()->Mask;
    Data->Attributes = Attributes;
    Data->Attributes.DeathSignal = LxDeathSignal;
    Data->Attributes.NoNewPrivileges = LxCurrentSignals()->NoNewPrivileges;
    Data->Attributes.Ignored = 0;
    for (ULONG i = 1; i <= 64; ++i)
        if (LxActions[i].Handler == 1)
            Data->Attributes.Ignored |= LX_BIT(i);
    Runtime.Buffer = (PWSTR)Data;
    Runtime.Length = (USHORT)Size;
    Runtime.MaximumLength = Runtime.Length + sizeof(WCHAR);
    Status = RtlCreateProcessParameters(&Params, Image, NULL, NULL, &Line, Environment, NULL, NULL, NULL, Linux ? &Runtime : NULL);
    if (NT_SUCCESS(Status))
    {
        LX_FILE *Files[3] = {NULL};
        Params->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
        if (Linux)
            Params->Flags |= RTL_USER_PROCESS_PARAMETERS_LINUX;
        else
        {
            for (ULONG i = 0; i < 3; ++i)
            {
                Files[i] = LxLookup(i);
                if (Files[i] && Files[i]->Type != LxRegular && Files[i]->Type != LxPipe &&
                    Files[i]->Type != LxTerminal)
                {
                    LxRelease(Files[i]);
                    Files[i] = NULL;
                }
            }
            Params->StandardInput = Files[0] ? Files[0]->Handle : NULL;
            Params->StandardOutput = Files[1] ? Files[1]->Handle : NULL;
            Params->StandardError = Files[2] ? Files[2]->Handle : NULL;
            Params->WindowFlags |= STARTF_USESTDHANDLES;
        }
        Info->Size = sizeof(*Info);
        Status = RtlCreateUserProcess(Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, Info);
        for (ULONG i = 0; i < 3; ++i)
            LxRelease(Files[i]);
        if (NT_SUCCESS(Status))
        {
            if (Linux && Children)
                Status = ExportChildren(Info->ProcessHandle, Params, Data);
            if (Linux && NT_SUCCESS(Status))
                Status = LxExportFiles(Info);
            if (NT_SUCCESS(Status))
                Status = SmResumeUserProcess(Info);
            else
            {
                NtTerminateProcess(Info->ProcessHandle, Status);
                NtClose(Info->ThreadHandle);
            }
            if (!NT_SUCCESS(Status))
                NtClose(Info->ProcessHandle);
        }
        RtlDestroyProcessParameters(Params);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Data);
    return Status;
}

static LONG_PTR
Exec(LONG Dir, PCSTR Path, char *const Args[], char *const Env[], ULONG Flags, ULONG Depth);

static LONG_PTR
Script(PCHAR Line, PCSTR Path, char *const Args[], char *const Env[], ULONG Depth)
{
    PCHAR End, Interpreter, Option;
    PCHAR *Vector;
    ULONG Count = 0, Index = 0;
    LONG_PTR Result;

    if (Depth >= 5)
        return -40;
    End = strchr(Line, '\n');
    if (!End)
        End = Line + strlen(Line);
    while (End > Line && (End[-1] == ' ' || End[-1] == '\t'))
        --End;
    *End = 0;
    Interpreter = Line + strspn(Line, " \t");
    if (!*Interpreter)
        return -8;
    Option = Interpreter + strcspn(Interpreter, " \t");
    if (*Option)
    {
        *Option++ = 0;
        Option += strspn(Option, " \t");
    }
    while (Args && Args[Count])
        ++Count;
    Vector = RtlAllocateHeap(RtlGetProcessHeap(), 0, (Count + 4) * sizeof(PCHAR));
    if (!Vector)
        return -12;
    Vector[Index++] = Interpreter;
    if (*Option)
        Vector[Index++] = Option;
    Vector[Index++] = (PCHAR)Path;
    for (ULONG i = 1; i < Count; ++i)
        Vector[Index++] = Args[i];
    Vector[Index] = NULL;
    Result = Exec(LX_AT_FDCWD, Interpreter, Vector, Env, 0, Depth + 1);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Vector);
    return Result;
}

/* Native-architecture System V and GNU/Linux ELF images stay in the Linux
 * subsystem; PE and foreign-architecture images launch via their own loader. */
static BOOLEAN
LinuxImage(PCHAR Header, ULONG Size)
{
    USHORT Machine;
    if (Size < 20 || memcmp(Header, "\177ELF", 4))
        return FALSE;
    Machine = (UCHAR)Header[18] | ((USHORT)(UCHAR)Header[19] << 8);
    if (Machine != LX_NR(3, 62, 183, 50))
        return FALSE;
    return Header[7] == 0 || Header[7] == 3;
}

static LONG_PTR
Exec(LONG Dir, PCSTR Path, char *const Args[], char *const Env[], ULONG Flags, ULONG Depth)
{
    RTL_USER_PROCESS_INFORMATION Info;
    UNICODE_STRING Image;
    PWSTR Command = NULL, Environment = NULL;
    UNIX_CHILD *Child;
    NTSTATUS Status;
    LONG_PTR Result;
    char *Empty[] = {"", NULL};
    CHAR Header[4097], ScriptPath[4096];
    BOOLEAN Linux;
    OBJECT_ATTRIBUTES Object;
    IO_STATUS_BLOCK Io;
    HANDLE File;

    if (Flags & ~(LX_AT_EMPTY_PATH | LX_AT_NOFOLLOW))
        return -22;

    if (CheckVector(Args) || CheckVector(Env))
        return -14;
    Result = LxExecPath(Dir, Path, Flags, ScriptPath, sizeof(ScriptPath));
    if (Result)
        return Result;
    Result = LxResolvePath(LX_AT_FDCWD, ScriptPath, &Image);
    if (Result)
        return Result;
    InitializeObjectAttributes(&Object, &Image, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&File, FILE_READ_DATA | SYNCHRONIZE, &Object, &Io,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(Status))
    {
        Status = NtReadFile(File, NULL, NULL, NULL, &Io, Header, sizeof(Header) - 1, NULL, NULL);
        NtClose(File);
    }
    if (!NT_SUCCESS(Status))
    {
        RtlFreeUnicodeString(&Image);
        return Status == STATUS_END_OF_FILE ? -8 : Status == STATUS_FILE_IS_A_DIRECTORY ? -13 : LxError(Status);
    }
    Header[Io.Information] = 0;
    if (Io.Information >= 2 && Header[0] == '#' && Header[1] == '!')
    {
        RtlFreeUnicodeString(&Image);
        Header[256] = 0;
        return Script(Header + 2, ScriptPath, Args, Env, Depth);
    }
    Linux = LinuxImage(Header, Io.Information);
    Status = UnixBuildVector(Args && Args[0] ? Args : Empty, TRUE, &Command);
    if (NT_SUCCESS(Status))
        Status = UnixBuildVector(Env, FALSE, &Environment);
    if (NT_SUCCESS(Status))
        Status = CreateImage(&Image, Command, Environment, Linux, &Info);
    RtlFreeUnicodeString(&Image);
    if (Command)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Command);
    if (Environment)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Environment);
    if (!NT_SUCCESS(Status))
    {
        switch (Status)
        {
            case STATUS_INVALID_IMAGE_FORMAT:
            case STATUS_INVALID_IMAGE_NOT_MZ:
            case STATUS_INVALID_IMAGE_PROTECT:
                return -8;
            case STATUS_FILE_IS_A_DIRECTORY:
                return -13;
            case STATUS_INTEGER_OVERFLOW:
                return -7;
            case STATUS_ILLEGAL_CHARACTER:
                return -84;
            default:
                return LxError(Status);
        }
    }

    LxCloseFiles();
    for (Child = Children; Child; Child = Child->Next)
        NtClose(Child->Handle);
    if (VforkEvent)
    {
        NtSetEvent(VforkEvent, NULL);
        NtClose(VforkEvent);
    }
    UnixRelayExit(Info.ProcessHandle);
}

static LONG_PTR
ProcessCall(
    ULONG Number,
    ULONG_PTR A,
    ULONG_PTR B,
    ULONG_PTR C,
    ULONG_PTR D,
    ULONG_PTR E,
    ULONG_PTR F,
    ULONG_PTR *Frame)
{
    switch (Number)
    {
        case LX_NR(340, 302, 261, 1325):
            return Limit(A, B, (PVOID)C, (PVOID)D, TRUE);
#ifdef _M_IX86
        case 191:
#endif
        case LX_NR(76, 97, 163, 1085):
            return Limit(0, A, NULL, (PVOID)B, FALSE);
        case LX_NR(75, 160, 164, 1084):
            return Limit(0, A, (PVOID)B, NULL, FALSE);
        case LX_NR(172, 157, 167, 1170):
            if ((A == 38 || A == 39) && (C || D || E || (A == 39 && B)))
                return -22;
            return Control(A, B);
        case LX_NR(435, 435, 435, 1459):
        {
            struct
            {
                ULONGLONG Flags, PidFd, ChildTid, ParentTid, Signal, Stack, Size, Tls, SetTid, Count, Cgroup;
            } CloneArgs = {0};
            if (B < 64)
                return -22;
            if (LxCopyIn(&CloneArgs, (PVOID)A, min(B, sizeof(CloneArgs))))
                return -14;
            if (CloneArgs.Count || CloneArgs.Flags > MAXULONG || CloneArgs.Signal > 64 ||
                (CloneArgs.Flags & 255) || CloneArgs.Stack > MAXULONG_PTR ||
                CloneArgs.Size > MAXULONG_PTR - CloneArgs.Stack || !!CloneArgs.Stack != !!CloneArgs.Size)
                return -22;
            A = CloneArgs.Flags | CloneArgs.Signal;
            B = CloneArgs.Stack + CloneArgs.Size;
            C = CloneArgs.ParentTid;
            D = CloneArgs.ChildTid;
            E = CloneArgs.Tls;
#ifdef _M_IA64
            if (CloneArgs.Size < STACK_SCRATCH_AREA && CloneArgs.Stack)
                return -22;
            Frame[2] = CloneArgs.Stack;
            if (B)
                B -= STACK_SCRATCH_AREA;
#endif
            if (A & LX_CLONE_THREAD)
                return LxCloneThread(A, B, (PULONG)C, (PULONG)D, E, Frame);
            return Clone(A, B, (PULONG)C, (PULONG)D);
        }
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(2, 57):
            return Clone(LX_SIGCHLD, 0, NULL, NULL);
        case LX_X86_NR(190, 58):
            return Clone(LX_CLONE_VFORK | LX_CLONE_VM | LX_SIGCHLD, 0, NULL, NULL);
#endif
        case LX_NR(120, 56, 220, 1128):
#ifdef _M_ARM64
        {
            ULONG_PTR Tls = D;
            LONG_PTR Result;

            if (A & LX_CLONE_THREAD)
                return LxCloneThread(A, B, (PULONG)C, (PULONG)E, D, Frame);
            if (!(A & LX_CLONE_SETTLS))
                __asm__ volatile("mrs %0, tpidr_el0" : "=r"(Tls));
            Result = Clone((ULONG)A & ~LX_CLONE_SETTLS, B, (PULONG)C, (PULONG)E);
            if (!Result)
                __asm__ volatile("msr tpidr_el0, %0" : : "r"(Tls));
            return Result;
        }
#elif defined(_M_IA64)
        case 1213: /* clone2 */
        {
            PCONTEXT Context = (PCONTEXT)Frame[8];
            ULONG_PTR Stack = B;
            LONG_PTR Result;

            if (B)
            {
                ULONG_PTR End = (ULONG_PTR)LxIa64Register(B, Context->StIFS & 0x7f);
                if ((B & 15) || End < B)
                    return -22;
                if (Number == 1213)
                {
                    if (C < End - B + STACK_SCRATCH_AREA || C > MAXULONG_PTR - B)
                        return -22;
                    Stack = B + C - STACK_SCRATCH_AREA;
                    if (!LxAccessible((PVOID)B, C, TRUE))
                        return -14;
                }
                if (!LxAccessible((PVOID)B, End - B, TRUE))
                    return -14;
            }
            if (Number == 1213)
            {
                C = D;
                D = E;
                E = F;
            }
            if (A & LX_CLONE_THREAD)
                return LxCloneThread(A, Stack, (PULONG)C, (PULONG)D, E, Frame);
            Result = Clone((ULONG)A & ~LX_CLONE_SETTLS, Stack, (PULONG)C, (PULONG)D);
            if (!Result && (A & LX_CLONE_SETTLS))
            {
                Context->IntTeb = E;
                Context->IntNats &= ~(1ULL << 13);
            }
            return Result;
        }
#elif defined(_M_AMD64)
            if (A & LX_CLONE_THREAD)
                return LxCloneThread(A, B, (PULONG)C, (PULONG)D, E, Frame);
            return Clone((ULONG)A, B, (PULONG)C, (PULONG)D);
#else
            if (A & LX_CLONE_THREAD)
                return LxCloneThread(A, B, (PULONG)C, (PULONG)E, D, Frame);
            return Clone((ULONG)A, B, (PULONG)C, (PULONG)E);
#endif
#ifdef _M_IX86
        case 7:
            return Wait(A, (PLONG)B, C, NULL, -1);
#endif
        case LX_NR(11, 59, 221, 1033):
            return Exec(LX_AT_FDCWD, (PCSTR)A, (char **)B, (char **)C, 0, 0);
        case LX_NR(358, 322, 281, 1342):
            return Exec(A, (PCSTR)B, (char **)C, (char **)D, E, 0);
        case LX_NR(114, 61, 260, 1126):
            return Wait((LONG)A, (PLONG)B, (ULONG)C, (LX_RUSAGE *)D, -1);
        case LX_NR(284, 247, 95, 1270): /* waitid */
            if ((LONG)A < 0)
                return -22;
            return Wait((LONG)B, (PVOID)C, (ULONG)D, (LX_RUSAGE *)E, (LONG)A);
        case LX_NR(64, 110, 173, 1042):
            return Parent;
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(65, 111):
            return LxGroup();
#endif
        case LX_NR(132, 121, 155, 1079):
        case LX_NR(147, 124, 156, 1082):
        case LX_NR(66, 112, 157, 1081):
        case LX_NR(57, 109, 154, 1080):
            return LxJobControl(Number, A, B);
        default:
            return -38;
    }
}

LONG_PTR
LxProcessSystemCall(ULONG Number, ULONG_PTR A, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E, ULONG_PTR F,
                    PULONG_PTR Frame)
{
    LONG_PTR Result;

    RtlAcquireSRWLockExclusive(&ProcessLock);
    Result = ProcessCall(Number, A, B, C, D, E, F, Frame);
    RtlReleaseSRWLockExclusive(&ProcessLock);
    return Result;
}
