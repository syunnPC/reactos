/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Process identity, child ownership, fork and image startup
 */

#include "psx.h"
#include <reactos/elf/reactos.h>
#include "../unix/process.h"

pid_t PsxPid, PsxParent;
static UNIX_CHILD *PsxChildren;

/* A process parameter block may cross a 32/64 bit boundary. */
typedef struct _PSX_RECORD
{
    ULONG Handle;
    int Number;
    int Flags;
    ULONG Description;
} PSX_RECORD;

typedef struct _PSX_STARTUP
{
    ULONG Version;
    pid_t Pid, Parent;
    ULONG Files, Children;
    mode_t Mask;
    sigset_t Blocked, Ignored;
    PSX_RECORD Records[ANYSIZE_ARRAY];
} PSX_STARTUP;

#define PSX_VERSION 0x50535802
#define PSX_HEADER FIELD_OFFSET(PSX_STARTUP, Records)

static ULONG
Identity(BOOLEAN Group, BOOLEAN Effective)
{
    union
    {
        TOKEN_USER User;
        TOKEN_PRIMARY_GROUP Group;
        BYTE Data[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    } Info;
    HANDLE Token;
    NTSTATUS Status = STATUS_NO_TOKEN;
    ULONG Size, Id;

    if (Effective)
        Status = NtOpenThreadToken(NtCurrentThread(), TOKEN_QUERY, TRUE, &Token);
    if (Status == STATUS_NO_TOKEN)
        Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return RTL_UNIX_UNMAPPED_ID;
    Status = NtQueryInformationToken(Token, Group ? TokenPrimaryGroup : TokenUser, &Info, sizeof(Info), &Size);
    NtClose(Token);
    if (NT_SUCCESS(Status))
        Status = RtlQueryUnixId(NULL, Group ? Info.Group.PrimaryGroup : Info.User.User.Sid, Group, &Id);
    return NT_SUCCESS(Status) ? Id : RTL_UNIX_UNMAPPED_ID;
}

uid_t
getuid(void)
{
    return Identity(FALSE, FALSE);
}

uid_t
geteuid(void)
{
    return Identity(FALSE, TRUE);
}

gid_t
getgid(void)
{
    return Identity(TRUE, FALSE);
}

gid_t
getegid(void)
{
    return Identity(TRUE, TRUE);
}

pid_t
getpid(void)
{
    return PsxPid;
}

pid_t
getppid(void)
{
    return PsxParent;
}

int
PsxInitializeProcess(PRTL_USER_PROCESS_PARAMETERS Parameters)
{
    PROCESS_BASIC_INFORMATION Basic;
    HANDLE Standard[] = {Parameters->StandardInput, Parameters->StandardOutput, Parameters->StandardError};
    PSX_STARTUP *Data = (PSX_STARTUP *)Parameters->RuntimeData.Buffer;
    ULONG i, Length = Parameters->RuntimeData.Length;
    PSX_RECORD *Record;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    PsxPid = (pid_t)Basic.UniqueProcessId;
    PsxParent = (pid_t)Basic.InheritedFromUniqueProcessId;
    if (Length < PSX_HEADER || Data->Version != PSX_VERSION)
    {
        for (i = 0; i < ARRAYSIZE(Standard); ++i)
        {
            if (Standard[i] && Standard[i] != INVALID_HANDLE_VALUE &&
                PsxInstall(i, Standard[i], i ? O_WRONLY : O_RDONLY) < 0)
                return -1;
        }
        return 0;
    }
    Length = (Length - PSX_HEADER) / sizeof(*Record);
    if (Data->Files > Length || Data->Children != Length - Data->Files)
        return PsxFail(EINVAL);
    if (Data->Pid)
        PsxPid = Data->Pid;
    PsxParent = Data->Parent;
    umask(Data->Mask);
    pthread_self()->Mask = Data->Blocked;
    for (i = 1; i < NSIG; ++i)
        if (Data->Ignored & (1U << i))
            signal(i, SIG_IGN);
    Record = Data->Records;
    for (i = 0; i < Data->Files; ++i, ++Record)
    {
        if (Record->Number < 0 || PsxInstall(Record->Number, UlongToHandle(Record->Handle), Record->Flags) < 0)
            return -1;
        PsxRestoreDescription(Record->Number, Record->Description);
    }
    for (i = 0; i < Data->Children; ++i, ++Record)
    {
        UNIX_CHILD *Child = malloc(sizeof(*Child));
        if (!Child)
            return -1;
        UnixTrackChild(&PsxChildren, Child, UlongToHandle(Record->Handle), Record->Number, FALSE);
        Child->Notified = Record->Flags;
    }
    return 0;
}

pid_t
fork(void)
{
    UNIX_CHILD *Child = malloc(sizeof(*Child));
    RTL_USER_PROCESS_INFORMATION Info;
    NTSTATUS Status;
    pthread_t Self = pthread_self();
    pid_t Id;

    if (!Child)
        return -1;
    PsxEnter();
    Status = RtlCloneUserProcess(RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES, NULL, NULL, NULL, &Info);
    if (Status == STATUS_PROCESS_CLONED)
    {
        PsxAfterFork(Self);
        PsxParent = PsxPid;
        PsxPid = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
        UnixDiscardChildren(&PsxChildren);
        free(Child);
        return 0;
    }
    if (!NT_SUCCESS(Status))
    {
        PsxLeave();
        free(Child);
        return PsxError(Status);
    }
    NtClose(Info.ThreadHandle);
    UnixTrackChild(&PsxChildren, Child, Info.ProcessHandle, HandleToUlong(Info.ClientId.UniqueProcess), FALSE);
    Id = Child->Id;
    PsxWatchChildren();
    PsxLeave();
    return Id;
}

BOOLEAN
PsxCheckChildren(void)
{
    UNIX_CHILD *Child;
    BOOLEAN Watching = FALSE;
    LARGE_INTEGER Zero = {0};

    for (Child = PsxChildren; Child; Child = Child->Next)
    {
        if (!Child->Notified && NtWaitForSingleObject(Child->Handle, FALSE, &Zero) == STATUS_SUCCESS)
        {
            Child->Notified = TRUE;
            PsxPostSignal(SIGCHLD);
        }
        if (!Child->Notified)
            Watching = TRUE;
    }
    return Watching;
}

int
PsxKillChild(pid_t Id, int Number)
{
    UNIX_CHILD *Child;
    NTSTATUS Status = STATUS_NOT_FOUND;

    PsxEnter();
    for (Child = PsxChildren; Child; Child = Child->Next)
    {
        if (Id != Child->Id)
            continue;
        if (!Number)
            Status = STATUS_SUCCESS;
        else if (Number == SIGKILL || Number == SIGTERM)
            Status = NtTerminateProcess(Child->Handle, PSX_SIGNAL_STATUS(Number));
        else if (Number == SIGCONT)
            Status = NtResumeProcess(Child->Handle);
        else if (Number == SIGSTOP)
            Status = NtSuspendProcess(Child->Handle);
        else
            Status = STATUS_NOT_SUPPORTED;
        break;
    }
    PsxLeave();
    if (Status == STATUS_NOT_FOUND)
        return PsxFail(ESRCH);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

pid_t
waitpid(pid_t Id, int *Code, int Options)
{
    UNIX_CHILD *Child;
    NTSTATUS Status;

    if (Options & ~WNOHANG)
        return PsxFail(EINVAL);
    if (Id == 0 || Id < -1)
        return PsxFail(ENOTSUP);
    for (;;)
    {
        int Signal;
        PsxEnter();
        Status = UnixWaitChild(&PsxChildren, Id, UNIX_WAIT_NONBLOCK, &Child);
        if (Status == STATUS_SUCCESS && !Child->Notified)
            PsxPostSignal(SIGCHLD);
        PsxLeave();
        if (Status != STATUS_TIMEOUT || (Options & WNOHANG))
            break;
        Signal = PsxPause(100000);
        if (Signal && Signal != SIGCHLD && !pthread_self()->Restart)
            return PsxFail(EINTR);
    }
    if (Status == STATUS_TIMEOUT)
        return 0;
    if (Status == STATUS_NOT_FOUND)
        return PsxFail(ECHILD);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    Status = UnixExitStatus(Child->Handle);
    if (Code)
    {
        if ((Status & ~255) == PSX_SIGNAL_STATUS(0))
            *Code = Status & 255;
        else if (Status == STATUS_ACCESS_VIOLATION)
            *Code = SIGSEGV;
        else if (Status == STATUS_ILLEGAL_INSTRUCTION)
            *Code = SIGILL;
        else if (Status == STATUS_INTEGER_DIVIDE_BY_ZERO)
            *Code = SIGFPE;
        else
            *Code = NT_SUCCESS(Status) ? (Status & 255) << 8 : SIGKILL;
    }
    Id = Child->Id;
    NtClose(Child->Handle);
    free(Child);
    PsxDispatch();
    return Id;
}

pid_t
wait(int *Code)
{
    return waitpid(-1, Code, 0);
}

static PWSTR
BuildVector(char *const Vector[], BOOLEAN Command)
{
    PWSTR Result;
    NTSTATUS Status = UnixBuildVector(Vector, Command, &Result);

    if (NT_SUCCESS(Status))
        return Result;
    errno = Status == STATUS_INTEGER_OVERFLOW ? E2BIG : Status == STATUS_NO_MEMORY ? ENOMEM : EILSEQ;
    return NULL;
}

static NTSTATUS
CopyHandles(HANDLE Process, PRTL_USER_PROCESS_PARAMETERS Params, PSX_STARTUP *Data)
{
    PROCESS_BASIC_INFORMATION Basic;
    PRTL_USER_PROCESS_PARAMETERS Remote;
    PSX_RECORD *Record = Data->Records;
    HANDLE Handles[] = {Params->StandardInput, Params->StandardOutput, Params->StandardError};
    NTSTATUS Status;
    HANDLE Copy;
    int i;
    UNIX_CHILD *Child;

    for (i = 0; i < PsxCapacity; ++i)
    {
        if (!PsxFiles[i].Handle || (PsxFiles[i].Flags & O_CLOEXEC))
            continue;
        if (i < 3)
            Copy = Handles[i];
        else
        {
            Status = NtDuplicateObject(
                NtCurrentProcess(), PsxFiles[i].Handle, Process, &Copy, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Record->Handle = HandleToUlong(Copy);
        Record->Number = i;
        Record->Flags = PsxFiles[i].Flags;
        Record->Description = PsxFiles[i].Description;
        ++Record;
    }
    if (Data->Children)
    {
        for (Child = PsxChildren; Child; Child = Child->Next)
        {
            Status = NtDuplicateObject(NtCurrentProcess(), Child->Handle, Process, &Copy, 0, 0, DUPLICATE_SAME_ACCESS);
            if (!NT_SUCCESS(Status))
                return Status;
            Record->Handle = HandleToUlong(Copy);
            Record->Number = Child->Id;
            Record->Flags = Child->Notified;
            ++Record;
        }
    }
    Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtReadVirtualMemory(Process, &Basic.PebBaseAddress->ProcessParameters, &Remote, sizeof(Remote), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    /* Only POSIX images receive the private descriptor block. RTL stores
     * relative offsets until the loader normalizes the parameters. */
    Status = NtWriteVirtualMemory(Process, &Remote->RuntimeData, &Params->RuntimeData, sizeof(UNICODE_STRING), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    return NtWriteVirtualMemory(
        Process, (PBYTE)Remote + (ULONG_PTR)Params->RuntimeData.Buffer, Data, Params->RuntimeData.Length, NULL);
}

static int
CreateImage(
    const char *Path,
    char *const Args[],
    char *const Env[],
    BOOLEAN Replace,
    PRTL_USER_PROCESS_INFORMATION Info)
{
    UNICODE_STRING Image, Line, Runtime;
    PRTL_USER_PROCESS_PARAMETERS Params;
    PWSTR Command = NULL, Environment = NULL;
    PSX_STARTUP *Data = NULL;
    NTSTATUS Status;
    UNIX_CHILD *Child;
    int i, Result = -1;
    ULONG Files = 0, Children = 0;
    SIZE_T Size;
    HANDLE Standard[3] = {NULL};

    if (PsxPath(Path, &Image) < 0)
        return -1;
    Command = BuildVector(Args, TRUE);
    if (!Command)
        goto Done;
    Environment = BuildVector(Env, FALSE);
    if (!Environment)
        goto Done;
    for (i = 0; i < PsxCapacity; ++i)
    {
        if (PsxFiles[i].Handle && !(PsxFiles[i].Flags & O_CLOEXEC))
        {
            ++Files;
            if (i < 3)
                Standard[i] = PsxFiles[i].Handle;
        }
    }
    if (Replace)
        for (Child = PsxChildren; Child; Child = Child->Next)
            ++Children;
    Size = PSX_HEADER + (Files + Children) * sizeof(PSX_RECORD);
    if (Size > UNICODE_STRING_MAX_BYTES - sizeof(WCHAR) || !NT_SUCCESS(RtlInitUnicodeStringEx(&Line, Command)))
    {
        errno = E2BIG;
        goto Done;
    }
    Data = calloc(1, Size);
    if (!Data)
        goto Done;
    Data->Mask = PsxMask;
    Data->Blocked = pthread_self()->Mask;
    for (i = 1; i < NSIG; ++i)
    {
        struct sigaction Action;
        sigaction(i, NULL, &Action);
        if (Action.sa_handler == SIG_IGN)
            Data->Ignored |= 1U << i;
    }
    Data->Pid = Replace ? PsxPid : 0;
    Data->Parent = Replace ? PsxParent : PsxPid;
    Data->Files = Files;
    Data->Children = Children;
    Runtime.Buffer = (PWSTR)Data;
    Runtime.Length = 0;
    Runtime.MaximumLength = (USHORT)Size + sizeof(WCHAR);
    Status = RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &Line, Environment, NULL, NULL, NULL, &Runtime);
    if (NT_SUCCESS(Status))
    {
        Runtime = Params->RuntimeData;
        Runtime.Length = (USHORT)Size;
        memset(&Params->RuntimeData, 0, sizeof(Params->RuntimeData));
        Params->ConsoleHandle = INVALID_HANDLE_VALUE;
        Params->StandardInput = Standard[0];
        Params->StandardOutput = Standard[1];
        Params->StandardError = Standard[2];
        Params->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
        Params->WindowFlags |= STARTF_USESTDHANDLES;
        Info->Size = sizeof(*Info);
        Status = RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, Info);
        if (NT_SUCCESS(Status))
        {
            switch (Info->ImageInformation.SubSystemType)
            {
                case IMAGE_SUBSYSTEM_POSIX_CUI:
                    Data->Version = PSX_VERSION;
                    Params->RuntimeData = Runtime;
                    Status = CopyHandles(Info->ProcessHandle, Params, Data);
                    break;
                case IMAGE_SUBSYSTEM_ELF:
                case IMAGE_SUBSYSTEM_NATIVE:
                case IMAGE_SUBSYSTEM_WINDOWS_CUI:
                case IMAGE_SUBSYSTEM_WINDOWS_GUI:
                    /* RTL already duplicated the three standard handles. */
                    break;
                default:
                    Status = STATUS_INVALID_IMAGE_FORMAT;
                    break;
            }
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
    Result = NT_SUCCESS(Status) ? 0 : PsxError(Status);
Done:
    free(Data);
    free(Command);
    free(Environment);
    RtlFreeUnicodeString(&Image);
    return Result;
}

int
PsxStart(pid_t *Id, const char *Path, char *const Args[], char *const Env[], BOOLEAN Replace)
{
    RTL_USER_PROCESS_INFORMATION Info;
    UNIX_CHILD *Child = NULL;
    int i;

    if (!Replace)
    {
        Child = malloc(sizeof(*Child));
        if (!Child)
            return -1;
    }
    PsxEnter();
    if (CreateImage(Path, Args, Env, Replace, &Info) < 0)
    {
        PsxLeave();
        free(Child);
        return -1;
    }
    if (!Replace)
    {
        UnixTrackChild(&PsxChildren, Child, Info.ProcessHandle, HandleToUlong(Info.ClientId.UniqueProcess), FALSE);
        if (Id)
            *Id = Child->Id;
        PsxWatchChildren();
        PsxLeave();
        return 0;
    }

    /* Keep the original process object waitable by the parent and SMSS.
     * Release all endpoints before waiting so a reader can observe EOF. */
    for (i = 0; i < PsxCapacity; ++i)
        if (PsxFiles[i].Handle)
            close(i);
    for (Child = PsxChildren; Child; Child = Child->Next)
        NtClose(Child->Handle);
    UnixRelayExit(Info.ProcessHandle);
}
