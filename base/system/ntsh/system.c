/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System, process and object manager commands
 */

#include "ntsh.h"

static NTSTATUS
QuerySystem(SYSTEM_INFORMATION_CLASS Class, PVOID *Data)
{
    NTSTATUS Status;
    ULONG Size = 65536, Needed;
    PVOID Buffer;

    for (;;)
    {
        Buffer = Alloc(Size);
        if (!Buffer)
            return STATUS_NO_MEMORY;
        Needed = 0;
        Status = NtQuerySystemInformation(Class, Buffer, Size, &Needed);
        if (NT_SUCCESS(Status))
        {
            *Data = Buffer;
            return Status;
        }
        Free(Buffer);
        if (Status != STATUS_INFO_LENGTH_MISMATCH && Status != STATUS_BUFFER_TOO_SMALL)
            return Status;
        if (Size > MAXULONG / 2)
            return STATUS_NO_MEMORY;
        Size = max(Needed, Size * 2);
    }
}

static NTSTATUS
ListProcesses(HANDLE Output, BOOLEAN Threads, ULONG Id)
{
    PVOID Buffer;
    PSYSTEM_PROCESS_INFORMATION Process;
    PSYSTEM_THREAD_INFORMATION Thread;
    ULONG Index;
    NTSTATUS Status;
    BOOLEAN Found = FALSE;

    Status = QuerySystem(SystemProcessInformation, &Buffer);
    if (!NT_SUCCESS(Status))
        return Status;
    Print(
        Output,
        Threads ? L"   PID    TID  Pri State  Start\r\n" : L"   PID   PPID  Session Threads  Handles  Name\r\n");
    Process = Buffer;
    for (;;)
    {
        if (Id == MAXULONG || Id == HandleToUlong(Process->UniqueProcessId))
        {
            Found = TRUE;
            if (Threads)
            {
                Thread = (PSYSTEM_THREAD_INFORMATION)(Process + 1);
                for (Index = 0; Index < Process->NumberOfThreads; ++Index, ++Thread)
                {
                    Status = Print(
                        Output, L"%6lu %6lu %4ld %5lu  %p\r\n", HandleToUlong(Process->UniqueProcessId),
                        HandleToUlong(Thread->ClientId.UniqueThread), Thread->Priority, Thread->ThreadState,
                        Thread->StartAddress);
                    if (!NT_SUCCESS(Status))
                        break;
                }
            }
            else
            {
                Status = Print(
                    Output, L"%6lu %6lu %8lu %7lu %8lu  %.*s\r\n", HandleToUlong(Process->UniqueProcessId),
                    HandleToUlong(Process->InheritedFromUniqueProcessId), Process->SessionId, Process->NumberOfThreads,
                    Process->HandleCount, (INT)(Process->ImageName.Length / sizeof(WCHAR)), Process->ImageName.Buffer);
            }
        }
        if (!NT_SUCCESS(Status) || !Process->NextEntryOffset)
            break;
        Process = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Process + Process->NextEntryOffset);
    }
    Free(Buffer);
    return Found ? Status : STATUS_NOT_FOUND;
}

static NTSTATUS
ListHandles(HANDLE Output, ULONG Id)
{
    PSYSTEM_HANDLE_INFORMATION_EX Info;
    PSYSTEM_HANDLE_TABLE_ENTRY_INFO_EX Entry;
    ULONG_PTR Index;
    NTSTATUS Status;

    Status = QuerySystem(SystemExtendedHandleInformation, (PVOID *)&Info);
    if (!NT_SUCCESS(Status))
        return Status;
    Print(Output, L"   PID  Handle  Access    Attributes\r\n");
    for (Index = 0; Index < Info->NumberOfHandles; ++Index)
    {
        Entry = &Info->Handles[Index];
        if (Id != MAXULONG && Entry->UniqueProcessId != Id)
            continue;
        Status = Print(
            Output, L"%6lu  %p  %08lx  %08lx\r\n", (ULONG)Entry->UniqueProcessId, (PVOID)Entry->HandleValue,
            Entry->GrantedAccess, Entry->HandleAttributes);
        if (!NT_SUCCESS(Status))
            break;
    }
    Free(Info);
    return Status;
}

static NTSTATUS
ListDrivers(HANDLE Output)
{
    PRTL_PROCESS_MODULES Modules;
    PRTL_PROCESS_MODULE_INFORMATION Module;
    NTSTATUS Status;
    ULONG Index;

    Status = QuerySystem(SystemModuleInformation, (PVOID *)&Modules);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Index = 0; Index < Modules->NumberOfModules; ++Index)
    {
        Module = &Modules->Modules[Index];
        Status = Print(Output, L"%p %10lu  %.256hs\r\n", Module->ImageBase, Module->ImageSize, Module->FullPathName);
        if (!NT_SUCCESS(Status))
            break;
    }
    Free(Modules);
    return Status;
}

