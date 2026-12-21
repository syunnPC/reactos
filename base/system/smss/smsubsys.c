/*
 * PROJECT:         ReactOS Windows-Compatible Session Manager
 * LICENSE:         BSD 2-Clause License
 * FILE:            base/system/smss/smsubsys.c
 * PURPOSE:         Main SMSS Code
 * PROGRAMMERS:     Alex Ionescu
 */

/* INCLUDES *******************************************************************/

#include "smss.h"

#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

RTL_CRITICAL_SECTION SmpKnownSubSysLock;
LIST_ENTRY SmpKnownSubSysHead;
HANDLE SmpWindowsSubSysProcess;
HANDLE SmpWindowsSubSysProcessId;
BOOLEAN RegPosixSingleInstance;
WCHAR InitialCommandBuffer[256];

#define DEFAULT_INITIAL_COMMAND     L"winlogon.exe"
#define DEFAULT_KMODE_SUBSYSTEM     L"\\SystemRoot\\System32\\win32k.sys"

/* FUNCTIONS ******************************************************************/

static NTSTATUS SmpEndSessionProcess(HANDLE Process);

NTSTATUS
NTAPI
SmpCallCsrCreateProcess(IN PSB_API_MSG SbApiMsg,
                        IN USHORT MessageLength,
                        IN HANDLE PortHandle)
{
    NTSTATUS Status;

    /* Initialize the header and send the message to CSRSS */
    SbApiMsg->h.u2.ZeroInit = 0;
    SbApiMsg->h.u1.s1.DataLength = MessageLength + 8;
    SbApiMsg->h.u1.s1.TotalLength = sizeof(SB_API_MSG);
    SbApiMsg->ApiNumber = SbpCreateProcess;
    Status = NtRequestWaitReplyPort(PortHandle, &SbApiMsg->h, &SbApiMsg->h);
    if (NT_SUCCESS(Status)) Status = SbApiMsg->ReturnValue;
    return Status;
}

VOID
NTAPI
SmpDereferenceSubsystem(IN PSMP_SUBSYSTEM SubSystem)
{
    /* Acquire the database lock while we (potentially) destroy this subsystem */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);

    /* Drop the reference and see if it's terminating */
    if (!(--SubSystem->ReferenceCount) && (SubSystem->Terminating))
    {
        /* Close all handles and free it */
        if (SubSystem->Event) NtClose(SubSystem->Event);
        if (SubSystem->ProcessHandle) NtClose(SubSystem->ProcessHandle);
        if (SubSystem->SbApiPort) NtClose(SubSystem->SbApiPort);
        RtlFreeHeap(SmpHeap, 0, SubSystem);
    }

    /* Release the database lock */
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
}

VOID
NTAPI
SmpRemoveSubsystem(IN PSMP_SUBSYSTEM Subsystem, IN NTSTATUS Status)
{
    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    if (!Subsystem->Terminating)
    {
        Subsystem->Terminating = TRUE;
        Subsystem->Status = Status;
        RemoveEntryList(&Subsystem->Entry);
        SmpDeleteSubsystemSessions(Subsystem);
        NtSetEvent(Subsystem->Event, NULL);
        SmpDereferenceSubsystem(Subsystem);
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
}

PSMP_SUBSYSTEM
NTAPI
SmpLocateKnownSubSysByCid(IN PCLIENT_ID ClientId)
{
    PSMP_SUBSYSTEM Subsystem = NULL;
    PLIST_ENTRY NextEntry;

    /* Lock the subsystem database */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);

    /* Loop each subsystem in the database */
    NextEntry = SmpKnownSubSysHead.Flink;
    while (NextEntry != &SmpKnownSubSysHead)
    {
        /* Check if this one matches the client ID and is still valid */
        Subsystem = CONTAINING_RECORD(NextEntry, SMP_SUBSYSTEM, Entry);
        if ((Subsystem->ClientId.UniqueProcess == ClientId->UniqueProcess) &&
            (Subsystem->ClientId.UniqueThread == ClientId->UniqueThread) &&
            !(Subsystem->Terminating))
        {
            /* Add a reference and return it */
            Subsystem->ReferenceCount++;
            break;
        }

        /* Reset the current pointer and keep searching */
        Subsystem = NULL;
        NextEntry = NextEntry->Flink;
    }

    /* Release the lock and return the subsystem we found */
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Subsystem;
}

