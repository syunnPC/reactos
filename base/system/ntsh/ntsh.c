/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native startup and command interpreter
 */

#include "ntsh.h"
#include <winioctl.h>

BOOLEAN Exiting;
NTSTATUS ExitCode;
static NTSTATUS LastStatus;

PWSTR
Join(PCWSTR Left, PCWSTR Separator, PCWSTR Right)
{
    SIZE_T Length = wcslen(Left) + wcslen(Separator) + wcslen(Right);
    PWSTR Result = Alloc((Length + 1) * sizeof(WCHAR));
    if (Result)
    {
        wcscpy(Result, Left);
        wcscat(Result, Separator);
        wcscat(Result, Right);
    }
    return Result;
}

NTSTATUS
Number(PCWSTR Text, PULONG Value)
{
    PWSTR End;
    ULONGLONG Result;

    Result = _wcstoui64(Text, &End, !_wcsnicmp(Text, L"0x", 2) ? 16 : 10);
    if (End == Text || *End || Result > MAXULONG)
        return STATUS_INVALID_PARAMETER;
    *Value = (ULONG)Result;
    return STATUS_SUCCESS;
}

static PWSTR
JoinArguments(ULONG Count, PWSTR *Args)
{
    ULONG Index;
    SIZE_T Length = 0;
    PWSTR Result, Dest;

    for (Index = 0; Index < Count; ++Index)
        Length += wcslen(Args[Index]) + 1;
    Dest = Result = Alloc((Length + 1) * sizeof(WCHAR));
    if (!Dest)
        return NULL;
    for (Index = 0; Index < Count; ++Index)
    {
        if (Index)
            *Dest++ = L' ';
        wcscpy(Dest, Args[Index]);
        Dest += wcslen(Dest);
    }
    return Result;
}

static NTSTATUS
SetCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    PWSTR Text, Separator, Entry;
    UNICODE_STRING Name, Value;
    NTSTATUS Status = STATUS_VARIABLE_NOT_FOUND;
    SIZE_T Length;

    Text = JoinArguments(Count - 1, Args + 1);
    if (!Text)
        return STATUS_NO_MEMORY;
    Separator = wcschr(Text, L'=');
    if (Separator)
    {
        *Separator++ = 0;
        RtlInitUnicodeString(&Name, Text);
        RtlInitUnicodeString(&Value, Separator);
        Status = *Text ? RtlSetEnvironmentVariable(NULL, &Name, *Separator ? &Value : NULL) : STATUS_INVALID_PARAMETER;
    }
    else
    {
        Length = wcslen(Text);
        Entry = NtCurrentPeb()->ProcessParameters->Environment;
        while (Entry && *Entry)
        {
            if (!_wcsnicmp(Entry, Text, Length))
            {
                Status = Print(Io->Output, L"%s\r\n", Entry);
                if (!NT_SUCCESS(Status))
                    break;
            }
            Entry += wcslen(Entry) + 1;
        }
    }
    Free(Text);
    return Status;
}

static NTSTATUS
BasicCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    const ENTRY *Entry;
    NTSTATUS Status;
    PWSTR Text;
    ULONG Code = 0;
    HANDLE File;

    if (Equal(Args[0], L"exit"))
    {
        if (Count > 2 || (Count == 2 && !NT_SUCCESS(Number(Args[1], &Code))))
            return STATUS_INVALID_PARAMETER;
        ExitCode = (NTSTATUS)Code;
        Exiting = TRUE;
        return STATUS_SUCCESS;
    }
    if (Equal(Args[0], L"cls"))
    {
        NtConClear();
        return STATUS_SUCCESS;
    }
    if (Equal(Args[0], L"echo"))
    {
        Text = JoinArguments(Count - 1, Args + 1);
        if (!Text)
            return STATUS_NO_MEMORY;
        Status = Print(Io->Output, L"%s\r\n", Text);
        Free(Text);
        return Status;
    }
    if (Equal(Args[0], L"source"))
    {
        if (Count < 2)
            return STATUS_INVALID_PARAMETER;
        Status = OpenFilePath(&File, Args[1], FILE_GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = RunScript(Io, File, Count - 1, Args + 1);
        NtClose(File);
        return Status;
    }

    if (Count == 1)
    {
        Print(
            Io->Output, L"ntsh [/i | /c command | /f script [args...]]\r\n"
                        L"Use \"quotes\", ^escape, %%NAME%%, %%CD%%, %%ERRORLEVEL%%, < > >> 2> 2>&1 and |.\r\n"
                        L"Scripts: UTF-8 or UTF-16 with BOM, # comments, %%0 to %%9.\r\n");
    }
    if (Count == 1 || Equal(Args[1], L"linux"))
    {
        Status = Print(Io->Output, L"  linux program [args...]  (use the Linux ABI for ELF)\r\n");
        if (!NT_SUCCESS(Status) || Count > 1)
            return Status;
    }
    for (Entry = Commands; Entry->Name; ++Entry)
    {
        if (Count == 1 || Equal(Entry->Name, Args[1]))
        {
            Status = Print(Io->Output, L"  %s %s\r\n", Entry->Name, Entry->Usage);
            if (!NT_SUCCESS(Status) || Count > 1)
                return Status;
        }
    }
    return Count > 1 ? STATUS_NOT_FOUND : STATUS_SUCCESS;
}

