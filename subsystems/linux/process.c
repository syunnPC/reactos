/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux process creation, image replacement and child accounting
 */

#define _NTSYSTEM_
#include <string.h>
#include "lx.h"
#include "fileabi.h"
#include <ndk/lpcfuncs.h>
#include <reactos/subsys/sm/smmsg.h>
#include "../unix/process.h"

#define LX_SIGCHLD             17
#define LX_CHILD_MASK (1ULL << (LX_SIGCHLD - 1))
#define LX_UNBLOCKABLE ((1ULL << (9 - 1)) | (1ULL << (19 - 1)))
#define LX_SA_NOCLDWAIT 0x00000002
#define LX_SA_SIGINFO   0x00000004
#define LX_SA_NODEFER   0x40000000
#define LX_SA_RESETHAND 0x80000000

#define LX_CSIGNAL             0x000000ff
#define LX_CLONE_VFORK         0x00004000

#define LX_WNOHANG    1
#define LX_WUNTRACED  2
#define LX_WCONTINUED 8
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
    ULONG IgnoreChild;
    LX_CHILD_RECORD Children[ANYSIZE_ARRAY];
} LX_STARTUP;

#define LX_HEADER FIELD_OFFSET(LX_STARTUP, Children)

typedef struct
{
    LONG_PTR UserSeconds, UserUsec, SystemSeconds, SystemUsec;
    LONG_PTR MaxRss, Shared, Data, Stack, Minor, Major, Swaps;
    LONG_PTR InBlock, OutBlock, Sent, Received, Signals, Voluntary, Involuntary;
} LX_RUSAGE;

#include <pshpack4.h>
typedef struct
{
    ULONG_PTR Handler, Flags;
#ifndef _M_IA64
    ULONG_PTR Restorer;
#endif
    ULONGLONG Mask;
} LX_ACTION;
#include <poppack.h>

static ULONG Pid, Parent, Group;
static RTL_SRWLOCK ProcessLock;
static UNIX_CHILD *Children;
static HANDLE VforkEvent;
static LX_ACTION ChildAction;

extern VOID __cdecl
LxCallHandler(ULONG_PTR Handler, ULONG Signal, ULONG_PTR Register);

/* UserReserved[0..1] holds the blocked signal set, [2..3] the clone return stack. */
static ULONGLONG
GetMask(VOID)
{
    ULONGLONG Mask;
    RtlCopyMemory(&Mask, NtCurrentTeb()->UserReserved, sizeof(Mask));
    return Mask;
}

static VOID
SetMask(ULONGLONG Mask)
{
    Mask &= ~LX_UNBLOCKABLE;
    RtlCopyMemory(NtCurrentTeb()->UserReserved, &Mask, sizeof(Mask));
}

LONG
LxSignalMask(ULONG How, PVOID Set, PVOID Previous, SIZE_T Size)
{
    ULONGLONG Old = GetMask(), Mask;

    if (Size != sizeof(Mask))
        return -22;
    if (Set)
    {
        if (LxCopyIn(&Mask, Set, Size))
            return -14;
        switch (How)
        {
            case 0:
                Mask |= Old;
                break;
            case 1:
                Mask = Old & ~Mask;
                break;
            case 2:
                break;
            default:
                return -22;
        }
        SetMask(Mask);
    }
    return Previous ? LxCopyOut(Previous, &Old, Size) : 0;
}

static LONG
SignalAction(ULONG Signal, LX_ACTION *Set, LX_ACTION *Previous, SIZE_T Size)
{
    LX_ACTION Old = ChildAction, Action;

    if (Size != sizeof(Old.Mask) || !Signal || Signal > 64 || Signal == 9 || Signal == 19)
        return -22;
    if (Signal != LX_SIGCHLD)
        return -38;
    if (Set)
    {
        if (LxCopyIn(&Action, Set, sizeof(Action)))
            return -14;
        if (Action.Flags & LX_SA_SIGINFO)
            return -95;
        Action.Mask &= ~LX_UNBLOCKABLE;
        ChildAction = Action;
    }
    return Previous ? LxCopyOut(Previous, &Old, sizeof(Old)) : 0;
}

static VOID
DeliverChildSignal(ULONGLONG Mask, PULONG_PTR Frame)
{
    LX_ACTION Action = ChildAction;
    ULONGLONG Old = GetMask();

    if (Action.Flags & LX_SA_RESETHAND)
        RtlZeroMemory(&ChildAction, sizeof(ChildAction));
    if (!(Action.Flags & LX_SA_NODEFER))
        Mask |= LX_CHILD_MASK;
    SetMask(Mask | Action.Mask);
    RtlReleaseSRWLockExclusive(&ProcessLock);
    LxCallHandler(Action.Handler, LX_SIGCHLD, Frame[7]);
    RtlAcquireSRWLockExclusive(&ProcessLock);
    SetMask(Old);
}

