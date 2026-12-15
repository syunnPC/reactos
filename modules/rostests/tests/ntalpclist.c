/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native ALPC completion lists and I/O completion notifications
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/alpcfuncs.h>

#define Check(Condition) do { \
    if (!(Condition)) { \
        DbgPrint("ntalpclist: line %d failed: %s\n", __LINE__, #Condition); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

#define Ok(Call) do { \
    NTSTATUS Result = (Call); \
    if (Result != STATUS_SUCCESS) DbgPrint("ntalpclist: status %lx\n", Result); \
    Check(Result == STATUS_SUCCESS); \
} while (0)

#define BURST 128
#define PORT_CONTEXT UlongToPtr(123)
#define COMPLETION_KEY UlongToPtr(456)

typedef struct _PACKET
{
    PORT_MESSAGE Header;
    ULONG Number;
    ULONG Checksum;
    UCHAR Padding[192];
} PACKET, *PPACKET;

typedef struct _ATTRIBUTES
{
    ALPC_MESSAGE_ATTRIBUTES Header;
    ALPC_CONTEXT_ATTR Context;
    ALPC_HANDLE_ATTR Handle;
} ATTRIBUTES, *PATTRIBUTES;

static UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\NtAlpcList");
static UNICODE_STRING ReadyName = RTL_CONSTANT_STRING(L"\\NtAlpcListReady");
static UNICODE_STRING Command = RTL_CONSTANT_STRING(L"alpc-list-client");
static LARGE_INTEGER Timeout = {{(ULONG)-100000000, -1}};
static LARGE_INTEGER Poll;
static PALPC_COMPLETION_LIST_HEADER List;
static LONG Seen[BURST];
static HANDLE Start, Registered;

static HANDLE
StartClient(PUNICODE_STRING Image)
{
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    PS_ATTRIBUTE_LIST Attributes = {sizeof(Attributes)};
    PRTL_USER_PROCESS_PARAMETERS Params;
    HANDLE Process, Thread;

    Ok(RtlCreateProcessParameters(&Params, Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL));
    Attributes.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    Attributes.Attributes[0].Size = Image->Length;
    Attributes.Attributes[0].ValuePtr = Image->Buffer;
    Ok(NtCreateUserProcess(
        &Process, &Thread, PROCESS_QUERY_INFORMATION | SYNCHRONIZE, SYNCHRONIZE, NULL, NULL, 0, 0, Params, &Info,
        &Attributes));
    RtlDestroyProcessParameters(Params);
    NtClose(Info.SuccessState.SectionHandle);
    NtClose(Info.SuccessState.FileHandle);
    NtClose(Thread);
    return Process;
}

static VOID
Client(VOID)
{
    OBJECT_ATTRIBUTES Object;
    ALPC_PORT_ATTRIBUTES Settings = {0};
    HANDLE Port, Ready, Event;
    PACKET Packet = {0};
    ATTRIBUTES Attributes;
    PALPC_MESSAGE_ATTRIBUTES ReplyAttributes;
    PALPC_CONTEXT_ATTR Context;
    PPACKET Reply;
    SIZE_T Size = PAGE_SIZE;
    ULONG i;

    InitializeObjectAttributes(&Object, &ReadyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Ok(NtOpenEvent(&Ready, EVENT_MODIFY_STATE, &Object));
    Settings.Flags = ALPC_PORFLG_WAITABLE_PORT | ALPC_PORFLG_ALLOW_DUP_OBJECT;
    Settings.DupObjectTypes = ALPC_PORFLG_OBJECT_TYPE_EVENT;
    Ok(NtAlpcConnectPort(&Port, &Name, NULL, &Settings, 0, NULL, NULL, NULL, NULL, NULL, &Timeout));
    Ok(NtAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&List, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    Ok(AlpcRegisterCompletionList(Port, List, Size, 1, ALPC_MESSAGE_CONTEXT_ATTRIBUTE));
    Ok(AlpcInitializeMessageAttribute(
        ALPC_MESSAGE_CONTEXT_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE, &Attributes.Header, sizeof(Attributes), &Size));
    Attributes.Header.ValidAttributes = ALPC_MESSAGE_CONTEXT_ATTRIBUTE;
    Attributes.Context.MessageContext = UlongToPtr(17);
    Packet.Header.u1.s1.TotalLength = sizeof(Packet);
    Packet.Header.u1.s1.DataLength = sizeof(Packet) - sizeof(PORT_MESSAGE);
    for (i = 0; i < BURST + 1; ++i)
    {
        if (i == 1)
        {
            Ok(NtAlpcSendWaitReceivePort(Port, 0, &Packet.Header, &Attributes.Header, NULL, NULL, NULL, NULL));
            Ok(NtAlpcCancelMessage(Port, ALPC_CANCELFLG_TRY_CANCEL, &Attributes.Context));
        }
        Packet.Number = i;
        Packet.Checksum = ~i;
        Ok(NtAlpcSendWaitReceivePort(Port, ALPC_MSGFLG_RELEASE_MESSAGE, &Packet.Header, NULL, NULL, NULL, NULL, NULL));
    }
    Ok(NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Attributes.Header.ValidAttributes |= ALPC_MESSAGE_HANDLE_ATTRIBUTE;
    Attributes.Handle.Handle = Event;
    Attributes.Handle.DesiredAccess = EVENT_MODIFY_STATE;
    Ok(NtAlpcSendWaitReceivePort(Port, 0, &Packet.Header, &Attributes.Header, NULL, NULL, NULL, NULL));
    Ok(NtSetEvent(Ready, NULL));
    NtClose(Ready);
    Ok(NtWaitForSingleObject(Port, FALSE, &Timeout));
    Reply = (PPACKET)AlpcGetMessageFromCompletionList(List, &ReplyAttributes);
    Check(Reply && Reply->Header.u2.s2.Type == LPC_REPLY && Reply->Number == BURST + 1);
    Check(ReplyAttributes && ReplyAttributes->ValidAttributes == ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Context = AlpcGetMessageAttribute(ReplyAttributes, ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Check(Context && Context->MessageContext == Attributes.Context.MessageContext);
    Check(Reply->Header.MessageId == Attributes.Context.MessageId);
    Ok(NtWaitForSingleObject(Event, FALSE, &Poll));
    NtClose(Event);
    AlpcFreeCompletionListMessage(List, &Reply->Header);
    NtClose(Port);
    Size = 0;
    Ok(NtFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&List, &Size, MEM_RELEASE));
}

static VOID
CheckPacket(PPACKET Packet, PALPC_MESSAGE_ATTRIBUTES Attributes)
{
    PALPC_CONTEXT_ATTR Context;

    Check(Packet != NULL && (PUCHAR)Packet >= (PUCHAR)List + List->DataOffset);
    Check((PUCHAR)(Packet + 1) <= (PUCHAR)List + List->TotalSize);
    Check(Packet->Header.u2.s2.Type == LPC_DATAGRAM);
    Check(Packet->Number < BURST && Packet->Number == ~Packet->Checksum);
    Check(!InterlockedExchange(&Seen[Packet->Number], 1));
    Check(Attributes == AlpcGetCompletionListMessageAttributes(List, &Packet->Header));
    Check(Attributes && Attributes->ValidAttributes == ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Context = AlpcGetMessageAttribute(Attributes, ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Check(Context && Context->PortContext == PORT_CONTEXT);
    Check(Context->MessageId == Packet->Header.MessageId);
}

static NTSTATUS NTAPI
Worker(PVOID Argument)
{
    ULONG i;
    PALPC_MESSAGE_ATTRIBUTES Attributes;
    PPACKET Packet;

    if (Argument)
    {
        Check(!AlpcRegisterCompletionListWorkerThread(List));
        Check(!AlpcUnregisterCompletionListWorkerThread(List));
        return STATUS_SUCCESS;
    }
    Check(AlpcRegisterCompletionListWorkerThread(List));
    Ok(NtSetEvent(Registered, NULL));
    Ok(NtWaitForSingleObject(Start, FALSE, &Timeout));
    for (i = 0; i < BURST / 2; ++i)
    {
        Packet = (PPACKET)AlpcGetMessageFromCompletionList(List, &Attributes);
        CheckPacket(Packet, Attributes);
        AlpcFreeCompletionListMessage(List, &Packet->Header);
    }
    Check(AlpcUnregisterCompletionListWorkerThread(List));
    return STATUS_SUCCESS;
}

static VOID
Server(PUNICODE_STRING Image)
{
    HANDLE Listener, Port, Child, Thread, Ready, Restricted;
    PVOID Key, Context;
    IO_STATUS_BLOCK IoStatus;
    ALPC_PORT_ASSOCIATE_COMPLETION_PORT Association;
    ALPC_PORT_COMPLETION_LIST_INFORMATION Info;
    ALPC_PORT_ATTRIBUTES Settings = {0};
    OBJECT_ATTRIBUTES Object;
    PROCESS_BASIC_INFORMATION Process;
    PALPC_MESSAGE_ATTRIBUTES Attributes;
    PPORT_MESSAGE Message;
    PACKET Packet;
    PPACKET Held[PAGE_SIZE / sizeof(Packet)];
    ULONG Id, Callback, i, Count;
    SIZE_T Size = PAGE_SIZE;

    Ok(NtAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&List, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    InitializeObjectAttributes(&Object, &ReadyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Ok(NtCreateEvent(&Ready, EVENT_ALL_ACCESS, &Object, NotificationEvent, FALSE));
    InitializeObjectAttributes(&Object, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Settings.Flags = ALPC_PORFLG_WAITABLE_PORT | ALPC_PORFLG_ALLOW_DUP_OBJECT;
    Settings.DupObjectTypes = ALPC_PORFLG_OBJECT_TYPE_EVENT;
    Settings.MaxMessageLength = sizeof(Packet);
    Ok(NtAlpcCreatePort(&Listener, &Object, &Settings));
    Check(!NT_SUCCESS(AlpcRegisterCompletionList(Listener, (PVOID)((PUCHAR)List + 1), Size, 1, 0)));
    Check(!NT_SUCCESS(AlpcRegisterCompletionList(Listener, List, Size - 1, 1, 0)));
    Check(!NT_SUCCESS(AlpcRegisterCompletionList(Listener, List, Size, 1, 1)));
    Ok(NtCreateIoCompletion(&Restricted, IO_COMPLETION_QUERY_STATE, NULL, 0));
    Association.CompletionKey = COMPLETION_KEY;
    Association.CompletionPort = Restricted;
    Check(
        NtAlpcSetInformation(Listener, AlpcAssociateCompletionPortInformation, &Association, sizeof(Association)) ==
        STATUS_ACCESS_DENIED);
    NtClose(Restricted);
    Ok(NtCreateIoCompletion(&Association.CompletionPort, IO_COMPLETION_ALL_ACCESS, NULL, 0));
    Ok(NtAlpcSetInformation(Listener, AlpcAssociateCompletionPortInformation, &Association, sizeof(Association)));
    Ok(AlpcRegisterCompletionList(Listener, List, Size, 1, ALPC_MESSAGE_CONTEXT_ATTRIBUTE));
    Check(AlpcRegisterCompletionList(Listener, List, Size, 1, 0) == STATUS_PORT_ALREADY_HAS_COMPLETION_LIST);
    Ok(NtAlpcQueryInformation(Listener, AlpcRegisterCompletionListInformation, &Info, sizeof(Info), &Count));
    Check(Count == sizeof(Info) && Info.Buffer == List && Info.Size == Size);
    Check(Info.AttributeFlags == ALPC_MESSAGE_CONTEXT_ATTRIBUTE && Info.ConcurrencyCount == 1);
    Check(AlpcRegisterCompletionListWorkerThread(List));
    Check(!AlpcRegisterCompletionListWorkerThread(List));
    Check(!AlpcGetMessageFromCompletionList(List, NULL));
    Check(NtRemoveIoCompletion(Association.CompletionPort, &Key, &Context, &IoStatus, &Poll) == STATUS_TIMEOUT);
    Child = StartClient(Image);
    Ok(NtRemoveIoCompletion(Association.CompletionPort, &Key, &Context, &IoStatus, &Timeout));
    Check(Key == COMPLETION_KEY && IoStatus.Status == STATUS_SUCCESS);
    Check(AlpcGetOutstandingCompletionListMessageCount(List) == 1);
    AlpcGetCompletionListLastMessageInformation(List, &Id, &Callback);
    Message = AlpcGetMessageFromCompletionList(List, NULL);
    Check(Message && Message->u2.s2.Type == LPC_CONNECTION_REQUEST);
    Check(Message->MessageId == Id && Message->CallbackId == Callback);
    Check(AlpcUnregisterCompletionList(Listener) == STATUS_RESOURCE_IN_USE);
    Ok(NtAlpcAcceptConnectPort(&Port, Listener, 0, NULL, &Settings, PORT_CONTEXT, Message, NULL, TRUE));
    AlpcFreeCompletionListMessage(List, Message);
    Ok(NtWaitForSingleObject(Ready, FALSE, &Timeout));
    NtClose(Ready);

    /* An ordinary receive must retire its list entry and admit the next packet. */
    i = AlpcGetOutstandingCompletionListMessageCount(List);
    Size = sizeof(Packet);
    Ok(NtAlpcSendWaitReceivePort(Port, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Poll));
    Check(Packet.Number == 0 && Packet.Checksum == ~0UL);
    Seen[0] = 1;
    Check(i > 0 && i == AlpcGetOutstandingCompletionListMessageCount(List));

    /* Keep all buffers until the list fills, then release them out of order. */
    for (Count = 0; Count < RTL_NUMBER_OF(Held); ++Count)
    {
        Held[Count] = (PPACKET)AlpcGetMessageFromCompletionList(List, &Attributes);
        if (!Held[Count])
            break;
        CheckPacket(Held[Count], Attributes);
        Check(Held[Count]->Number == Count + 1);
    }
    Check(Count > 0 && Count < RTL_NUMBER_OF(Held));
    for (i = Count; i > 0; --i)
    {
        Check(Held[i - 1]->Number == i);
        AlpcFreeCompletionListMessage(List, &Held[i - 1]->Header);
    }

    Ok(NtCreateThreadEx(&Thread, SYNCHRONIZE, NULL, NtCurrentProcess(), Worker, List, 0, 0, 0, 0, NULL));
    Ok(NtWaitForSingleObject(Thread, FALSE, &Timeout));
    NtClose(Thread);
    Ok(AlpcAdjustCompletionListConcurrencyCount(Listener, 2));
    Ok(NtAlpcQueryInformation(Listener, AlpcAdjustCompletionListConcurrencyCountInformation, &i, sizeof(i), NULL));
    Check(i == 2);
    Ok(NtCreateEvent(&Registered, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Ok(NtCreateEvent(&Start, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE));
    Ok(NtCreateThreadEx(&Thread, SYNCHRONIZE, NULL, NtCurrentProcess(), Worker, NULL, 0, 0, 0, 0, NULL));
    Ok(NtWaitForSingleObject(Registered, FALSE, &Timeout));
    Check(List->State.u1.s1.ActiveThreadCount == 2);
    Ok(NtSetEvent(Start, NULL));
    for (i = Count + 1; i < BURST / 2; ++i)
    {
        PPACKET Current = (PPACKET)AlpcGetMessageFromCompletionList(List, &Attributes);
        CheckPacket(Current, Attributes);
        AlpcFreeCompletionListMessage(List, &Current->Header);
    }
    Ok(NtWaitForSingleObject(Thread, FALSE, &Timeout));
    NtClose(Thread);
    NtClose(Start);
    NtClose(Registered);
    for (i = 0; i < BURST; ++i)
        Check(Seen[i]);
    Check(AlpcUnregisterCompletionListWorkerThread(List));
    Check(!AlpcUnregisterCompletionListWorkerThread(List));

    /* Unclaimed messages remain receivable through the ordinary port. */
    Ok(AlpcRundownCompletionList(Listener));
    Ok(AlpcUnregisterCompletionList(Listener));
    Size = sizeof(Packet);
    Ok(NtAlpcSendWaitReceivePort(Listener, 0, NULL, NULL, &Packet.Header, &Size, NULL, &Timeout));
    Check(Packet.Header.u2.s2.Type == LPC_DATAGRAM && Packet.Number == BURST);
    Ok(AlpcRegisterCompletionList(
        Listener, List, PAGE_SIZE, 1, ALPC_MESSAGE_CONTEXT_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE));
    Ok(NtWaitForSingleObject(Listener, FALSE, &Timeout));
    Message = AlpcGetMessageFromCompletionList(List, &Attributes);
    Check(Message && Message->u2.s2.Type == LPC_REQUEST);
    Check(
        Attributes && Attributes->ValidAttributes == (ALPC_MESSAGE_CONTEXT_ATTRIBUTE | ALPC_MESSAGE_HANDLE_ATTRIBUTE));
    Restricted = ((PATTRIBUTES)Attributes)->Handle.Handle;
    Check(NtWaitForSingleObject(Restricted, FALSE, &Poll) == STATUS_ACCESS_DENIED);
    Ok(NtSetEvent(Restricted, NULL));
    NtClose(Restricted);
    ((PPACKET)Message)->Number++;
    Ok(NtAlpcSendWaitReceivePort(Listener, ALPC_MSGFLG_REPLY_MESSAGE, Message, NULL, NULL, NULL, NULL, NULL));
    AlpcFreeCompletionListMessage(List, Message);
    Ok(NtWaitForSingleObject(Child, FALSE, &Timeout));
    Ok(NtQueryInformationProcess(Child, ProcessBasicInformation, &Process, sizeof(Process), NULL));
    Check(Process.ExitStatus == STATUS_SUCCESS);
    NtClose(Child);
    Message = AlpcGetMessageFromCompletionList(List, NULL);
    Check(Message && Message->u2.s2.Type == LPC_PORT_CLOSED);
    AlpcFreeCompletionListMessage(List, Message);
    Check(!AlpcGetOutstandingCompletionListMessageCount(List));
    Ok(NtAlpcDisconnectPort(Listener, 0));
    Check(!AlpcGetMessageFromCompletionList(List, NULL));
    do
    {
        Ok(NtRemoveIoCompletion(Association.CompletionPort, &Key, &Context, &IoStatus, &Poll));
        Check(Key == COMPLETION_KEY);
    } while (IoStatus.Status == STATUS_SUCCESS);
    Check(IoStatus.Status == STATUS_PORT_DISCONNECTED);
    Check(NtRemoveIoCompletion(Association.CompletionPort, &Key, &Context, &IoStatus, &Poll) == STATUS_TIMEOUT);
    NtClose(Port);
    NtClose(Listener);
    NtClose(Association.CompletionPort);
    Size = 0;
    Ok(NtFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&List, &Size, MEM_RELEASE));
    DbgPrint("ntalpclist: passed\n");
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
