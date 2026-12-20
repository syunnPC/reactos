/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native ALPC client and server
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/lpcfuncs.h>
#include <ndk/alpcfuncs.h>

#define Check(Condition) do { \
    if (!(Condition)) { \
        DbgPrint("ntalpc: line %d failed: %s\n", __LINE__, #Condition); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

#define Ok(Call) do { \
    NTSTATUS Result = (Call); \
    if (Result != STATUS_SUCCESS) DbgPrint("ntalpc: status %lx\n", Result); \
    Check(Result == STATUS_SUCCESS); \
} while (0)

typedef struct _PACKET
{
    PORT_MESSAGE Header;
    ULONG Value;
    ULONG Checksum;
} PACKET;

typedef struct _ATTRIBUTES
{
    ALPC_MESSAGE_ATTRIBUTES Header;
    ALPC_CONTEXT_ATTR Context;
} ATTRIBUTES;

typedef struct _ALL_ATTRIBUTES
{
    ALPC_MESSAGE_ATTRIBUTES Header;
    ALPC_SECURITY_ATTR Security;
    ALPC_DATA_VIEW_ATTR View;
    ALPC_CONTEXT_ATTR Context;
    ALPC_HANDLE_ATTR Handle;
} ALL_ATTRIBUTES;

static UNICODE_STRING Legacy = RTL_CONSTANT_STRING(L"\\NtLpcCompatibility");
static UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\NtAlpcTest");
static UNICODE_STRING Command = RTL_CONSTANT_STRING(L"alpc-client");
static LARGE_INTEGER Timeout = {{(ULONG)-100000000, -1}};
static LARGE_INTEGER Poll;

static VOID
Prepare(PACKET *Packet, ULONG Value)
{
    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->Header.u1.s1.TotalLength = sizeof(*Packet);
    Packet->Header.u1.s1.DataLength = sizeof(*Packet) - sizeof(PORT_MESSAGE);
    Packet->Value = Value;
    Packet->Checksum = ~Value;
}

static VOID
Receive(HANDLE Port, PACKET *Packet, ATTRIBUTES *Attributes)
{
    SIZE_T Size = sizeof(*Packet);

    Ok(NtAlpcSendWaitReceivePort(
        Port, 0, NULL, NULL, &Packet->Header, &Size, Attributes ? &Attributes->Header : NULL, &Timeout));
    Check(Size == Packet->Header.u1.s1.TotalLength);
    if (Size == sizeof(*Packet))
        Check(Packet->Checksum == ~Packet->Value);
}

static NTSTATUS
Send(HANDLE Port, ULONG Flags, PACKET *Packet)
{
    SIZE_T Size = sizeof(*Packet);
    Packet->Checksum = ~Packet->Value;
    return NtAlpcSendWaitReceivePort(
        Port, Flags, &Packet->Header, NULL, Flags & ALPC_MSGFLG_SYNC_REQUEST ? &Packet->Header : NULL,
        Flags & ALPC_MSGFLG_SYNC_REQUEST ? &Size : NULL, NULL, &Timeout);
}

static VOID
Client(VOID)
{
    HANDLE Port;
    PACKET Packet;
    SIZE_T Size = sizeof(Packet);
    ULONG Id = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
    ALPC_SERVER_SESSION_INFORMATION Server;
    ALPC_PORT_ATTRIBUTES Settings = {0};
    ALL_ATTRIBUTES Attributes;
    HANDLE Event;

    Settings.Flags = ALPC_PORFLG_ALLOW_DUP_OBJECT;
    Settings.DupObjectTypes = ALPC_PORFLG_OBJECT_TYPE_EVENT;

    Prepare(&Packet, Id);
    Ok(NtAlpcConnectPort(&Port, &Name, NULL, &Settings, 0, NULL, &Packet.Header, &Size, NULL, NULL, &Timeout));
    Check(Packet.Value == Id + 1);
    Ok(NtAlpcQueryInformation(Port, AlpcServerSessionInformation, &Server, sizeof(Server), NULL));
    Check(Server.ProcessId != Id && Server.SessionId == NtCurrentPeb()->SessionId);
    Prepare(&Packet, Id);
    Ok(Send(Port, ALPC_MSGFLG_SYNC_REQUEST, &Packet));
    Check(Packet.Header.u2.s2.Type == LPC_REPLY && Packet.Value == Id + 2);
    Receive(Port, &Packet, NULL);
    Check(Packet.Header.u2.s2.Type == LPC_REQUEST && Packet.Value == Id + 3);
    Packet.Value++;
    Ok(Send(Port, ALPC_MSGFLG_REPLY_MESSAGE, &Packet));
    Prepare(&Packet, Id + 5);
    Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_ATTRIBUTES_ALL, &Attributes.Header, sizeof(Attributes), &Size));
    Check(Size == sizeof(Attributes));
    Check(AlpcGetMessageAttribute(&Attributes.Header, ALPC_MESSAGE_HANDLE_ATTRIBUTE) == &Attributes.Handle);
    Ok(NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Attributes.Header.ValidAttributes = ALPC_MESSAGE_CONTEXT_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE;
    Attributes.Context.MessageContext = UlongToPtr(Id);
    Attributes.Handle.Handle = Event;
    Attributes.Handle.DesiredAccess = EVENT_MODIFY_STATE;
    Ok(NtAlpcSendWaitReceivePort(Port, 0, &Packet.Header, &Attributes.Header, NULL, NULL, NULL, NULL));
    Check(Attributes.Context.MessageId != 0);
    Size = sizeof(Packet);
    Ok(NtAlpcSendWaitReceivePort(Port, 0, NULL, NULL, &Packet.Header, &Size, &Attributes.Header, &Timeout));
    Check(Attributes.Header.ValidAttributes == ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Check(Attributes.Context.MessageContext == UlongToPtr(Id));
    Ok(NtWaitForSingleObject(Event, FALSE, &Poll));
    NtClose(Event);
    Check(Packet.Header.u2.s2.Type == LPC_REPLY && Packet.Value == Id + 6);
    Prepare(&Packet, Id + 7);
    Check(Send(Port, ALPC_MSGFLG_SYNC_REQUEST, &Packet) == STATUS_CANCELLED);
    Receive(Port, &Packet, NULL);
    Check(Packet.Value == Id + 8);
    /* Process rundown closes the port while the server is waiting. */
}

static HANDLE
StartClient(PUNICODE_STRING Image)
{
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    PS_ATTRIBUTE_LIST List = {sizeof(List)};
    PRTL_USER_PROCESS_PARAMETERS Params;
    HANDLE Process, Thread;

    Ok(RtlCreateProcessParameters(&Params, Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL));
    List.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    List.Attributes[0].Size = Image->Length;
    List.Attributes[0].ValuePtr = Image->Buffer;
    Ok(NtCreateUserProcess(
        &Process, &Thread, PROCESS_QUERY_INFORMATION | SYNCHRONIZE, SYNCHRONIZE, NULL, NULL, 0, 0, Params, &Info,
        &List));
    RtlDestroyProcessParameters(Params);
    NtClose(Info.SuccessState.SectionHandle);
    NtClose(Info.SuccessState.FileHandle);
    NtClose(Thread);
    return Process;
}

static NTSTATUS NTAPI
LegacyClient(PVOID Argument)
{
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityIdentification};
    HANDLE Port;
    PACKET Packet, Reply;

    Ok(NtConnectPort(&Port, &Legacy, &Qos, NULL, NULL, NULL, NULL, NULL));
    Prepare(&Packet, 42);
    Ok(NtRequestWaitReplyPort(Port, &Packet.Header, &Reply.Header));
    Check(Reply.Value == 43);
    NtClose(Port);
    return STATUS_SUCCESS;
}

