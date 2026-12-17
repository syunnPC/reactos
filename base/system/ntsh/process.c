/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native process creation, jobs and pipelines
 */

#include "ntsh.h"
#include <ndk/lpctypes.h>
#include <reactos/subsys/sm/smmsg.h>

typedef struct _JOB
{
    struct _JOB *Next;
    ULONG Id;
    HANDLE Process;
} JOB, *PJOB;

static PJOB Jobs;
ULONG LastPid;

static NTSTATUS
CheckImage(PCWSTR Path, PUNICODE_STRING Name)
{
    OBJECT_ATTRIBUTES Attributes;
    FILE_BASIC_INFORMATION Info;
    NTSTATUS Status;

    Status = NativePath(Path, Name);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Attributes, Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtQueryAttributesFile(&Attributes, &Info);
    if (NT_SUCCESS(Status) && (Info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        Status = STATUS_FILE_IS_A_DIRECTORY;
    if (!NT_SUCCESS(Status))
        RtlFreeUnicodeString(Name);
    return Status;
}

static NTSTATUS
CheckProgram(PCWSTR Path, BOOLEAN TryExe, PUNICODE_STRING Name)
{
    NTSTATUS Status;
    PWSTR File;

    Status = CheckImage(Path, Name);
    if (NT_SUCCESS(Status) || !TryExe)
        return Status;

    File = Join(Path, L"", L".exe");
    if (!File)
        return STATUS_NO_MEMORY;
    Status = CheckImage(File, Name);
    Free(File);
    return Status;
}

static NTSTATUS
FindImage(PCWSTR Program, PUNICODE_STRING Name)
{
    UNICODE_STRING Variable = RTL_CONSTANT_STRING(L"PATH"), Path;
    PWSTR Candidate, Directory, Next;
    BOOLEAN TryExe;
    NTSTATUS Status;
    PCWSTR Part = Program + wcslen(Program);

    while (Part > Program && Part[-1] != L'\\' && Part[-1] != L'/' && Part[-1] != L':')
        --Part;
    if (!*Part)
        return STATUS_OBJECT_NAME_INVALID;
    TryExe = !wcschr(Part, L'.');
    Status = CheckProgram(Program, TryExe, Name);
    if (NT_SUCCESS(Status) || Part != Program)
        return Status;

    Path.Buffer = Alloc(UNICODE_STRING_MAX_BYTES);
    if (!Path.Buffer)
        return STATUS_NO_MEMORY;
    Path.MaximumLength = UNICODE_STRING_MAX_BYTES;
    if (!NT_SUCCESS(RtlQueryEnvironmentVariable_U(NULL, &Variable, &Path)))
        wcscpy(Path.Buffer, L"\\SystemRoot\\System32");
    for (Directory = Path.Buffer; Directory; Directory = Next)
    {
        Next = wcschr(Directory, L';');
        if (Next)
            *Next++ = 0;
        if (!*Directory)
            continue;
        if (*Directory == L'"' && Directory[wcslen(Directory) - 1] == L'"')
        {
            Directory[wcslen(Directory) - 1] = 0;
            ++Directory;
        }
        Candidate = CombinePath(Directory, Program);
        if (!Candidate)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }
        Status = CheckProgram(Candidate, TryExe, Name);
        Free(Candidate);
        if (NT_SUCCESS(Status))
            break;
    }
    Free(Path.Buffer);
    return Status;
}

static NTSTATUS
CreateChild(PSTREAMS Io, PWSTR *Args, PHANDLE Process, PULONG Id)
{
    UNICODE_STRING Image, CommandLine;
    PRTL_USER_PROCESS_PARAMETERS Params;
    RTL_USER_PROCESS_INFORMATION Info;
    NTSTATUS Status;
    PWSTR Text;
    HANDLE Input, Output;
    ULONG Flags;

    Args = ParseProgram(Args, &Flags);
    if (!Args)
        return STATUS_INVALID_PARAMETER;
    Status = FindImage(Args[0], &Image);
    if (!NT_SUCCESS(Status))
        return Status;
    Text = BuildCommandLine(Args);
    Status = Text ? RtlInitUnicodeStringEx(&CommandLine, Text) : STATUS_NO_MEMORY;
    if (NT_SUCCESS(Status))
        Status = RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &CommandLine, NULL, NULL, NULL, NULL, NULL);
    Free(Text);
    if (NT_SUCCESS(Status))
    {
        NtConGetHandles(&Input, &Output);
        Params->StandardInput = Io->Input ? Io->Input : Input;
        Params->StandardOutput = Io->Output ? Io->Output : Output;
        Params->StandardError = Io->Error ? Io->Error : Output;
        /* These are NT handles, with no console object to inherit. */
        Params->WindowFlags |= STARTF_USESTDHANDLES;
        Params->ConsoleHandle = INVALID_HANDLE_VALUE;
        Params->Flags |= RTL_USER_PROCESS_PARAMETERS_NX | Flags;
        Info.Size = sizeof(Info);
        /* RTL duplicates the three standard handles into the new process. */
        Status = RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Info);
        RtlDestroyProcessParameters(Params);
    }
    RtlFreeUnicodeString(&Image);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = SmResumeUserProcess(&Info);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Info.ProcessHandle);
        return Status;
    }
    if (Id)
        *Id = HandleToUlong(Info.ClientId.UniqueProcess);
    *Process = Info.ProcessHandle;
    return STATUS_SUCCESS;
}