const ENTRY Commands[] = {
    {L"help", BasicCommand, L"[command]"},
    {L"ver", SystemCommand, L""},
    {L"cls", BasicCommand, L""},
    {L"echo", BasicCommand, L"[text...]"},
    {L"set", SetCommand, L"[prefix | name=value | name=]"},
    {L"source", BasicCommand, L"script [args...]"},
    {L"exit", BasicCommand, L"[code]"},
    {L"shutdown", SystemCommand, L""},
    {L"reboot", SystemCommand, L""},
    {L"dir", FileCommand, L"[directory | pattern]"},
    {L"cd", FileCommand, L"[directory]"},
    {L"mkdir", FileCommand, L"directory..."},
    {L"rmdir", FileCommand, L"directory..."},
    {L"copy", FileCommand, L"source destination"},
    {L"move", FileCommand, L"source destination"},
    {L"del", FileCommand, L"file..."},
    {L"type", FileCommand, L"[file...]"},
    {L"more", MoreCommand, L"[lines]  (command | more, Space: page, Enter: line, Q: quit)"},
    {L"ren", FileCommand, L"source new-name"},
    {L"hexdump", FileCommand, L"[file...]"},
    {L"mount", SystemCommand, L"[drive: [device | /d]]"},
    {L"sync", VolumeCommand, L"drive: | NT-volume-path  (flush writes, Btrfs requires a lock)"},
    {L"dismount", VolumeCommand, L"drive: | NT-volume-path  (lock, flush and dismount)"},
    {L"ps", SystemCommand, L"[pid]"},
    {L"threads", SystemCommand, L"[pid]"},
    {L"kill", ProcessCommand, L"pid"},
    {L"start", ProcessCommand, L"[linux] program [args...]  (sets %LASTPID%)"},
    {L"wait", ProcessCommand, L"pid"},
    {L"mem", SystemCommand, L""},
    {L"sysinfo", SystemCommand, L""},
    {L"drivers", SystemCommand, L""},
    {L"devices", SystemCommand, L""},
    {L"pnp", PnpCommand,
     L"[/v] [/tree] [/resources] [/problems] [/inactive] [/unbound] [id ...]\r\n"
     L"    /v: full IDs  /tree: live device tree  /resources: boot and allocated\r\n"
     L"    /problems: problem or unknown status  /inactive: not started\r\n"
     L"    /unbound: no service  (filters combine; match any ID or service substring)\r\n"
     L"    IRQ: - none, ? unavailable, + more interrupts (see /resources)"},
    {L"reg", RegistryCommand,
     L"query key [value] | create key | set key value sz|expand|dword|binary data | delete key [value]"},
    {L"objdir", SystemCommand, L"[object-directory]"},
    {L"handles", SystemCommand, L"[pid]"},
    {L"load", SystemCommand, L"service | registry-path"},
    {L"unload", SystemCommand, L"service | registry-path"},
    {NULL, NULL, NULL}};

NTSTATUS
Dispatch(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    const ENTRY *Entry;
    HANDLE Process;
    NTSTATUS Status;

    for (Entry = Commands; Entry->Name; ++Entry)
    {
        if (Equal(Args[0], Entry->Name))
            return Entry->Function(Io, Count, Args);
    }
    Status = Launch(Io, Args, &Process);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = WaitProcess(Process);
    NtClose(Process);
    return Status;
}

