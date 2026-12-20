/*
 * PROJECT:     ReactOS Session Manager Tests
 * LICENSE:     BSD-2-Clause
 * PURPOSE:     Native SB server and concurrent deferred activation tests
 */

#include "../smss.h"

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("smtest: FAILED line %u: %s\n", __LINE__, #Expression); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static UNICODE_STRING DoneName = RTL_CONSTANT_STRING(L"\\SmForeignDone");

static VOID
TestOwner(HANDLE Sm, HANDLE Listener, HANDLE Connection)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\smmissing.exe");
    PRTL_USER_PROCESS_PARAMETERS Params;
    RTL_USER_PROCESS_INFORMATION Child = {0};
    SB_API_MSG Message;
    ULONG Id, i;
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -100000000;
    for (i = 0; i < 3; ++i)
    {
        Check(NT_SUCCESS(RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &Image, NULL, NULL, NULL, NULL, NULL)));
        Child.Size = sizeof(Child);
        Check(NT_SUCCESS(RtlCreateUserProcess(
            &Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Child)));
        RtlDestroyProcessParameters(Params);
        Check(NT_SUCCESS(SmCreateForeignSession(Sm, &Child, &Id)));
        Check(Id != 0);
        NtClose(Child.ThreadHandle);
        if (i == 0)
        {
            Check(NT_SUCCESS(NtReplyWaitReceivePort(Listener, NULL, NULL, &Message.h)));
            Check(Message.h.u2.s2.Type == LPC_REQUEST && Message.ApiNumber == SbpForeignSessionComplete);
            Check(Message.u.ForeignSessionComplete.SessionId == Id);
            Message.ReturnValue = STATUS_SUCCESS;
            Check(NT_SUCCESS(NtReplyPort(Connection, &Message.h)));
            Check(SmTerminateForeignSession(Sm, Id) == STATUS_NOT_FOUND);
        }
        else if (i == 1)
        {
            Check(SmSessionComplete(Sm, Id, STATUS_SUCCESS) == STATUS_ACCESS_DENIED);
            Check(NT_SUCCESS(SmTerminateForeignSession(Sm, Id)));
            Check(SmTerminateForeignSession(Sm, Id) == STATUS_NOT_FOUND);
        }
        else
        {
            /* Abandon a live session. The peer must receive a terminate request. */
            NtClose(Sm);
        }
        Check(NtWaitForSingleObject(Child.ProcessHandle, FALSE, &Timeout) == STATUS_WAIT_0);
        NtClose(Child.ProcessHandle);
    }
    DbgPrint("smtest: foreign passed\n");
}

typedef struct _START_REQUEST
{
    HANDLE Port;
    HANDLE Pid;
    ULONG Id;
} START_REQUEST;

static ULONG NTAPI
StartSession(PVOID Context)
{
    START_REQUEST *Request = Context;
    UNICODE_STRING Command = RTL_CONSTANT_STRING(L"smtest.exe /hold");
    HANDLE Server;

    Check(NT_SUCCESS(SmStartCsr(Request->Port, &Request->Id, &Command, &Server, &Request->Pid)));
    RtlExitUserThread(STATUS_SUCCESS);
    return 0;
}

