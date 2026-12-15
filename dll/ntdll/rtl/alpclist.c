/*
 * PROJECT:     ReactOS NT User-Mode DLL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ALPC completion list dispatch
 */

#include <ntdll.h>
#include <reactos/alpc.h>

NTSTATUS
NTAPI
AlpcRegisterCompletionList(
    HANDLE PortHandle,
    PALPC_COMPLETION_LIST_HEADER Buffer,
    ULONG Size,
    ULONG ConcurrencyCount,
    ULONG AttributeFlags)
{
    ALPC_PORT_COMPLETION_LIST_INFORMATION Information;

    Information.Buffer = Buffer;
    Information.Size = Size;
    Information.ConcurrencyCount = ConcurrencyCount;
    Information.AttributeFlags = AttributeFlags;
    return NtAlpcSetInformation(PortHandle, AlpcRegisterCompletionListInformation, &Information, sizeof(Information));
}

NTSTATUS
NTAPI
AlpcUnregisterCompletionList(HANDLE PortHandle)
{
    return NtAlpcSetInformation(PortHandle, AlpcUnregisterCompletionListInformation, NULL, 0);
}

NTSTATUS
NTAPI
AlpcRundownCompletionList(HANDLE PortHandle)
{
    return NtAlpcSetInformation(PortHandle, AlpcCompletionListRundownInformation, NULL, 0);
}

NTSTATUS
NTAPI
AlpcAdjustCompletionListConcurrencyCount(HANDLE PortHandle, ULONG ConcurrencyCount)
{
    return NtAlpcSetInformation(
        PortHandle, AlpcAdjustCompletionListConcurrencyCountInformation, &ConcurrencyCount, sizeof(ConcurrencyCount));
}

static BOOLEAN
AlpcpValidList(PALPC_COMPLETION_LIST_HEADER List)
{
    return List && List->StartMagic == ALPC_LIST_START_MAGIC && List->EndMagic == ALPC_LIST_END_MAGIC;
}

static BOOLEAN
AlpcpListOperation(PALPC_COMPLETION_LIST_HEADER List, ALPC_LIST_OPERATION Operation, PPORT_MESSAGE *Message)
{
    ALPC_LIST_REQUEST Request;
    NTSTATUS Status;

    if (!AlpcpValidList(List))
        return FALSE;
    Request.List = List;
    Request.Operation = Operation;
    Request.Message = Message ? *Message : NULL;
    Status = NtAlpcQueryInformation(ALPC_LIST_PORT(List), AlpcCompletionListOperation, &Request, sizeof(Request), NULL);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    if (Message)
        *Message = Request.Message;
    return TRUE;
}

BOOLEAN
NTAPI
AlpcRegisterCompletionListWorkerThread(PVOID CompletionList)
{
    return AlpcpListOperation(CompletionList, AlpcListRegisterWorker, NULL);
}

BOOLEAN
NTAPI
AlpcUnregisterCompletionListWorkerThread(PVOID CompletionList)
{
    return AlpcpListOperation(CompletionList, AlpcListUnregisterWorker, NULL);
}

PALPC_MESSAGE_ATTRIBUTES
NTAPI
AlpcGetCompletionListMessageAttributes(PVOID CompletionList, PPORT_MESSAGE Message)
{
    PALPC_COMPLETION_LIST_HEADER List = CompletionList;
    ULONG_PTR Offset = (ULONG_PTR)Message - (ULONG_PTR)List;

    if (!AlpcpValidList(List) || !List->AttributeSize || Offset < List->DataOffset + List->AttributeSize ||
        Offset > List->TotalSize - sizeof(PORT_MESSAGE))
        return NULL;
    return (PALPC_MESSAGE_ATTRIBUTES)((PUCHAR)Message - List->AttributeSize);
}

PPORT_MESSAGE
NTAPI
AlpcGetMessageFromCompletionList(PVOID CompletionList, PALPC_MESSAGE_ATTRIBUTES *MessageAttributes)
{
    PALPC_COMPLETION_LIST_HEADER List = CompletionList;
    PPORT_MESSAGE Message = NULL;

    if (MessageAttributes)
        *MessageAttributes = NULL;
    if (!AlpcpValidList(List))
        return NULL;

    /* Only the claim is serialized. Each worker keeps its own message until free. */
    RtlAcquireSRWLockExclusive(&List->UserLock);
    if (AlpcpListOperation(List, AlpcListGetMessage, &Message) && MessageAttributes)
        *MessageAttributes = AlpcGetCompletionListMessageAttributes(List, Message);
    RtlReleaseSRWLockExclusive(&List->UserLock);
    return Message;
}

VOID
NTAPI
AlpcFreeCompletionListMessage(PVOID CompletionList, PPORT_MESSAGE Message)
{
    AlpcpListOperation(CompletionList, AlpcListFreeMessage, &Message);
}

VOID
NTAPI
AlpcGetCompletionListLastMessageInformation(PVOID CompletionList, PULONG LastMessageId, PULONG LastCallbackId)
{
    PALPC_COMPLETION_LIST_HEADER List = CompletionList;
    LARGE_INTEGER Ids;

    Ids.QuadPart = InterlockedCompareExchange64((PLONG64)&List->LastMessageId, 0, 0);
    *LastMessageId = Ids.LowPart;
    *LastCallbackId = Ids.HighPart;
}

ULONG
NTAPI
AlpcGetOutstandingCompletionListMessageCount(PVOID CompletionList)
{
    PALPC_COMPLETION_LIST_HEADER List = CompletionList;
    ULONG Returned, Posted;

    do
    {
        Returned = InterlockedCompareExchange((PLONG)&List->ReturnCount, 0, 0);
        Posted = InterlockedCompareExchange((PLONG)&List->PostCount, 0, 0);
    } while (Returned != InterlockedCompareExchange((PLONG)&List->ReturnCount, 0, 0));
    return Posted - Returned;
}