static VOID
ReleaseChild(UNIX_CHILD *Child)
{
    NtClose(Child->Handle);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
}

/* No child record may be retained across a blocking wait. A competing
 * waiter can reap it or exec can replace the table while we sleep. */
static NTSTATUS
WaitChild(LONG Id, ULONG Flags, UNIX_CHILD **Result)
{
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    UNIX_CHILD *Child;
    ULONG Count;
    LARGE_INTEGER Delay;
    NTSTATUS Status;

    for (;;)
    {
        Status = UnixWaitChild(&Children, Id, Flags | UNIX_WAIT_NONBLOCK, Result);
        if (Status != STATUS_TIMEOUT || (Flags & UNIX_WAIT_NONBLOCK))
            return Status;
        Count = 0;
        for (Child = Children; Child && Count < RTL_NUMBER_OF(Handles); Child = Child->Next)
        {
            if ((Id != -1 && Id != Child->Id) || ((Flags & UNIX_WAIT_NOTIFY) && Child->Notified) ||
                (!(Flags & UNIX_WAIT_ALL) && !!(Flags & UNIX_WAIT_CLONE) != Child->Clone))
                continue;
            Status = NtDuplicateObject(NtCurrentProcess(), Child->Handle, NtCurrentProcess(),
                                       &Handles[Count], SYNCHRONIZE, 0, 0);
            if (!NT_SUCCESS(Status))
                break;
            Count++;
        }
        RtlReleaseSRWLockExclusive(&ProcessLock);
        Delay.QuadPart = -1000000;
        if (NT_SUCCESS(Status) && Count)
            Status = NtWaitForMultipleObjects(Count, Handles, WaitAny, FALSE, &Delay);
        while (Count)
            NtClose(Handles[--Count]);
        RtlAcquireSRWLockExclusive(&ProcessLock);
        if (!NT_SUCCESS(Status))
            return Status;
    }
}