static NTSTATUS
ListObjects(HANDLE Output, PCWSTR Path)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Directory;
    NTSTATUS Status;
    ULONG Context = 0;
    POBJECT_DIRECTORY_INFORMATION Entry;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenDirectoryObject(&Directory, DIRECTORY_QUERY, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;
    Entry = Alloc(2 * UNICODE_STRING_MAX_BYTES + 2 * sizeof(*Entry));
    if (!Entry)
    {
        NtClose(Directory);
        return STATUS_NO_MEMORY;
    }
    for (;;)
    {
        Status = NtQueryDirectoryObject(
            Directory, Entry, 2 * UNICODE_STRING_MAX_BYTES + 2 * sizeof(*Entry), TRUE, FALSE, &Context, NULL);
        if (!NT_SUCCESS(Status))
            break;
        Status = Print(
            Output, L"%-20.*s %.*s\r\n", (INT)(Entry->TypeName.Length / sizeof(WCHAR)), Entry->TypeName.Buffer,
            (INT)(Entry->Name.Length / sizeof(WCHAR)), Entry->Name.Buffer);
        if (!NT_SUCCESS(Status))
            break;
    }
    Free(Entry);
    NtClose(Directory);
    return Status == STATUS_NO_MORE_ENTRIES ? STATUS_SUCCESS : Status;
}

static NTSTATUS
DriveLink(HANDLE Output, WCHAR Letter, PCWSTR Device)
{
    WCHAR Path[] = L"\\??\\A:";
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name, Target;
    HANDLE Link;
    NTSTATUS Status;
    BOOLEAN WasEnabled;

    Path[4] = Letter;
    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!Device)
    {
        Status = NtOpenSymbolicLinkObject(&Link, SYMBOLIC_LINK_QUERY, &Attributes);
        if (!NT_SUCCESS(Status))
            return Status;
        Target.Buffer = Alloc(UNICODE_STRING_MAX_BYTES);
        Target.MaximumLength = UNICODE_STRING_MAX_BYTES;
        Target.Length = 0;
        Status = Target.Buffer ? NtQuerySymbolicLinkObject(Link, &Target, NULL) : STATUS_NO_MEMORY;
        if (NT_SUCCESS(Status))
            Status = Print(Output, L"%c:  %.*s\r\n", Letter, (INT)(Target.Length / sizeof(WCHAR)), Target.Buffer);
        Free(Target.Buffer);
        NtClose(Link);
        return Status;
    }
    if (Equal(Device, L"/d"))
    {
        Status = NtOpenSymbolicLinkObject(&Link, DELETE, &Attributes);
        if (NT_SUCCESS(Status))
        {
            Status = NtMakeTemporaryObject(Link);
            NtClose(Link);
        }
        return Status;
    }
    Status = NativePath(Device, &Target);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = RtlAdjustPrivilege(SE_CREATE_PERMANENT_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    if (NT_SUCCESS(Status))
    {
        Attributes.Attributes |= OBJ_PERMANENT;
        Status = NtCreateSymbolicLinkObject(&Link, SYMBOLIC_LINK_ALL_ACCESS, &Attributes, &Target);
        if (NT_SUCCESS(Status))
            NtClose(Link);
        if (!WasEnabled)
            RtlAdjustPrivilege(SE_CREATE_PERMANENT_PRIVILEGE, FALSE, FALSE, &WasEnabled);
    }
    RtlFreeUnicodeString(&Target);
    return Status;
}

static NTSTATUS
MountCommand(HANDLE Output, ULONG Count, PWSTR *Args)
{
    WCHAR Letter;
    NTSTATUS Status;

    if (Count == 1)
    {
        for (Letter = L'A'; Letter <= L'Z'; ++Letter)
        {
            Status = DriveLink(Output, Letter, NULL);
            if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND && Status != STATUS_OBJECT_PATH_NOT_FOUND)
                return Status;
        }
        return STATUS_SUCCESS;
    }
    Letter = DriveLetter(Args[1]);
    if (Count > 3 || !Letter)
        return STATUS_INVALID_PARAMETER;
    return DriveLink(Output, Letter, Args[2]);
}

