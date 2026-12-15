/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native ALPC shared sections and message reserves
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/alpcfuncs.h>

#define Check(Condition) do { \
    if (!(Condition)) { \
        DbgPrint("ntalpcview: line %d failed: %s\n", __LINE__, #Condition); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

#define Ok(Call) do { \
    NTSTATUS Result = (Call); \
    if (Result != STATUS_SUCCESS) DbgPrint("ntalpcview: status %lx\n", Result); \
    Check(Result == STATUS_SUCCESS); \
} while (0)

#define DATA_SIZE (512 * 1024)
#define ATTRIBUTES_MASK (ALPC_MESSAGE_VIEW_ATTRIBUTE | ALPC_MESSAGE_CONTEXT_ATTRIBUTE)

typedef struct _ATTRIBUTES
{
    ALPC_MESSAGE_ATTRIBUTES Header;
    ALPC_DATA_VIEW_ATTR View;
    ALPC_CONTEXT_ATTR Context;
} ATTRIBUTES;

static UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\NtAlpcViewTest");
static UNICODE_STRING Command = RTL_CONSTANT_STRING(L"view-client");
static LARGE_INTEGER Timeout = {{(ULONG)-200000000, -1}};

static VOID
InitAttributes(ATTRIBUTES *Attributes)
{
    SIZE_T Size;

    Ok(AlpcInitializeMessageAttribute(ATTRIBUTES_MASK, &Attributes->Header, sizeof(*Attributes), &Size));
    Check(AlpcGetMessageAttribute(&Attributes->Header, ALPC_MESSAGE_VIEW_ATTRIBUTE) == &Attributes->View);
}

static VOID
CheckUnmapped(PVOID Base)
{
    MEMORY_BASIC_INFORMATION Info;

    Ok(NtQueryVirtualMemory(NtCurrentProcess(), Base, MemoryBasicInformation, &Info, sizeof(Info), NULL));
    Check(Info.State == MEM_FREE);
}

static VOID
Data(PALPC_DATA_VIEW_ATTR View, ULONG Key, BOOLEAN Write)
{
    PULONG Words = View->ViewBase;
    ULONG i, Value;

    Check(Words && View->ViewSize == DATA_SIZE);
    for (i = 0; i < DATA_SIZE / sizeof(ULONG); ++i)
    {
        Value = (i * 2654435761u) ^ Key;
        if (Write)
            Words[i] = Value;
        else
            Check(Words[i] == Value);
    }
}

static VOID
LocalSections(VOID)
{
    ALPC_PORT_ATTRIBUTES Limits = {0};
    ALPC_DATA_VIEW_ATTR View = {0};
    HANDLE Port, Other, Backing, ReadOnly;
    ALPC_HANDLE Section, Extra;
    SIZE_T Size;
    LARGE_INTEGER Length;
    ULONG Id;
    PVOID Replacement;

    Limits.MaxSectionSize = Limits.MaxTotalSectionSize = DATA_SIZE;
    Limits.MaxViewSize = DATA_SIZE / 2;
    Limits.MaxPoolUsage = 4096;
    Ok(NtAlpcCreatePort(&Port, NULL, &Limits));
    Ok(NtAlpcCreatePort(&Other, NULL, NULL));
    Check(!NT_SUCCESS(NtAlpcCreatePortSection(Port, 0, NULL, DATA_SIZE + 1, &Extra, &Size)));
    Ok(ZwAlpcCreatePortSection(Port, 0, NULL, DATA_SIZE, &Section, &Size));
    Check(Size == DATA_SIZE);
    Check(!NT_SUCCESS(NtAlpcCreatePortSection(Port, 0, NULL, 1, &Extra, &Size)));
    Limits.MaxTotalSectionSize /= 2;
    Check(NtAlpcSetInformation(Port, AlpcPortInformation, &Limits, sizeof(Limits)) == STATUS_INVALID_PORT_ATTRIBUTES);
    Limits.MaxTotalSectionSize = DATA_SIZE;
    View.SectionHandle = Section;
    View.ViewSize = DATA_SIZE;
    Check(!NT_SUCCESS(NtAlpcCreateSectionView(Port, 0, &View)));
    View.ViewSize /= 2;
    Check(!NT_SUCCESS(NtAlpcCreateSectionView(Other, 0, &View)));
    Ok(ZwAlpcCreateSectionView(Port, 0, &View));
    Check(!NT_SUCCESS(NtAlpcDeletePortSection(Port, 0, Section)));
    Check(!NT_SUCCESS(NtAlpcDeleteSectionView(Other, 0, View.ViewBase)));
    Check(!NT_SUCCESS(NtAlpcDeleteSectionView(Port, 0, (PUCHAR)View.ViewBase + 1)));
    Ok(ZwAlpcDeleteSectionView(Port, 0, View.ViewBase));
    CheckUnmapped(View.ViewBase);
    Ok(ZwAlpcDeletePortSection(Port, 0, Section));
    Check(!NT_SUCCESS(NtAlpcDeletePortSection(Port, 0, Section)));

    Length.QuadPart = DATA_SIZE;
    Ok(NtCreateSection(&Backing, SECTION_ALL_ACCESS, NULL, &Length, PAGE_READWRITE, SEC_COMMIT, NULL));
    Ok(NtDuplicateObject(NtCurrentProcess(), Backing, NtCurrentProcess(), &ReadOnly, SECTION_MAP_READ, 0, 0));
    Check(NtAlpcCreatePortSection(Port, 0, ReadOnly, DATA_SIZE, &Extra, &Size) == STATUS_ACCESS_DENIED);
    NtClose(ReadOnly);
    Ok(NtAlpcCreatePortSection(Port, 0, Backing, DATA_SIZE, &Section, &Size));
    NtClose(Backing);
    View.ViewBase = NULL;
    View.SectionHandle = Section;
    Ok(NtAlpcCreateSectionView(Port, 0, &View));
    *(PULONG)View.ViewBase = 42;
    Check(!NT_SUCCESS(NtAlpcCreateResourceReserve(Port, 0, 8192, &Id)));
    Ok(ZwAlpcCreateResourceReserve(Port, 0, 512, &Id));
    Check(!NT_SUCCESS(NtAlpcDeleteResourceReserve(Other, 0, Id)));
    Ok(ZwAlpcDeleteResourceReserve(Port, 0, Id));
    Check(!NT_SUCCESS(NtAlpcDeleteResourceReserve(Port, 0, Id)));

    /* An address reused for another section belongs to the new mapping. */
    Ok(NtUnmapViewOfSection(NtCurrentProcess(), View.ViewBase));
    Ok(NtCreateSection(&Backing, SECTION_ALL_ACCESS, NULL, &Length, PAGE_READWRITE, SEC_COMMIT, NULL));
    Replacement = View.ViewBase;
    Size = View.ViewSize;
    Ok(NtMapViewOfSection(Backing, NtCurrentProcess(), &Replacement, 0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READWRITE));
    Check(Replacement == View.ViewBase);
    *(PULONG)Replacement = 1234;
    Ok(NtClose(Port));
    Check(*(PULONG)Replacement == 1234);
    Ok(NtUnmapViewOfSection(NtCurrentProcess(), Replacement));
    NtClose(Backing);
    NtClose(Other);
}

static NTSTATUS
Request(HANDLE Port, ULONG Id, ATTRIBUTES *Send, ATTRIBUTES *Receive)
{
    PORT_MESSAGE Message = {0};
    SIZE_T Size = sizeof(Message);

    Message.u1.s1.TotalLength = sizeof(Message);
    Message.MessageId = Id;
    Send->Header.ValidAttributes = ATTRIBUTES_MASK;
    return NtAlpcSendWaitReceivePort(
        Port, ALPC_MSGFLG_SYNC_REQUEST, &Message, &Send->Header, &Message, &Size, &Receive->Header, &Timeout);
}

static VOID
Client(VOID)
{
    HANDLE Port;
    ATTRIBUTES Send, Receive;
    SIZE_T Size;
    ULONG Id, Key = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);

    Ok(NtAlpcConnectPort(&Port, &Name, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, &Timeout));
    InitAttributes(&Send);
    InitAttributes(&Receive);
    Ok(NtAlpcCreatePortSection(Port, 0, NULL, DATA_SIZE, &Send.View.SectionHandle, &Size));
    Send.View.ViewSize = DATA_SIZE;
    Ok(NtAlpcCreateSectionView(Port, 0, &Send.View));
    Data(&Send.View, Key, TRUE);
    Ok(NtAlpcCreateResourceReserve(Port, 0, sizeof(PORT_MESSAGE), &Id));
    Check(Request(Port, Id, &Send, &Receive) == STATUS_CANCELLED);
    Ok(Request(Port, Id, &Send, &Receive));
    Check(Receive.Header.ValidAttributes == ATTRIBUTES_MASK);
    Check(!(Receive.View.Flags & ALPC_VIEWFLG_NOT_SECURE));
    Data(&Send.View, Key + 1, FALSE);
    Data(&Receive.View, ~Key, FALSE);
    Data(&Receive.View, ~Key + 1, TRUE);
    Ok(NtAlpcDeleteSectionView(Port, 0, Receive.View.ViewBase));
    Send.View.Flags = ALPC_VIEWFLG_AUTO_RELEASE;
    Ok(Request(Port, Id, &Send, &Receive));
    Check(Receive.Header.ValidAttributes == ALPC_MESSAGE_CONTEXT_ATTRIBUTE);
    Ok(NtAlpcDeleteResourceReserve(Port, 0, Id));
    CheckUnmapped(Send.View.ViewBase);
    Ok(NtAlpcDeletePortSection(Port, 0, Send.View.SectionHandle));

    /* Leave a section, mapping and reserve for process rundown. */
    Ok(NtAlpcCreateResourceReserve(Port, 0, sizeof(PORT_MESSAGE), &Id));
    Ok(NtAlpcCreatePortSection(Port, 0, NULL, DATA_SIZE, &Send.View.SectionHandle, &Size));
    Send.View.Flags = 0;
    Send.View.ViewBase = NULL;
    Ok(NtAlpcCreateSectionView(Port, 0, &Send.View));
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

static VOID
Receive(HANDLE Port, PPORT_MESSAGE Message, ATTRIBUTES *Attributes)
{
    SIZE_T Size = sizeof(*Message);

    Ok(NtAlpcSendWaitReceivePort(Port, 0, NULL, NULL, Message, &Size, &Attributes->Header, &Timeout));
}

static VOID
CancelQueued(HANDLE Port, ATTRIBUTES *Attributes)
{
    PORT_MESSAGE Message = {0};
    ULONG Id, i;

    Ok(NtAlpcCreateResourceReserve(Port, 0, sizeof(Message), &Id));
    Message.u1.s1.TotalLength = sizeof(Message);
    Message.MessageId = Id;
    Attributes->Header.ValidAttributes = ATTRIBUTES_MASK;
    for (i = 0; i < 3; ++i)
    {
        Ok(NtAlpcSendWaitReceivePort(Port, 0, &Message, &Attributes->Header, NULL, NULL, NULL, NULL));
        Check(
            NtAlpcSendWaitReceivePort(Port, 0, &Message, &Attributes->Header, NULL, NULL, NULL, NULL) ==
            STATUS_RESOURCE_IN_USE);
        Check(NtAlpcDeleteResourceReserve(Port, 0, Id) == STATUS_RESOURCE_IN_USE);
        Ok(NtAlpcCancelMessage(Port, ALPC_CANCELFLG_TRY_CANCEL, &Attributes->Context));
    }
    Ok(NtAlpcDeleteResourceReserve(Port, 0, Id));
}

static VOID
Server(PUNICODE_STRING Image)
{
    HANDLE Listener, Port[2], Child[2];
    OBJECT_ATTRIBUTES Object;
    ATTRIBUTES Input[2], Output;
    PORT_MESSAGE Message[2];
    PROCESS_BASIC_INFORMATION Process;
    SIZE_T Size;
    ULONG i, Key;

    LocalSections();
    InitializeObjectAttributes(&Object, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Ok(NtAlpcCreatePort(&Listener, &Object, NULL));
    for (i = 0; i < 2; ++i)
    {
        InitAttributes(&Input[i]);
        Child[i] = StartClient(Image);
        Receive(Listener, &Message[i], &Input[i]);
        Check(Message[i].u2.s2.Type == LPC_CONNECTION_REQUEST);
        Ok(NtAlpcAcceptConnectPort(&Port[i], Listener, 0, NULL, NULL, UlongToPtr(i + 1), &Message[i], NULL, TRUE));
        Receive(Port[i], &Message[i], &Input[i]);
        Check(Input[i].Header.ValidAttributes == ATTRIBUTES_MASK);
        Ok(NtAlpcDeleteSectionView(Port[i], 0, Input[i].View.ViewBase));
        Ok(NtAlpcCancelMessage(Port[i], 0, &Input[i].Context));
        Size = 1;
        Check(
            NtAlpcSendWaitReceivePort(Listener, 0, NULL, NULL, &Message[i], &Size, &Input[i].Header, &Timeout) ==
            STATUS_BUFFER_TOO_SMALL);
        Receive(Listener, &Message[i], &Input[i]);
        Check(Input[i].Header.ValidAttributes == ATTRIBUTES_MASK);
        Check(Input[i].Context.PortContext == UlongToPtr(i + 1));
    }
    Check(Input[0].View.ViewBase != Input[1].View.ViewBase);
    for (i = 0; i < 2; ++i)
    {
        Key = HandleToUlong(Message[i].ClientId.UniqueProcess);
        Data(&Input[i].View, Key, FALSE);
        Data(&Input[i].View, Key + 1, TRUE);
        Ok(NtAlpcDeleteSectionView(Listener, 0, Input[i].View.ViewBase));
        InitAttributes(&Output);
        Ok(NtAlpcCreatePortSection(
            Port[i], ALPC_CREATEPORTSECTIONFLG_SECURE, NULL, DATA_SIZE, &Output.View.SectionHandle, &Size));
        Output.View.ViewSize = DATA_SIZE;
        Ok(NtAlpcCreateSectionView(Port[i], 0, &Output.View));
        Data(&Output.View, ~Key, TRUE);
        CancelQueued(Port[i], &Output);
        Output.Header.ValidAttributes = ALPC_MESSAGE_VIEW_ATTRIBUTE;
        Ok(NtAlpcSendWaitReceivePort(
            Port[i], ALPC_MSGFLG_REPLY_MESSAGE, &Message[i], &Output.Header, NULL, NULL, NULL, NULL));
        Receive(Port[i], &Message[i], &Input[i]);
        Data(&Output.View, ~Key + 1, FALSE);
        Data(&Input[i].View, Key + 1, FALSE);
        Ok(NtAlpcDeleteSectionView(Port[i], 0, Input[i].View.ViewBase));
        Ok(NtAlpcSendWaitReceivePort(Port[i], ALPC_MSGFLG_REPLY_MESSAGE, &Message[i], NULL, NULL, NULL, NULL, NULL));
        Ok(NtWaitForSingleObject(Child[i], FALSE, &Timeout));
        Ok(NtQueryInformationProcess(Child[i], ProcessBasicInformation, &Process, sizeof(Process), NULL));
        Check(Process.ExitStatus == STATUS_SUCCESS);
        NtClose(Child[i]);
        NtClose(Port[i]);
        CheckUnmapped(Output.View.ViewBase);
    }
    NtClose(Listener);
    DbgPrint("ntalpcview: passed\n");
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