static VOID
TestSessions(VOID)
{
    UNICODE_STRING Name;
    UNICODE_STRING Missing = RTL_CONSTANT_STRING(L"nosuchsmcommand.exe");
    START_REQUEST Requests[2] = {0};
    HANDLE Port, Server, Pid, Directory, Child[2], Ready, Threads[2];
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Timeout;
    CLIENT_ID Cid = {0};
    WCHAR Buffer[80];
    ULONG Id, i, Actual;

    Timeout.QuadPart = -150000000;
    Check(NT_SUCCESS(SmConnectToSm(NULL, NULL, 0, &Port)));
    Check(SmTerminateForeignSession(Port, 1) == STATUS_ACCESS_DENIED);
    Check(!NT_SUCCESS(SmStopCsr(Port, 0)));
    Check(SmStartCsr(Port, &Id, &Missing, &Server, &Pid) == STATUS_OBJECT_NAME_NOT_FOUND);
    RtlInitUnicodeString(&Name, L"\\SmTestChildReady");
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreateSemaphore(&Ready, SEMAPHORE_ALL_ACCESS, &Attributes, 0, ARRAYSIZE(Requests))));
    for (i = 0; i < ARRAYSIZE(Requests); ++i)
    {
        Requests[i].Port = Port;
        Check(NT_SUCCESS(RtlCreateUserThread(
            NtCurrentProcess(), NULL, FALSE, 0, 0, 0, StartSession, &Requests[i], &Threads[i], NULL)));
    }
    for (i = 0; i < ARRAYSIZE(Requests); ++i)
    {
        Check(NtWaitForSingleObject(Threads[i], FALSE, &Timeout) == STATUS_WAIT_0);
        NtClose(Threads[i]);
        Id = Requests[i].Id;
        Check(Id && Requests[i].Pid && (!i || Requests[0].Id != Id));
        Check(NtWaitForSingleObject(Ready, FALSE, &Timeout) == STATUS_WAIT_0);
        _snwprintf(Buffer, ARRAYSIZE(Buffer), L"\\Sessions\\%lu\\BaseNamedObjects", Id);
        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
        Check(NT_SUCCESS(NtOpenDirectoryObject(&Directory, DIRECTORY_QUERY, &Attributes)));
        NtClose(Directory);
        Cid.UniqueProcess = Requests[i].Pid;
        InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
        Check(NT_SUCCESS(NtOpenProcess(&Child[i], PROCESS_QUERY_INFORMATION | SYNCHRONIZE, &Attributes, &Cid)));
        Check(NT_SUCCESS(NtQueryInformationProcess(Child[i], ProcessSessionInformation, &Actual, sizeof(Actual), NULL)));
        Check(Actual == Id);
    }
    for (i = 0; i < ARRAYSIZE(Requests); ++i)
    {
        LARGE_INTEGER Poll = {{0}};
        Id = Requests[i].Id;
        Check(NtWaitForSingleObject(Child[i], FALSE, &Poll) == STATUS_TIMEOUT);
        Check(NT_SUCCESS(SmStopCsr(Port, Id)));
        Check(NtWaitForSingleObject(Child[i], FALSE, &Timeout) == STATUS_WAIT_0);
        NtClose(Child[i]);
        Check(SmStopCsr(Port, Id) == STATUS_NOT_FOUND);
        _snwprintf(Buffer, ARRAYSIZE(Buffer), L"\\Sessions\\%lu\\BaseNamedObjects", Id);
        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
        Check(!NT_SUCCESS(NtOpenDirectoryObject(&Directory, DIRECTORY_QUERY, &Attributes)));
    }
    NtClose(Ready);
    DbgPrint("smtest: sessions passed\n");
    NtClose(Port);
}

static VOID
TestForeignSessions(VOID)
{
    UNICODE_STRING Remote = RTL_CONSTANT_STRING(L"Remote");
    UNICODE_STRING Owner = RTL_CONSTANT_STRING(L"Owner");
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Timeout;
    HANDLE Port, Done;

    Timeout.QuadPart = -150000000;
    Check(NT_SUCCESS(SmConnectToSm(NULL, NULL, 0, &Port)));
    InitializeObjectAttributes(&Attributes, &DoneName, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreateEvent(&Done, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE)));
    Check(NT_SUCCESS(SmLoadDeferedSubsystem(Port, &Remote)));
    Check(NT_SUCCESS(SmLoadDeferedSubsystem(Port, &Owner)));
    Check(NtWaitForSingleObject(Done, FALSE, &Timeout) == STATUS_WAIT_0);
    NtClose(Done);
    NtClose(Port);
}

