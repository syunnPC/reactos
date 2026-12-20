/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Advanced local procedure call ports
 */

#include <ntoskrnl.h>
#include <internal/alpc.h>
#define NDEBUG
#include <debug.h>

#define TAG_ALPC 'cpLA'
#define ALPC_WAIT_FLAGS (ALPC_MSGFLG_WAIT_USER_MODE | ALPC_MSGFLG_WAIT_ALERTABLE)
#define ALPC_MESSAGE_SIZE(m) (FIELD_OFFSET(ALPCP_MESSAGE, Header) + (USHORT)(m)->Header.u1.s1.TotalLength)

static POBJECT_TYPE AlpcpPortType;
static LONG AlpcpSequence;
static LONG AlpcpMessageId;
static LONG AlpcpSecurityId;

static ULONG
AlpcpNextId(PLONG Counter)
{
    ULONG Id;
    do
    {
        Id = InterlockedIncrement(Counter);
    } while (!Id);
    return Id;
}

static NTSTATUS
AlpcpCopyBuffer(PVOID Destination, const VOID *Source, SIZE_T Length, BOOLEAN Write)
{
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        if (KeGetPreviousMode() != KernelMode)
        {
            if (Write)
                ProbeForWrite(Destination, Length, 1);
            else
                ProbeForRead((PVOID)Source, Length, 1);
        }
        RtlCopyMemory(Destination, Source, Length);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
    }
    _SEH2_END;
    return Status;
}

NTSTATUS
AlpcpRead(PVOID Destination, const VOID *Source, SIZE_T Length)
{
    return AlpcpCopyBuffer(Destination, Source, Length, FALSE);
}

NTSTATUS
AlpcpWrite(PVOID Destination, const VOID *Source, SIZE_T Length)
{
    return AlpcpCopyBuffer(Destination, Source, Length, TRUE);
}

static VOID
AlpcpCaptureIdentity(PTOKEN Token, PSID Sid, PLUID ModifiedId)
{
    SepAcquireTokenLockShared(Token);
    RtlCopySid(SECURITY_MAX_SID_SIZE, Sid, Token->UserAndGroups[0].Sid);
    if (ModifiedId)
        *ModifiedId = Token->ModifiedId;
    SepReleaseTokenLock(Token);
    ObDereferenceObject(Token);
}

static NTSTATUS
AlpcpCheckSid(PSID Sid, ULONG Length, PSID Expected)
{
    ULONG Buffer[(SECURITY_MAX_SID_SIZE + 3) / 4];
    PISID Captured = (PISID)Buffer;
    ULONG Size;
    NTSTATUS Status;

    if (Length < FIELD_OFFSET(SID, SubAuthority))
        return STATUS_BUFFER_TOO_SMALL;
    Status = AlpcpRead(Captured, Sid, FIELD_OFFSET(SID, SubAuthority));
    if (!NT_SUCCESS(Status))
        return Status;
    if (!RtlValidSid(Captured))
        return STATUS_INVALID_SID;
    Size = RtlLengthSid(Captured);
    if (Length < Size)
        return STATUS_BUFFER_TOO_SMALL;
    Status = AlpcpRead(Captured->SubAuthority, ((PISID)Sid)->SubAuthority, Size - FIELD_OFFSET(SID, SubAuthority));
    if (!NT_SUCCESS(Status))
        return Status;
    return RtlEqualSid(Captured, Expected) ? STATUS_SUCCESS : STATUS_SERVER_SID_MISMATCH;
}

static VOID
AlpcpDereferenceSecurity(PALPCP_SECURITY Security)
{
    if (InterlockedDecrement(&Security->References) == 0)
    {
        SeDeleteClientSecurity(&Security->Client);
        ExFreePoolWithTag(Security, TAG_ALPC);
    }
}

static VOID
AlpcpDereferenceMessage(PALPCP_MESSAGE Message)
{
    if (InterlockedDecrement(&Message->References) == 0)
    {
        ULONG i;

        if (Message->SenderThread)
            ObDereferenceObjectDeferDelete(Message->SenderThread);
        if (Message->Security)
            AlpcpDereferenceSecurity(Message->Security);
        if (Message->Handles)
        {
            for (i = 0; i < Message->HandleCount; ++i)
            {
                if (Message->Handles[i].Object)
                    ObDereferenceObjectDeferDelete(Message->Handles[i].Object);
            }
            ExFreePoolWithTag(Message->Handles, TAG_ALPC);
        }
        if (Message->Event)
            ExFreePoolWithTag(Message->Event, TAG_ALPC);
        if (Message->View)
            AlpcpReleaseView(Message->View);
        if (Message->Reserve)
        {
            AlpcpReturnReserve(Message);
            return;
        }
        if (Message->QuotaProcess)
        {
            PsReturnPoolQuota(Message->QuotaProcess, PagedPool, ALPC_MESSAGE_SIZE(Message));
            ObDereferenceObjectDeferDelete(Message->QuotaProcess);
        }
        ExFreePoolWithTag(Message, TAG_ALPC);
    }
}

static NTSTATUS
AlpcpCaptureMessage(
    PALPCP_PORT ReservePort,
    PPORT_MESSAGE Buffer,
    SIZE_T Capacity,
    BOOLEAN Synchronous,
    PALPCP_MESSAGE *Captured)
{
    PORT_MESSAGE Header = {0};
    USHORT Length = sizeof(Header);
    PALPCP_MESSAGE Message;
    NTSTATUS Status;
    SIZE_T Charge;
    TOKEN_TYPE Type;
    BOOLEAN EffectiveOnly;
    SECURITY_IMPERSONATION_LEVEL Level;
    PTOKEN Token;
    PEPROCESS Process = PsGetCurrentProcess();

    if (Buffer)
    {
        if (Capacity < sizeof(Header))
            return STATUS_BUFFER_TOO_SMALL;
        Status = AlpcpRead(&Header, Buffer, sizeof(Header));
        if (!NT_SUCCESS(Status))
            return Status;
        Length = (USHORT)Header.u1.s1.TotalLength;
        if (Length < sizeof(Header) || (USHORT)Header.u1.s1.DataLength > Length - sizeof(Header) ||
            Header.u2.s2.DataInfoOffset)
        {
            return STATUS_INVALID_MESSAGE;
        }
        if (Length > Capacity)
            return STATUS_BUFFER_TOO_SMALL;
    }
    else
    {
        Header.u1.s1.TotalLength = Length;
    }

    if (ReservePort && (Header.MessageId & 0x80000000))
    {
        Status = AlpcpUseReserve(ReservePort, Header.MessageId, Length, &Message);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else
    {
        Charge = FIELD_OFFSET(ALPCP_MESSAGE, Header) + Length;
        Status = PsChargeProcessPoolQuota(Process, PagedPool, Charge);
        if (!NT_SUCCESS(Status))
            return Status;
        Message = ExAllocatePoolWithTag(PagedPool, Charge, TAG_ALPC);
        if (!Message)
        {
            PsReturnPoolQuota(Process, PagedPool, Charge);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(Message, Charge);
        ObReferenceObject(Process);
        Message->QuotaProcess = Process;
    }
    Message->References = 1;
    Message->Header = Header;
    if (Length > sizeof(Header))
    {
        Status = AlpcpRead(&Message->Header + 1, Buffer + 1, Length - sizeof(Header));
        if (!NT_SUCCESS(Status))
            goto Failure;
    }
    if (Synchronous)
    {
        Message->Event = ExAllocatePoolWithTag(NonPagedPool, sizeof(KEVENT), TAG_ALPC);
        if (!Message->Event)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Failure;
        }
        KeInitializeEvent(Message->Event, NotificationEvent, FALSE);
    }
    Message->SenderThread = PsGetCurrentThread();
    ObReferenceObject(Message->SenderThread);
    Token = PsReferenceEffectiveToken(Message->SenderThread, &Type, &EffectiveOnly, &Level);
    AlpcpCaptureIdentity(Token, Message->SenderSid, &Message->ModifiedId);
    *Captured = Message;
    return STATUS_SUCCESS;

Failure:
    AlpcpDereferenceMessage(Message);
    return Status;
}

static NTSTATUS
AlpcpCaptureAttributes(PALPC_MESSAGE_ATTRIBUTES Attributes, BOOLEAN Sending, PALPCP_ATTRIBUTES Slots)
{
    ALPC_MESSAGE_ATTRIBUTES Header;
    NTSTATUS Status;
    PUCHAR Address;
    ULONG Mask;

    RtlZeroMemory(Slots, sizeof(*Slots));
    if (!Attributes)
        return STATUS_SUCCESS;
    Status = AlpcpRead(&Header, Attributes, sizeof(Header));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Header.AllocatedAttributes & ~ALPC_MESSAGE_ATTRIBUTES_ALL)
        return STATUS_INVALID_PARAMETER;
    Mask = Header.AllocatedAttributes;
    if (Sending)
    {
        if (Header.ValidAttributes & ~Mask)
            return STATUS_INVALID_PARAMETER;
        Mask = Header.ValidAttributes;
    }

    Address = (PUCHAR)(Attributes + 1);
    if (Mask & ALPC_MESSAGE_SECURITY_ATTRIBUTE)
        Slots->Security = (PALPC_SECURITY_ATTR)Address;
    if (Header.AllocatedAttributes & ALPC_MESSAGE_SECURITY_ATTRIBUTE)
        Address += sizeof(ALPC_SECURITY_ATTR);
    if (Mask & ALPC_MESSAGE_VIEW_ATTRIBUTE)
        Slots->View = (PALPC_DATA_VIEW_ATTR)Address;
    if (Header.AllocatedAttributes & ALPC_MESSAGE_VIEW_ATTRIBUTE)
        Address += sizeof(ALPC_DATA_VIEW_ATTR);
    if (Mask & ALPC_MESSAGE_CONTEXT_ATTRIBUTE)
        Slots->Context = (PALPC_CONTEXT_ATTR)Address;
    if (Header.AllocatedAttributes & ALPC_MESSAGE_CONTEXT_ATTRIBUTE)
        Address += sizeof(ALPC_CONTEXT_ATTR);
    if (Mask & ALPC_MESSAGE_HANDLE_ATTRIBUTE)
        Slots->Handle = (PALPC_HANDLE_ATTR)Address;
    return STATUS_SUCCESS;
}