/* Expand after tokenizing so variable values cannot introduce shell operators. */
static NTSTATUS
Expand(PWSTR *Word, ULONG Count, PWSTR *Args)
{
    PWSTR Result, Dest, End, Ptr, Value;
    WCHAR Code[16], Directory[MAX_PATH];
    UNICODE_STRING Name, Variable;
    ULONG Index, Length, Remaining;
    NTSTATUS Status;

    if (!*Word || !wcschr(*Word, L'%'))
        return STATUS_SUCCESS;
    Result = Dest = Alloc(UNICODE_STRING_MAX_BYTES);
    if (!Result)
        return STATUS_NO_MEMORY;
    for (Ptr = *Word; *Ptr;)
    {
        Remaining = UNICODE_STRING_MAX_BYTES / sizeof(WCHAR) - (ULONG)(Dest - Result) - 1;
        if (*Ptr == L'%' && Args && Ptr[1] >= L'0' && Ptr[1] <= L'9')
        {
            Index = Ptr[1] - L'0';
            Value = Index < Count ? Args[Index] : L"";
            Ptr += 2;
        }
        else if (*Ptr == L'%' && (End = wcschr(Ptr + 1, L'%')) != NULL)
        {
            *End = 0;
            RtlInitUnicodeString(&Name, Ptr + 1);
            if (Equal(Ptr + 1, L"ERRORLEVEL"))
            {
                _snwprintf(Code, ARRAYSIZE(Code), L"%ld", LastStatus);
                Value = Code;
            }
            else if (Equal(Ptr + 1, L"LASTPID"))
            {
                _snwprintf(Code, ARRAYSIZE(Code), L"%lu", LastPid);
                Value = Code;
            }
            else if (Equal(Ptr + 1, L"CD"))
            {
                RtlGetCurrentDirectory_U(sizeof(Directory), Directory);
                Value = Directory;
            }
            else if (Ptr + 1 == End)
                Value = L"%";
            else
            {
                RtlInitEmptyUnicodeString(&Variable, Dest, (USHORT)((Remaining + 1) * sizeof(WCHAR)));
                Status = RtlQueryEnvironmentVariable_U(NULL, &Name, &Variable);
                if (NT_SUCCESS(Status))
                {
                    Dest += Variable.Length / sizeof(WCHAR);
                    Ptr = End + 1;
                    continue;
                }
                if (Status != STATUS_VARIABLE_NOT_FOUND)
                {
                    Free(Result);
                    return Status;
                }
                *End = L'%';
                Value = Ptr;
                Length = (ULONG)(End + 1 - Ptr);
                Ptr = End + 1;
                goto Copy;
            }
            Ptr = End + 1;
        }
        else
        {
            Value = Ptr++;
            Length = 1;
            goto Copy;
        }
        Length = (ULONG)wcslen(Value);
Copy:
        if (Length > Remaining)
        {
            Free(Result);
            return STATUS_NAME_TOO_LONG;
        }
        RtlCopyMemory(Dest, Value, Length * sizeof(WCHAR));
        Dest += Length;
    }
    *Dest = 0;
    Free(*Word);
    *Word = Result;
    return STATUS_SUCCESS;
}

NTSTATUS
RunLine(PSTREAMS Io, PCWSTR Line, ULONG Count, PWSTR *Args)
{
    PCOMMAND First = NULL, Command;
    ULONG Index;
    NTSTATUS Status;

    Line += wcsspn(Line, L" \t\r\n");
    if (!*Line || *Line == L'#' || !_wcsnicmp(Line, L"rem ", 4))
        return LastStatus;

    Status = ParseLine(Line, &First);
    for (Command = First; Command && NT_SUCCESS(Status); Command = Command->Next)
    {
        for (Index = 0; Index < Command->Count && NT_SUCCESS(Status); ++Index)
            Status = Expand(&Command->Args[Index], Count, Args);
        if (NT_SUCCESS(Status))
            Status = Expand(&Command->Input, Count, Args);
        if (NT_SUCCESS(Status))
            Status = Expand(&Command->Output, Count, Args);
        if (NT_SUCCESS(Status))
            Status = Expand(&Command->Error, Count, Args);
    }
    if (NT_SUCCESS(Status))
        Status = Execute(Io, First);
    else
        Print(Io->Error, L"ntsh: %s (0x%08lx)\r\n", First ? First->Args[0] : L"syntax", Status);
    FreeCommands(First);
    LastStatus = Status;
    return Status;
}