PSMP_SUBSYSTEM
NTAPI
SmpLocateKnownSubSysByType(IN ULONG MuSessionId,
                           IN ULONG ImageType)
{
    PSMP_SUBSYSTEM Subsystem = NULL;
    PLIST_ENTRY NextEntry;

    /* Lock the subsystem database */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);

    /* Loop each subsystem in the database */
    NextEntry = SmpKnownSubSysHead.Flink;
    while (NextEntry != &SmpKnownSubSysHead)
    {
        /* Check if this one matches the image and uID, and is still valid */
        Subsystem = CONTAINING_RECORD(NextEntry, SMP_SUBSYSTEM, Entry);
        if ((Subsystem->ImageType == ImageType) &&
            !(Subsystem->Terminating) &&
            (Subsystem->MuSessionId == MuSessionId))
        {
            /* Return it referenced for the caller */
            Subsystem->ReferenceCount++;
            break;
        }

        /* Reset the current pointer and keep searching */
        Subsystem = NULL;
        NextEntry = NextEntry->Flink;
    }

    /* Release the lock and return the subsystem we found */
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Subsystem;
}

NTSTATUS
NTAPI
SmpLoadDeferredSubsystem(IN ULONG MuSessionId, IN PUNICODE_STRING Name OPTIONAL, IN ULONG ImageType)
{
    PLIST_ENTRY Entry;
    PSMP_REGISTRY_VALUE Command;

    if (!SmpMinWin && !SmpCheckDuplicateMuSessionId(MuSessionId))
        return STATUS_OBJECT_NAME_NOT_FOUND;

    for (Entry = SmpSubSystemsToDefer.Flink; Entry != &SmpSubSystemsToDefer; Entry = Entry->Flink)
    {
        Command = CONTAINING_RECORD(Entry, SMP_REGISTRY_VALUE, Entry);
        if (Name ? RtlEqualUnicodeString(&Command->Name, Name, TRUE) : Command->ImageType == ImageType)
        {
            return SmpExecuteCommand(&Command->Value, MuSessionId, NULL, SMP_SUBSYSTEM_FLAG);
        }
    }
    return Name ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_NO_SUCH_PACKAGE;
}