static VOID
LegacyExchange(VOID)
{
    HANDLE Port, Listener, Thread;
    PACKET Packet;
    OBJECT_ATTRIBUTES Object;

    InitializeObjectAttributes(&Object, &Legacy, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Ok(NtCreatePort(&Listener, &Object, 0, sizeof(Packet), 0));
    Check(NtAlpcDisconnectPort(Listener, 0) == STATUS_OBJECT_TYPE_MISMATCH);
    Ok(NtCreateThreadEx(&Thread, SYNCHRONIZE, NULL, NtCurrentProcess(), LegacyClient, NULL, 0, 0, 0, 0, NULL));
    Ok(NtListenPort(Listener, &Packet.Header));
    Ok(NtAcceptConnectPort(&Port, NULL, &Packet.Header, TRUE, NULL, NULL));
    Ok(NtCompleteConnectPort(Port));
    Ok(NtReplyWaitReceivePort(Port, NULL, NULL, &Packet.Header));
    Check(Packet.Value == 42);
    Packet.Value++;
    Ok(NtReplyPort(Port, &Packet.Header));
    Ok(NtWaitForSingleObject(Thread, FALSE, &Timeout));
    NtClose(Thread);
    NtClose(Port);
    NtClose(Listener);
}

static NTSTATUS NTAPI
WaitClient(PVOID Argument)
{
    HANDLE Port;
    PACKET Packet;
    SIZE_T Size;
    ATTRIBUTES Attributes;

    Check(
        NtAlpcConnectPort(&Port, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Timeout) ==
        STATUS_PORT_CONNECTION_REFUSED);
    Ok(NtAlpcConnectPort(&Port, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Timeout));
    Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_CONTEXT_ATTRIBUTE, &Attributes.Header, sizeof(Attributes), &Size));
    Attributes.Header.ValidAttributes = ALPC_MESSAGE_CONTEXT_ATTRIBUTE;
    Prepare(&Packet, 1);
    Ok(NtAlpcSendWaitReceivePort(Port, 0, &Packet.Header, &Attributes.Header, NULL, NULL, NULL, NULL));
    Attributes.Context.MessageContext = &Packet;
    Check(NtAlpcCancelMessage(Port, 0, &Attributes.Context) == STATUS_MESSAGE_NOT_FOUND);
    Attributes.Context.MessageContext = NULL;
    Ok(NtAlpcCancelMessage(Port, 0, &Attributes.Context));
    Size = sizeof(Packet);
    Check(
        NtAlpcSendWaitReceivePort(
            Port, ALPC_MSGFLG_SYNC_REQUEST, &Packet.Header, NULL, &Packet.Header, &Size, NULL, &Poll) ==
        STATUS_TIMEOUT);
    Prepare(&Packet, 2);
    Ok(Send(Port, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet));
    Ok(NtSetEvent(Argument, NULL));
    Prepare(&Packet, 3);
    Size = sizeof(PORT_MESSAGE);
    Check(
        NtAlpcSendWaitReceivePort(
            Port, ALPC_MSGFLG_SYNC_REQUEST, &Packet.Header, NULL, &Packet.Header, &Size, NULL, &Timeout) ==
        STATUS_BUFFER_TOO_SMALL);
    Check(Size == sizeof(Packet));
    Receive(Port, &Packet, NULL);
    Check(Packet.Value == 4 && Packet.Header.u2.s2.Type == LPC_REPLY);
    Prepare(&Packet, 5);
    Ok(Send(Port, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet));
    Size = sizeof(Packet);
    Check(
        NtAlpcSendWaitReceivePort(Port, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Timeout) ==
        STATUS_PORT_DISCONNECTED);
    NtClose(Port);
    return STATUS_SUCCESS;
}