static NTSTATUS
Startup(PSTREAMS Io, PCWSTR Line)
{
    PWSTR Arg, *Args = NULL, *NewArgs;
    ULONG Count = 0;
    NTSTATUS Status;
    BOOLEAN Script;
    HANDLE File;
    WCHAR Directory[MAX_PATH];

    if (*Line)
    {
        Status = ReadArgument(&Line, FALSE, &Arg);
        if (!NT_SUCCESS(Status))
            return Status;
        Free(Arg);
    }
    if (*Line)
    {
        Status = ReadArgument(&Line, FALSE, &Arg);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Equal(Arg, L"/i") && !*Line)
        {
            Free(Arg);
            goto Interactive;
        }
        Script = Equal(Arg, L"/f");
        if (Equal(Arg, L"/c"))
        {
            PCWSTR Tail = Line;

            Free(Arg);
            if (*Line != L'"')
                return RunLine(Io, Line, 0, NULL);
            Status = ReadArgument(&Tail, FALSE, &Arg);
            if (!NT_SUCCESS(Status))
                return Status;
            /* Accept a single quoted command as well as a quoted executable. */
            if (!*Tail && wcspbrk(Arg, L" \t<>|") && !RtlDoesFileExists_U(Arg))
                Line = Arg;
            Status = RunLine(Io, Line, 0, NULL);
            Free(Arg);
            return Status;
        }
        Status = Script || Equal(Arg, L"/exec") ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        Free(Arg);
        if (!NT_SUCCESS(Status) || !*Line)
            return STATUS_INVALID_PARAMETER;
        while (*Line)
        {
            NewArgs = Grow(Args, (Count + 2) * sizeof(PWSTR));
            if (!NewArgs)
            {
                Status = STATUS_NO_MEMORY;
                break;
            }
            Args = NewArgs;
            Status = ReadArgument(&Line, FALSE, &Args[Count]);
            if (!NT_SUCCESS(Status))
                break;
            Args[++Count] = NULL;
        }
        if (NT_SUCCESS(Status))
        {
            if (Script)
            {
                Status = OpenFilePath(&File, Args[0], FILE_GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE);
                if (NT_SUCCESS(Status))
                {
                    Status = RunScript(Io, File, Count, Args);
                    NtClose(File);
                }
            }
            else
                Status = Dispatch(Io, Count, Args);
        }
        while (Count)
            Free(Args[--Count]);
        Free(Args);
        return Status;
    }
    if (Io->Input)
        return RunScript(Io, Io->Input, 0, NULL);

Interactive:
    /* The interactive terminal owns standard input, even when it is a pipe. */
    Io->Input = NULL;
    Print(Io->Output, L"ReactOS Native Shell\r\nType help for commands.\r\n");
    while (!Exiting)
    {
        RtlGetCurrentDirectory_U(sizeof(Directory), Directory);
        Print(Io->Output, L"%s> ", Directory);
        Status = ReadLine(&Arg);
        if (!NT_SUCCESS(Status))
            return Status;
        RunLine(Io, Arg, 0, NULL);
        Free(Arg);
    }
    return ExitCode;
}

/* A NULL stream uses ntcon for terminal-specific encoding and device I/O. */
static HANDLE
StandardStream(HANDLE Handle)
{
    FILE_FS_DEVICE_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;

    if (!Handle || (ULONG_PTR)Handle >= (ULONG_PTR)-3)
        return NULL;
    if (NT_SUCCESS(NtQueryVolumeInformationFile(Handle, &Iosb, &Info, sizeof(Info), FileFsDeviceInformation)) &&
        (Info.DeviceType == FILE_DEVICE_KEYBOARD || Info.DeviceType == FILE_DEVICE_SERIAL_PORT ||
         Info.DeviceType == FILE_DEVICE_SCREEN))
        return NULL;
    return Handle;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = RtlNormalizeProcessParams(Peb->ProcessParameters);
    STREAMS Io;
    NTSTATUS Status;
    PCWSTR Line = Params->CommandLine.Buffer;

    Io.Input = StandardStream(Params->StandardInput);
    Io.Output = StandardStream(Params->StandardOutput);
    Io.Error = StandardStream(Params->StandardError);
    Status = NtConOpen();
    if (Status == STATUS_DEVICE_NOT_CONNECTED && !Io.Input && !Io.Output)
    {
        LARGE_INTEGER Retry;

        DbgPrint("NTSH: Waiting for a console device\n");
        Retry.QuadPart = -10000000LL;
        do
        {
            NtDelayExecution(FALSE, &Retry);
            Status = NtConOpen();
        } while (Status == STATUS_DEVICE_NOT_CONNECTED);
    }
    if (NT_SUCCESS(Status))
        Status = Startup(&Io, Line ? Line : L"");
    CloseJobs();
    FreeHistory();
    NtConClose();
    NtTerminateProcess(NtCurrentProcess(), Exiting ? ExitCode : Status);
}