NTSTATUS
NTAPI
SmpLoadSubSystem(IN PUNICODE_STRING FileName,
                 IN PUNICODE_STRING Directory,
                 IN PUNICODE_STRING CommandLine,
                 IN ULONG MuSessionId,
                 OUT PHANDLE ProcessId,
                 IN ULONG Flags)
{
    PSMP_SUBSYSTEM Subsystem, NewSubsystem, KnownSubsystem = NULL;
    HANDLE WaitHandles[2];
    PLIST_ENTRY Entry;
    NTSTATUS Status;
    SB_API_MSG SbApiMsg = {0};
    RTL_USER_PROCESS_INFORMATION ProcessInformation = {0};
    LARGE_INTEGER Timeout;
    PSB_CREATE_PROCESS_MSG CreateProcess = &SbApiMsg.u.CreateProcess;

    /* Make sure this is a found subsystem */
    if (Flags & SMP_INVALID_PATH)
    {
        DPRINT1("SMSS: Unable to find subsystem - %wZ\n", FileName);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    /* Don't use a session if the flag is set */
    if (Flags & 0x80) MuSessionId = 0;

    /* Each registry command has stable storage for the lifetime of SMSS. */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    for (Entry = SmpKnownSubSysHead.Flink; Entry != &SmpKnownSubSysHead; Entry = Entry->Flink)
    {
        Subsystem = CONTAINING_RECORD(Entry, SMP_SUBSYSTEM, Entry);
        if (Subsystem->MuSessionId != MuSessionId || Subsystem->CommandLine != CommandLine)
            continue;

        Subsystem->ReferenceCount++;
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        Status = NtWaitForSingleObject(Subsystem->Event, FALSE, NULL);
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
        if (Status == STATUS_WAIT_0)
        {
            Status = Subsystem->Status;
            if (NT_SUCCESS(Status) && ProcessId)
                *ProcessId = Subsystem->ClientId.UniqueProcess;
        }
        SmpDereferenceSubsystem(Subsystem);
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        return Status;
    }

    /* Allocate a new subsystem! */
    NewSubsystem = RtlAllocateHeap(SmpHeap, SmBaseTag | HEAP_ZERO_MEMORY, sizeof(SMP_SUBSYSTEM));
    if (!NewSubsystem)
    {
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        return STATUS_NO_MEMORY;
    }

    /* The list and the thread starting the server each own a reference. */
    NewSubsystem->ReferenceCount = 2;
    NewSubsystem->MuSessionId = MuSessionId;
    NewSubsystem->CommandLine = CommandLine;
    NewSubsystem->Status = STATUS_PENDING;

    /* Create the event we'll be waiting on for initialization */
    Status = NtCreateEvent(&NewSubsystem->Event,
                           EVENT_ALL_ACCESS,
                           NULL,
                           NotificationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(SmpHeap, 0, NewSubsystem);
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        return Status;
    }

    /* Insert the subsystem and release the lock. It can now be found */
    InsertTailList(&SmpKnownSubSysHead, &NewSubsystem->Entry);
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);

    /* The OS/2 and POSIX subsystems are actually Windows applications! */
    if (Flags & (SMP_POSIX_FLAG | SMP_OS2_FLAG))
    {
        /* Locate the Windows subsystem for this session */
        KnownSubsystem = SmpLocateKnownSubSysByType(MuSessionId,
                                                    IMAGE_SUBSYSTEM_WINDOWS_GUI);
        if (!KnownSubsystem)
        {
            DPRINT1("SMSS: SmpLoadSubSystem - SmpLocateKnownSubSysByType Failed\n");
            Status = STATUS_NO_SUCH_PACKAGE;
            goto Cleanup;
        }

        /* Fill out all the process details and call CSRSS to launch it */
        CreateProcess->In.ImageName = FileName;
        CreateProcess->In.CurrentDirectory = Directory;
        CreateProcess->In.CommandLine = CommandLine;
        CreateProcess->In.DllPath = SmpDefaultLibPath.Length ?
                                    &SmpDefaultLibPath : NULL;
        CreateProcess->In.Flags = Flags | SMP_DEFERRED_FLAG;
        CreateProcess->In.DebugFlags = SmpDebug;
        Status = SmpCallCsrCreateProcess(&SbApiMsg,
                                         sizeof(*CreateProcess),
                                         KnownSubsystem->SbApiPort);
        if (!NT_SUCCESS(Status))
        {
            /* Handle failures */
            DPRINT1("SMSS: SmpLoadSubSystem - SmpCallCsrCreateProcess Failed with  Status %lx\n",
                    Status);
            goto Cleanup;
        }

        /* Save the process information we'll need for the create session */
        ProcessInformation.ProcessHandle = CreateProcess->Out.ProcessHandle;
        ProcessInformation.ThreadHandle = CreateProcess->Out.ThreadHandle;
        ProcessInformation.ClientId = CreateProcess->Out.ClientId;
        ProcessInformation.ImageInformation.SubSystemType = CreateProcess->Out.SubsystemType;
    }
    else
    {
        /* Environment servers implemented as native images start directly. */
        Status = SmpExecuteImage(FileName,
                                 Directory,
                                 CommandLine,
                                 MuSessionId,
                                 Flags | SMP_DEFERRED_FLAG,
                                 &ProcessInformation);
        if (!NT_SUCCESS(Status))
        {
            /* Handle failures */
            DPRINT1("SMSS: SmpLoadSubSystem - SmpExecuteImage Failed with  Status %lx\n",
                    Status);
            goto Cleanup;
        }
    }

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    NewSubsystem->ProcessHandle = ProcessInformation.ProcessHandle;
    NewSubsystem->ClientId = ProcessInformation.ClientId;
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);

    if (SmpMinWin && ProcessInformation.ImageInformation.SubSystemType != IMAGE_SUBSYSTEM_NATIVE)
        Status = STATUS_INVALID_IMAGE_FORMAT;
    else
        Status = SmpSbCreateSession(MuSessionId, &ProcessInformation, NULL);
    if (!NT_SUCCESS(Status))
        goto Terminate;

    /* A server may exit before it ever calls SmConnectToSm. */
    WaitHandles[0] = ProcessInformation.ProcessHandle;
    WaitHandles[1] = NewSubsystem->Event;
    Timeout.QuadPart = -600000000;
    Status = NtWaitForMultipleObjects(
        ARRAYSIZE(WaitHandles), WaitHandles, WaitAny, FALSE, (MuSessionId || SmpMinWin) ? &Timeout : NULL);
    if (Status == STATUS_WAIT_1)
    {
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
        Status = NewSubsystem->Status;
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    }
    else if (Status == STATUS_TIMEOUT)
    {
        Status = STATUS_IO_TIMEOUT;
    }
    else if (NT_SUCCESS(Status))
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
    }
    if (!NT_SUCCESS(Status))
        goto Terminate;

    if (NewSubsystem->ImageType == IMAGE_SUBSYSTEM_WINDOWS_GUI)
    {
        if (ProcessId)
            *ProcessId = ProcessInformation.ClientId.UniqueProcess;
        if (!SmpMinWin && !MuSessionId)
        {
            Status = NtDuplicateObject(
                NtCurrentProcess(), ProcessInformation.ProcessHandle, NtCurrentProcess(), &SmpWindowsSubSysProcess, 0,
                0, DUPLICATE_SAME_ACCESS);
            if (!NT_SUCCESS(Status))
                goto Terminate;
            SmpWindowsSubSysProcessId = ProcessInformation.ClientId.UniqueProcess;
        }
    }
    NtClose(ProcessInformation.ThreadHandle);
    goto Cleanup;