NTSTATUS
AlpcpPrepareReceive(
    PALPCP_RECEIVE Receive,
    PPORT_MESSAGE Buffer,
    PSIZE_T Length,
    PALPC_MESSAGE_ATTRIBUTES Attributes,
    PLARGE_INTEGER Timeout,
    ULONG Flags)
{
    NTSTATUS Status;

    RtlZeroMemory(Receive, sizeof(*Receive));
    Receive->Buffer = Buffer;
    Receive->Length = Length;
    Receive->Attributes = Attributes;
    Receive->Mode = (Flags & ALPC_MSGFLG_WAIT_USER_MODE) ? UserMode : KeGetPreviousMode();
    Receive->Alertable = !!(Flags & ALPC_MSGFLG_WAIT_ALERTABLE);
    if (Timeout)
    {
        Status = AlpcpRead(&Receive->Timeout, Timeout, sizeof(*Timeout));
        if (!NT_SUCCESS(Status))
            return Status;
        Receive->Interval = &Receive->Timeout;
    }
    if (Buffer)
    {
        if (!Length)
            return STATUS_INVALID_PARAMETER;
        Status = AlpcpRead(&Receive->Capacity, Length, sizeof(*Length));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    return AlpcpCaptureAttributes(Attributes, FALSE, &Receive->Slots);
}

static NTSTATUS
AlpcpDeliverHandles(PALPCP_RECEIVE Receive, PALPCP_MESSAGE Message)
{
    ALPC_HANDLE_ATTR Attribute = {0};
    PALPC_HANDLE_ATTR_ENTRY Entry;
    PALPCP_HANDLE Source;
    ULONG i, Capacity;
    HANDLE Handle;
    NTSTATUS Status;

    if (Message->Indirect)
    {
        Status = AlpcpRead(&Attribute, Receive->Slots.Handle, sizeof(Attribute));
        if (!NT_SUCCESS(Status))
            return Status;
        if (!(Attribute.Flags & ALPC_HANDLEFLG_INDIRECT))
        {
            /* Completion lists have no caller-provided array. The handles
             * can also be retrieved by index on the delivered request. */
            RtlZeroMemory(&Attribute, sizeof(Attribute));
        }
        Capacity = Attribute.HandleCount;
        Attribute.Flags = ALPC_HANDLEFLG_INDIRECT;
        Attribute.HandleCount = Message->HandleCount;
        if (Attribute.HandleAttrArray && Capacity < Message->HandleCount)
        {
            Status = AlpcpWrite(Receive->Slots.Handle, &Attribute, sizeof(Attribute));
            return NT_SUCCESS(Status) ? STATUS_BUFFER_TOO_SMALL : Status;
        }
        if (!Attribute.HandleAttrArray && Message->Header.u2.s2.Type != LPC_REQUEST &&
            Message->Header.u2.s2.Type != LPC_CONNECTION_REQUEST)
            return STATUS_BUFFER_TOO_SMALL;
    }

    Receive->ReceivedHandles = ExAllocatePoolWithQuotaTag(
        PagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE, Message->HandleCount * sizeof(*Entry), TAG_ALPC);
    if (!Receive->ReceivedHandles)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; i < Message->HandleCount; ++i)
    {
        Source = &Message->Handles[i];
        Entry = &Receive->ReceivedHandles[i];
        /* The sender's granted access was checked before enqueueing. */
        Status = ObOpenObjectByPointer(
            Source->Object, Source->Attributes, NULL, Source->Info.GrantedAccess, NULL, KernelMode, &Handle);
        if (!NT_SUCCESS(Status))
            return Status;
        Entry->Flags = Source->Info.Flags;
        Entry->DesiredAccess = Source->Info.GrantedAccess;
        Entry->ObjectType = Source->Info.ObjectType;
        Entry->Handle = HandleToUlong(Handle);
        ++Receive->ReceivedCount;
        Source->Info.Handle = Entry->Handle;
    }

    if (!Message->Indirect)
    {
        Entry = Receive->ReceivedHandles;
        Attribute.Flags = Entry->Flags;
        Attribute.Handle = UlongToHandle(Entry->Handle);
        Attribute.ObjectType = Entry->ObjectType;
        Attribute.DesiredAccess = Entry->DesiredAccess;
    }
    else if (Attribute.HandleAttrArray)
    {
        Status = AlpcpWrite(Attribute.HandleAttrArray, Receive->ReceivedHandles, Message->HandleCount * sizeof(*Entry));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return AlpcpWrite(Receive->Slots.Handle, &Attribute, sizeof(Attribute));
}

static NTSTATUS
AlpcpCopyMessage(PALPCP_PORT Port, PALPCP_RECEIVE Receive, PALPCP_MESSAGE Message)
{
    SIZE_T Size = (USHORT)Message->Header.u1.s1.TotalLength;
    ALPC_SECURITY_ATTR Security = {0};
    ULONG Valid = 0;
    NTSTATUS Status;

    if (Receive->Length)
    {
        Status = AlpcpWrite(Receive->Length, &Size, sizeof(Size));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Receive->Buffer)
    {
        if (Receive->Capacity < Size)
            return STATUS_BUFFER_TOO_SMALL;
        Status = AlpcpWrite(Receive->Buffer, &Message->Header, Size);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Receive->Slots.Context)
    {
        Status = AlpcpWrite(Receive->Slots.Context, &Message->Context, sizeof(Message->Context));
        if (!NT_SUCCESS(Status))
            return Status;
        Valid = ALPC_MESSAGE_CONTEXT_ATTRIBUTE;
    }
    if (Receive->Slots.View && Message->View)
    {
        Status = AlpcpDeliverView(Port, Message, Receive->Slots.View, &Receive->MappedView);
        if (!NT_SUCCESS(Status))
            return Status;
        Valid |= ALPC_MESSAGE_VIEW_ATTRIBUTE;
    }
    if (Receive->Slots.Security && Message->SecurityAttribute)
    {
        Security.ContextHandle = Message->Security->Handle;
        Status = AlpcpWrite(Receive->Slots.Security, &Security, sizeof(Security));
        if (!NT_SUCCESS(Status))
            return Status;
        Valid |= ALPC_MESSAGE_SECURITY_ATTRIBUTE;
    }
    if (Receive->Slots.Handle && Message->HandleCount)
    {
        Status = AlpcpDeliverHandles(Receive, Message);
        if (!NT_SUCCESS(Status))
            return Status;
        Valid |= ALPC_MESSAGE_HANDLE_ATTRIBUTE;
    }
    if (Receive->Attributes)
    {
        Status = AlpcpWrite(&Receive->Attributes->ValidAttributes, &Valid, sizeof(Valid));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

static VOID
AlpcpFinishReceive(PALPCP_RECEIVE Receive, NTSTATUS Status)
{
    if (Receive->MappedView)
    {
        AlpcpFinishView(Receive->MappedView, Status == STATUS_SUCCESS);
        Receive->MappedView = NULL;
    }
    if (Receive->ReceivedHandles)
    {
        if (Status != STATUS_SUCCESS)
        {
            while (Receive->ReceivedCount)
                ObCloseHandle(UlongToHandle(Receive->ReceivedHandles[--Receive->ReceivedCount].Handle), KernelMode);
        }
        ExFreePoolWithTag(Receive->ReceivedHandles, TAG_ALPC);
        Receive->ReceivedHandles = NULL;
        Receive->ReceivedCount = 0;
    }
}

/* A server can dispatch all clients through the connection port or receive
 * only its own messages through a communication port. */
static BOOLEAN
AlpcpIsTarget(PALPCP_PORT Port, PALPCP_MESSAGE Message)
{
    return Message->Target == Port || (Port->Type == AlpcConnectionPort && Message->Target->Type == AlpcServerPort);
}

static PALPCP_MESSAGE
AlpcpNextMessage(PALPCP_PORT Port)
{
    PLIST_ENTRY Head = &Port->ConnectionPort->Messages, Entry;
    PALPCP_MESSAGE Message;

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        if (!Message->Delivered && !Message->Busy && AlpcpIsTarget(Port, Message))
            return Message;
    }
    return NULL;
}

static VOID
AlpcpUpdateEvent(PALPCP_PORT Port)
{
    if (Port->Disconnected || AlpcpNextMessage(Port))
        KeSetEvent(&Port->Event, IO_NO_INCREMENT, FALSE);
    else
        KeClearEvent(&Port->Event);
}

static VOID
AlpcpUpdateEvents(PALPCP_PORT Target)
{
    AlpcpUpdateEvent(Target);
    if (Target->Type == AlpcServerPort)
        AlpcpUpdateEvent(Target->ConnectionPort);
}

PALPCP_MESSAGE
AlpcpFindMessage(PALPCP_PORT Port, PPORT_MESSAGE Header)
{
    PLIST_ENTRY Head = &Port->ConnectionPort->Messages, Entry;
    PALPCP_MESSAGE Message;

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        if (Message->Delivered && AlpcpIsTarget(Port, Message) && Message->Header.MessageId == Header->MessageId &&
            Message->Header.CallbackId == Header->CallbackId &&
            Message->Header.ClientId.UniqueProcess == Header->ClientId.UniqueProcess &&
            Message->Header.ClientId.UniqueThread == Header->ClientId.UniqueThread)
        {
            return Message;
        }
    }
    return NULL;
}

static VOID
AlpcpIdentifyMessage(PALPCP_MESSAGE Message, USHORT Type)
{
    Message->Header.u2.ZeroInit = Type;
    Message->Header.ClientId = PsGetCurrentThread()->Cid;
    Message->Header.MessageId = AlpcpNextId(&AlpcpMessageId);
    Message->Header.ClientViewSize = 0;
    Message->Context.MessageId = Message->Header.MessageId;
}

static BOOLEAN
AlpcpAllowsHandle(PALPCP_PORT Port, ULONG ObjectType)
{
    return (Port->Attributes.Flags & ALPC_PORFLG_ALLOW_DUP_OBJECT) && (Port->Attributes.DupObjectTypes & ObjectType);
}

static NTSTATUS
AlpcpCheckTransfer(PALPCP_PORT Sender, PALPCP_PORT Target, PALPCP_MESSAGE Message)
{
    PALPCP_PORT Connection = Target->ConnectionPort;
    SIZE_T Length = (USHORT)Message->Header.u1.s1.TotalLength;
    ULONG i, ObjectType;

    if (Target->Disconnected || Connection->Disconnected)
        return STATUS_PORT_DISCONNECTED;
    if (Message->Security && Message->Security->Revoked)
        return STATUS_HANDLE_REVOKED;
    for (i = 0; i < Message->HandleCount; ++i)
    {
        ObjectType = Message->Handles[i].Info.ObjectType;
        if (!AlpcpAllowsHandle(Sender, ObjectType) || !AlpcpAllowsHandle(Target, ObjectType) ||
            !AlpcpAllowsHandle(Connection, ObjectType))
            return STATUS_ACCESS_DENIED;
    }
    if (Length > Target->Attributes.MaxMessageLength || Length > Connection->Attributes.MaxMessageLength ||
        (Sender && Length > Sender->Attributes.MaxMessageLength))
        return STATUS_PORT_MESSAGE_TOO_LONG;
    if (Message->View && !AlpcpViewAllowed(Target, Message->View))
        return STATUS_INVALID_VIEW_SIZE;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpQueueMessage(PALPCP_PORT Sender, PALPCP_PORT Target, PALPCP_MESSAGE Message)
{
    PALPCP_PORT Connection = Target->ConnectionPort;
    SIZE_T Charge = ALPC_MESSAGE_SIZE(Message) + Message->HandleCount * sizeof(ALPCP_HANDLE);
    NTSTATUS Status;

    Status = AlpcpCheckTransfer(Sender, Target, Message);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Charge > Connection->Attributes.MaxPoolUsage - Connection->PoolUsage ||
        Charge > Target->Attributes.MaxPoolUsage - Target->PoolUsage)
        return STATUS_QUOTA_EXCEEDED;

    Connection->PoolUsage += Charge;
    if (Target != Connection)
        Target->PoolUsage += Charge;
    Message->Sender = Sender;
    Message->Target = Target;
    if (Sender)
    {
        Message->Context.PortContext = Target->Context;
        Message->Context.Sequence = Target->Sequence;
    }
    Message->Status = STATUS_PENDING;
    InterlockedIncrement(&Message->References);
    InsertTailList(&Connection->Messages, &Message->Link);
    AlpcpPostCompletion(Message);
    KeSetEvent(&Target->Event, IO_NO_INCREMENT, FALSE);
    if (Target->Type == AlpcServerPort)
        KeSetEvent(&Connection->Event, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static VOID
AlpcpCompleteMessage(PALPCP_MESSAGE Message, NTSTATUS Status)
{
    PALPCP_PORT Target = Message->Target;
    PALPCP_PORT Connection = Target->ConnectionPort;
    SIZE_T Charge = ALPC_MESSAGE_SIZE(Message) + Message->HandleCount * sizeof(ALPCP_HANDLE);

    AlpcpRemoveCompletion(Message);
    RemoveEntryList(&Message->Link);
    Connection->PoolUsage -= Charge;
    if (Target != Connection)
        Target->PoolUsage -= Charge;
    Message->Status = Status;
    if (!Message->Delivered)
        AlpcpUpdateEvents(Target);
    if (Message->Event)
        KeSetEvent(Message->Event, IO_NO_INCREMENT, FALSE);
    AlpcpDereferenceMessage(Message);
}

static NTSTATUS
AlpcpWaitForReply(PALPCP_PORT Port, PALPCP_MESSAGE Request, PALPCP_RECEIVE Receive)
{
    PALPCP_PORT Connection = Port->ConnectionPort;
    PALPCP_MESSAGE Reply;
    NTSTATUS Status;

    Status = KeWaitForSingleObject(Request->Event, WrLpcReply, Receive->Mode, Receive->Alertable, Receive->Interval);
    KeAcquireGuardedMutex(&Connection->Lock);
    if (Request->Status == STATUS_PENDING)
        AlpcpCompleteMessage(Request, Status);
    Status = Request->Status;
    Reply = Request->Reply;
    KeReleaseGuardedMutex(&Connection->Lock);

    if (Reply)
    {
        Status = AlpcpCopyMessage(Port, Receive, Reply);
        if (Request->Header.u2.s2.Type != LPC_CONNECTION_REQUEST)
        {
            AlpcpFinishReceive(Receive, Status);
            if (!NT_SUCCESS(Status))
            {
                KeAcquireGuardedMutex(&Connection->Lock);
                if (Port->Peer)
                    AlpcpQueueMessage(Port->Peer, Port, Reply);
                KeReleaseGuardedMutex(&Connection->Lock);
            }
        }
        AlpcpDereferenceMessage(Reply);
    }
    return Status;
}

NTSTATUS
AlpcpReceiveMessage(PALPCP_PORT Port, PALPCP_RECEIVE Receive)
{
    PALPCP_PORT Connection = Port->ConnectionPort;
    PALPCP_MESSAGE Message;
    NTSTATUS Status;
    ULONGLONG Start = KeQueryInterruptTime();
    LARGE_INTEGER Remaining = Receive->Timeout;

    for (;;)
    {
        KeAcquireGuardedMutex(&Connection->Lock);
        if (Port->Disconnected)
        {
            KeReleaseGuardedMutex(&Connection->Lock);
            return STATUS_PORT_DISCONNECTED;
        }
        Message = AlpcpNextMessage(Port);
        if (Receive->ExpectedMessageId && (!Message || Message->Header.MessageId != Receive->ExpectedMessageId))
        {
            KeReleaseGuardedMutex(&Connection->Lock);
            return STATUS_RETRY;
        }
        if (Message)
            break;
        KeReleaseGuardedMutex(&Connection->Lock);
        Status = KeWaitForSingleObject(
            &Port->Event, WrLpcReceive, Receive->Mode, Receive->Alertable, Receive->Interval ? &Remaining : NULL);
        if (Status != STATUS_SUCCESS)
            return Status;
        if (Receive->Timeout.QuadPart < 0)
        {
            Remaining.QuadPart = Receive->Timeout.QuadPart + (KeQueryInterruptTime() - Start);
            if (Remaining.QuadPart > 0)
                Remaining.QuadPart = 0;
        }
    }

    /* User memory can fault or block. Pin the message, never the port lock. */
    Message->Busy = TRUE;
    InterlockedIncrement(&Message->References);
    AlpcpUpdateEvents(Message->Target);
    KeReleaseGuardedMutex(&Connection->Lock);
    Status = AlpcpCopyMessage(Port, Receive, Message);
    KeAcquireGuardedMutex(&Connection->Lock);
    if (Message->Status != STATUS_PENDING)
    {
        Status = Message->Status == STATUS_PORT_DISCONNECTED ? STATUS_PORT_DISCONNECTED : STATUS_CANCELLED;
    }
    else
    {
        Message->Busy = FALSE;
        if (!NT_SUCCESS(Status))
            AlpcpUpdateEvents(Message->Target);
        else if (Message->Header.u2.s2.Type == LPC_REQUEST || Message->Header.u2.s2.Type == LPC_CONNECTION_REQUEST)
        {
            AlpcpRemoveCompletion(Message);
            Message->Delivered = TRUE;
        }
        else
            AlpcpCompleteMessage(Message, STATUS_SUCCESS);
    }
    KeReleaseGuardedMutex(&Connection->Lock);
    AlpcpFinishReceive(Receive, Status);
    AlpcpDereferenceMessage(Message);
    return Status;
}

static VOID
AlpcpDetach(PALPCP_PORT Server)
{
    PALPCP_PORT Client = Server->Peer;

    RemoveEntryList(&Server->Link);
    Server->Peer = Client->Peer = NULL;
    Server->Disconnected = Client->Disconnected = TRUE;
    AlpcpDisconnectCompletion(Server);
    AlpcpDisconnectCompletion(Client);
    KeSetEvent(&Server->Event, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&Client->Event, IO_NO_INCREMENT, FALSE);
}

static VOID
AlpcpDisconnect(PALPCP_PORT Port)
{
    PALPCP_PORT Connection = Port->ConnectionPort, Peer;
    PLIST_ENTRY Head = &Connection->Messages, Entry;
    PALPCP_MESSAGE Message;
    PVOID Context = NULL;
    ULONG Sequence = 0;
    LIST_ENTRY Resources;

    InitializeListHead(&Resources);
    KeAcquireGuardedMutex(&Connection->Lock);
    while (!IsListEmpty(&Port->SecurityContexts))
    {
        PALPCP_SECURITY Security = CONTAINING_RECORD(RemoveHeadList(&Port->SecurityContexts), ALPCP_SECURITY, Link);
        Security->Revoked = TRUE;
        AlpcpDereferenceSecurity(Security);
    }
    AlpcpDetachResources(Port, &Resources);
    if (Port->Disconnected)
    {
        KeReleaseGuardedMutex(&Connection->Lock);
        AlpcpFreeResources(&Resources);
        return;
    }

    Peer = Port->Peer;
    if (!Peer)
    {
        Port->Disconnected = TRUE;
        AlpcpDisconnectCompletion(Port);
        KeSetEvent(&Port->Event, IO_NO_INCREMENT, FALSE);
    }
    if (Port == Connection)
    {
        while (!IsListEmpty(&Connection->Connections))
        {
            AlpcpDetach(CONTAINING_RECORD(Connection->Connections.Flink, ALPCP_PORT, Link));
        }
    }
    else if (Peer)
    {
        Context = Peer->Context;
        Sequence = Peer->Sequence;
        AlpcpDetach(Port->Type == AlpcServerPort ? Port : Peer);
    }

    Entry = Head->Flink;
    while (Entry != Head)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        Entry = Entry->Flink;
        if (Port == Connection || Message->Sender == Port || Message->Target == Port ||
            (Peer && (Message->Sender == Peer || Message->Target == Peer)))
        {
            AlpcpCompleteMessage(Message, STATUS_PORT_DISCONNECTED);
        }
    }

    /* No endpoint reference is left in a close notification. */
    if (Peer && Port->Type == AlpcClientPort)
    {
        Message = ExAllocatePoolWithTag(PagedPool, sizeof(*Message), TAG_ALPC);
        if (Message)
        {
            RtlZeroMemory(Message, sizeof(*Message));
            Message->References = 1;
            Message->Header.u1.s1.TotalLength = sizeof(PORT_MESSAGE);
            AlpcpIdentifyMessage(Message, LPC_PORT_CLOSED);
            Message->Header.ClientId = Port->Creator;
            Message->Context.PortContext = Context;
            Message->Context.Sequence = Sequence;
            AlpcpQueueMessage(NULL, Connection, Message);
            AlpcpDereferenceMessage(Message);
        }
    }
    KeReleaseGuardedMutex(&Connection->Lock);
    AlpcpFreeResources(&Resources);
}

static VOID
NTAPI
AlpcpClosePort(
    PEPROCESS Process,
    PVOID Object,
    ACCESS_MASK GrantedAccess,
    ULONG_PTR ProcessHandleCount,
    ULONG_PTR SystemHandleCount)
{
    if (SystemHandleCount == 1)
        AlpcpDisconnect(Object);
    else if (ProcessHandleCount == 1)
        AlpcpCloseProcessResources(Object, Process);
    if (ProcessHandleCount == 1)
        AlpcpCloseProcessCompletion(Object, Process);
}

static VOID
NTAPI
AlpcpDeletePort(PVOID Object)
{
    PALPCP_PORT Port = Object;

    AlpcpDisconnect(Port);
    AlpcpDeleteCompletion(Port);
    if (Port != Port->ConnectionPort)
        ObDereferenceObject(Port->ConnectionPort);
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
AlpcInitSystem(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"ALPC Port");
    OBJECT_TYPE_INITIALIZER Type = {0};

    Type.Length = sizeof(Type);
    Type.PoolType = NonPagedPool;
    Type.DefaultNonPagedPoolCharge = sizeof(ALPCP_PORT);
    Type.ValidAccessMask = PORT_ALL_ACCESS;
    Type.GenericMapping.GenericRead = READ_CONTROL | PORT_CONNECT;
    Type.GenericMapping.GenericWrite = PORT_CONNECT;
    Type.GenericMapping.GenericExecute = SYNCHRONIZE;
    Type.GenericMapping.GenericAll = PORT_ALL_ACCESS;
    Type.InvalidAttributes = OBJ_OPENIF | OBJ_PERMANENT | OBJ_EXCLUSIVE;
    Type.MaintainHandleCount = TRUE;
    Type.CloseProcedure = AlpcpClosePort;
    Type.DeleteProcedure = AlpcpDeletePort;
    return NT_SUCCESS(ObCreateObjectType(&Name, &Type, NULL, &AlpcpPortType));
}

NTSTATUS
AlpcpReferencePort(HANDLE Handle, PALPCP_PORT *Port)
{
    return ObReferenceObjectByHandle(Handle, PORT_CONNECT, AlpcpPortType, KeGetPreviousMode(), (PVOID *)Port, NULL);
}

static NTSTATUS
AlpcpCapturePortAttributes(PALPC_PORT_ATTRIBUTES Source, PALPC_PORT_ATTRIBUTES Attributes)
{
    NTSTATUS Status;

    RtlZeroMemory(Attributes, sizeof(*Attributes));
    if (Source)
    {
        Status = AlpcpRead(Attributes, Source, sizeof(*Attributes));
        if (!NT_SUCCESS(Status))
            return Status;
        if (Attributes->Flags & ~(ALPC_PORFLG_WAITABLE_PORT | ALPC_PORFLG_ALLOW_DUP_OBJECT |
                                  ALPC_PORFLG_ALLOW_IMPERSONATION))
            return STATUS_NOT_SUPPORTED;
        if (Attributes->MaxMessageLength > ALPC_MAXIMUM_MESSAGE_LENGTH ||
            (Attributes->MaxMessageLength && Attributes->MaxMessageLength < sizeof(PORT_MESSAGE)) ||
            Attributes->SecurityQos.ImpersonationLevel > SecurityDelegation ||
            Attributes->SecurityQos.ContextTrackingMode > SECURITY_DYNAMIC_TRACKING)
        {
            return STATUS_INVALID_PORT_ATTRIBUTES;
        }
    }
    if (!Attributes->MaxMessageLength)
        Attributes->MaxMessageLength = ALPC_MAXIMUM_MESSAGE_LENGTH;
    if (!Attributes->MaxPoolUsage)
        Attributes->MaxPoolUsage = MAXULONG_PTR;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpCreatePort(
    ALPCP_PORT_TYPE Type,
    PALPCP_PORT Connection,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PALPC_PORT_ATTRIBUTES PortAttributes,
    PVOID Context,
    PALPCP_PORT *NewPort)
{
    ALPC_PORT_ATTRIBUTES Attributes;
    KPROCESSOR_MODE Mode = KeGetPreviousMode();
    PALPCP_PORT Port;
    NTSTATUS Status;

    Status = AlpcpCapturePortAttributes(PortAttributes, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ObCreateObject(Mode, AlpcpPortType, ObjectAttributes, Mode, NULL, sizeof(*Port), 0, 0, (PVOID *)&Port);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(Port, sizeof(*Port));
    KeInitializeEvent(&Port->Event, NotificationEvent, FALSE);
    InitializeListHead(&Port->Resources);
    InitializeListHead(&Port->SecurityContexts);
    Port->Type = Type;
    Port->Attributes = Attributes;
    Port->Context = Context;
    Port->Sequence = AlpcpNextId(&AlpcpSequence);
    Port->Creator = PsGetCurrentThread()->Cid;
    Port->SessionId = PsGetCurrentProcessSessionId();
    AlpcpCaptureIdentity(PsReferencePrimaryToken(PsGetCurrentProcess()), Port->OwnerSid, NULL);
    if (Connection)
    {
        if (Type == AlpcServerPort && !PortAttributes)
        {
            KeAcquireGuardedMutex(&Connection->Lock);
            Port->Attributes = Connection->Attributes;
            KeReleaseGuardedMutex(&Connection->Lock);
        }
        ObReferenceObject(Connection);
        Port->ConnectionPort = Connection;
    }
    else
    {
        Port->ConnectionPort = Port;
        KeInitializeGuardedMutex(&Port->Lock);
        InitializeListHead(&Port->Connections);
        InitializeListHead(&Port->Messages);
    }
    *NewPort = Port;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpInsertPort(PALPCP_PORT Port, PHANDLE Handle)
{
    ACCESS_MASK Access = PORT_ALL_ACCESS;

    if (!(Port->Attributes.Flags & ALPC_PORFLG_WAITABLE_PORT))
        Access &= ~SYNCHRONIZE;
    return ObInsertObject(Port, NULL, Access, 0, NULL, Handle);
}

static NTSTATUS
AlpcpReturnHandle(PHANDLE PortHandle, HANDLE Handle)
{
    NTSTATUS Status = AlpcpWrite(PortHandle, &Handle, sizeof(Handle));

    if (!NT_SUCCESS(Status))
        ObCloseHandle(Handle, KeGetPreviousMode());
    return Status;
}

static NTSTATUS
AlpcpProbeHandle(PHANDLE Handle)
{
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        if (KeGetPreviousMode() != KernelMode)
            ProbeForWriteHandle(Handle);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
    }
    _SEH2_END;
    return Status;
}

NTSTATUS
NTAPI
NtAlpcCreatePort(PHANDLE PortHandle, POBJECT_ATTRIBUTES ObjectAttributes, PALPC_PORT_ATTRIBUTES PortAttributes)
{
    PALPCP_PORT Port;
    HANDLE Handle;
    NTSTATUS Status;

    Status = AlpcpProbeHandle(PortHandle);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpCreatePort(AlpcConnectionPort, NULL, ObjectAttributes, PortAttributes, NULL, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpInsertPort(Port, &Handle);
    if (!NT_SUCCESS(Status))
        return Status;
    return AlpcpReturnHandle(PortHandle, Handle);
}

NTSTATUS
NTAPI
NtAlpcDisconnectPort(HANDLE PortHandle, ULONG Flags)
{
    PALPCP_PORT Port;
    NTSTATUS Status;

    if (Flags)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    AlpcpDisconnect(Port);
    ObDereferenceObject(Port);
    return STATUS_SUCCESS;
}

static ULONG
AlpcpObjectType(POBJECT_TYPE Type)
{
    if (Type == ExEventObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_EVENT;
    if (Type == ExSemaphoreObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_SEMAPHORE;
    if (Type == ExMutantObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_MUTEX;
    if (Type == IoFileObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_FILE;
    if (Type == PsProcessType)
        return ALPC_PORFLG_OBJECT_TYPE_PROCESS;
    if (Type == PsThreadType)
        return ALPC_PORFLG_OBJECT_TYPE_THREAD;
    if (Type == PsJobType)
        return ALPC_PORFLG_OBJECT_TYPE_JOB;
    if (Type == CmpKeyObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_REGKEY;
    if (Type == MmSectionObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_SECTION;
    if (Type == SeTokenObjectType)
        return ALPC_PORFLG_OBJECT_TYPE_TOKEN;
    return 0;
}

static NTSTATUS
AlpcpCaptureHandle(PALPCP_HANDLE Target, ALPC_HANDLE_ATTR Attribute)
{
    OBJECT_HANDLE_INFORMATION Info;
    POBJECT_TYPE Type;
    NTSTATUS Status;

    if (Attribute.Flags & ~(ALPC_HANDLEFLG_DUPLICATE_SAME_ACCESS | ALPC_HANDLEFLG_DUPLICATE_SAME_ATTRIBUTES |
                            ALPC_HANDLEFLG_DUPLICATE_INHERIT))
        return STATUS_NOT_SUPPORTED;

    Status = ObReferenceObjectByHandle(Attribute.Handle, 0, NULL, KeGetPreviousMode(), &Target->Object, &Info);
    if (!NT_SUCCESS(Status))
        return Status;
    Type = OBJECT_TO_OBJECT_HEADER(Target->Object)->Type;
    Target->Info.ObjectType = AlpcpObjectType(Type);
    if (!Target->Info.ObjectType ||
        (Attribute.ObjectType && Attribute.ObjectType != Target->Info.ObjectType))
        return STATUS_OBJECT_TYPE_MISMATCH;

    Info.GrantedAccess &= ~ObpAccessProtectCloseBit;
    if (Attribute.Flags & ALPC_HANDLEFLG_DUPLICATE_SAME_ACCESS)
        Attribute.DesiredAccess = Info.GrantedAccess;
    RtlMapGenericMask(&Attribute.DesiredAccess, &Type->TypeInfo.GenericMapping);
    if (Attribute.DesiredAccess & ~Info.GrantedAccess)
        return STATUS_ACCESS_DENIED;

    if (Attribute.Flags & ALPC_HANDLEFLG_DUPLICATE_SAME_ATTRIBUTES)
        Target->Attributes = Info.HandleAttributes & OBJ_INHERIT;
    if (Attribute.Flags & ALPC_HANDLEFLG_DUPLICATE_INHERIT)
        Target->Attributes |= OBJ_INHERIT;
    Target->Info.Flags = Attribute.Flags;
    Target->Info.GrantedAccess = Attribute.DesiredAccess;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpCaptureHandles(PALPCP_MESSAGE Message, PALPC_HANDLE_ATTR Address)
{
    ALPC_HANDLE_ATTR Attribute;
    ALPC_HANDLE_ATTR_ENTRY Entry;
    PALPC_HANDLE_ATTR_ENTRY Array = NULL;
    ULONG Count = 1, i;
    NTSTATUS Status;

    Status = AlpcpRead(&Attribute, Address, sizeof(Attribute));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Attribute.Flags & ALPC_HANDLEFLG_INDIRECT)
    {
        Count = Attribute.HandleCount;
        Array = Attribute.HandleAttrArray;
        if (!Array || !Count || Count > MAXULONG / sizeof(ALPCP_HANDLE))
            return STATUS_INVALID_PARAMETER;
        Message->Indirect = TRUE;
    }

    Message->Handles = ExAllocatePoolWithQuotaTag(
        PagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE, Count * sizeof(ALPCP_HANDLE), TAG_ALPC);
    if (!Message->Handles)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Message->Handles, Count * sizeof(ALPCP_HANDLE));
    for (i = 0; i < Count; ++i)
    {
        if (Array)
        {
            Status = AlpcpRead(&Entry, &Array[i], sizeof(Entry));
            if (!NT_SUCCESS(Status))
                return Status;
            Attribute.Flags = Entry.Flags;
            Attribute.Handle = LongToHandle((LONG)Entry.Handle);
            Attribute.ObjectType = Entry.ObjectType;
            Attribute.DesiredAccess = Entry.DesiredAccess;
        }
        Message->Handles[i].Info.Index = i;
        ++Message->HandleCount;
        Status = AlpcpCaptureHandle(&Message->Handles[i], Attribute);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

/* Context handles are local to the creating endpoint. The connection lock
 * serializes lookup and revocation with message submission and impersonation. */
static PALPCP_SECURITY
AlpcpFindSecurity(PALPCP_PORT Port, ALPC_HANDLE Handle)
{
    PLIST_ENTRY Entry;
    PALPCP_SECURITY Security;

    for (Entry = Port->SecurityContexts.Flink; Entry != &Port->SecurityContexts; Entry = Entry->Flink)
    {
        Security = CONTAINING_RECORD(Entry, ALPCP_SECURITY, Link);
        if (Security->Handle == Handle)
            return Security;
    }
    return NULL;
}

static NTSTATUS
AlpcpCreateSecurity(PSECURITY_QUALITY_OF_SERVICE Qos, PALPCP_SECURITY *Result)
{
    PALPCP_SECURITY Security;
    NTSTATUS Status;

    if (Qos->ContextTrackingMode > SECURITY_DYNAMIC_TRACKING)
        return STATUS_INVALID_PARAMETER;
    Security = ExAllocatePoolWithQuotaTag(
        PagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE, sizeof(*Security), TAG_ALPC);
    if (!Security)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Security, sizeof(*Security));
    Status = SeCreateClientSecurity(PsGetCurrentThread(), Qos, FALSE, &Security->Client);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Security, TAG_ALPC);
        return Status;
    }
    Security->References = 1;
    *Result = Security;
    return STATUS_SUCCESS;
}

static NTSTATUS
AlpcpCaptureSecurity(
    PALPCP_PORT Port,
    PALPC_SECURITY_ATTR UserAttribute,
    PALPCP_MESSAGE Message)
{
    ALPC_SECURITY_ATTR Attribute = {0};
    SECURITY_QUALITY_OF_SERVICE Qos;
    PALPCP_SECURITY Security;
    PKGUARDED_MUTEX Lock = &Port->ConnectionPort->Lock;
    NTSTATUS Status;

    if (UserAttribute)
    {
        Status = AlpcpRead(&Attribute, UserAttribute, sizeof(Attribute));
        if (!NT_SUCCESS(Status))
            return Status;
        if (Attribute.Flags & ~ALPC_SECFLG_CREATE_HANDLE)
            return STATUS_INVALID_PARAMETER;
    }

    KeAcquireGuardedMutex(Lock);
    if (Port->Disconnected)
    {
        KeReleaseGuardedMutex(Lock);
        return STATUS_PORT_DISCONNECTED;
    }
    if (!(Port->Attributes.Flags & ALPC_PORFLG_ALLOW_IMPERSONATION))
    {
        KeReleaseGuardedMutex(Lock);
        return UserAttribute ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
    }
    if (Message && Attribute.ContextHandle)
    {
        Security = AlpcpFindSecurity(Port, Attribute.ContextHandle);
        if (!Security)
            Status = STATUS_INVALID_HANDLE;
        else if (Security->Revoked)
            Status = STATUS_HANDLE_REVOKED;
        else
        {
            InterlockedIncrement(&Security->References);
            Message->Security = Security;
            Status = STATUS_SUCCESS;
        }
        KeReleaseGuardedMutex(Lock);
        return Status;
    }
    Qos = Port->Attributes.SecurityQos;
    KeReleaseGuardedMutex(Lock);

    if (Attribute.QoS)
    {
        Status = AlpcpRead(&Qos, Attribute.QoS, sizeof(Qos));
        if (!NT_SUCCESS(Status))
            return Status;
        if (Qos.Length != sizeof(Qos))
            return STATUS_INVALID_PARAMETER;
    }
    Status = AlpcpCreateSecurity(&Qos, &Security);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!Message || (Attribute.Flags & ALPC_SECFLG_CREATE_HANDLE))
    {
        Security->Handle = UlongToHandle(AlpcpNextId(&AlpcpSecurityId));
        Status = AlpcpWrite(&UserAttribute->ContextHandle, &Security->Handle, sizeof(Security->Handle));
        if (NT_SUCCESS(Status))
        {
            KeAcquireGuardedMutex(Lock);
            if (Port->Disconnected)
                Status = STATUS_PORT_DISCONNECTED;
            else
            {
                InterlockedIncrement(&Security->References);
                InsertTailList(&Port->SecurityContexts, &Security->Link);
            }
            KeReleaseGuardedMutex(Lock);
        }
    }

    if (Message && NT_SUCCESS(Status))
        Message->Security = Security;
    else
        AlpcpDereferenceSecurity(Security);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcCreateSecurityContext(HANDLE PortHandle, ULONG Flags, PALPC_SECURITY_ATTR SecurityAttribute)
{
    PALPCP_PORT Port;
    NTSTATUS Status;

    if (Flags || !SecurityAttribute)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpCaptureSecurity(Port, SecurityAttribute, NULL);
    ObDereferenceObject(Port);
    return Status;
}

static NTSTATUS
AlpcpRevokeSecurity(HANDLE PortHandle, ULONG Flags, ALPC_HANDLE ContextHandle, BOOLEAN Delete)
{
    PALPCP_PORT Port;
    PALPCP_SECURITY Security;
    NTSTATUS Status;

    if (Flags)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Security = AlpcpFindSecurity(Port, ContextHandle);
    if (Security)
    {
        Security->Revoked = TRUE;
        if (Delete)
            RemoveEntryList(&Security->Link);
    }
    else
        Status = STATUS_INVALID_HANDLE;
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    if (Delete && Security)
        AlpcpDereferenceSecurity(Security);
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcDeleteSecurityContext(HANDLE PortHandle, ULONG Flags, ALPC_HANDLE ContextHandle)
{
    return AlpcpRevokeSecurity(PortHandle, Flags, ContextHandle, TRUE);
}

NTSTATUS
NTAPI
NtAlpcRevokeSecurityContext(HANDLE PortHandle, ULONG Flags, ALPC_HANDLE ContextHandle)
{
    return AlpcpRevokeSecurity(PortHandle, Flags, ContextHandle, FALSE);
}

static NTSTATUS
AlpcpReferenceMessage(HANDLE PortHandle, PPORT_MESSAGE PortMessage, PALPCP_MESSAGE *Result)
{
    PALPCP_PORT Port;
    PALPCP_MESSAGE Message;
    PORT_MESSAGE Header;
    NTSTATUS Status;

    Status = AlpcpRead(&Header, PortMessage, sizeof(Header));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Message = AlpcpFindMessage(Port, &Header);
    if (Message)
    {
        InterlockedIncrement(&Message->References);
        *Result = Message;
    }
    else
        Status = STATUS_MESSAGE_NOT_FOUND;
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcImpersonateClientOfPort(HANDLE PortHandle, PPORT_MESSAGE PortMessage, ULONG Flags)
{
    PALPCP_PORT Port;
    PALPCP_MESSAGE Message;
    PALPCP_SECURITY Security = NULL;
    SECURITY_CLIENT_CONTEXT Client;
    SECURITY_IMPERSONATION_LEVEL Level;
    PORT_MESSAGE Header;
    NTSTATUS Status;

    if (Flags & ~(ALPC_IMPERSONATEFLG_ANONYMOUS | ALPC_IMPERSONATEFLG_REQUIRE_IMPERSONATE |
                  ALPC_IMPERSONATEFLG_LEVEL_DELEGATION))
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpRead(&Header, PortMessage, sizeof(Header));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;

    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    Message = AlpcpFindMessage(Port, &Header);
    if (!Message)
        Status = STATUS_MESSAGE_NOT_FOUND;
    else if (!Message->Security || !(Message->Sender->Attributes.Flags & ALPC_PORFLG_ALLOW_IMPERSONATION))
        Status = STATUS_ACCESS_DENIED;
    else if (Message->Security->Revoked)
        Status = STATUS_HANDLE_REVOKED;
    else
    {
        Security = Message->Security;
        InterlockedIncrement(&Security->References);
    }
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    ObDereferenceObject(Port);
    if (!Security)
        return Status;

    /* A requested level may restrict, but never elevate, the captured QoS. */
    Client = Security->Client;
    Level = (Flags & ALPC_IMPERSONATEFLG_LEVEL_DELEGATION) >> 2;
    if (Flags & ALPC_IMPERSONATEFLG_ANONYMOUS)
        Level = SecurityAnonymous;
    else if (!Level)
        Level = Client.SecurityQos.ImpersonationLevel;
    if (Level > Client.SecurityQos.ImpersonationLevel ||
        ((Flags & ALPC_IMPERSONATEFLG_REQUIRE_IMPERSONATE) && Level < SecurityImpersonation))
        Status = STATUS_BAD_IMPERSONATION_LEVEL;
    else
    {
        Client.SecurityQos.ImpersonationLevel = Level;
        Status = SeImpersonateClientEx(&Client, NULL);
    }
    AlpcpDereferenceSecurity(Security);
    return Status;
}

static NTSTATUS
AlpcpOpenSender(
    PHANDLE SenderHandle,
    HANDLE PortHandle,
    PPORT_MESSAGE PortMessage,
    ULONG Flags,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    BOOLEAN Thread)
{
    PALPCP_MESSAGE Message;
    OBJECT_ATTRIBUTES Attributes = {0};
    KPROCESSOR_MODE Mode = KeGetPreviousMode();
    PVOID Object;
    HANDLE Handle;
    NTSTATUS Status;

    if (Flags)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpProbeHandle(SenderHandle);
    if (!NT_SUCCESS(Status))
        return Status;
    if (ObjectAttributes)
    {
        Status = AlpcpRead(&Attributes, ObjectAttributes, sizeof(Attributes));
        if (!NT_SUCCESS(Status))
            return Status;
        if (Attributes.Length != sizeof(Attributes) || Attributes.ObjectName || Attributes.RootDirectory ||
            (Mode != KernelMode && (Attributes.Attributes & OBJ_KERNEL_HANDLE)))
            return STATUS_INVALID_PARAMETER;
    }

    /* Pin the original sender across exit and ID reuse. */
    Status = AlpcpReferenceMessage(PortHandle, PortMessage, &Message);
    if (!NT_SUCCESS(Status))
        return Status;
    Object = Thread ? (PVOID)Message->SenderThread : (PVOID)PsGetThreadProcess(Message->SenderThread);
    Status = ObOpenObjectByPointer(Object, Attributes.Attributes, NULL, DesiredAccess,
                                   Thread ? PsThreadType : PsProcessType, Mode, &Handle);
    AlpcpDereferenceMessage(Message);
    if (!NT_SUCCESS(Status))
        return Status;
    return AlpcpReturnHandle(SenderHandle, Handle);
}

NTSTATUS
NTAPI
NtAlpcOpenSenderProcess(
    PHANDLE ProcessHandle,
    HANDLE PortHandle,
    PPORT_MESSAGE PortMessage,
    ULONG Flags,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    return AlpcpOpenSender(ProcessHandle, PortHandle, PortMessage, Flags, DesiredAccess, ObjectAttributes, FALSE);
}

NTSTATUS
NTAPI
NtAlpcOpenSenderThread(
    PHANDLE ThreadHandle,
    HANDLE PortHandle,
    PPORT_MESSAGE PortMessage,
    ULONG Flags,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    return AlpcpOpenSender(ThreadHandle, PortHandle, PortMessage, Flags, DesiredAccess, ObjectAttributes, TRUE);
}

static NTSTATUS
AlpcpSendContext(PALPCP_PORT Port, PALPCP_MESSAGE Message, PALPC_MESSAGE_ATTRIBUTES Attributes)
{
    ALPC_CONTEXT_ATTR Context;
    ALPCP_ATTRIBUTES Slots;
    NTSTATUS Status;

    Status = AlpcpCaptureAttributes(Attributes, TRUE, &Slots);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Slots.Security || Message->Header.u2.s2.Type == LPC_REQUEST ||
        Message->Header.u2.s2.Type == LPC_CONNECTION_REQUEST)
    {
        Message->SecurityAttribute = Slots.Security != NULL;
        Status = AlpcpCaptureSecurity(Port, Slots.Security, Message);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Slots.View)
    {
        Status = AlpcpCaptureView(Port, Message, Slots.View);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Slots.Handle)
    {
        Status = AlpcpCaptureHandles(Message, Slots.Handle);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (!Slots.Context)
        return STATUS_SUCCESS;
    Status = AlpcpRead(&Context, Slots.Context, sizeof(Context));
    if (!NT_SUCCESS(Status))
        return Status;
    Message->SenderContext = Context.MessageContext;
    Context.PortContext = Port->Context;
    Context.Sequence = Port->Sequence;
    Context.MessageId = Message->Header.MessageId;
    Context.CallbackId = Message->Header.CallbackId;
    return AlpcpWrite(Slots.Context, &Context, sizeof(Context));
}

NTSTATUS
NTAPI
NtAlpcConnectPort(
    PHANDLE PortHandle,
    PUNICODE_STRING PortName,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PALPC_PORT_ATTRIBUTES PortAttributes,
    ULONG Flags,
    PSID RequiredServerSid,
    PPORT_MESSAGE ConnectionMessage,
    PSIZE_T BufferLength,
    PALPC_MESSAGE_ATTRIBUTES OutMessageAttributes,
    PALPC_MESSAGE_ATTRIBUTES InMessageAttributes,
    PLARGE_INTEGER Timeout)
{
    PALPCP_PORT Connection, Client;
    PALPCP_MESSAGE Request;
    ALPCP_RECEIVE Receive;
    NTSTATUS Status;
    HANDLE Handle;
    KPROCESSOR_MODE Mode = KeGetPreviousMode();

    if (Flags & ~(ALPC_WAIT_FLAGS | ALPC_MSGFLG_SYNC_REQUEST))
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpProbeHandle(PortHandle);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpPrepareReceive(&Receive, ConnectionMessage, BufferLength, InMessageAttributes, Timeout, Flags);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ObReferenceObjectByName(
        PortName, OBJ_CASE_INSENSITIVE, NULL, PORT_CONNECT, AlpcpPortType, Mode, NULL, (PVOID *)&Connection);
    if (!NT_SUCCESS(Status))
        return Status;
    if (OBJECT_TO_OBJECT_HEADER(Connection)->Type != AlpcpPortType || Connection->Type != AlpcConnectionPort)
    {
        Status = STATUS_INVALID_PORT_HANDLE;
        goto Exit;
    }
    if (RequiredServerSid)
    {
        Status = AlpcpCheckSid(RequiredServerSid, SECURITY_MAX_SID_SIZE, Connection->OwnerSid);
        if (!NT_SUCCESS(Status))
            goto Exit;
    }
    Status = AlpcpCreatePort(AlpcClientPort, Connection, ObjectAttributes, PortAttributes, NULL, &Client);
    if (!NT_SUCCESS(Status))
        goto Exit;
    Status = AlpcpCaptureMessage(NULL, ConnectionMessage, Receive.Capacity, TRUE, &Request);
    if (NT_SUCCESS(Status))
    {
        AlpcpIdentifyMessage(Request, LPC_CONNECTION_REQUEST);
        Status = AlpcpSendContext(Client, Request, OutMessageAttributes);
        if (NT_SUCCESS(Status))
        {
            KeAcquireGuardedMutex(&Connection->Lock);
            Status = AlpcpQueueMessage(Client, Connection, Request);
            KeReleaseGuardedMutex(&Connection->Lock);
            if (NT_SUCCESS(Status))
                Status = AlpcpWaitForReply(Client, Request, &Receive);
        }
        AlpcpDereferenceMessage(Request);
    }

    /* Commit any received view and handle only with the client port. */
    if (Status == STATUS_SUCCESS)
    {
        ObReferenceObject(Client);
        Status = AlpcpInsertPort(Client, &Handle);
        if (NT_SUCCESS(Status))
            Status = AlpcpReturnHandle(PortHandle, Handle);
    }
    AlpcpFinishReceive(&Receive, Status);
    ObDereferenceObject(Client);

Exit:
    ObDereferenceObject(Connection);
    return Status;
}

static NTSTATUS
AlpcpReply(PALPCP_PORT Port, PALPCP_MESSAGE Request, PALPCP_MESSAGE Reply)
{
    PALPCP_PORT Target = Request->Sender;
    PALPCP_PORT Sender = (Port->Type == AlpcConnectionPort) ? Request->Target : Port;
    NTSTATUS Status;

    Reply->Header.u2.ZeroInit = LPC_REPLY;
    Reply->Header.ClientId = PsGetCurrentThread()->Cid;
    Reply->Header.ClientViewSize = 0;
    Reply->Context.PortContext = Target->Context;
    Reply->Context.Sequence = Target->Sequence;
    Reply->Context.MessageId = Request->Header.MessageId;
    Reply->Context.MessageContext = Request->SenderContext;

    if (Request->Event)
    {
        Status = AlpcpCheckTransfer(Sender, Target, Reply);
        if (!NT_SUCCESS(Status))
            return Status;
        InterlockedIncrement(&Reply->References);
        Request->Reply = Reply;
    }
    else
    {
        Status = AlpcpQueueMessage(Sender, Target, Reply);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    AlpcpCompleteMessage(Request, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NtAlpcAcceptConnectPort(
    PHANDLE PortHandle,
    HANDLE ConnectionPortHandle,
    ULONG Flags,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PALPC_PORT_ATTRIBUTES PortAttributes,
    PVOID PortContext,
    PPORT_MESSAGE ConnectionRequest,
    PALPC_MESSAGE_ATTRIBUTES ConnectionMessageAttributes,
    BOOLEAN AcceptConnection)
{
    PALPCP_PORT Connection, Client, Server = NULL;
    PALPCP_MESSAGE Request, Reply;
    NTSTATUS Status;
    HANDLE Handle = NULL;

    if (Flags || !ConnectionRequest)
        return STATUS_INVALID_PARAMETER;
    if (AcceptConnection)
    {
        Status = AlpcpProbeHandle(PortHandle);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Status = AlpcpReferencePort(ConnectionPortHandle, &Connection);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Connection->Type != AlpcConnectionPort)
    {
        Status = STATUS_INVALID_PORT_HANDLE;
        goto Exit;
    }

    Status = AlpcpCaptureMessage(NULL, ConnectionRequest, MAXULONG_PTR, FALSE, &Reply);
    if (!NT_SUCCESS(Status))
        goto Exit;
    if (AcceptConnection)
    {
        Status = AlpcpCreatePort(AlpcServerPort, Connection, ObjectAttributes, PortAttributes, PortContext, &Server);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        Status = AlpcpSendContext(Server, Reply, ConnectionMessageAttributes);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        ObReferenceObject(Server);
        Status = AlpcpInsertPort(Server, &Handle);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }

    KeAcquireGuardedMutex(&Connection->Lock);
    Request = AlpcpFindMessage(Connection, &Reply->Header);
    if (!Request || Request->Header.u2.s2.Type != LPC_CONNECTION_REQUEST)
    {
        Status = STATUS_REPLY_MESSAGE_MISMATCH;
    }
    else if (!AcceptConnection)
    {
        AlpcpCompleteMessage(Request, STATUS_PORT_CONNECTION_REFUSED);
        Status = STATUS_SUCCESS;
    }
    else if (Server->Disconnected)
    {
        Status = STATUS_PORT_DISCONNECTED;
    }
    else
    {
        Client = Request->Sender;
        Status = AlpcpReply(Server, Request, Reply);
        if (NT_SUCCESS(Status))
        {
            Server->Peer = Client;
            Client->Peer = Server;
            InsertTailList(&Connection->Connections, &Server->Link);
        }
    }
    KeReleaseGuardedMutex(&Connection->Lock);

    if (Handle)
    {
        if (NT_SUCCESS(Status))
            Status = AlpcpReturnHandle(PortHandle, Handle);
        else
            ObCloseHandle(Handle, KeGetPreviousMode());
    }

Cleanup:
    if (Server)
        ObDereferenceObject(Server);
    AlpcpDereferenceMessage(Reply);
Exit:
    ObDereferenceObject(Connection);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcSendWaitReceivePort(
    HANDLE PortHandle,
    ULONG Flags,
    PPORT_MESSAGE SendMessage,
    PALPC_MESSAGE_ATTRIBUTES SendMessageAttributes,
    PPORT_MESSAGE ReceiveMessage,
    PSIZE_T BufferLength,
    PALPC_MESSAGE_ATTRIBUTES ReceiveMessageAttributes,
    PLARGE_INTEGER Timeout)
{
    PALPCP_PORT Port, Connection;
    PALPCP_MESSAGE Message, Request;
    ALPCP_RECEIVE Receive;
    BOOLEAN Sync = !!(Flags & ALPC_MSGFLG_SYNC_REQUEST);
    BOOLEAN Reply = !!(Flags & ALPC_MSGFLG_REPLY_MESSAGE);
    NTSTATUS Status;

    if (Flags & ~(ALPC_WAIT_FLAGS | ALPC_MSGFLG_REPLY_MESSAGE | ALPC_MSGFLG_SYNC_REQUEST | ALPC_MSGFLG_RELEASE_MESSAGE))
        return STATUS_INVALID_PARAMETER;
    if (Sync && !ReceiveMessage)
        return STATUS_LPC_RECEIVE_BUFFER_EXPECTED;
    if ((!SendMessage && (!ReceiveMessage || Sync || Reply || SendMessageAttributes)) ||
        (Sync && (Reply || (Flags & ALPC_MSGFLG_RELEASE_MESSAGE))))
        return STATUS_INVALID_PARAMETER;

    Status = AlpcpPrepareReceive(&Receive, ReceiveMessage, BufferLength, ReceiveMessageAttributes, Timeout, Flags);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    Connection = Port->ConnectionPort;
    if (SendMessage)
    {
        Status = AlpcpCaptureMessage(Reply ? NULL : Port, SendMessage, MAXULONG_PTR, Sync, &Message);
        if (!NT_SUCCESS(Status))
            goto Exit;
        if (!Reply)
            AlpcpIdentifyMessage(Message, Flags & ALPC_MSGFLG_RELEASE_MESSAGE ? LPC_DATAGRAM : LPC_REQUEST);
        Status = AlpcpSendContext(Port, Message, SendMessageAttributes);
        if (NT_SUCCESS(Status))
        {
            KeAcquireGuardedMutex(&Connection->Lock);
            if (Port->Disconnected)
            {
                Status = STATUS_PORT_DISCONNECTED;
            }
            else if (Reply)
            {
                Request = AlpcpFindMessage(Port, &Message->Header);
                if (!Request || Request->Header.u2.s2.Type != LPC_REQUEST)
                    Status = STATUS_REPLY_MESSAGE_MISMATCH;
                else
                    Status = AlpcpReply(Port, Request, Message);
            }
            else if (Port == Connection)
            {
                Status = STATUS_LPC_INVALID_CONNECTION_USAGE;
            }
            else if (!Port->Peer)
            {
                Status = STATUS_PORT_DISCONNECTED;
            }
            else
            {
                Status = AlpcpQueueMessage(Port, Port->Peer, Message);
            }
            KeReleaseGuardedMutex(&Connection->Lock);
            if (Sync && NT_SUCCESS(Status))
                Status = AlpcpWaitForReply(Port, Message, &Receive);
        }
        AlpcpDereferenceMessage(Message);
    }
    if (Status == STATUS_SUCCESS && ReceiveMessage && !Sync)
        Status = AlpcpReceiveMessage(Port, &Receive);

Exit:
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcCancelMessage(HANDLE PortHandle, ULONG Flags, PALPC_CONTEXT_ATTR MessageContext)
{
    PALPCP_PORT Port, Connection;
    PALPCP_MESSAGE Message;
    ALPC_CONTEXT_ATTR Context;
    PLIST_ENTRY Entry, Next;
    BOOLEAN Flush = !!(Flags & ALPC_CANCELFLG_FLUSH);
    BOOLEAN Sending;
    NTSTATUS Status;

    if (Flags & ~(ALPC_CANCELFLG_TRY_CANCEL | ALPC_CANCELFLG_NO_CONTEXT_CHECK | ALPC_CANCELFLG_FLUSH))
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpRead(&Context, MessageContext, sizeof(Context));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    Connection = Port->ConnectionPort;
    KeAcquireGuardedMutex(&Connection->Lock);
    Status = STATUS_MESSAGE_NOT_FOUND;
    for (Entry = Connection->Messages.Flink; Entry != &Connection->Messages; Entry = Next)
    {
        Message = CONTAINING_RECORD(Entry, ALPCP_MESSAGE, Link);
        Next = Entry->Flink;
        Sending = Message->Sender == Port;
        if ((!Flush && Message->Header.MessageId != Context.MessageId) ||
            Message->Header.CallbackId != Context.CallbackId ||
            (!Sending && ((!Flush && !Message->Delivered) || !AlpcpIsTarget(Port, Message))))
            continue;

        if (!(Flags & ALPC_CANCELFLG_NO_CONTEXT_CHECK) &&
            (Context.Sequence != (Sending ? Port->Sequence : Message->Context.Sequence) ||
             Context.MessageContext != (Sending ? Message->SenderContext : Message->Context.MessageContext)))
            continue;

        if ((Flags & ALPC_CANCELFLG_TRY_CANCEL) && (Message->Busy || Message->Delivered))
        {
            if (Status != STATUS_SUCCESS)
                Status = STATUS_MESSAGE_RETRIEVED;
        }
        else
        {
            AlpcpCompleteMessage(Message, STATUS_CANCELLED);
            Status = STATUS_SUCCESS;
        }
        if (!Flush)
            break;
    }
    KeReleaseGuardedMutex(&Connection->Lock);
    ObDereferenceObject(Port);
    return Status;
}

static NTSTATUS
AlpcpReturnInformation(PVOID Buffer, ULONG Length, PULONG ReturnLength, PVOID Data, ULONG Size)
{
    NTSTATUS Status;

    if (ReturnLength)
    {
        Status = AlpcpWrite(ReturnLength, &Size, sizeof(Size));
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Length < Size)
        return STATUS_BUFFER_TOO_SMALL;
    return AlpcpWrite(Buffer, Data, Size);
}

NTSTATUS
NTAPI
NtAlpcQueryInformation(
    HANDLE PortHandle,
    ALPC_PORT_INFORMATION_CLASS PortInformationClass,
    PVOID PortInformation,
    ULONG Length,
    PULONG ReturnLength)
{
    PALPCP_PORT Port, Connection;
    ALPC_BASIC_INFORMATION Basic = {0};
    ALPC_SERVER_SESSION_INFORMATION Server;
    ALPC_PORT_ATTRIBUTES Attributes;
    ULONG Sid[(SECURITY_MAX_SID_SIZE + 3) / 4];
    NTSTATUS Status;

    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    Connection = Port->ConnectionPort;
    switch (PortInformationClass)
    {
        case AlpcBasicInformation:
            KeAcquireGuardedMutex(&Connection->Lock);
            Basic.Flags = Port->Attributes.Flags;
            Basic.SequenceNo = Port->Sequence;
            Basic.PortContext = Port->Context;
            KeReleaseGuardedMutex(&Connection->Lock);
            Status = AlpcpReturnInformation(PortInformation, Length, ReturnLength, &Basic, sizeof(Basic));
            break;
        case AlpcPortInformation:
            KeAcquireGuardedMutex(&Connection->Lock);
            Attributes = Port->Attributes;
            KeReleaseGuardedMutex(&Connection->Lock);
            Status = AlpcpReturnInformation(PortInformation, Length, ReturnLength, &Attributes, sizeof(Attributes));
            break;
        case AlpcServerSessionInformation:
            Server.SessionId = Connection->SessionId;
            Server.ProcessId = HandleToUlong(Connection->Creator.UniqueProcess);
            Status = AlpcpReturnInformation(PortInformation, Length, ReturnLength, &Server, sizeof(Server));
            break;
        case AlpcConnectedSIDInformation:
            KeAcquireGuardedMutex(&Connection->Lock);
            if (!Port->Peer)
                Status = STATUS_PORT_DISCONNECTED;
            else
                RtlCopySid(sizeof(Sid), Sid, Port->Peer->OwnerSid);
            KeReleaseGuardedMutex(&Connection->Lock);
            if (NT_SUCCESS(Status))
                Status = AlpcpCheckSid(PortInformation, Length, Sid);
            break;
        default:
            Status = AlpcpQueryCompletionInformation(Port, PortInformationClass, PortInformation, Length, ReturnLength);
    }
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcSetInformation(
    HANDLE PortHandle,
    ALPC_PORT_INFORMATION_CLASS PortInformationClass,
    PVOID PortInformation,
    ULONG Length)
{
    PALPCP_PORT Port;
    ALPC_PORT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    if (PortInformationClass != AlpcPortInformation)
        return AlpcpSetCompletionInformation(PortHandle, PortInformationClass, PortInformation, Length);
    if (Length != sizeof(Attributes))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (!PortInformation)
        return STATUS_INVALID_PARAMETER;
    Status = AlpcpCapturePortAttributes(PortInformation, &Attributes);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = AlpcpReferencePort(PortHandle, &Port);
    if (!NT_SUCCESS(Status))
        return Status;
    KeAcquireGuardedMutex(&Port->ConnectionPort->Lock);
    if (Port->Disconnected)
        Status = STATUS_PORT_DISCONNECTED;
    else if (
        Attributes.MaxPoolUsage < Port->PoolUsage || !AlpcpCheckResourceLimits(Port, &Attributes) ||
        ((Attributes.Flags ^ Port->Attributes.Flags) & ALPC_PORFLG_WAITABLE_PORT))
        Status = STATUS_INVALID_PORT_ATTRIBUTES;
    else
        Port->Attributes = Attributes;
    KeReleaseGuardedMutex(&Port->ConnectionPort->Lock);
    ObDereferenceObject(Port);
    return Status;
}

NTSTATUS
NTAPI
NtAlpcQueryInformationMessage(
    HANDLE PortHandle,
    PPORT_MESSAGE PortMessage,
    ALPC_MESSAGE_INFORMATION_CLASS MessageInformationClass,
    PVOID MessageInformation,
    ULONG Length,
    PULONG ReturnLength)
{
    PALPCP_MESSAGE Message;
    NTSTATUS Status;

    Status = AlpcpReferenceMessage(PortHandle, PortMessage, &Message);
    if (!NT_SUCCESS(Status))
        return Status;

    switch (MessageInformationClass)
    {
        case AlpcMessageHandleInformation:
        {
            ULONG Index;
            if (Length < sizeof(Index))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            Status = AlpcpRead(&Index, MessageInformation, sizeof(Index));
            if (!NT_SUCCESS(Status))
                break;
            if (Index >= Message->HandleCount || !Message->Handles[Index].Info.Handle)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            Status = AlpcpReturnInformation(
                MessageInformation, Length, ReturnLength, &Message->Handles[Index].Info, sizeof(ALPC_MESSAGE_HANDLE_INFORMATION));
            break;
        }
        case AlpcMessageSidInformation:
            Status = AlpcpReturnInformation(
                MessageInformation, Length, ReturnLength, Message->SenderSid, RtlLengthSid(Message->SenderSid));
            break;
        case AlpcMessageTokenModifiedIdInformation:
            Status =
                AlpcpReturnInformation(MessageInformation, Length, ReturnLength, &Message->ModifiedId, sizeof(LUID));
            break;
        default:
            Status = STATUS_INVALID_INFO_CLASS;
    }
    AlpcpDereferenceMessage(Message);
    return Status;
}