NTSTATUS
Launch(PSTREAMS Io, PWSTR *Args, PHANDLE Process)
{
    return CreateChild(Io, Args, Process, NULL);
}

NTSTATUS
WaitProcess(HANDLE Process)
{
    PROCESS_BASIC_INFORMATION Info;
    NTSTATUS Status;

    Status = NtWaitForSingleObject(Process, FALSE, NULL);
    if (NT_SUCCESS(Status))
        Status = NtQueryInformationProcess(Process, ProcessBasicInformation, &Info, sizeof(Info), NULL);
    return NT_SUCCESS(Status) ? Info.ExitStatus : Status;
}

VOID
CloseJobs(VOID)
{
    PJOB Job;
    while ((Job = Jobs) != NULL)
    {
        Jobs = Job->Next;
        NtClose(Job->Process);
        Free(Job);
    }
}

NTSTATUS
ProcessCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    PJOB Job, *Link;
    HANDLE Process;
    OBJECT_ATTRIBUTES Attributes;
    CLIENT_ID Client;
    NTSTATUS Status;
    ULONG Id;
    BOOLEAN Kill = Equal(Args[0], L"kill");

    if (Count >= 2 && Equal(Args[0], L"start"))
    {
        Job = Alloc(sizeof(*Job));
        if (!Job)
            return STATUS_NO_MEMORY;
        Status = CreateChild(Io, Args + 1, &Job->Process, &Job->Id);
        if (!NT_SUCCESS(Status))
        {
            Free(Job);
            return Status;
        }
        Job->Next = Jobs;
        Jobs = Job;
        LastPid = Job->Id;
        return Print(Io->Output, L"%lu\r\n", Job->Id);
    }
    if (Count != 2 || !NT_SUCCESS(Number(Args[1], &Id)) || !Id)
        return STATUS_INVALID_PARAMETER;
    Client.UniqueProcess = UlongToHandle(Id);
    Client.UniqueThread = NULL;
    if (Client.UniqueProcess == NtCurrentTeb()->ClientId.UniqueProcess)
        return STATUS_INVALID_PARAMETER;
    for (Link = &Jobs; *Link; Link = &(*Link)->Next)
    {
        Job = *Link;
        if (Job->Id == Id)
        {
            if (Kill)
                return NtTerminateProcess(Job->Process, STATUS_CANCELLED);
            *Link = Job->Next;
            Status = WaitProcess(Job->Process);
            NtClose(Job->Process);
            Free(Job);
            return Status;
        }
    }
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Status = NtOpenProcess(
        &Process, Kill ? PROCESS_TERMINATE : SYNCHRONIZE | PROCESS_QUERY_INFORMATION, &Attributes, &Client);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = Kill ? NtTerminateProcess(Process, STATUS_CANCELLED) : WaitProcess(Process);
    NtClose(Process);
    return Status;
}