static VOID
CheckDisconnect(HANDLE Listener)
{
    HANDLE Port, Thread, Duplicate, Event;
    PACKET Packet;
    SIZE_T Size;

    Ok(NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Ok(NtCreateThreadEx(&Thread, SYNCHRONIZE, NULL, NtCurrentProcess(), WaitClient, Event, 0, 0, 0, 0, NULL));
    Receive(Listener, &Packet, NULL);
    Ok(NtAlpcAcceptConnectPort(&Port, Listener, 0, NULL, NULL, NULL, &Packet.Header, NULL, FALSE));
    Receive(Listener, &Packet, NULL);
    Ok(NtAlpcAcceptConnectPort(&Port, Listener, 0, NULL, NULL, NULL, &Packet.Header, NULL, TRUE));
    Ok(NtWaitForSingleObject(Event, FALSE, &Timeout));
    Ok(NtDuplicateObject(NtCurrentProcess(), Port, NtCurrentProcess(), &Duplicate, PORT_CONNECT, 0, 0));
    NtClose(Port);
    Size = sizeof(Packet);
    Check(
        NtAlpcSendWaitReceivePort(Duplicate, 0, NULL, NULL, (PPORT_MESSAGE)(ULONG_PTR)-1, &Size, NULL, &Poll) ==
        STATUS_ACCESS_VIOLATION);
    Receive(Duplicate, &Packet, NULL);
    Check(Packet.Value == 2 && Packet.Header.u2.s2.Type == LPC_DATAGRAM);
    Receive(Duplicate, &Packet, NULL);
    Check(Packet.Value == 3);
    Packet.Value++;
    Ok(Send(Duplicate, ALPC_MSGFLG_REPLY_MESSAGE, &Packet));
    Receive(Duplicate, &Packet, NULL);
    Check(Packet.Value == 5);
    NtClose(Duplicate);
    Ok(NtWaitForSingleObject(Thread, FALSE, &Timeout));
    NtClose(Thread);
    NtClose(Event);
}

static NTSTATUS NTAPI
ConcurrentRequest(PVOID Port)
{
    ULONG Id = HandleToUlong(NtCurrentTeb()->ClientId.UniqueThread);
    PACKET Packet;

    Prepare(&Packet, Id);
    Ok(Send(Port, ALPC_MSGFLG_SYNC_REQUEST, &Packet));
    Check(Packet.Value == Id + 1 && Packet.Header.u2.s2.Type == LPC_REPLY);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
ConnectWorker(PVOID Client)
{
    Ok(NtAlpcConnectPort(Client, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Timeout));
    return STATUS_SUCCESS;
}

typedef struct _ALPC_TEST
{
    HANDLE Server;
    PTP_ALPC Alpc;
    PVOID List;
    LONG Count;
    LONG Sum;
    HANDLE Entered, Resume, Waiting;
} ALPC_TEST;

static VOID NTAPI
Completion(PTP_CALLBACK_INSTANCE Instance, PVOID Context, PTP_ALPC Alpc)
{
    ALPC_TEST *Test = Context;
    PACKET Packet, *Entry;
    SIZE_T Size = sizeof(Packet);

    Check(Instance && Alpc == Test->Alpc);
    if (Test->Entered)
    {
        Ok(NtSetEvent(Test->Entered, NULL));
        Ok(NtWaitForSingleObject(Test->Resume, FALSE, &Timeout));
    }
    if (Test->List)
    {
        Entry = (PACKET *)AlpcGetMessageFromCompletionList(Test->List, NULL);
        Check(Entry != NULL);
        Packet = *Entry;
        AlpcFreeCompletionListMessage(Test->List, &Entry->Header);
    }
    else
    {
        Ok(NtAlpcSendWaitReceivePort(Test->Server, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Poll));
    }
    Check(Packet.Checksum == ~Packet.Value);
    InterlockedExchangeAdd(&Test->Sum, Packet.Value);
    InterlockedIncrement(&Test->Count);
}

static NTSTATUS NTAPI
Burst(PVOID Client)
{
    PACKET Packet;
    ULONG i;

    for (i = 1; i <= 16; ++i)
    {
        Prepare(&Packet, i);
        Ok(Send(Client, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
CancelCallbacks(PVOID Context)
{
    ALPC_TEST *Test = Context;

    Ok(NtSetEvent(Test->Waiting, NULL));
    TpWaitForAlpcCompletion(Test->Alpc, TRUE);
    return STATUS_SUCCESS;
}

static VOID
CheckThreadpool(HANDLE Listener)
{
    ALPC_TEST Test = {0};
    ALPC_PORT_COMPLETION_LIST_INFORMATION Info;
    PTP_ALPC Other;
    HANDLE Client, Threads[4];
    PACKET Packet;
    ULONG i, Pass, Received, Sum;

    Ok(NtCreateThreadEx(&Threads[0], SYNCHRONIZE, NULL, NtCurrentProcess(), ConnectWorker, &Client, 0, 0, 0, 0, NULL));
    Receive(Listener, &Packet, NULL);
    Ok(NtAlpcAcceptConnectPort(&Test.Server, Listener, 0, NULL, NULL, NULL, &Packet.Header, NULL, TRUE));
    Ok(NtWaitForSingleObject(Threads[0], FALSE, &Timeout));
    NtClose(Threads[0]);

    Check(!NT_SUCCESS(TpAllocAlpcCompletion(&Other, NULL, Completion, &Test, NULL)));
    Ok(TpAllocAlpcCompletion(&Test.Alpc, Test.Server, Completion, &Test, NULL));
    Check(TpAllocAlpcCompletion(&Other, Test.Server, Completion, &Test, NULL) == STATUS_PORT_ALREADY_SET);
    Ok(NtCreateEvent(&Test.Entered, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Ok(NtCreateEvent(&Test.Resume, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Ok(NtCreateEvent(&Test.Waiting, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Prepare(&Packet, 42);
    Ok(Send(Client, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet));
    Ok(NtWaitForSingleObject(Test.Entered, FALSE, &Timeout));
    Ok(NtCreateThreadEx(&Threads[0], SYNCHRONIZE, NULL, NtCurrentProcess(), CancelCallbacks, &Test, 0, 0, 0, 0, NULL));
    Ok(NtWaitForSingleObject(Test.Waiting, FALSE, &Timeout));
    Check(NtWaitForSingleObject(Threads[0], FALSE, &Poll) == STATUS_TIMEOUT);
    Ok(NtSetEvent(Test.Resume, NULL));
    Ok(NtWaitForSingleObject(Threads[0], FALSE, &Timeout));
    Check(Test.Count == 1 && Test.Sum == 42);
    NtClose(Threads[0]);
    NtClose(Test.Waiting);
    NtClose(Test.Resume);
    NtClose(Test.Entered);
    Test.Entered = NULL;
    Test.Count = Test.Sum = 0;

    /* A cancelled notification leaves its message available to the receiver. */
    Ok(Burst(Client));
    TpWaitForAlpcCompletion(Test.Alpc, TRUE);
    Received = Test.Count;
    Sum = Test.Sum;
    Check(Received <= 16);
    for (i = Received; i < 16; ++i)
    {
        Receive(Test.Server, &Packet, NULL);
        Sum += Packet.Value;
    }
    Check(Sum == 136 && Test.Count == Received);
    Test.Count = Test.Sum = 0;

    for (Pass = 0; Pass < 2; ++Pass)
    {
        if (Pass)
        {
            Ok(TpAlpcRegisterCompletionList(Test.Alpc));
            Check(TpAlpcRegisterCompletionList(Test.Alpc) == STATUS_PORT_ALREADY_HAS_COMPLETION_LIST);
            Ok(NtAlpcQueryInformation(Test.Server, AlpcRegisterCompletionListInformation, &Info, sizeof(Info), NULL));
            Test.List = Info.Buffer;
            Check(Test.List != NULL);
        }
        for (i = 0; i < ARRAYSIZE(Threads); ++i)
            Ok(NtCreateThreadEx(&Threads[i], SYNCHRONIZE, NULL, NtCurrentProcess(), Burst, Client, 0, 0, 0, 0, NULL));
        for (i = 0; i < ARRAYSIZE(Threads); ++i)
        {
            Ok(NtWaitForSingleObject(Threads[i], FALSE, &Timeout));
            NtClose(Threads[i]);
        }
        TpWaitForAlpcCompletion(Test.Alpc);
        Check(Test.Count == (Pass + 1) * 64);
        Check(Test.Sum == (Pass + 1) * 4 * 136);
    }
    Ok(TpAlpcUnregisterCompletionList(Test.Alpc));
    Check(NtAlpcQueryInformation(Test.Server, AlpcRegisterCompletionListInformation, &Info, sizeof(Info), NULL)
          == STATUS_NOT_FOUND);
    Ok(TpAlpcRegisterCompletionList(Test.Alpc));
    TpReleaseAlpcCompletion(Test.Alpc);
    Check(NtAlpcQueryInformation(Test.Server, AlpcRegisterCompletionListInformation, &Info, sizeof(Info), NULL)
          == STATUS_NOT_FOUND);

    /* The kernel may still post notifications until the port is closed. */
    Prepare(&Packet, 1234);
    Ok(Send(Client, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet));
    Receive(Test.Server, &Packet, NULL);
    Check(Packet.Value == 1234 && Test.Count == 128);
    NtClose(Client);
    Receive(Listener, &Packet, NULL);
    NtClose(Test.Server);
    DbgPrint("ntalpc: threadpool passed\n");
}

static VOID
CheckSender(HANDLE Port, PPORT_MESSAGE Header)
{
    OBJECT_ATTRIBUTES Object;
    PROCESS_BASIC_INFORMATION Process;
    THREAD_BASIC_INFORMATION Thread;
    HANDLE Handle;

    InitializeObjectAttributes(&Object, NULL, 0, NULL, NULL);
    Ok(NtAlpcOpenSenderProcess(&Handle, Port, Header, 0, PROCESS_QUERY_INFORMATION, &Object));
    Ok(NtQueryInformationProcess(Handle, ProcessBasicInformation, &Process, sizeof(Process), NULL));
    Check(Process.UniqueProcessId == (ULONG_PTR)Header->ClientId.UniqueProcess);
    NtClose(Handle);
    Ok(NtAlpcOpenSenderThread(&Handle, Port, Header, 0, THREAD_QUERY_INFORMATION, &Object));
    Ok(NtQueryInformationThread(Handle, ThreadBasicInformation, &Thread, sizeof(Thread), NULL));
    Check(Thread.ClientId.UniqueThread == Header->ClientId.UniqueThread);
    NtClose(Handle);
    Header->MessageId++;
    Check(NtAlpcOpenSenderThread(&Handle, Port, Header, 0, SYNCHRONIZE, &Object) == STATUS_MESSAGE_NOT_FOUND);
    Header->MessageId--;
}

static VOID
CheckAttributes(HANDLE Client, HANDLE Server)
{
    ALL_ATTRIBUTES SendAttrs, ReceiveAttrs;
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityImpersonation, SECURITY_STATIC_TRACKING, TRUE};
    ALPC_HANDLE_ATTR_ENTRY Handles[2] = {{0}}, Received[2] = {{0}};
    ALPC_MESSAGE_HANDLE_INFORMATION Info = {0};
    ALPC_PORT_ATTRIBUTES Settings = {0};
    HANDLE Events[2], Token, Revert = NULL;
    PACKET Packet;
    SIZE_T Size;
    ULONG i, Before, After;

    Settings.Flags = ALPC_PORFLG_ALLOW_IMPERSONATION | ALPC_PORFLG_ALLOW_DUP_OBJECT;
    Settings.SecurityQos = Qos;
    Settings.DupObjectTypes = ALPC_PORFLG_OBJECT_TYPE_EVENT;
    Ok(NtAlpcSetInformation(Client, AlpcPortInformation, &Settings, sizeof(Settings)));
    Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_ATTRIBUTES_ALL, &SendAttrs.Header, sizeof(SendAttrs), &Size));
    Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_ATTRIBUTES_ALL, &ReceiveAttrs.Header, sizeof(ReceiveAttrs), &Size));
    SendAttrs.Security.QoS = &Qos;
    Ok(NtAlpcCreateSecurityContext(Client, 0, &SendAttrs.Security));
    Check(SendAttrs.Security.ContextHandle != NULL);
    for (i = 0; i < 2; ++i)
    {
        Ok(NtCreateEvent(&Events[i], EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE));
        Handles[i].Handle = HandleToUlong(Events[i]);
        Handles[i].DesiredAccess = EVENT_MODIFY_STATE;
    }
    SendAttrs.Header.ValidAttributes = ALPC_MESSAGE_SECURITY_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE;
    SendAttrs.Handle.Flags = ALPC_HANDLEFLG_INDIRECT;
    SendAttrs.Handle.HandleCount = 2;
    SendAttrs.Handle.HandleAttrArray = Handles;
    Prepare(&Packet, 42);
    Handles[1].Handle = 0;
    Check(NtAlpcSendWaitReceivePort(Client, 0, &Packet.Header, &SendAttrs.Header, NULL, NULL, NULL, NULL) ==
          STATUS_INVALID_HANDLE);
    Handles[1].Handle = HandleToUlong(Events[1]);
    Ok(NtAlpcSendWaitReceivePort(Client, 0, &Packet.Header, &SendAttrs.Header, NULL, NULL, NULL, NULL));
    ReceiveAttrs.Handle.Flags = ALPC_HANDLEFLG_INDIRECT;
    ReceiveAttrs.Handle.HandleCount = 1;
    ReceiveAttrs.Handle.HandleAttrArray = Received;
    Size = sizeof(Packet);
    Check(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet.Header, &Size, &ReceiveAttrs.Header, &Poll) ==
          STATUS_BUFFER_TOO_SMALL);
    Check(ReceiveAttrs.Handle.HandleCount == 2);
    Ok(NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &Before, sizeof(Before), NULL));
    ReceiveAttrs.Handle.HandleAttrArray = (PVOID)(ULONG_PTR)-1;
    Check(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet.Header, &Size, &ReceiveAttrs.Header, &Poll) ==
          STATUS_ACCESS_VIOLATION);
    Ok(NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &After, sizeof(After), NULL));
    Check(Before == After);
    ReceiveAttrs.Handle.HandleAttrArray = Received;
    Ok(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet.Header, &Size, &ReceiveAttrs.Header, &Poll));
    Check(ReceiveAttrs.Header.ValidAttributes == (SendAttrs.Header.ValidAttributes | ALPC_MESSAGE_CONTEXT_ATTRIBUTE));
    Check(ReceiveAttrs.Security.ContextHandle == SendAttrs.Security.ContextHandle && !ReceiveAttrs.Security.QoS);
    for (i = 0; i < 2; ++i)
    {
        Info.Index = i;
        Ok(NtAlpcQueryInformationMessage(Server, &Packet.Header, AlpcMessageHandleInformation, &Info, sizeof(Info), NULL));
        Check(Info.Index == i && Info.Handle == Received[i].Handle && Info.GrantedAccess == EVENT_MODIFY_STATE);
        Ok(NtSetEvent(UlongToHandle(Info.Handle), NULL));
        Ok(NtWaitForSingleObject(Events[i], FALSE, &Poll));
        NtClose(UlongToHandle(Info.Handle));
        NtClose(Events[i]);
    }
    Info.Index = 2;
    Check(NtAlpcQueryInformationMessage(Server, &Packet.Header, AlpcMessageHandleInformation, &Info, sizeof(Info), NULL) ==
          STATUS_INVALID_PARAMETER);
    Check(NtAlpcImpersonateClientOfPort(Server, &Packet.Header, ALPC_IMPERSONATEFLG_LEVEL_DELEGATION) ==
          STATUS_BAD_IMPERSONATION_LEVEL);
    Ok(NtAlpcImpersonateClientOfPort(Server, &Packet.Header, 0));
    Ok(NtOpenThreadToken(NtCurrentThread(), TOKEN_QUERY, TRUE, &Token));
    NtClose(Token);
    Ok(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &Revert, sizeof(Revert)));
    Ok(NtAlpcRevokeSecurityContext(Client, 0, SendAttrs.Security.ContextHandle));
    Check(!NT_SUCCESS(NtAlpcImpersonateClientOfPort(Server, &Packet.Header, 0)));
    Ok(NtAlpcDeleteSecurityContext(Client, 0, SendAttrs.Security.ContextHandle));
    Check(NtAlpcDeleteSecurityContext(Client, 0, SendAttrs.Security.ContextHandle) == STATUS_INVALID_HANDLE);
    Ok(NtAlpcCancelMessage(Server, 0, &ReceiveAttrs.Context));

    SendAttrs.Header.ValidAttributes = ALPC_MESSAGE_CONTEXT_ATTRIBUTE;
    SendAttrs.Context.MessageContext = &SendAttrs;
    Ok(NtAlpcSendWaitReceivePort(Client, 0, &Packet.Header, &SendAttrs.Header, NULL, NULL, NULL, NULL));
    SendAttrs.Context.MessageContext = &Packet;
    for (i = 0; i < 4; ++i)
        Ok(NtAlpcSendWaitReceivePort(Client, 0, &Packet.Header, &SendAttrs.Header, NULL, NULL, NULL, NULL));
    Ok(NtAlpcCancelMessage(Client, ALPC_CANCELFLG_FLUSH, &SendAttrs.Context));
    Ok(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet.Header, &Size, &ReceiveAttrs.Header, &Poll));
    Ok(NtAlpcImpersonateClientOfPort(Server, &Packet.Header, 0));
    Ok(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &Revert, sizeof(Revert)));
    Ok(NtAlpcCancelMessage(Server, 0, &ReceiveAttrs.Context));
    Check(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Poll) == STATUS_TIMEOUT);
}