Terminate:
    SmpEndSessionProcess(ProcessInformation.ProcessHandle);
    NtClose(ProcessInformation.ThreadHandle);

Cleanup:
    if (KnownSubsystem) SmpDereferenceSubsystem(KnownSubsystem);
    if (!NT_SUCCESS(Status))
        SmpRemoveSubsystem(NewSubsystem, Status);
    SmpDereferenceSubsystem(NewSubsystem);
    return Status;
}

typedef struct _SMP_MU_SESSION
{
    LIST_ENTRY Entry;
    ULONG Id;
    HANDLE Directory;
    HANDLE BaseNamedObjects;
    HANDLE InitialProcess;
} SMP_MU_SESSION, *PSMP_MU_SESSION;

static LIST_ENTRY SmpMuSessions = {&SmpMuSessions, &SmpMuSessions};
RTL_CRITICAL_SECTION SmpMuSessionLock;

static NTSTATUS
SmpCreateSessionDirectories(PSMP_MU_SESSION Session)
{
    WCHAR Buffer[16];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    RtlStringCchPrintfW(Buffer, ARRAYSIZE(Buffer), L"%lu", Session->Id);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, SmpSessionsObjectDirectory,
                               SmpPrimarySecurityDescriptor);
    Status = NtCreateDirectoryObject(&Session->Directory, DIRECTORY_ALL_ACCESS, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlInitUnicodeString(&Name, L"BaseNamedObjects");
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, Session->Directory,
                               SmpLiberalSecurityDescriptor);
    return NtCreateDirectoryObject(&Session->BaseNamedObjects, DIRECTORY_ALL_ACCESS, &Attributes);
}