static NTSTATUS
MakePipe(PHANDLE Reader, PHANDLE Writer)
{
    static ULONG Serial;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    _snwprintf(
        Buffer, ARRAYSIZE(Buffer), L"\\Device\\NamedPipe\\ntsh.%p.%lu", NtCurrentTeb()->ClientId.UniqueProcess,
        ++Serial);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Timeout.QuadPart = -1200000000;
    Status = NtCreateNamedPipeFile(
        Reader, FILE_GENERIC_READ | FILE_WRITE_ATTRIBUTES, &Attributes, &Iosb, FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_CREATE, FILE_SYNCHRONOUS_IO_NONALERT, FILE_PIPE_BYTE_STREAM_TYPE, FILE_PIPE_BYTE_STREAM_MODE,
        FILE_PIPE_QUEUE_OPERATION, 1, 16384, 16384, &Timeout);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtOpenFile(
        Writer, FILE_GENERIC_WRITE, &Attributes, &Iosb, FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
    {
        NtClose(*Reader);
        *Reader = NULL;
    }
    return Status;
}

static NTSTATUS
RedirectOutput(PHANDLE File, PCWSTR Path, BOOLEAN Append)
{
    FILE_STANDARD_INFORMATION Info;
    FILE_POSITION_INFORMATION Position;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    if (!Append)
        return OpenFilePath(File, Path, FILE_GENERIC_WRITE, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);

    Status = OpenFilePath(File, Path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_OPEN_IF, FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Synchronous writes with a NULL offset use the shared file position. */
    Status = NtQueryInformationFile(*File, &Iosb, &Info, sizeof(Info), FileStandardInformation);
    if (!NT_SUCCESS(Status))
        return Status;
    Position.CurrentByteOffset = Info.EndOfFile;
    return NtSetInformationFile(*File, &Iosb, &Position, sizeof(Position), FilePositionInformation);
}

static NTSTATUS
StartStage(PSTREAMS Io, PCOMMAND Command)
{
    const ENTRY *Entry;
    PWSTR *Args;
    NTSTATUS Status;

    for (Entry = Commands; Entry->Name; ++Entry)
    {
        if (!Equal(Entry->Name, Command->Args[0]))
            continue;
        Args = Alloc((Command->Count + 3) * sizeof(PWSTR));
        if (!Args)
            return STATUS_NO_MEMORY;
        Args[0] = NtCurrentPeb()->ProcessParameters->ImagePathName.Buffer;
        Args[1] = L"/exec";
        RtlCopyMemory(Args + 2, Command->Args, Command->Count * sizeof(PWSTR));
        Status = Launch(Io, Args, &Command->Process);
        Free(Args);
        return Status;
    }
    return Launch(Io, Command->Args, &Command->Process);
}

NTSTATUS
Execute(PSTREAMS Io, PCOMMAND First)
{
    PCOMMAND Command;
    STREAMS Stage;
    HANDLE Reader = NULL, Input, Output, Error, Previous;
    NTSTATUS Status = STATUS_SUCCESS, Code;
    BOOLEAN PagerQuit = FALSE;

    for (Command = First; Command; Command = Command->Next)
    {
        Previous = Reader;
        Reader = Input = Output = Error = NULL;
        Stage = *Io;
        if (Previous)
            Stage.Input = Previous;
        if (Command->Input)
        {
            Status = OpenSource(&Input, Command->Input);
            Stage.Input = Input;
        }
        if (NT_SUCCESS(Status) && Command->Next)
        {
            Status = MakePipe(&Reader, &Output);
            Stage.Output = Output;
        }
        if (NT_SUCCESS(Status) && Command->Output)
        {
            if (Output)
                NtClose(Output);
            Output = NULL;
            Status = RedirectOutput(&Output, Command->Output, Command->Append);
            Stage.Output = Output;
        }
        if (NT_SUCCESS(Status) && Command->Error)
        {
            Status = RedirectOutput(&Error, Command->Error, Command->AppendError);
            Stage.Error = Error;
        }
        if (Command->MergeError)
            Stage.Error = Stage.Output;
        if (NT_SUCCESS(Status))
        {
            /* Run producers concurrently. The last stage can use the shell console. */
            Status = Command->Next ? StartStage(&Stage, Command) : Dispatch(&Stage, Command->Count, Command->Args);
            if (Status == STATUS_CANCELLED && !Command->Next && Equal(Command->Args[0], L"more"))
            {
                PagerQuit = TRUE;
                Status = STATUS_SUCCESS;
            }
        }
        if (!NT_SUCCESS(Status))
            Print(Stage.Error ? Stage.Error : Io->Error, L"ntsh: %s (0x%08lx)\r\n", Command->Args[0], Status);
        if (Input)
            NtClose(Input);
        if (Output)
            NtClose(Output);
        if (Error)
            NtClose(Error);
        if (Previous)
            NtClose(Previous);
        if (!NT_SUCCESS(Status))
            break;
    }
    if (Reader)
        NtClose(Reader);
    for (Command = First; Command && Command->Process; Command = Command->Next)
    {
        Code = WaitProcess(Command->Process);
        NtClose(Command->Process);
        if (PagerQuit &&
            (Code == STATUS_PIPE_CLOSING || Code == STATUS_PIPE_BROKEN || Code == STATUS_PIPE_DISCONNECTED))
            continue;
        if (!NT_SUCCESS(Code) && NT_SUCCESS(Status))
        {
            Status = Code;
            Print(Io->Error, L"ntsh: %s (0x%08lx)\r\n", Command->Args[0], Code);
        }
    }
    return Status;
}