static VOID
CheckConcurrentRequests(HANDLE Listener, PALPC_PORT_ATTRIBUTES Settings)
{
    HANDLE Client, Server, Thread[2];
    PACKET Packet[2];
    PPORT_MESSAGE Buffer;
    SIZE_T Size;
    ULONG i;

    Settings->MaxMessageLength = AlpcMaxAllowedMessageLength();
    Settings->MaxPoolUsage = Settings->MaxMessageLength * 2;
    Ok(NtAlpcSetInformation(Listener, AlpcPortInformation, Settings, sizeof(*Settings)));
    Ok(NtCreateThreadEx(&Thread[0], SYNCHRONIZE, NULL, NtCurrentProcess(), ConnectWorker, &Client, 0, 0, 0, 0, NULL));
    Receive(Listener, Packet, NULL);
    Ok(NtAlpcAcceptConnectPort(&Server, Listener, 0, NULL, NULL, NULL, &Packet->Header, NULL, TRUE));
    Ok(NtWaitForSingleObject(Thread[0], FALSE, &Timeout));
    NtClose(Thread[0]);

    CheckAttributes(Client, Server);
    Size = Settings->MaxMessageLength;
    Buffer = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, HEAP_ZERO_MEMORY, Size);
    Check(Buffer != NULL);
    Buffer->u1.s1.TotalLength = (USHORT)Size;
    Buffer->u1.s1.DataLength = (USHORT)(Size - sizeof(*Buffer));
    RtlFillMemory(Buffer + 1, Size - sizeof(*Buffer), 0xA5);
    Ok(NtAlpcSendWaitReceivePort(Client, ALPC_MSGFLG_RELEASE_MESSAGE, Buffer, NULL, NULL, NULL, NULL, NULL));
    RtlZeroMemory(Buffer, Size);
    Ok(NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, Buffer, &Size, NULL, &Timeout));
    Check(Size == Settings->MaxMessageLength && (USHORT)Buffer->u1.s1.TotalLength == Size);
    for (i = sizeof(*Buffer); i < Size; ++i)
        Check(((PUCHAR)Buffer)[i] == 0xA5);
    RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, Buffer);

    for (i = 0; i < 2; ++i)
        Ok(NtCreateThreadEx(
            &Thread[i], SYNCHRONIZE, NULL, NtCurrentProcess(), ConcurrentRequest, Client, 0, 0, 0, 0, NULL));
    Receive(Server, &Packet[0], NULL);
    Receive(Server, &Packet[1], NULL);
    Check(Packet[0].Header.MessageId != Packet[1].Header.MessageId);
    for (i = 2; i-- > 0;)
    {
        Packet[i].Value++;
        Ok(Send(Server, ALPC_MSGFLG_REPLY_MESSAGE, &Packet[i]));
    }
    for (i = 0; i < 2; ++i)
    {
        Ok(NtWaitForSingleObject(Thread[i], FALSE, &Timeout));
        NtClose(Thread[i]);
    }
    Ok(NtAlpcDisconnectPort(Client, 0));
    Size = sizeof(*Packet);
    Check(
        NtAlpcSendWaitReceivePort(Server, 0, NULL, NULL, &Packet->Header, &Size, NULL, &Poll) ==
        STATUS_PORT_DISCONNECTED);
    Receive(Listener, Packet, NULL);
    Check(Packet->Header.u2.s2.Type == LPC_PORT_CLOSED);
    NtClose(Client);
    NtClose(Server);
}