static NTSTATUS
SmpCreateSessionSpace(PULONG SessionId)
{
    NTSTATUS Status;
    PVOID State;

    Status = SmpAcquirePrivilege(SE_LOAD_DRIVER_PRIVILEGE, &State);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtSetSystemInformation(SystemSessionCreate, SessionId, sizeof(*SessionId));
    if (NT_SUCCESS(Status))
        AttachedSessionId = *SessionId;
    SmpReleasePrivilege(State);
    return Status;
}

NTSTATUS
NTAPI
SmpDetachSession(VOID)
{
    NTSTATUS Status;
    PVOID State;

    if (AttachedSessionId == MAXULONG)
        return STATUS_SUCCESS;
    Status = SmpAcquirePrivilege(SE_LOAD_DRIVER_PRIVILEGE, &State);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtSetSystemInformation(SystemSessionDetach, &AttachedSessionId, sizeof(AttachedSessionId));
    if (NT_SUCCESS(Status))
        AttachedSessionId = MAXULONG;
    SmpReleasePrivilege(State);
    return Status;
}

static NTSTATUS
SmpLoadRequiredSubsystems(ULONG MuSessionId, PHANDLE ProcessId)
{
    PLIST_ENTRY Entry;
    PSMP_REGISTRY_VALUE Command;
    UNICODE_STRING Driver = RTL_CONSTANT_STRING(DEFAULT_KMODE_SUBSYSTEM);
    NTSTATUS Status;
    PVOID State;
    ULONG Flags;

    *ProcessId = NULL;
    /* Subsequent sessions inherit the registered Win32k entry points. */
    if (!MuSessionId && (!SmpMinWin || SmpWindowsRequired))
    {
        for (Entry = SmpSubSystemList.Flink; Entry != &SmpSubSystemList; Entry = Entry->Flink)
        {
            Command = CONTAINING_RECORD(Entry, SMP_REGISTRY_VALUE, Entry);
            if (_wcsicmp(Command->Name.Buffer, L"Kmode"))
                continue;

            Status = SmpAcquirePrivilege(SE_LOAD_DRIVER_PRIVILEGE, &State);
            if (!NT_SUCCESS(Status))
                return Status;
            Status = NtSetSystemInformation(SystemExtendServiceTableInformation, &Driver, sizeof(Driver));
            SmpReleasePrivilege(State);
            if (!NT_SUCCESS(Status))
                return Status;
            break;
        }
    }

    for (Entry = SmpSubSystemsToLoad.Flink; Entry != &SmpSubSystemsToLoad; Entry = Entry->Flink)
    {
        Command = CONTAINING_RECORD(Entry, SMP_REGISTRY_VALUE, Entry);
        Flags = SMP_SUBSYSTEM_FLAG;
        if (!_wcsicmp(Command->Name.Buffer, L"Debug"))
            Flags |= SMP_DEBUG_FLAG;
        else if (!_wcsicmp(Command->Name.Buffer, L"Windows"))
            Flags |= SMP_WINDOWS_FLAG;

        Status = SmpExecuteCommand(&Command->Value, MuSessionId, ProcessId, Flags);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
SmpEndSessionProcess(HANDLE Process)
{
    ULONG Critical;
    NTSTATUS Status;
    PVOID State;

    /* Session servers can opt into break-on-termination during startup. */
    Status = NtQueryInformationProcess(Process, ProcessBreakOnTermination, &Critical, sizeof(Critical), NULL);
    if (NT_SUCCESS(Status) && Critical)
    {
        Status = SmpAcquirePrivilege(SE_DEBUG_PRIVILEGE, &State);
        if (!NT_SUCCESS(Status))
            return Status;
        Critical = FALSE;
        Status = NtSetInformationProcess(Process, ProcessBreakOnTermination, &Critical, sizeof(Critical));
        SmpReleasePrivilege(State);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Status = NtTerminateProcess(Process, STATUS_PROCESS_IS_TERMINATING);
    if (NT_SUCCESS(Status) || Status == STATUS_PROCESS_IS_TERMINATING)
        return NtWaitForSingleObject(Process, FALSE, NULL);
    return Status;
}

/* A session can also contain descendants of the initial command and servers.
 * Query each live process handle because the system snapshot may be stale. */
static NTSTATUS
SmpEndSessionChildren(ULONG SessionId)
{
    PSYSTEM_PROCESS_INFORMATION Info;
    PVOID Buffer;
    ULONG Size = 0x10000, Needed, Id;
    OBJECT_ATTRIBUTES Attributes;
    CLIENT_ID ClientId = {0};
    HANDLE Process;
    NTSTATUS Status;
    BOOLEAN Found;
    LARGE_INTEGER Poll = {{0}};

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    do
    {
        Buffer = RtlAllocateHeap(SmpHeap, HEAP_ZERO_MEMORY, Size);
        if (!Buffer)
            return STATUS_NO_MEMORY;
        Status = NtQuerySystemInformation(SystemProcessInformation, Buffer, Size, &Needed);
        if (Status == STATUS_INFO_LENGTH_MISMATCH)
        {
            RtlFreeHeap(SmpHeap, 0, Buffer);
            Size = Needed + 0x10000;
            continue;
        }
        if (!NT_SUCCESS(Status))
        {
            RtlFreeHeap(SmpHeap, 0, Buffer);
            return Status;
        }

        Found = FALSE;
        Info = Buffer;
        for (;;)
        {
            ClientId.UniqueProcess = Info->UniqueProcessId;
            if (Info->NumberOfThreads && ClientId.UniqueProcess &&
                NT_SUCCESS(NtOpenProcess(&Process, PROCESS_QUERY_INFORMATION | PROCESS_TERMINATE |
                                         PROCESS_SET_INFORMATION | SYNCHRONIZE, &Attributes, &ClientId)))
            {
                if (NT_SUCCESS(SmpGetProcessMuSessionId(Process, &Id)) && Id == SessionId &&
                    NtWaitForSingleObject(Process, FALSE, &Poll) == STATUS_TIMEOUT)
                {
                    Status = SmpEndSessionProcess(Process);
                    Found = TRUE;
                }
                NtClose(Process);
                if (!NT_SUCCESS(Status))
                    break;
            }
            if (!Info->NextEntryOffset)
                break;
            Info = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset);
        }
        RtlFreeHeap(SmpHeap, 0, Buffer);
        if (!NT_SUCCESS(Status) || !Found)
            return Status;
    } while (TRUE);
}

static NTSTATUS
SmpDestroyMuSession(PSMP_MU_SESSION Session)
{
    PSMP_SUBSYSTEM Server;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS, Result;

    if (Session->InitialProcess)
    {
        Status = SmpEndSessionProcess(Session->InitialProcess);
        NtClose(Session->InitialProcess);
    }

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    for (;;)
    {
        for (Entry = SmpKnownSubSysHead.Blink; Entry != &SmpKnownSubSysHead; Entry = Entry->Blink)
        {
            Server = CONTAINING_RECORD(Entry, SMP_SUBSYSTEM, Entry);
            if (Server->MuSessionId == Session->Id)
                break;
        }
        if (Entry == &SmpKnownSubSysHead)
            break;

        ++Server->ReferenceCount;
        SmpRemoveSubsystem(Server, STATUS_PROCESS_IS_TERMINATING);
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        if (Server->ProcessHandle)
        {
            Result = SmpEndSessionProcess(Server->ProcessHandle);
            if (!NT_SUCCESS(Result))
                Status = Result;
        }
        SmpDereferenceSubsystem(Server);
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);

    Result = SmpEndSessionChildren(Session->Id);
    if (!NT_SUCCESS(Result))
        Status = Result;
    if (Session->BaseNamedObjects)
        NtClose(Session->BaseNamedObjects);
    if (Session->Directory)
        NtClose(Session->Directory);
    RtlFreeHeap(SmpHeap, 0, Session);
    return Status;
}

NTSTATUS
NTAPI
SmpStartMuSession(PSM_START_CSR_MSG Request)
{
    PSMP_MU_SESSION Session;
    PSMP_REGISTRY_VALUE Command;
    UNICODE_STRING InitialCommand;
    NTSTATUS Status, DetachStatus;

    Session = RtlAllocateHeap(SmpHeap, HEAP_ZERO_MEMORY, sizeof(*Session));
    if (!Session)
        return STATUS_NO_MEMORY;

    if (Request->Length)
    {
        InitialCommand.Length = InitialCommand.MaximumLength = (USHORT)Request->Length;
        InitialCommand.Buffer = Request->Buffer;
    }
    else if (!IsListEmpty(&SmpExecuteList))
    {
        Command = CONTAINING_RECORD(SmpExecuteList.Blink, SMP_REGISTRY_VALUE, Entry);
        InitialCommand = Command->Name;
    }
    else
        RtlInitUnicodeString(&InitialCommand, DEFAULT_INITIAL_COMMAND);

    /* Session attachment is process-wide. Serialize it with other SM launches. */
    RtlEnterCriticalSection(&SmpMuSessionLock);
    Status = SmpCreateSessionSpace(&Session->Id);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(SmpHeap, 0, Session);
        goto Done;
    }

    if (!Session->Id)
    {
        SmpDetachSession();
        RtlFreeHeap(SmpHeap, 0, Session);
        Status = STATUS_BAD_LOGON_SESSION_STATE;
        goto Done;
    }

    Status = SmpCreateSessionDirectories(Session);
    if (NT_SUCCESS(Status))
        Status = SmpLoadRequiredSubsystems(Session->Id, &Request->WindowsSubSysProcessId);
    if (NT_SUCCESS(Status))
        Status = SmpExecuteInitialCommand(Session->Id, &InitialCommand, &Session->InitialProcess,
                                          &Request->SmpInitialCommandProcessId);

    DetachStatus = SmpDetachSession();
    if (NT_SUCCESS(Status))
        Status = DetachStatus;
    if (NT_SUCCESS(Status))
    {
        Request->MuSessionId = Session->Id;
        InsertTailList(&SmpMuSessions, &Session->Entry);
    }
    else
        SmpDestroyMuSession(Session);
Done:
    RtlLeaveCriticalSection(&SmpMuSessionLock);
    return Status;
}

NTSTATUS
NTAPI
SmpStopMuSession(ULONG Id)
{
    PLIST_ENTRY Entry;
    PSMP_MU_SESSION Session;
    NTSTATUS Status = STATUS_NOT_FOUND;

    if (!Id)
        return STATUS_ACCESS_DENIED;
    RtlEnterCriticalSection(&SmpMuSessionLock);
    for (Entry = SmpMuSessions.Flink; Entry != &SmpMuSessions; Entry = Entry->Flink)
    {
        Session = CONTAINING_RECORD(Entry, SMP_MU_SESSION, Entry);
        if (Session->Id != Id)
            continue;
        RemoveEntryList(Entry);
        Status = SmpDestroyMuSession(Session);
        break;
    }
    RtlLeaveCriticalSection(&SmpMuSessionLock);
    return Status;
}

NTSTATUS
NTAPI
SmpLoadSubSystemsForMuSession(IN PULONG MuSessionId,
                              OUT PHANDLE ProcessId,
                              IN PUNICODE_STRING InitialCommand)
{
    NTSTATUS Status = STATUS_SUCCESS, Status2;
    PSMP_REGISTRY_VALUE RegEntry;
    PLIST_ENTRY NextEntry;
    LARGE_INTEGER Timeout;

    /* Write a few last registry keys with the boot partition information */
    SmpTranslateSystemPartitionInformation();

    /* Process "SetupExecute" values */
    NextEntry = SmpSetupExecuteList.Flink;
    while (NextEntry != &SmpSetupExecuteList)
    {
        /* Execute each one and move on */
        RegEntry = CONTAINING_RECORD(NextEntry, SMP_REGISTRY_VALUE, Entry);
        SmpExecuteCommand(&RegEntry->Name, 0, NULL, 0);
        NextEntry = NextEntry->Flink;
    }

    /* Reserve session zero even when the native profile has no Win32k server. */
    Status = SmpCreateSessionSpace(MuSessionId);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SmpLoadRequiredSubsystems(*MuSessionId, ProcessId);
    if (!NT_SUCCESS(Status))
    {
        SmpDetachSession();
        return Status;
    }

    if (SmpMinWin)
    {
        /* Reserve the last Execute entry for the session supervisor. */
        if (IsListEmpty(&SmpExecuteList))
            return STATUS_OBJECT_NAME_NOT_FOUND;

        for (NextEntry = SmpExecuteList.Flink; NextEntry != SmpExecuteList.Blink; NextEntry = NextEntry->Flink)
        {
            RegEntry = CONTAINING_RECORD(NextEntry, SMP_REGISTRY_VALUE, Entry);
            SmpExecuteCommand(&RegEntry->Name, *MuSessionId, NULL, 0);
        }
        RegEntry = CONTAINING_RECORD(NextEntry, SMP_REGISTRY_VALUE, Entry);
        *InitialCommand = RegEntry->Name;
        *ProcessId = NULL;
        return STATUS_SUCCESS;
    }

    /* Process the "Execute" list now */
    NextEntry = SmpExecuteList.Blink;
    if (NextEntry != &SmpExecuteList)
    {
        /* Get the custom initial command */
        RegEntry = CONTAINING_RECORD(NextEntry, SMP_REGISTRY_VALUE, Entry);

        /* Write the initial command and wait for 5 seconds (why??!) */
        *InitialCommand = RegEntry->Name;
        Timeout.QuadPart = -50000000;
        NtDelayExecution(FALSE, &Timeout);
    }
    else
    {
        /* Use the default initial command (Winlogon) */
        RtlInitUnicodeString(InitialCommand, DEFAULT_INITIAL_COMMAND);
        InitialCommandBuffer[0] = UNICODE_NULL;

        /* Check if there is a debugger for it */
        Status2 = LdrQueryImageFileExecutionOptions(InitialCommand,
                                                    L"Debugger",
                                                    REG_SZ,
                                                    InitialCommandBuffer,
                                                    sizeof(InitialCommandBuffer) -
                                                    InitialCommand->Length,
                                                    NULL);
        if ((NT_SUCCESS(Status2)) && (InitialCommandBuffer[0]))
        {
            /* Set up the debugger string */
            RtlStringCbCatW(InitialCommandBuffer, sizeof(InitialCommandBuffer), L" ");
            RtlStringCbCatW(InitialCommandBuffer, sizeof(InitialCommandBuffer), InitialCommand->Buffer);
            RtlInitUnicodeString(InitialCommand, InitialCommandBuffer);
        }
    }

    /* Finally check if there was a custom initial command */
    NextEntry = SmpExecuteList.Flink;
    while (NextEntry != &SmpExecuteList)
    {
        /* Execute each one */
        RegEntry = CONTAINING_RECORD(NextEntry, SMP_REGISTRY_VALUE, Entry);
        SmpExecuteCommand(&RegEntry->Name, *MuSessionId, NULL, 0);
        NextEntry = NextEntry->Flink;
    }

    /* Return status */
    return Status;
}
