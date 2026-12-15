/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ALPC completion lists and I/O completion port notifications
 */

#include <ntoskrnl.h>
#include <internal/alpc.h>
#include <reactos/alpc.h>

#define TAG_ALPC_LIST 'lcLA'
#define ALPC_BLOCK_SIZE (ALPC_COMPLETION_LIST_BUFFER_GRANULARITY_MASK + 1)
#define ALPC_HELD 0x8000

typedef struct _ALPCP_WORKER
{
    LIST_ENTRY Link;
    PETHREAD Thread;
} ALPCP_WORKER, *PALPCP_WORKER;

typedef struct _ALPCP_COMPLETION
{
    PEPROCESS Process;
    LONG References;
    SIZE_T Charge;
    PMDL Mdl;
    PALPC_COMPLETION_LIST_HEADER Header;
    ALPC_PORT_COMPLETION_LIST_INFORMATION Info;
    ULONG AttributeSize;
    ULONG DataOffset;
    ULONG Capacity;
    PULONG Entries;
    RTL_BITMAP Bitmap;
    RTL_BITMAP SharedBitmap;
    ALPC_COMPLETION_LIST_STATE State;
    LIST_ENTRY Workers;
    ULONG ClaimOffset;
    ULONG HeldCount;
    BOOLEAN Removed;
    BOOLEAN Rundown;
    BOOLEAN Overflow;
    USHORT Blocks[ANYSIZE_ARRAY];
} ALPCP_COMPLETION, *PALPCP_COMPLETION;

static VOID
AlpcpReleaseWorker(PALPCP_WORKER Worker)
{
    RemoveEntryList(&Worker->Link);
    ObDereferenceObjectDeferDelete(Worker->Thread);
    ExFreePoolWithTag(Worker, TAG_ALPC_LIST);
}

static VOID
AlpcpReleaseList(PALPCP_COMPLETION List)
{
    if (InterlockedDecrement(&List->References))
        return;

    while (!IsListEmpty(&List->Workers))
        AlpcpReleaseWorker(CONTAINING_RECORD(List->Workers.Flink, ALPCP_WORKER, Link));
    if (List->Mdl)
    {
        if (List->Mdl->MdlFlags & MDL_PAGES_LOCKED)
            MmUnlockPages(List->Mdl);
        IoFreeMdl(List->Mdl);
    }
    PsReturnPoolQuota(List->Process, PagedPool, List->Charge);
    ObDereferenceObjectDeferDelete(List->Process);
    ExFreePoolWithTag(List, TAG_ALPC_LIST);
}