static VOID
CheckSecurity(HANDLE Listener)
{
    HANDLE Restricted;
    ACL Acl;
    SECURITY_DESCRIPTOR Security;
    SID Sid;
    SID_IDENTIFIER_AUTHORITY Authority = {SECURITY_WORLD_SID_AUTHORITY};
    OBJECT_BASIC_INFORMATION Before, After;

    Ok(NtDuplicateObject(NtCurrentProcess(), Listener, NtCurrentProcess(), &Restricted, SYNCHRONIZE, 0, 0));
    Check(NtAlpcDisconnectPort(Restricted, 0) == STATUS_ACCESS_DENIED);
    NtClose(Restricted);
    Ok(RtlInitializeSid(&Sid, &Authority, 1));
    Sid.SubAuthority[0] = SECURITY_WORLD_RID;
    Check(
        NtAlpcConnectPort(&Restricted, &Name, NULL, NULL, 0, &Sid, NULL, NULL, NULL, NULL, &Poll) ==
        STATUS_SERVER_SID_MISMATCH);
    Ok(RtlCreateSecurityDescriptor(&Security, SECURITY_DESCRIPTOR_REVISION));
    Ok(RtlCreateAcl(&Acl, sizeof(Acl), ACL_REVISION));
    Ok(RtlSetDaclSecurityDescriptor(&Security, TRUE, &Acl, FALSE));
    Ok(NtSetSecurityObject(Listener, DACL_SECURITY_INFORMATION, &Security));
    Ok(NtQueryObject(Listener, ObjectBasicInformation, &Before, sizeof(Before), NULL));
    Check(
        NtAlpcConnectPort(&Restricted, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Poll) ==
        STATUS_ACCESS_DENIED);
    Ok(NtQueryObject(Listener, ObjectBasicInformation, &After, sizeof(After), NULL));
    Check(Before.PointerCount == After.PointerCount);
}

