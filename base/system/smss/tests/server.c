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
    ULONG Suspended;
    BOOLEAN Rejected = FALSE;
    ULONG Type = wcsstr(Mode, L"/second") ? IMAGE_SUBSYSTEM_EFI_APPLICATION : IMAGE_SUBSYSTEM_POSIX_CUI;

    Check(NT_SUCCESS(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Parent, sizeof(Parent), NULL)));
    _snwprintf(Buffer, ARRAYSIZE(Buffer), L"\\SmTest%p", NtCurrentTeb()->ClientId.UniqueProcess);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreatePort(&Listener, &Attributes, sizeof(SB_CONNECTION_INFO), sizeof(Message), 0)));
    if (wcsstr(Mode, L"/disconnect"))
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
    for (;;)
    {
        Check(NT_SUCCESS(NtReplyWaitReceivePort(Listener, NULL, NULL, &Message.h)));
        if (Message.h.u2.s2.Type == LPC_PORT_CLOSED)
            break;
        Check(Message.h.u2.s2.Type == LPC_REQUEST);
        Check(Message.h.ClientId.UniqueProcess == (HANDLE)Parent.InheritedFromUniqueProcessId);
        Check(Message.ApiNumber == SbpCreateSession);
        Check(Process->ImageInformation.SubSystemType == Type);
        Check(NT_SUCCESS(
            NtQueryInformationProcess(Process->ProcessHandle, ProcessBasicInformation, &Child, sizeof(Child), NULL)));
        Check((HANDLE)Child.UniqueProcessId == Process->ClientId.UniqueProcess);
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

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PCWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;

    if (wcsstr(Line, L"/probe"))
        TestDisconnect();
    else if (wcschr(Line, L'/'))
        Serve(Line);
    else
        TestActivation();
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