static VOID
Serve(PCWSTR Mode)
{
    PROCESS_BASIC_INFORMATION Parent, Child;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    WCHAR Buffer[64];
    HANDLE Listener, Connection, Sm;
    SB_API_MSG Message;
    PSB_CREATE_SESSION_MSG Session = &Message.u.CreateSession;
    PRTL_USER_PROCESS_INFORMATION Process = &Session->ProcessInfo;
    NTSTATUS Status;
    ULONG Suspended, MuSessionId;
    BOOLEAN Rejected = FALSE, Completed = FALSE;
    HANDLE Foreign = NULL, Done;
    ULONG ForeignId = 0, Terminated = 0;
    ULONG Type = wcsstr(Mode, L"/second") ? IMAGE_SUBSYSTEM_EFI_APPLICATION : IMAGE_SUBSYSTEM_POSIX_CUI;

    Check(NT_SUCCESS(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Parent, sizeof(Parent), NULL)));
    _snwprintf(Buffer, ARRAYSIZE(Buffer), L"\\SmTest%p", NtCurrentTeb()->ClientId.UniqueProcess);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreatePort(&Listener, &Attributes, sizeof(SB_CONNECTION_INFO), sizeof(Message), 0)));
    if (wcsstr(Mode, L"/owner"))
        Type = IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER;
    if (wcsstr(Mode, L"/disconnect") || wcsstr(Mode, L"/remote"))
        Type = IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER;
    if (wcsstr(Mode, L"/broken"))
    {
        Type = IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER;
        RtlInitUnicodeString(&Name, L"\\MissingSmTestPort");
    }
    Status = SmConnectToSm(&Name, Listener, Type, &Sm);
    if (wcsstr(Mode, L"/duplicate"))
    {
        Check(!NT_SUCCESS(Status));
        return;
    }
    Check(NT_SUCCESS(Status));
    Check(NT_SUCCESS(NtListenPort(Listener, &Message.h)));
    Check(Message.h.ClientId.UniqueProcess == (HANDLE)Parent.InheritedFromUniqueProcessId);
    Check(NT_SUCCESS(NtAcceptConnectPort(&Connection, NULL, &Message.h, TRUE, NULL, NULL)));
    Check(NT_SUCCESS(NtCompleteConnectPort(Connection)));
    DbgPrint("smtest: ready %lu pid %p\n", Type, NtCurrentTeb()->ClientId.UniqueProcess);
    if (wcsstr(Mode, L"/owner"))
    {
        TestOwner(Sm, Listener, Connection);
        InitializeObjectAttributes(&Attributes, &DoneName, 0, NULL, NULL);
        Check(NT_SUCCESS(NtOpenEvent(&Done, EVENT_MODIFY_STATE, &Attributes)));
        NtSetEvent(Done, NULL);
        NtClose(Done);
        return;
    }
    for (;;)
    {
        Check(NT_SUCCESS(NtReplyWaitReceivePort(Listener, NULL, NULL, &Message.h)));
        if (Message.h.u2.s2.Type == LPC_PORT_CLOSED)
            break;
        Check(Message.h.u2.s2.Type == LPC_REQUEST);
        Check(Message.h.ClientId.UniqueProcess == (HANDLE)Parent.InheritedFromUniqueProcessId);
        if (Message.ApiNumber == SbpTerminateSession)
        {
            Check(Foreign && Message.u.TerminateSession.SessionId == ForeignId);
            Check(NT_SUCCESS(NtTerminateProcess(Foreign, STATUS_CANCELLED)));
            NtClose(Foreign);
            Foreign = NULL;
            Message.ReturnValue = STATUS_SUCCESS;
            Check(NT_SUCCESS(NtReplyPort(Connection, &Message.h)));
            if (++Terminated == 2)
                break;
            continue;
        }
        Check(Message.ApiNumber == SbpCreateSession);
        Check(Process->ImageInformation.SubSystemType == Type);
        Check(NT_SUCCESS(
            NtQueryInformationProcess(Process->ProcessHandle, ProcessBasicInformation, &Child, sizeof(Child), NULL)));
        Check((HANDLE)Child.UniqueProcessId == Process->ClientId.UniqueProcess);
        Check(NT_SUCCESS(NtQueryInformationProcess(
            Process->ProcessHandle, ProcessSessionInformation, &MuSessionId, sizeof(MuSessionId), NULL)));
        Check(MuSessionId == NtCurrentPeb()->SessionId);
        if (wcsstr(Mode, L"/remote"))
        {
            Foreign = Process->ProcessHandle;
            ForeignId = Session->SessionId;
            if (!Completed)
                Check(NT_SUCCESS(NtResumeThread(Process->ThreadHandle, NULL)));
            NtClose(Process->ThreadHandle);
            Message.ReturnValue = STATUS_SUCCESS;
            Check(NT_SUCCESS(NtReplyPort(Connection, &Message.h)));
            if (!Completed)
            {
                Check(NtWaitForSingleObject(Foreign, FALSE, NULL) == STATUS_WAIT_0);
                NtClose(Foreign);
                Foreign = NULL;
                Check(SmTerminateForeignSession(Sm, ForeignId) == STATUS_ACCESS_DENIED);
                Check(NT_SUCCESS(SmSessionComplete(Sm, ForeignId, STATUS_SUCCESS)));
                Completed = TRUE;
            }
            continue;
        }
        if (Type == IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER)
        {
            if (Rejected)
                break;
            Message.ReturnValue = STATUS_CANCELLED;
            Check(NT_SUCCESS(NtReplyPort(Connection, &Message.h)));
            Rejected = TRUE;
            continue;
        }
        Check(NT_SUCCESS(NtResumeThread(Process->ThreadHandle, &Suspended)));
        Check(Suspended == 1);
        NtClose(Process->ThreadHandle);
        Message.ReturnValue = STATUS_SUCCESS;
        Check(NT_SUCCESS(NtReplyPort(Connection, &Message.h)));
        Check(NtWaitForSingleObject(Process->ProcessHandle, FALSE, NULL) == STATUS_WAIT_0);
        Check(NT_SUCCESS(
            NtQueryInformationProcess(Process->ProcessHandle, ProcessBasicInformation, &Child, sizeof(Child), NULL)));
        NtClose(Process->ProcessHandle);
        Check(Child.ExitStatus == (NTSTATUS)Type);
        Check(NT_SUCCESS(SmSessionComplete(Sm, Session->SessionId, Child.ExitStatus)));
        Check(!NT_SUCCESS(SmSessionComplete(Sm, Session->SessionId, Child.ExitStatus)));
        DbgPrint("smtest: complete %lu session %lu exit %lx\n", Type, Session->SessionId, Child.ExitStatus);
    }
}