static VOID
Server(PUNICODE_STRING Image)
{
    ALPC_PORT_ATTRIBUTES Settings = {0};
    ALPC_BASIC_INFORMATION Basic;
    ATTRIBUTES Attributes;
    ALL_ATTRIBUTES All;
    ALPC_MESSAGE_HANDLE_INFORMATION Info = {0};
    OBJECT_ATTRIBUTES Object;
    HANDLE Listener, Port[2], Child[2], Handle;
    PACKET Request[2], Packet;
    PROCESS_BASIC_INFORMATION Process;
    SIZE_T Size;
    ULONG i, Length, Id;
    UCHAR Sid[SECURITY_MAX_SID_SIZE];
    SID Other;
    SID_IDENTIFIER_AUTHORITY World = {SECURITY_WORLD_SID_AUTHORITY};
    LUID Modified;

    Check(AlpcGetHeaderSize(ALPC_MESSAGE_CONTEXT_ATTRIBUTE) == sizeof(Attributes));
    Check(AlpcInitializeMessageAttribute(ALPC_MESSAGE_CONTEXT_ATTRIBUTE, NULL, 0, &Size) == STATUS_BUFFER_TOO_SMALL);
    Check(Size == sizeof(Attributes));
    Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_CONTEXT_ATTRIBUTE, &Attributes.Header, sizeof(Attributes), &Size));
    Check(AlpcGetMessageAttribute(&Attributes.Header, ALPC_MESSAGE_CONTEXT_ATTRIBUTE) == &Attributes.Context);
    Check(!AlpcGetMessageAttribute(&Attributes.Header, ALPC_MESSAGE_VIEW_ATTRIBUTE));
    InitializeObjectAttributes(&Object, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Settings.Flags = ALPC_PORFLG_WAITABLE_PORT | ALPC_PORFLG_ALLOW_DUP_OBJECT | ALPC_PORFLG_ALLOW_IMPERSONATION;
    Settings.DupObjectTypes = ALPC_PORFLG_OBJECT_TYPE_EVENT;
    Settings.MaxMessageLength = sizeof(Packet);
    Ok(NtAlpcCreatePort(&Listener, &Object, &Settings));
    Check(NtAlpcCreatePort(&Handle, &Object, NULL) == STATUS_OBJECT_NAME_COLLISION);
    Settings.MaxPoolUsage = 65536;
    Ok(NtAlpcSetInformation(Listener, AlpcPortInformation, &Settings, sizeof(Settings)));
    Size = sizeof(Packet);
    Check(NtAlpcSendWaitReceivePort(Listener, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Poll) == STATUS_TIMEOUT);
    Check(NtAlpcConnectPort(&Handle, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Poll) == STATUS_TIMEOUT);

    for (i = 0; i < 2; ++i)
    {
        Child[i] = StartClient(Image);
        Ok(NtWaitForSingleObject(Listener, FALSE, &Timeout));
        Size = sizeof(PORT_MESSAGE);
        Check(
            NtAlpcSendWaitReceivePort(Listener, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Poll) ==
            STATUS_BUFFER_TOO_SMALL);
        Check(Size == sizeof(Packet));
        Receive(Listener, &Packet, NULL);
        Check(Packet.Header.u2.s2.Type == LPC_CONNECTION_REQUEST);
        Check(Packet.Value == HandleToUlong(Packet.Header.ClientId.UniqueProcess));
        Packet.Value++;
        Packet.Checksum = ~Packet.Value;
        Ok(NtAlpcAcceptConnectPort(
            &Port[i], Listener, 0, NULL, &Settings, UlongToPtr(i + 1), &Packet.Header, NULL, TRUE));
        Ok(NtAlpcQueryInformation(Port[i], AlpcBasicInformation, &Basic, sizeof(Basic), &Length));
        Check(Length == sizeof(Basic) && Basic.PortContext == UlongToPtr(i + 1));
        Receive(Listener, &Request[i], &Attributes);
        Check(Attributes.Header.ValidAttributes == ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
        Check(Attributes.Context.PortContext == Basic.PortContext);
        Check(Attributes.Context.MessageId == Request[i].Header.MessageId);
        Ok(NtAlpcQueryInformationMessage(
            Port[i], &Request[i].Header, AlpcMessageSidInformation, Sid, sizeof(Sid), &Length));
        Check(RtlValidSid(Sid) && Length == RtlLengthSid(Sid));
        Ok(NtAlpcQueryInformation(Port[i], AlpcConnectedSIDInformation, Sid, Length, NULL));
        Check(NtAlpcQueryInformation(Port[i], AlpcConnectedSIDInformation, Sid, Length - 1, NULL) ==
              STATUS_BUFFER_TOO_SMALL);
        Ok(RtlInitializeSid(&Other, &World, 0));
        Check(NtAlpcQueryInformation(Port[i], AlpcConnectedSIDInformation, &Other, RtlLengthSid(&Other), NULL) ==
              STATUS_SERVER_SID_MISMATCH);
        CheckSender(Port[i], &Request[i].Header);
        Ok(NtAlpcQueryInformationMessage(
            Listener, &Request[i].Header, AlpcMessageTokenModifiedIdInformation, &Modified, sizeof(Modified), NULL));
    }

    Check(Send(Port[0], ALPC_MSGFLG_REPLY_MESSAGE, &Request[1]) == STATUS_REPLY_MESSAGE_MISMATCH);
    for (i = 2; i-- > 0;)
    {
        Id = Request[i].Value;
        Request[i].Value += 2;
        Ok(Send(Listener, ALPC_MSGFLG_REPLY_MESSAGE, &Request[i]));
        Check(Send(Listener, ALPC_MSGFLG_REPLY_MESSAGE, &Request[i]) == STATUS_REPLY_MESSAGE_MISMATCH);
        Prepare(&Packet, Id + 3);
        Ok(Send(Port[i], ALPC_MSGFLG_SYNC_REQUEST, &Packet));
        Check(Packet.Value == Id + 4);
        Ok(AlpcInitializeMessageAttribute(ALPC_MESSAGE_ATTRIBUTES_ALL, &All.Header, sizeof(All), &Size));
        Size = sizeof(Packet);
        Ok(NtAlpcSendWaitReceivePort(Port[i], 0, NULL, NULL, &Packet.Header, &Size, &All.Header, &Timeout));
        Check(Packet.Value == Id + 5);
        Check(All.Header.ValidAttributes == (ALPC_MESSAGE_CONTEXT_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE));
        Check(All.Context.PortContext == UlongToPtr(i + 1) && !All.Context.MessageContext);
        Check(All.Handle.ObjectType == ALPC_PORFLG_OBJECT_TYPE_EVENT);
        Ok(NtAlpcQueryInformationMessage(
            Port[i], &Packet.Header, AlpcMessageHandleInformation, &Info, sizeof(Info), NULL));
        Check(Info.GrantedAccess == EVENT_MODIFY_STATE && Info.Handle == HandleToUlong(All.Handle.Handle));
        Check(NtWaitForSingleObject(All.Handle.Handle, FALSE, &Poll) == STATUS_ACCESS_DENIED);
        Ok(NtSetEvent(All.Handle.Handle, NULL));
        NtClose(All.Handle.Handle);
        Packet.Value++;
        Ok(Send(Port[i], ALPC_MSGFLG_REPLY_MESSAGE, &Packet));
        Receive(Port[i], &Packet, &Attributes);
        Check(Packet.Value == Id + 7);
        Ok(NtAlpcCancelMessage(Port[i], 0, &Attributes.Context));
        Prepare(&Packet, Id + 8);
        Check(Send(Port[i], ALPC_MSGFLG_SYNC_REQUEST, &Packet) == STATUS_PORT_DISCONNECTED);
        Receive(Listener, &Packet, &Attributes);
        Check(Packet.Header.u2.s2.Type == LPC_PORT_CLOSED);
        Check(Attributes.Context.PortContext == UlongToPtr(i + 1));
        Ok(NtWaitForSingleObject(Child[i], FALSE, &Timeout));
        Ok(NtQueryInformationProcess(Child[i], ProcessBasicInformation, &Process, sizeof(Process), NULL));
        Check(Process.ExitStatus == STATUS_SUCCESS);
        NtClose(Child[i]);
        NtClose(Port[i]);
    }
    CheckDisconnect(Listener);
    CheckThreadpool(Listener);
    CheckConcurrentRequests(Listener, &Settings);
    CheckSecurity(Listener);
    Ok(ZwAlpcDisconnectPort(Listener, 0));
    NtClose(Listener);
    LegacyExchange();
    DbgPrint("ntalpc: passed\n");
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = RtlNormalizeProcessParams(Peb->ProcessParameters);
    if (RtlEqualUnicodeString(&Params->CommandLine, &Command, FALSE))
        Client();
    else
        Server(&Params->ImagePathName);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