static LONG
Suspend(PVOID Set, SIZE_T Size, PULONG_PTR Frame)
{
    ULONGLONG Mask;
    UNIX_CHILD *Child;
    NTSTATUS Status;

    if (Size != sizeof(Mask))
        return -22;
    if (LxCopyIn(&Mask, Set, Size))
        return -14;
    if ((Mask & LX_CHILD_MASK) || ChildAction.Handler <= 1)
        return -95;

    /* SIGCHLD interrupts sigsuspend without consuming the wait status. */
    Status = WaitChild(-1, UNIX_WAIT_NOTIFY, &Child);
    if (!NT_SUCCESS(Status))
        return Status == STATUS_NOT_FOUND ? -10 : LxError(Status);
    if (ChildAction.Flags & LX_SA_NOCLDWAIT)
        ReleaseChild(Child);
    else
    {
        Child->Notified = TRUE;
        Child->Next = Children;
        Children = Child;
    }
    DeliverChildSignal(Mask, Frame);
    return -4;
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
        Group = Pid = (ULONG)Basic.UniqueProcessId;
        Parent = (ULONG)Basic.InheritedFromUniqueProcessId;
        return STATUS_SUCCESS;
    }

    if ((Runtime->Length - LX_HEADER) % sizeof(LX_CHILD_RECORD))
        return STATUS_INVALID_PARAMETER;
    Pid = Data->Pid;
    Parent = Data->Parent;
    Group = Data->Group;
    SetMask(Data->Mask);
    ChildAction.Handler = Data->IgnoreChild;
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
    ULONGLONG Mask = GetMask();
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
    LxLockMemory();
    LxLockFiles();
    Status = RtlCloneUserProcess(RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES, NULL, NULL, NULL, &Info);
    LxUnlockMemory(Status == STATUS_PROCESS_CLONED);
    if (Status != STATUS_PROCESS_CLONED)
        LxUnlockFiles(NT_SUCCESS(Status) ? HandleToUlong(Info.ClientId.UniqueProcess) : 0);
    if (Status == STATUS_PROCESS_CLONED)
    {
        RtlInitializeSRWLock(&ProcessLock);
        RtlAcquireSRWLockExclusive(&ProcessLock);
        if (VforkEvent)
            NtClose(VforkEvent);
        VforkEvent = Event;
        SetMask(Mask);
        Parent = Pid;
        Pid = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
        UnixDiscardChildren(&Children);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
        LxAfterForkFiles();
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
Wait(LONG Id, PLONG Code, ULONG Options, LX_RUSAGE *Usage, PULONG_PTR Frame)
{
    UNIX_CHILD *Child;
    LX_RUSAGE Resources;
    NTSTATUS Status;
    LONG Result;
    BOOLEAN Discard;
    ULONG Flags = 0;

    if (Options & ~(LX_WNOHANG | LX_WUNTRACED | LX_WCONTINUED | LX_WNOTHREAD | LX_WALL | LX_WCLONE))
        return -22;
    if (!Id || Id == -(LONG)Group)
        Id = -1;
    if (Options & LX_WNOHANG)
        Flags |= UNIX_WAIT_NONBLOCK;
    if (Options & LX_WCLONE)
        Flags |= UNIX_WAIT_CLONE;
    if (Options & LX_WALL)
        Flags |= UNIX_WAIT_ALL;

    for (;;)
    {
        Status = WaitChild(Id, Flags, &Child);
        if (Status == STATUS_TIMEOUT)
            return 0;
        if (Status == STATUS_NOT_FOUND)
            return -10;
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Discard = !Child->Clone && (ChildAction.Handler == 1 || (ChildAction.Flags & LX_SA_NOCLDWAIT));
        if (!Child->Clone && !Child->Notified && ChildAction.Handler > 1 && !(GetMask() & LX_CHILD_MASK))
            DeliverChildSignal(GetMask(), Frame);
        if (!Discard)
            break;
        ReleaseChild(Child);
    }
    Id = Child->Id;
    Result = WaitStatus(UnixExitStatus(Child->Handle));
    if (Code && LxCopyOut(Code, &Result, sizeof(Result)))
        Id = -14;
    if (Usage)
    {
        GetUsage(Child->Handle, &Resources);
        if (LxCopyOut(Usage, &Resources, sizeof(Resources)))
            Id = -14;
    }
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
CreateImage(PUNICODE_STRING Image, PWSTR Command, PWSTR Environment, PRTL_USER_PROCESS_INFORMATION Info)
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
    Data->Group = Group;
    Data->Mask = GetMask();
    Data->IgnoreChild = ChildAction.Handler == 1;
    Runtime.Buffer = (PWSTR)Data;
    Runtime.Length = (USHORT)Size;
    Runtime.MaximumLength = Runtime.Length + sizeof(WCHAR);
    Status = RtlCreateProcessParameters(&Params, Image, NULL, NULL, &Line, Environment, NULL, NULL, NULL, &Runtime);
    if (NT_SUCCESS(Status))
    {
        Params->Flags |= RTL_USER_PROCESS_PARAMETERS_NX | RTL_USER_PROCESS_PARAMETERS_LINUX;
        Info->Size = sizeof(*Info);
        Status = RtlCreateUserProcess(Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, Info);
        if (NT_SUCCESS(Status))
        {
            if (Info->ImageInformation.SubSystemType != IMAGE_SUBSYSTEM_ELF)
                Status = STATUS_INVALID_IMAGE_FORMAT;
            if (NT_SUCCESS(Status) && Children)
                Status = ExportChildren(Info->ProcessHandle, Params, Data);
            if (NT_SUCCESS(Status))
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
Exec(PCSTR Path, char *const Args[], char *const Env[])
{
    RTL_USER_PROCESS_INFORMATION Info;
    UNICODE_STRING Image;
    PWSTR Command = NULL, Environment = NULL;
    UNIX_CHILD *Child;
    NTSTATUS Status;
    LONG_PTR Result;
    char *Empty[] = {"", NULL};

    if (CheckVector(Args) || CheckVector(Env))
        return -14;
    Result = LxResolvePath(LX_AT_FDCWD, Path, &Image);
    if (Result)
        return Result;
    Status = UnixBuildVector(Args && Args[0] ? Args : Empty, TRUE, &Command);
    if (NT_SUCCESS(Status))
        Status = UnixBuildVector(Env, FALSE, &Environment);
    if (NT_SUCCESS(Status))
        Status = CreateImage(&Image, Command, Environment, &Info);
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
        case LX_NR(174, 13, 134, 1177):
            return SignalAction((ULONG)A, (LX_ACTION *)B, (LX_ACTION *)C, D);
        case LX_NR(175, 14, 135, 1179):
            return LxSignalMask((ULONG)A, (PVOID)B, (PVOID)C, D);
        case LX_NR(179, 130, 133, 1182):
            return Suspend((PVOID)A, B, Frame);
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
            return Wait(A, (PLONG)B, C, NULL, Frame);
#endif
        case LX_NR(11, 59, 221, 1033):
            return Exec((PCSTR)A, (char **)B, (char **)C);
        case LX_NR(114, 61, 260, 1126):
            return Wait((LONG)A, (PLONG)B, (ULONG)C, (LX_RUSAGE *)D, Frame);
        case LX_NR(64, 110, 173, 1042):
            return Parent;
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(65, 111):
            return Group;
#endif
        case LX_NR(132, 121, 155, 1079):
            return !A || A == Pid ? (LONG_PTR)Group : -3;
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