static ULONG NTAPI
Load(PVOID Port)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"Second");
    RtlExitUserThread(SmLoadDeferedSubsystem(Port, &Name));
    return 0;
}

static VOID
TestActivation(VOID)
{
    HANDLE Port, Threads[4];
    UNICODE_STRING Duplicate = RTL_CONSTANT_STRING(L"Duplicate");
    UNICODE_STRING Broken = RTL_CONSTANT_STRING(L"Broken");
    UNICODE_STRING Missing = RTL_CONSTANT_STRING(L"Missing");
    THREAD_BASIC_INFORMATION Info;
    ULONG i;

    Check(NT_SUCCESS(SmConnectToSm(NULL, NULL, 0, &Port)));
    Check(SmLoadDeferedSubsystem(Port, &Missing) == STATUS_OBJECT_NAME_NOT_FOUND);
    Check(!NT_SUCCESS(SmLoadDeferedSubsystem(Port, &Duplicate)));
    Check(!NT_SUCCESS(SmLoadDeferedSubsystem(Port, &Broken)));
    for (i = 0; i < ARRAYSIZE(Threads); ++i)
        Check(NT_SUCCESS(RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, Load, Port, &Threads[i], NULL)));
    for (i = 0; i < ARRAYSIZE(Threads); ++i)
    {
        Check(NtWaitForSingleObject(Threads[i], FALSE, NULL) == STATUS_WAIT_0);
        Check(NT_SUCCESS(NtQueryInformationThread(Threads[i], ThreadBasicInformation, &Info, sizeof(Info), NULL)));
        Check(Info.ExitStatus == STATUS_SUCCESS);
        NtClose(Threads[i]);
    }
    RtlInitUnicodeString(&Missing, L"Second");
    Check(SmLoadDeferedSubsystem(Port, &Missing) == STATUS_SUCCESS);
    NtClose(Port);
    DbgPrint("smtest: activation passed\n");
}

static VOID
TestFailure(HANDLE Port, NTSTATUS Expected)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\smmissing.exe");
    PRTL_USER_PROCESS_PARAMETERS Params;
    RTL_USER_PROCESS_INFORMATION Process = {0};
    PROCESS_BASIC_INFORMATION Basic;
    HANDLE Child;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Check(NT_SUCCESS(RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &Image, NULL, NULL, NULL, NULL, NULL)));
    Process.Size = sizeof(Process);
    Check(NT_SUCCESS(
        RtlCreateUserProcess(&Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Process)));
    RtlDestroyProcessParameters(Params);
    Check(NT_SUCCESS(NtDuplicateObject(
        NtCurrentProcess(), Process.ProcessHandle, NtCurrentProcess(), &Child, 0, 0, DUPLICATE_SAME_ACCESS)));
    /* A client-supplied type must not override the mapped image. */
    Process.ImageInformation.SubSystemType = IMAGE_SUBSYSTEM_NATIVE;
    Status = SmExecPgm(Port, &Process, FALSE);
    Check(!NT_SUCCESS(Status));
    if (Expected)
        Check(Status == Expected);
    Timeout.QuadPart = -50000000;
    Check(NtWaitForSingleObject(Child, FALSE, &Timeout) == STATUS_WAIT_0);
    Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(Basic.ExitStatus == Status);
    NtClose(Child);
}