static NTSTATUS
AlpcpAllocateList(PALPC_PORT_COMPLETION_LIST_INFORMATION Info, PALPCP_COMPLETION *Result)
{
    PALPCP_COMPLETION List;
    PEPROCESS Process = PsGetCurrentProcess();
    ULONG Capacity, BitmapSize, BlockSize, Size;
    NTSTATUS Status;

    Capacity = Info->Size / ALPC_BLOCK_SIZE;
    if (!Info->Buffer || BYTE_OFFSET(Info->Buffer) || !Info->Size || BYTE_OFFSET(Info->Size) ||
        Capacity > (1UL << 24) || Info->ConcurrencyCount > MAXUSHORT ||
        (Info->AttributeFlags & ~ALPC_MESSAGE_ATTRIBUTES_ALL))
        return STATUS_INVALID_PARAMETER;

    BitmapSize = ((Capacity + 31) / 32) * sizeof(ULONG);
    BlockSize = ALIGN_UP_BY(FIELD_OFFSET(ALPCP_COMPLETION, Blocks) + Capacity * sizeof(USHORT), sizeof(ULONG));
    Size = BlockSize + BitmapSize;
    Status = PsChargeProcessPoolQuota(Process, PagedPool, Size);
    if (!NT_SUCCESS(Status))
        return Status;
    List = ExAllocatePoolWithTag(PagedPool, Size, TAG_ALPC_LIST);
    if (!List)
    {
        PsReturnPoolQuota(Process, PagedPool, Size);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(List, Size);
    List->References = 1;
    List->Charge = Size;
    List->Process = Process;
    ObReferenceObject(Process);
    InitializeListHead(&List->Workers);
    List->Info = *Info;
    if (!List->Info.ConcurrencyCount)
        List->Info.ConcurrencyCount = KeNumberProcessors;
    if (Info->AttributeFlags)
    {
        List->AttributeSize = sizeof(ALPC_MESSAGE_ATTRIBUTES);
        if (Info->AttributeFlags & ALPC_MESSAGE_SECURITY_ATTRIBUTE)
            List->AttributeSize += sizeof(ALPC_SECURITY_ATTR);
        if (Info->AttributeFlags & ALPC_MESSAGE_VIEW_ATTRIBUTE)
            List->AttributeSize += sizeof(ALPC_DATA_VIEW_ATTR);
        if (Info->AttributeFlags & ALPC_MESSAGE_CONTEXT_ATTRIBUTE)
            List->AttributeSize += sizeof(ALPC_CONTEXT_ATTR);
        if (Info->AttributeFlags & ALPC_MESSAGE_HANDLE_ATTRIBUTE)
            List->AttributeSize += sizeof(ALPC_HANDLE_ATTR);
    }

    /* Only use kernel copies of sizes, allocation state and queue indices. */
    List->Capacity = Capacity;
    List->DataOffset = ALIGN_UP_BY(
        sizeof(ALPC_COMPLETION_LIST_HEADER) + sizeof(HANDLE) + Capacity * sizeof(ULONG) + BitmapSize, ALPC_BLOCK_SIZE);
    RtlInitializeBitMap(
        &List->Bitmap, (PULONG)((PUCHAR)List + BlockSize), (Info->Size - List->DataOffset) / ALPC_BLOCK_SIZE);
    List->Mdl = IoAllocateMdl(Info->Buffer, Info->Size, FALSE, FALSE, NULL);
    if (!List->Mdl)
    {
        AlpcpReleaseList(List);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    _SEH2_TRY
    {
        MmProbeAndLockPages(List->Mdl, KeGetPreviousMode(), IoWriteAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (NT_SUCCESS(Status))
    {
        List->Header = MmGetSystemAddressForMdlSafe(List->Mdl, NormalPagePriority);
        if (!List->Header)
            Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!NT_SUCCESS(Status))
    {
        AlpcpReleaseList(List);
        return Status;
    }
    *Result = List;
    return STATUS_SUCCESS;
}

static VOID
AlpcpInitializeList(PALPCP_COMPLETION List, HANDLE Handle)
{
    PALPC_COMPLETION_LIST_HEADER Header = List->Header;

    RtlZeroMemory(Header, List->DataOffset);
    Header->TotalSize = List->Info.Size;
    Header->ListOffset = sizeof(*Header) + sizeof(HANDLE);
    Header->ListSize = List->Capacity * sizeof(ULONG);
    Header->BitmapOffset = Header->ListOffset + Header->ListSize;
    Header->BitmapSize = ((List->Capacity + 31) / 32) * sizeof(ULONG);
    Header->DataOffset = List->DataOffset;
    Header->DataSize = List->Info.Size - List->DataOffset;
    Header->AttributeFlags = List->Info.AttributeFlags;
    Header->AttributeSize = List->AttributeSize;
    ALPC_LIST_PORT(Header) = Handle;
    List->Entries = (PULONG)((PUCHAR)Header + sizeof(*Header) + sizeof(HANDLE));
    RtlInitializeBitMap(&List->SharedBitmap, List->Entries + List->Capacity, List->Bitmap.SizeOfBitMap);
    Header->EndMagic = ALPC_LIST_END_MAGIC;
    Header->StartMagic = ALPC_LIST_START_MAGIC;
}

static VOID
AlpcpPublishState(PALPCP_COMPLETION List)
{
    InterlockedExchange64((PLONG64)&List->Header->State.u1.Value, List->State.u1.Value);
    ++List->Header->LogSequenceNumber;
}

static VOID
AlpcpNotify(PALPCP_PORT Port, NTSTATUS Status)
{
    if (Port->CompletionPort)
        IoSetIoCompletion(Port->CompletionPort, Port->CompletionKey, NULL, Status, 0, FALSE);
}

/* A server message may be received on either the communication port or its listener. */
static PULONG
AlpcpMessageOffset(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    return &Message->CompletionOffset[Port != Message->Target];
}

static BOOLEAN
AlpcpMatchesPort(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    return !Message->Delivered &&
           (Message->Target == Port || (Port->Type == AlpcConnectionPort && Message->Target->Type == AlpcServerPort));
}

static BOOLEAN
AlpcpInsertEntry(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    PALPCP_COMPLETION List = Port->Completion;
    PALPC_COMPLETION_LIST_HEADER Header = List->Header;
    ULONG Length = (USHORT)Message->Header.u1.s1.TotalLength;
    ULONG Blocks = (Length + List->AttributeSize + ALPC_BLOCK_SIZE - 1) / ALPC_BLOCK_SIZE;
    ULONG Index, Offset, Tail;
    PALPC_MESSAGE_ATTRIBUTES Attributes;
    LARGE_INTEGER Ids;

    Index = RtlFindClearBitsAndSet(&List->Bitmap, Blocks, 0);
    if (Index == MAXULONG)
    {
        List->Overflow = TRUE;
        return FALSE;
    }

    RtlSetBits(&List->SharedBitmap, Index, Blocks);
    List->Blocks[Index] = Blocks;
    Offset = List->DataOffset + Index * ALPC_BLOCK_SIZE;
    if (List->AttributeSize)
    {
        Attributes = (PALPC_MESSAGE_ATTRIBUTES)((PUCHAR)Header + Offset);
        RtlZeroMemory(Attributes, List->AttributeSize);
        Attributes->AllocatedAttributes = List->Info.AttributeFlags;
        Offset += List->AttributeSize;
    }
    RtlCopyMemory((PUCHAR)Header + Offset, &Message->Header, Length);
    *AlpcpMessageOffset(Port, Message) = Offset;
    Tail = List->State.u1.s1.Tail;
    List->Entries[Tail] = Offset;
    List->State.u1.s1.Tail = (Tail + 1) % List->Capacity;
    Ids.LowPart = Message->Header.MessageId;
    Ids.HighPart = Message->Header.CallbackId;
    InterlockedExchange64((PLONG64)&Header->LastMessageId, Ids.QuadPart);
    ++Header->PostCount;
    AlpcpPublishState(List);
    return TRUE;
}

static VOID
AlpcpFillList(PALPCP_PORT Port, PALPCP_MESSAGE Exclude)
{
    PALPCP_COMPLETION List = Port->Completion;
    PLIST_ENTRY Head = &Port->ConnectionPort->Messages, Entry;
    PALPCP_MESSAGE Message;

    List->Overflow = FALSE;
    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        if (Message != Exclude && AlpcpMatchesPort(Port, Message) && !*AlpcpMessageOffset(Port, Message) &&
            !AlpcpInsertEntry(Port, Message))
            break;
    }
}

static VOID
AlpcpPostToPort(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    PALPCP_COMPLETION List = Port->Completion;

    if (List && !List->Rundown && !List->Overflow)
        AlpcpInsertEntry(Port, Message);
    AlpcpNotify(Port, STATUS_SUCCESS);
}

VOID
AlpcpPostCompletion(PALPCP_MESSAGE Message)
{
    PALPCP_PORT Target = Message->Target;

    AlpcpPostToPort(Target, Message);
    if (Target->Type == AlpcServerPort)
        AlpcpPostToPort(Target->ConnectionPort, Message);
}

static ULONG
AlpcpBlockIndex(PALPCP_COMPLETION List, ULONG Offset)
{
    return (Offset - List->DataOffset - List->AttributeSize) / ALPC_BLOCK_SIZE;
}

static VOID
AlpcpFreeBlocks(PALPCP_COMPLETION List, ULONG Offset)
{
    ULONG Index = AlpcpBlockIndex(List, Offset);
    ULONG Blocks = List->Blocks[Index] & ~ALPC_HELD;

    List->Blocks[Index] = 0;
    RtlClearBits(&List->Bitmap, Index, Blocks);
    RtlClearBits(&List->SharedBitmap, Index, Blocks);
    ++List->Header->ReturnCount;
}

static VOID
AlpcpRemoveEntry(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    PALPCP_COMPLETION List = Port->Completion;
    PULONG Slot = AlpcpMessageOffset(Port, Message);
    ULONG Head, Entry, Previous;

    if (!*Slot)
    {
        if (List && List->Overflow && !List->Rundown && !Message->Delivered)
            AlpcpFillList(Port, Message);
        return;
    }
    Head = List->State.u1.s1.Head;
    Entry = Head;
    /* Cancellation may remove a message from the middle of the ring. */
    while (Entry != List->State.u1.s1.Tail && List->Entries[Entry] != *Slot)
        Entry = (Entry + 1) % List->Capacity;
    if (Entry != List->State.u1.s1.Tail)
    {
        while (Entry != Head)
        {
            Previous = Entry ? Entry - 1 : List->Capacity - 1;
            List->Entries[Entry] = List->Entries[Previous];
            Entry = Previous;
        }
    }
    List->Entries[Head] = 0;
    List->State.u1.s1.Head = (Head + 1) % List->Capacity;
    if (List->ClaimOffset == *Slot)
        List->Removed = TRUE;
    else
    {
        AlpcpFreeBlocks(List, *Slot);
        if (!List->Rundown && List->Overflow)
            AlpcpFillList(Port, Message);
    }
    *Slot = 0;
    AlpcpPublishState(List);
}

VOID
AlpcpRemoveCompletion(PALPCP_MESSAGE Message)
{
    PALPCP_PORT Target = Message->Target;

    AlpcpRemoveEntry(Target, Message);
    if (Target->Type == AlpcServerPort)
        AlpcpRemoveEntry(Target->ConnectionPort, Message);
}

static PALPCP_COMPLETION
AlpcpDetachList(PALPCP_PORT Port)
{
    PALPCP_COMPLETION List = Port->Completion;
    PLIST_ENTRY Head = &Port->ConnectionPort->Messages, Entry;
    PALPCP_MESSAGE Message;

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        if (AlpcpMatchesPort(Port, Message))
            *AlpcpMessageOffset(Port, Message) = 0;
    }
    List->Rundown = TRUE;
    List->Header->StartMagic = 0;
    List->Header->EndMagic = 0;
    List->Header->ReturnCount = List->Header->PostCount;
    List->State.u1.Value = 0;
    AlpcpPublishState(List);
    Port->Completion = NULL;
    return List;
}

VOID
AlpcpDisconnectCompletion(PALPCP_PORT Port)
{
    if (Port->Completion)
        Port->Completion->Rundown = TRUE;
    AlpcpNotify(Port, STATUS_PORT_DISCONNECTED);
}

VOID
AlpcpCloseProcessCompletion(PALPCP_PORT Port, PEPROCESS Process)
{
    PALPCP_COMPLETION List = NULL;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    if (Port->Completion && Port->Completion->Process == Process)
        List = AlpcpDetachList(Port);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (List)
        AlpcpReleaseList(List);
}

VOID
AlpcpDeleteCompletion(PALPCP_PORT Port)
{
    if (Port->Completion)
        AlpcpCloseProcessCompletion(Port, Port->Completion->Process);
    if (Port->CompletionPort)
        ObDereferenceObject(Port->CompletionPort);
}

static NTSTATUS
AlpcpSetCompletion(
    PALPCP_PORT Port,
    HANDLE PortHandle,
    ALPC_PORT_INFORMATION_CLASS InformationClass,
    PVOID Information,
    ULONG Length)
{
    ALPC_PORT_ASSOCIATE_COMPLETION_PORT Association;
    ALPC_PORT_COMPLETION_LIST_INFORMATION Info;
    PALPCP_COMPLETION List = NULL;
    PVOID Queue = NULL;
    ULONG Count = 0;
    NTSTATUS Status;

    switch (InformationClass)
    {
        case AlpcAssociateCompletionPortInformation:
            if (Length != sizeof(Association))
                return STATUS_INFO_LENGTH_MISMATCH;
            Status = AlpcpRead(&Association, Information, Length);
            if (!NT_SUCCESS(Status))
                return Status;
            Status = ObReferenceObjectByHandle(
                Association.CompletionPort, IO_COMPLETION_MODIFY_STATE, IoCompletionType, KeGetPreviousMode(), &Queue,
                NULL);
            if (!NT_SUCCESS(Status))
                return Status;
            break;

        case AlpcRegisterCompletionListInformation:
            if (Length != sizeof(Info))
                return STATUS_INFO_LENGTH_MISMATCH;
            Status = AlpcpRead(&Info, Information, Length);
            if (!NT_SUCCESS(Status))
                return Status;
            Status = AlpcpAllocateList(&Info, &List);
            if (!NT_SUCCESS(Status))
                return Status;
            break;

        case AlpcAdjustCompletionListConcurrencyCountInformation:
            if (Length != sizeof(Count))
                return STATUS_INFO_LENGTH_MISMATCH;
            Status = AlpcpRead(&Count, Information, Length);
            if (!NT_SUCCESS(Status))
                return Status;
            if (Count > MAXUSHORT)
                return STATUS_INVALID_PARAMETER;
            if (!Count)
                Count = KeNumberProcessors;
            break;

        case AlpcUnregisterCompletionListInformation:
        case AlpcCompletionListRundownInformation:
            if (Length)
                return STATUS_INFO_LENGTH_MISMATCH;
            break;

        default:
            return STATUS_INVALID_INFO_CLASS;
    }

    Status = STATUS_SUCCESS;
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    if (Port->Disconnected && InformationClass != AlpcUnregisterCompletionListInformation)
        Status = STATUS_PORT_DISCONNECTED;
    else if (Queue)
    {
        if (Port->CompletionPort)
            Status = STATUS_PORT_ALREADY_SET;
        else
        {
            Port->CompletionPort = Queue;
            Port->CompletionKey = Association.CompletionKey;
            Queue = NULL;
            if (KeReadStateEvent(&Port->Event))
                AlpcpNotify(Port, STATUS_SUCCESS);
        }
    }
    else if (List)
    {
        if (Port->Completion)
            Status = STATUS_PORT_ALREADY_HAS_COMPLETION_LIST;
        else
        {
            AlpcpInitializeList(List, PortHandle);
            Port->Completion = List;
            List = NULL;
            AlpcpFillList(Port, NULL);
        }
    }
    else if (!Port->Completion)
        Status = STATUS_NOT_FOUND;
    else if (Port->Completion->Process != PsGetCurrentProcess())
        Status = STATUS_ACCESS_DENIED;
    else if (InformationClass == AlpcUnregisterCompletionListInformation)
    {
        if (Port->Completion->ClaimOffset || Port->Completion->HeldCount)
            Status = STATUS_RESOURCE_IN_USE;
        else
            List = AlpcpDetachList(Port);
    }
    else if (InformationClass == AlpcCompletionListRundownInformation)
        Port->Completion->Rundown = TRUE;
    else
        Port->Completion->Info.ConcurrencyCount = Count;
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (List)
        AlpcpReleaseList(List);
    if (Queue)
        ObDereferenceObject(Queue);
    return Status;
}

NTSTATUS
AlpcpSetCompletionInformation(
    HANDLE PortHandle,
    ALPC_PORT_INFORMATION_CLASS InformationClass,
    PVOID Information,
    ULONG Length)
{
    PALPCP_PORT Port;
    NTSTATUS Status;

    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    if (KeGetPreviousMode() != KernelMode && Port->Creator.UniqueProcess != PsGetCurrentProcessId())
        Status = STATUS_ACCESS_DENIED;
    else
        Status = AlpcpSetCompletion(Port, PortHandle, InformationClass, Information, Length);
    ObDereferenceObject(Port);
    return Status;
}

static NTSTATUS
AlpcpChangeWorker(PALPCP_COMPLETION List, BOOLEAN Register)
{
    PETHREAD Thread = PsGetCurrentThread();
    PLIST_ENTRY Entry = List->Workers.Flink;
    PALPCP_WORKER Worker;

    while (Entry != &List->Workers)
    {
        Worker = CONTAINING_RECORD(Entry, ALPCP_WORKER, Link);
        Entry = Entry->Flink;
        if (Worker->Thread == Thread)
        {
            if (Register)
                return STATUS_ALREADY_REGISTERED;
            AlpcpReleaseWorker(Worker);
            --List->State.u1.s1.ActiveThreadCount;
            AlpcpPublishState(List);
            return STATUS_SUCCESS;
        }
        if (PsIsThreadTerminating(Worker->Thread))
        {
            AlpcpReleaseWorker(Worker);
            --List->State.u1.s1.ActiveThreadCount;
            AlpcpPublishState(List);
        }
    }
    if (!Register)
        return STATUS_NOT_FOUND;
    if (List->Rundown || List->State.u1.s1.ActiveThreadCount >= List->Info.ConcurrencyCount)
        return STATUS_DEVICE_BUSY;

    Worker = ExAllocatePoolWithQuotaTag(PagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE, sizeof(*Worker), TAG_ALPC_LIST);
    if (!Worker)
        return STATUS_INSUFFICIENT_RESOURCES;
    ObReferenceObject(Thread);
    Worker->Thread = Thread;
    InsertTailList(&List->Workers, &Worker->Link);
    ++List->State.u1.s1.ActiveThreadCount;
    AlpcpPublishState(List);
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpReturnEntry(PALPCP_PORT Port, PPORT_MESSAGE Message)
{
    PALPCP_COMPLETION List = Port->Completion;
    ULONG_PTR Offset = (ULONG_PTR)Message - (ULONG_PTR)List->Info.Buffer;
    ULONG Index;

    if (Offset < List->DataOffset + List->AttributeSize || Offset >= List->Info.Size ||
        ((Offset - List->AttributeSize) & ALPC_COMPLETION_LIST_BUFFER_GRANULARITY_MASK))
        return STATUS_INVALID_PARAMETER;
    Index = AlpcpBlockIndex(List, Offset);
    if (!(List->Blocks[Index] & ALPC_HELD))
        return STATUS_INVALID_PARAMETER;
    AlpcpFreeBlocks(List, Offset);
    --List->HeldCount;
    if (!List->Rundown && List->Overflow)
        AlpcpFillList(Port, NULL);
    return STATUS_SUCCESS;
}

/* The port lock protects the reservation. Attribute transfer may fault, open
 * handles or map views and therefore runs in the receiving process without it. */
static NTSTATUS
AlpcpClaimEntry(PALPCP_PORT Port, PALPC_LIST_REQUEST Output)
{
    PALPCP_COMPLETION List = Port->Completion;
    PLIST_ENTRY Head = &Port->ConnectionPort->Messages, Entry;
    PALPCP_MESSAGE Message;
    ALPCP_RECEIVE Receive;
    PALPC_MESSAGE_ATTRIBUTES Attributes = NULL;
    PPORT_MESSAGE Buffer;
    ULONG Offset = 0, Id = 0, Flags;
    NTSTATUS Status;

    if (List->Rundown || List->ClaimOffset)
        return STATUS_DEVICE_BUSY;
    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        if (!Message->Busy && AlpcpMatchesPort(Port, Message))
        {
            Offset = *AlpcpMessageOffset(Port, Message);
            Id = Message->Header.MessageId;
            break;
        }
    }
    if (!Offset)
        return STATUS_NO_MORE_ENTRIES;

    List->ClaimOffset = Offset;
    InterlockedIncrement(&List->References);
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    Buffer = (PPORT_MESSAGE)((PUCHAR)List->Info.Buffer + Offset);
    if (List->AttributeSize)
        Attributes = (PALPC_MESSAGE_ATTRIBUTES)((PUCHAR)Buffer - List->AttributeSize);
    Status = AlpcpWrite(&Output->Message, &Buffer, sizeof(Buffer));
    if (NT_SUCCESS(Status))
    {
        Status = AlpcpPrepareReceive(&Receive, NULL, NULL, Attributes, NULL, 0);
        if (NT_SUCCESS(Status))
        {
            /* Allocation flags in the shared mapping are writable by the caller. */
            Flags = (Receive.Slots.Security ? ALPC_MESSAGE_SECURITY_ATTRIBUTE : 0) |
                    (Receive.Slots.View ? ALPC_MESSAGE_VIEW_ATTRIBUTE : 0) |
                    (Receive.Slots.Context ? ALPC_MESSAGE_CONTEXT_ATTRIBUTE : 0) |
                    (Receive.Slots.Handle ? ALPC_MESSAGE_HANDLE_ATTRIBUTE : 0);
            if (Flags != List->Info.AttributeFlags)
                Status = STATUS_INVALID_PARAMETER;
            else
            {
                Receive.ExpectedMessageId = Id;
                Status = AlpcpReceiveMessage(Port, &Receive);
            }
        }
    }
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    List->ClaimOffset = 0;
    if (Status == STATUS_SUCCESS)
    {
        List->Blocks[AlpcpBlockIndex(List, Offset)] |= ALPC_HELD;
        ++List->HeldCount;
    }
    else if (List->Removed)
    {
        AlpcpFreeBlocks(List, Offset);
        if (!List->Rundown && List->Overflow)
            AlpcpFillList(Port, NULL);
    }
    List->Removed = FALSE;
    AlpcpReleaseList(List);
    return Status;
}

NTSTATUS
AlpcpQueryCompletionInformation(
    PALPCP_PORT Port,
    ALPC_PORT_INFORMATION_CLASS InformationClass,
    PVOID Information,
    ULONG Length,
    PULONG ReturnLength)
{
    ALPC_LIST_REQUEST Request;
    ALPC_PORT_COMPLETION_LIST_INFORMATION Info = {0};
    PALPCP_COMPLETION List;
    ULONG Size;
    NTSTATUS Status;

    if (InformationClass == AlpcCompletionListOperation)
    {
        if (Length != sizeof(Request))
            return STATUS_INFO_LENGTH_MISMATCH;
        Status = AlpcpRead(&Request, Information, sizeof(Request));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else if (
        InformationClass != AlpcRegisterCompletionListInformation &&
        InformationClass != AlpcAdjustCompletionListConcurrencyCountInformation)
        return STATUS_INVALID_INFO_CLASS;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    List = Port->Completion;
    if (!List)
        Status = STATUS_NOT_FOUND;
    else if (List->Process != PsGetCurrentProcess())
        Status = STATUS_ACCESS_DENIED;
    else if (InformationClass != AlpcCompletionListOperation)
    {
        Info = List->Info;
        Status = STATUS_SUCCESS;
    }
    else if (Request.List != List->Info.Buffer)
        Status = STATUS_INVALID_PARAMETER;
    else
    {
        switch (Request.Operation)
        {
            case AlpcListRegisterWorker:
            case AlpcListUnregisterWorker:
                Status = AlpcpChangeWorker(List, Request.Operation == AlpcListRegisterWorker);
                break;
            case AlpcListGetMessage:
                Status = AlpcpClaimEntry(Port, Information);
                break;
            case AlpcListFreeMessage:
                Status = AlpcpReturnEntry(Port, Request.Message);
                break;
            default:
                Status = STATUS_INVALID_PARAMETER;
        }
    }
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (!NT_SUCCESS(Status) || InformationClass == AlpcCompletionListOperation)
        return Status;
    Size = InformationClass == AlpcRegisterCompletionListInformation ? sizeof(Info) : sizeof(Info.ConcurrencyCount);
    if (ReturnLength)
    {
        Status = AlpcpWrite(ReturnLength, &Size, sizeof(Size));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Length < Size)
        return STATUS_INFO_LENGTH_MISMATCH;
    if (InformationClass == AlpcRegisterCompletionListInformation)
        return AlpcpWrite(Information, &Info, Size);
    return AlpcpWrite(Information, &Info.ConcurrencyCount, Size);
}