static NTSTATUS
DriverCommand(PCWSTR Service, BOOLEAN Load)
{
    UNICODE_STRING Name;
    BOOLEAN WasEnabled;
    NTSTATUS Status;
    PWSTR Path = NULL;

    if (*Service != L'\\')
    {
        Path = CombinePath(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services", Service);
        if (!Path)
            return STATUS_NO_MEMORY;
        Service = Path;
    }
    Status = RtlInitUnicodeStringEx(&Name, Service);
    if (NT_SUCCESS(Status))
        Status = RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    if (NT_SUCCESS(Status))
    {
        Status = Load ? NtLoadDriver(&Name) : NtUnloadDriver(&Name);
        if (!WasEnabled)
            RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, FALSE, FALSE, &WasEnabled);
    }
    Free(Path);
    return Status;
}

static NTSTATUS
ShowSystem(HANDLE Output, PCWSTR Command)
{
    RTL_OSVERSIONINFOW Version;
    SYSTEM_BASIC_INFORMATION Basic;
    SYSTEM_PROCESSOR_INFORMATION Cpu;
    SYSTEM_PERFORMANCE_INFORMATION Perf;
    NTSTATUS Status;
    ULONGLONG PageKiB;

    if (!Equal(Command, L"mem"))
    {
        Version.dwOSVersionInfoSize = sizeof(Version);
        Status = RtlGetVersion(&Version);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = Print(
            Output, L"ReactOS NT %lu.%lu.%lu %s\r\n", Version.dwMajorVersion, Version.dwMinorVersion,
            Version.dwBuildNumber, Version.szCSDVersion);
        if (Equal(Command, L"ver") || !NT_SUCCESS(Status))
            return Status;
    }
    Status = NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Equal(Command, L"sysinfo"))
    {
        Status = NtQuerySystemInformation(SystemProcessorInformation, &Cpu, sizeof(Cpu), NULL);
        if (!NT_SUCCESS(Status))
            return Status;
        Print(
            Output,
            L"Processors: %u  Architecture: %u  Level: %u  Revision: %04x\r\n"
            L"Page size: %lu  Session: %lu  PID: %lu\r\n",
            (UCHAR)Basic.NumberOfProcessors, Cpu.ProcessorArchitecture, Cpu.ProcessorLevel, Cpu.ProcessorRevision,
            Basic.PageSize, NtCurrentPeb()->SessionId, HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess));
    }
    Status = NtQuerySystemInformation(SystemPerformanceInformation, &Perf, sizeof(Perf), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    PageKiB = Basic.PageSize / 1024;
    return Print(
        Output,
        L"Physical: %I64u KiB  Available: %I64u KiB\r\n"
        L"Committed: %I64u KiB  Limit: %I64u KiB\r\n",
        PageKiB * Basic.NumberOfPhysicalPages, PageKiB * Perf.AvailablePages, PageKiB * Perf.CommittedPages,
        PageKiB * Perf.CommitLimit);
}

NTSTATUS
SystemCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    NTSTATUS Status;
    BOOLEAN WasEnabled;
    ULONG Id = MAXULONG;

    if (Equal(Args[0], L"mount"))
        return MountCommand(Io->Output, Count, Args);
    if (Equal(Args[0], L"ps") || Equal(Args[0], L"threads") || Equal(Args[0], L"handles"))
    {
        if (Count > 2 || (Count == 2 && !NT_SUCCESS(Number(Args[1], &Id))))
            return STATUS_INVALID_PARAMETER;
        if (Equal(Args[0], L"handles"))
            return ListHandles(Io->Output, Id);
        return ListProcesses(Io->Output, Equal(Args[0], L"threads"), Id);
    }
    if (Equal(Args[0], L"objdir"))
        return Count > 2 ? STATUS_INVALID_PARAMETER : ListObjects(Io->Output, Count == 2 ? Args[1] : L"\\");
    if (Equal(Args[0], L"load") || Equal(Args[0], L"unload"))
        return Count == 2 ? DriverCommand(Args[1], Equal(Args[0], L"load")) : STATUS_INVALID_PARAMETER;
    if (Count != 1)
        return STATUS_INVALID_PARAMETER;
    if (Equal(Args[0], L"devices"))
        return ListObjects(Io->Output, L"\\Device");
    if (Equal(Args[0], L"drivers"))
        return ListDrivers(Io->Output);
    if (Equal(Args[0], L"shutdown") || Equal(Args[0], L"reboot"))
    {
        Status = RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, TRUE, FALSE, &WasEnabled);
        if (NT_SUCCESS(Status))
        {
            Status = NtShutdownSystem(Equal(Args[0], L"reboot") ? ShutdownReboot : ShutdownPowerOff);
            if (!WasEnabled)
                RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, FALSE, FALSE, &WasEnabled);
        }
        return Status;
    }
    return ShowSystem(Io->Output, Args[0]);
}