static VOID
TestDisconnect(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"Disconnect");
    UNICODE_STRING Fake = RTL_CONSTANT_STRING(L"\\SmTestFakePort");
    HANDLE Port, Other;
    ULONG i;

    Check(NT_SUCCESS(SmConnectToSm(NULL, NULL, 0, &Port)));
    Check(!NT_SUCCESS(SmConnectToSm(&Fake, Port, IMAGE_SUBSYSTEM_POSIX_CUI, &Other)));
    Check(!NT_SUCCESS(SmSessionComplete(Port, 1, STATUS_SUCCESS)));
    TestFailure(Port, STATUS_NO_SUCH_PACKAGE);
    for (i = 0; i < 2; ++i)
    {
        Check(NT_SUCCESS(SmLoadDeferedSubsystem(Port, &Name)));
        TestFailure(Port, STATUS_CANCELLED);
        TestFailure(Port, 0);
    }
    NtClose(Port);
    DbgPrint("smtest: disconnect passed\n");
}

static VOID
HoldSession(BOOLEAN Descendant)
{
    UNICODE_STRING Image = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\smtest.exe");
    UNICODE_STRING Command = RTL_CONSTANT_STRING(L"smtest.exe /descendant");
    UNICODE_STRING Ready = RTL_CONSTANT_STRING(L"\\SmTestChildReady");
    RTL_USER_PROCESS_INFORMATION Child = {0};
    PRTL_USER_PROCESS_PARAMETERS Params;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Event;

    Check(NtCurrentPeb()->SessionId != 0);
    if (Descendant)
    {
        PROCESS_BASIC_INFORMATION Info;
        HANDLE Semaphore;

        RtlInitUnicodeString(&Image, L"\\SystemRoot\\System32\\smfirst.exe");
        Check(NT_SUCCESS(RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &Image, NULL, NULL, NULL, NULL, NULL)));
        Child.Size = sizeof(Child);
        Check(NT_SUCCESS(RtlCreateUserProcess(
            &Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Child)));
        RtlDestroyProcessParameters(Params);
        Check(NT_SUCCESS(SmResumeUserProcess(&Child)));
        Check(NtWaitForSingleObject(Child.ProcessHandle, FALSE, NULL) == STATUS_WAIT_0);
        Check(NT_SUCCESS(NtQueryInformationProcess(
            Child.ProcessHandle, ProcessBasicInformation, &Info, sizeof(Info), NULL)));
        Check(Info.ExitStatus == IMAGE_SUBSYSTEM_POSIX_CUI);
        NtClose(Child.ProcessHandle);
        InitializeObjectAttributes(&Attributes, &Ready, 0, NULL, NULL);
        Check(NT_SUCCESS(NtOpenSemaphore(&Semaphore, SEMAPHORE_MODIFY_STATE, &Attributes)));
        Check(NT_SUCCESS(NtReleaseSemaphore(Semaphore, 1, NULL)));
        NtClose(Semaphore);
    }
    else
    {
        Check(NT_SUCCESS(RtlCreateProcessParameters(&Params, &Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL)));
        Child.Size = sizeof(Child);
        Check(NT_SUCCESS(RtlCreateUserProcess(
            &Image, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Child)));
        RtlDestroyProcessParameters(Params);
        Check(NT_SUCCESS(NtResumeThread(Child.ThreadHandle, NULL)));
        NtClose(Child.ThreadHandle);
        NtClose(Child.ProcessHandle);
    }
    Check(NT_SUCCESS(NtCreateEvent(&Event, SYNCHRONIZE, NULL, NotificationEvent, FALSE)));
    NtWaitForSingleObject(Event, FALSE, NULL);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PCWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;

    if (wcsstr(Line, L"/foreign"))
        TestForeignSessions();
    else if (wcsstr(Line, L"/sessions"))
        TestSessions();
    else if (wcsstr(Line, L"/hold"))
        HoldSession(FALSE);
    else if (wcsstr(Line, L"/descendant"))
        HoldSession(TRUE);
    else if (wcsstr(Line, L"/probe"))
        TestDisconnect();
    else if (wcschr(Line, L'/'))
        Serve(Line);
    else
        TestActivation();
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
