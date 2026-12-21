/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native AFD transport for Linux IPv4 sockets
 */

#define _NTSYSTEM_
#include <wchar.h>
#include <stdio.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "inet.h"
#include <ndk/kefuncs.h>
#include <tdi.h>
#include <tdiinfo.h>
#include <tcpioctl.h>
#define _INC_WINDOWS
#include <winsock2.h>
#include <reactos/drivers/afd/shared.h>

typedef struct
{
    USHORT Family, Port;
    ULONG Address;
    UCHAR Padding[8];
} INET_ADDRESS;

typedef struct
{
    INET_ADDRESS Peer;
    ULONG Type, Error, Events;
    LONG Reuse, KeepAlive, NoDelay, RecvErr, SendSize, RecvSize;
    BOOLEAN Bound, Listening, Connecting, Connected, ReadClosed, WriteClosed, CloseSeen;
} INET_STATE;

#define INET(File) ((INET_STATE *)((File)->State + 1))

static LONG
InetError(NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_CANT_WAIT: return -11;
        case STATUS_ADDRESS_ALREADY_EXISTS:
        case STATUS_SHARING_VIOLATION:
        case STATUS_ADDRESS_ALREADY_ASSOCIATED: return -98;
        case STATUS_INVALID_ADDRESS:
        case STATUS_INVALID_ADDRESS_COMPONENT: return -99;
        case STATUS_NETWORK_UNREACHABLE: return -101;
        case STATUS_CONNECTION_ABORTED: return -103;
        case STATUS_REMOTE_DISCONNECT:
        case STATUS_CONNECTION_RESET: return -104;
        case STATUS_CONNECTION_DISCONNECTED:
        case STATUS_INVALID_CONNECTION: return -107;
        case STATUS_IO_TIMEOUT:
        case STATUS_TIMEOUT: return -110;
        case STATUS_CONNECTION_REFUSED:
        case STATUS_REMOTE_NOT_LISTENING: return -111;
        case STATUS_HOST_UNREACHABLE: return -113;
        case STATUS_BUFFER_OVERFLOW: return -90;
        default: return LxError(Status);
    }
}

/* Never wait on the file object itself. A second thread can have an
 * independent operation outstanding on the same socket. */
static LONG
Control(HANDLE Handle, ULONG Code, PVOID Input, ULONG InSize, PVOID Output, ULONG OutSize, PULONG_PTR Bytes)
{
    IO_STATUS_BLOCK Io = {0};
    HANDLE Event;
    NTSTATUS Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE);

    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Status = NtDeviceIoControlFile(Handle, Event, NULL, NULL, &Io, Code, Input, InSize, Output, OutSize);
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Event, FALSE, NULL);
        Status = Io.Status;
    }
    NtClose(Event);
    if (Bytes)
        *Bytes = Io.Information;
    return InetError(Status);
}

static LONG
NewSocket(ULONG Flags, LX_FILE **Result)
{
    ULONG Type = Flags & ~LX_FD_FLAGS;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\Afd");
    static const WCHAR Tcp[] = L"\\Device\\Tcp", Udp[] = L"\\Device\\Udp";
    ULONG Ea[32] = {0};
    PFILE_FULL_EA_INFORMATION Header = (PFILE_FULL_EA_INFORMATION)Ea;
    PAFD_CREATE_PACKET Packet;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    LX_FILE *File;
    HANDLE Handle;
    INET_STATE *State;

    Header->EaNameLength = AFD_PACKET_COMMAND_LENGTH;
    RtlCopyMemory(Header->EaName, AfdCommand, sizeof(AfdCommand));
    Packet = (PAFD_CREATE_PACKET)(Header->EaName + sizeof(AfdCommand));
    Header->EaValueLength = FIELD_OFFSET(AFD_CREATE_PACKET, TransportName) + sizeof(Tcp);
    Packet->SizeOfTransportName = sizeof(Tcp) - sizeof(WCHAR);
    if (Type == LX_DGRAM)
        Packet->EndpointFlags = AFD_ENDPOINT_CONNECTIONLESS | AFD_ENDPOINT_MESSAGE_ORIENTED;
    RtlCopyMemory(Packet->TransportName, Type == LX_DGRAM ? Udp : Tcp, sizeof(Tcp));
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Status = NtCreateFile(&Handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Io, NULL,
                          0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF, 0, Ea,
                          FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) + sizeof(AfdCommand) + Header->EaValueLength);
    if (!NT_SUCCESS(Status))
        return Status == STATUS_OBJECT_NAME_NOT_FOUND ? -97 : InetError(Status);
    File = LxNewFile(Handle, LX_O_RDWR | (Flags & LX_O_NONBLOCK), LxSocket, NULL);
    if (!File)
    {
        NtClose(Handle);
        return -12;
    }
    Status = LxCreateState(File, sizeof(INET_STATE));
    if (!NT_SUCCESS(Status))
    {
        LxRelease(File);
        return LxError(Status);
    }
    File->State->Flags = File->Flags;
    State = INET(File);
    State->Type = Type;
    State->SendSize = State->RecvSize = 8192;
    *Result = File;
    return 0;
}

LONG
LxInetCreate(ULONG Flags, ULONG Protocol)
{
    ULONG Type = Flags & ~LX_FD_FLAGS;
    LX_FILE *File;
    LONG Result;

    if (Type & ~15U)
        return -22;
    if (Type != LX_STREAM && Type != LX_DGRAM)
        return -94;
    if (Protocol && Protocol != (Type == LX_STREAM ? 6 : 17))
        return -93;
    Result = NewSocket(Flags, &File);
    return Result ? Result : LxInstall(File, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

static LONG
ReadAddress(INET_ADDRESS *Address, PVOID User, ULONG Length)
{
    if (Length < sizeof(*Address))
        return -22;
    if (!FileCopyIn(Address, User, sizeof(*Address)))
        return -14;
    return Address->Family == LX_INET ? 0 : -97;
}

static LONG
WriteAddress(INET_ADDRESS *Address, PVOID User, PULONG Size)
{
    ULONG Length;
    if (!FileCopyIn(&Length, Size, sizeof(Length)))
        return -14;
    if (Length > MAXLONG)
        return -22;
    if (Length && FileCopyOut(User, Address, min(Length, sizeof(*Address))))
        return -14;
    Length = sizeof(*Address);
    return FileCopyOut(Size, &Length, sizeof(Length));
}

static VOID
TransportAddress(PTRANSPORT_ADDRESS Target, INET_ADDRESS *Address)
{
    Target->TAAddressCount = 1;
    Target->Address[0].AddressLength = sizeof(*Address) - sizeof(USHORT);
    RtlCopyMemory(&Target->Address[0].AddressType, Address, sizeof(*Address));
}

static LONG
Bind(LX_FILE *File, INET_ADDRESS *Address)
{
    struct { AFD_BIND_DATA Data; INET_ADDRESS Space; } Request = {0};
    INET_STATE *State = INET(File);
    ULONG_PTR Handle;
    LONG Result;

    if (State->Bound)
        return -22;
    Request.Data.ShareType = State->Reuse ? AFD_SHARE_REUSE :
                             Address->Port ? AFD_SHARE_UNIQUE : AFD_SHARE_WILDCARD;
    TransportAddress(&Request.Data.Address, Address);
    Result = Control(File->Handle, IOCTL_AFD_BIND, &Request, sizeof(Request), &Request, sizeof(Request), &Handle);
    if (!Result)
    {
        if (Handle)
            NtClose((HANDLE)Handle);
        State->Bound = TRUE;
    }
    return Result;
}

static LONG
AutoBind(LX_FILE *File)
{
    INET_ADDRESS Address = {LX_INET};
    LONG Result;

    LxIpcLock();
    Result = INET(File)->Bound ? 0 : Bind(File, &Address);
    LxIpcUnlock();
    return Result;
}

static LONG
LocalAddress(LX_FILE *File, INET_ADDRESS *Address)
{
    struct { TDI_ADDRESS_INFO Info; INET_ADDRESS Space; } Reply = {0};
    LONG Result;

    if (!INET(File)->Bound)
    {
        Address->Family = LX_INET;
        return 0;
    }
    Result = Control(File->Handle, IOCTL_AFD_GET_SOCK_NAME, NULL, 0, &Reply, sizeof(Reply), NULL);
    if (!Result)
        RtlCopyMemory(Address, &Reply.Info.Address.Address[0].AddressType, sizeof(*Address));
    return Result;
}

/* TCP/IP exposes connection options through TDI, not AFD_SET_INFO. The
 * provider is global. Match the established four-tuple before setting any
 * option and never guess an entity from its position in the list. Some
 * accepted connections share a listener and have no independent TDI row. */
static VOID
TcpOptions(LX_FILE *File)
{
    INET_STATE *State = INET(File);
    UNICODE_STRING Name = RTL_CONSTANT_STRING(DD_TCP_DEVICE_NAME);
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE Tcp;
    INET_ADDRESS Local;
    TCP_REQUEST_QUERY_INFORMATION_EX Query = {0};
    struct { ULONG State, LocalIp, LocalPort, RemoteIp, RemotePort; } Row;
    struct { TDIObjectID Id; ULONG Size, Value; } Update;
    TDIEntityID *Entities;
    ULONG_PTR Bytes, Count, i;

    if (!State->Connected || State->Type != LX_STREAM || LocalAddress(File, &Local))
        return;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(NtCreateFile(&Tcp, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                                 &Attributes, &Io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 FILE_OPEN, 0, NULL, 0)))
        return;
    Entities = RtlAllocateHeap(RtlGetProcessHeap(), 0, MAX_TDI_ENTITIES * sizeof(*Entities));
    if (!Entities)
        goto Done;
    Query.ID.toi_class = INFO_CLASS_GENERIC;
    Query.ID.toi_type = INFO_TYPE_PROVIDER;
    Query.ID.toi_id = ENTITY_LIST_ID;
    Query.ID.toi_entity.tei_entity = GENERIC_ENTITY;
    if (Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), Entities,
            MAX_TDI_ENTITIES * sizeof(*Entities), &Bytes))
        goto Done;
    Count = min(MAX_TDI_ENTITIES, Bytes / sizeof(*Entities));
    Query.ID.toi_class = INFO_CLASS_PROTOCOL;
    Query.ID.toi_id = IP_MIB_ARPTABLE_ENTRY_ID;
    for (i = 0; i < Count; ++i)
    {
        if (Entities[i].tei_entity != CO_TL_ENTITY)
            continue;
        Query.ID.toi_entity = Entities[i];
        if (Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), &Row, sizeof(Row), &Bytes) ||
            Bytes != sizeof(Row) || Row.State != 5 || Row.LocalIp != Local.Address ||
            Row.LocalPort != Local.Port || Row.RemoteIp != State->Peer.Address ||
            Row.RemotePort != State->Peer.Port)
            continue;
        Update.Id = Query.ID;
        Update.Id.toi_type = INFO_TYPE_CONNECTION;
        Update.Size = sizeof(Update.Value);
        Update.Id.toi_id = TCP_SOCKET_NODELAY;
        Update.Value = State->NoDelay;
        Control(Tcp, IOCTL_TCP_SET_INFORMATION_EX, &Update, sizeof(Update), NULL, 0, NULL);
        Update.Id.toi_id = TCP_SOCKET_KEEPALIVE;
        Update.Value = State->KeepAlive;
        Control(Tcp, IOCTL_TCP_SET_INFORMATION_EX, &Update, sizeof(Update), NULL, 0, NULL);
        break;
    }
Done:
    if (Entities)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Entities);
    NtClose(Tcp);
}

/* Pending METHOD_NEITHER requests must survive close, dup and an early
 * EINPROGRESS return. Keep process-local pointers out of the shared state.
 * The AFD poll state supplies the result to any inheriting process. */
typedef struct _INET_CONNECT
{
    struct _INET_CONNECT *Next;
    HANDLE Event;
    IO_STATUS_BLOCK Io;
    AFD_CONNECT_INFO Request;
    INET_ADDRESS Space;
} INET_CONNECT;

static INET_CONNECT *Pending;
static HANDLE PendingOwner;

static VOID
ReapConnects(VOID)
{
    INET_CONNECT **Link, *Entry;
    LARGE_INTEGER Zero = {0};

    if (PendingOwner != NtCurrentTeb()->ClientId.UniqueProcess)
    {
        PendingOwner = NtCurrentTeb()->ClientId.UniqueProcess;
        Pending = NULL;
    }
    Link = &Pending;
    while ((Entry = *Link))
    {
        if (NtWaitForSingleObject(Entry->Event, FALSE, &Zero) == STATUS_WAIT_0)
        {
            *Link = Entry->Next;
            NtClose(Entry->Event);
            RtlFreeHeap(RtlGetProcessHeap(), 0, Entry);
        }
        else
            Link = &Entry->Next;
    }
}

static LONG
Connect(LX_FILE *File, INET_ADDRESS *Address)
{
    INET_STATE *State = INET(File);
    INET_CONNECT *Entry;
    NTSTATUS Status;
    LONG Result;

    if (State->Listening)
        return -22;
    if (State->Connecting)
        return -114;
    if (State->Connected && State->Type == LX_STREAM)
        return -106;
    Result = AutoBind(File);
    if (Result)
        return Result;
    Entry = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Entry));
    if (!Entry)
        return -12;
    TransportAddress(&Entry->Request.RemoteAddress, Address);
    Status = NtCreateEvent(&Entry->Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    if (NT_SUCCESS(Status))
    {
        State->Peer = *Address;
        State->Connecting = TRUE;
        State->Error = 0;
        Status = NtDeviceIoControlFile(File->Handle, Entry->Event, NULL, NULL, &Entry->Io, IOCTL_AFD_CONNECT,
                                       &Entry->Request, sizeof(Entry->Request) + sizeof(Entry->Space), NULL, 0);
        if (Status == STATUS_PENDING)
        {
            if (File->State->Flags & LX_O_NONBLOCK)
            {
                LxIpcLock();
                ReapConnects();
                Entry->Next = Pending;
                Pending = Entry;
                LxIpcUnlock();
                return -115;
            }
            NtWaitForSingleObject(Entry->Event, FALSE, NULL);
            Status = Entry->Io.Status;
        }
        NtClose(Entry->Event);
        State->Connecting = FALSE;
        State->Connected = NT_SUCCESS(Status);
        if (State->Connected && (State->KeepAlive || State->NoDelay))
            TcpOptions(File);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Entry);
    /* A reset during the SYN handshake means ECONNREFUSED. */
    return Status == STATUS_REMOTE_DISCONNECT || Status == STATUS_CONNECTION_RESET ? -111 : InetError(Status);
}

LONG
LxInetEvents(LX_FILE *File, PULONG Available, PULONG Sequence, LX_WAIT_SET *Set)
{
    INET_STATE *State = INET(File);
    AFD_ENUM_NETWORK_EVENTS_INFO Info = {0};
    AFD_INFO Size = {AFD_INFO_RECEIVE_CONTENT_SIZE};
    ULONG Events, Result = 0;
    BOOLEAN Apply = FALSE;

    if (Available)
        *Available = 0;
    if (Set)
        Set->Rescan = TRUE;
    /* No event-select mask is installed, so this samples level readiness
     * without disabling any events for the next poll or another waiter. */
    if (Control(File->Handle, IOCTL_AFD_ENUM_NETWORK_EVENTS, &Info, sizeof(Info), NULL, 0, NULL))
        return LX_POLLERR;
    Events = Info.PollEvents;
    if ((Events & AFD_EVENT_RECEIVE) && State->Type == LX_DGRAM &&
        (State->Connected || (Available && !Set)))
    {
        /* AFD reports all queued senders and sums their lengths. Filter
         * connected sockets and report just the first packet for FIONREAD. */
        LX_MESSAGE Message = {0};
        UCHAR Byte;
        LONG Length = LxInetMessage(File, &Message, LX_PEEK | LX_DONTWAIT | LX_TRUNC, FALSE, &Byte, 1);
        if (Length == -11)
            Events &= ~AFD_EVENT_RECEIVE;
        else if (Length >= 0 && Available)
            *Available = Length;
    }
    LxIpcLock();
    ReapConnects();
    if (State->Connecting && (Events & (AFD_EVENT_CONNECT | AFD_EVENT_CONNECT_FAIL)))
    {
        State->Connecting = FALSE;
        State->Connected = !!(Events & AFD_EVENT_CONNECT);
        if (!State->Connected)
        {
            State->Error = -InetError(Info.EventStatus[FD_CONNECT_BIT]);
            if (!State->Error || State->Error == 104)
                State->Error = 111;
        }
        else
            Apply = State->KeepAlive || State->NoDelay;
    }
    if (Events & (AFD_EVENT_RECEIVE | AFD_EVENT_ACCEPT))
        Result |= LX_POLLIN | LX_POLLRDNORM;
    if (State->ReadClosed || (Events & (AFD_EVENT_DISCONNECT | AFD_EVENT_ABORT | AFD_EVENT_CLOSE)))
        Result |= LX_POLLIN | LX_POLLRDNORM | LX_POLLRDHUP;
    if (!State->Listening && !State->Connecting)
    {
        if (State->Type == LX_DGRAM || !State->Connected || (Events & AFD_EVENT_SEND) || State->WriteClosed)
            Result |= LX_POLLOUT | LX_POLLWRNORM;
        if ((State->Type == LX_STREAM && !State->Connected) ||
            (State->WriteClosed && (Result & LX_POLLRDHUP)) || (Events & (AFD_EVENT_ABORT | AFD_EVENT_CLOSE)))
            Result |= LX_POLLHUP;
    }
    if (State->Connected && !State->CloseSeen && (Events & (AFD_EVENT_ABORT | AFD_EVENT_CLOSE)))
    {
        State->CloseSeen = TRUE;
        State->Error = -InetError(Info.EventStatus[FD_CLOSE_BIT]);
        if (!State->Error && (Events & AFD_EVENT_ABORT))
            State->Error = 104;
    }
    if (State->Error)
        Result |= LX_POLLERR;
    if (State->Events != Result)
    {
        State->Events = Result;
        ++File->State->Sequence;
    }
    if (Sequence)
        *Sequence = File->State->Sequence;
    LxIpcUnlock();
    if (Apply)
        TcpOptions(File);
    if (Available && !Set && State->Type == LX_STREAM && (Events & AFD_EVENT_RECEIVE) &&
        !Control(File->Handle, IOCTL_AFD_GET_INFO, &Size, sizeof(Size), NULL, 0, NULL))
        *Available = Size.Information.Ulong;
    return Result;
}

static LONG
Retry(LX_FILE *File, ULONG Flags)
{
    LX_WAIT_SET Wait;
    if ((Flags & LX_DONTWAIT) || (File->State->Flags & LX_O_NONBLOCK))
        return -11;
    LxBeginWait(&Wait, TRUE);
    Wait.Rescan = TRUE;
    return LxWaitSet(&Wait, MAXLONGLONG);
}

static LONG
Accept(LX_FILE *File, PVOID User, PULONG Size, ULONG Flags)
{
    struct { AFD_RECEIVED_ACCEPT_DATA Data; INET_ADDRESS Space; } Reply = {0};
    AFD_ACCEPT_DATA Request = {0};
    INET_STATE *State = INET(File), *Child;
    LX_FILE *Accepted;
    LONG Result;

    if (State->Type != LX_STREAM)
        return -95;
    if (!State->Listening || (Flags & ~LX_FD_FLAGS))
        return -22;
    for (;;)
    {
        Result = Control(File->Handle, IOCTL_AFD_WAIT_FOR_LISTEN, NULL, 0, &Reply, sizeof(Reply), NULL);
        if (Result != -11)
            break;
        Result = Retry(File, 0);
        if (Result)
            return Result;
    }
    if (Result)
        return Result;
    Result = NewSocket(LX_STREAM | Flags, &Accepted);
    if (Result)
        return Result;
    Request.ListenHandle = Accepted->Handle;
    Request.SequenceNumber = Reply.Data.SequenceNumber;
    Result = Control(File->Handle, IOCTL_AFD_ACCEPT, &Request, sizeof(Request), NULL, 0, NULL);
    if (!Result)
    {
        Child = INET(Accepted);
        Child->Bound = Child->Connected = TRUE;
        Child->KeepAlive = State->KeepAlive;
        Child->NoDelay = State->NoDelay;
        Child->Reuse = State->Reuse;
        Child->SendSize = State->SendSize;
        Child->RecvSize = State->RecvSize;
        RtlCopyMemory(&Child->Peer, &Reply.Data.Address.Address[0].AddressType, sizeof(Child->Peer));
        if (Child->KeepAlive || Child->NoDelay)
            TcpOptions(Accepted);
        if (User)
            Result = WriteAddress(&Child->Peer, User, Size);
    }
    if (Result)
    {
        LxRelease(Accepted);
        return Result;
    }
    return LxInstall(Accepted, 0, FALSE, !!(Flags & LX_O_CLOEXEC));
}

static LONG
Option(LX_FILE *File, BOOLEAN Set, ULONG Level, ULONG Name, PVOID User, ULONG_PTR Length)
{
    INET_STATE *State = INET(File);
    ULONG Size;
    LONG Value, *Target = NULL;

    if (Level == 0 && Name == 11)
        Target = &State->RecvErr;
    else if (Level == 6 && Name == 1 && State->Type == LX_STREAM)
        Target = &State->NoDelay;
    else if (Level == 1)
    {
        switch (Name)
        {
            case 2: Target = &State->Reuse; break;
            case 3: Value = State->Type; break;
            case 4:
                LxInetEvents(File, NULL, NULL, NULL);
                Value = State->Error;
                break;
            case 7: Target = &State->SendSize; break;
            case 8: Target = &State->RecvSize; break;
            case 9: Target = &State->KeepAlive; break;
            case 30: Value = State->Listening; break;
            case 38: Value = State->Type == LX_STREAM ? 6 : 17; break;
            case 39: Value = LX_INET; break;
            default: return -92;
        }
    }
    else
        return -92;
    if (Set)
    {
        if (!Target)
            return -92;
        if (Length < sizeof(Value))
            return -22;
        if (!FileCopyIn(&Value, User, sizeof(Value)))
            return -14;
        if (Name == 7 || Name == 8)
            *Target = max(4096, min((ULONG)Value, 212992) * 2);
        else
            *Target = !!Value;
        if (Target == &State->KeepAlive || Target == &State->NoDelay)
            TcpOptions(File);
        return 0;
    }
    if (!FileCopyIn(&Size, (PVOID)Length, sizeof(Size)))
        return -14;
    if (Size > MAXLONG)
        return -22;
    Size = min(Size, sizeof(Value));
    if (Target)
        Value = *Target;
    if ((Size && FileCopyOut(User, &Value, Size)) || FileCopyOut((PVOID)Length, &Size, sizeof(Size)))
        return -14;
    if (Name == 4)
        State->Error = 0;
    return 0;
}

LONG
LxInetOperation(LX_FILE *File, ULONG Op, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E)
{
    INET_STATE *State = INET(File);
    INET_ADDRESS Address = {0};
    AFD_LISTEN_DATA Listen = {0};
    AFD_INFO Mode = {AFD_INFO_BLOCKING_MODE};
    AFD_DISCONNECT_INFO Disconnect = {0};
    LONG Result;

    if (State->Connecting)
        LxInetEvents(File, NULL, NULL, NULL);
    switch (Op)
    {
        case 2:
        case 3:
            Result = ReadAddress(&Address, (PVOID)B, C);
            if (Result)
                return Result;
            return Op == 2 ? Bind(File, &Address) : Connect(File, &Address);
        case 4:
            if (State->Type != LX_STREAM)
                return -95;
            if (State->Listening)
                return 0;
            if (State->Connected || State->Connecting)
                return -22;
            Result = AutoBind(File);
            if (Result)
                return Result;
            /* Wait-for-listen must never block across an FIONBIO change. */
            Mode.Information.Boolean = TRUE;
            Result = Control(File->Handle, IOCTL_AFD_SET_INFO, &Mode, sizeof(Mode), NULL, 0, NULL);
            if (Result)
                return Result;
            Listen.Backlog = max(1, min((ULONG)B, 4096));
            Result = Control(File->Handle, IOCTL_AFD_START_LISTEN, &Listen, sizeof(Listen), NULL, 0, NULL);
            State->Listening = !Result;
            return Result;
        case 5:
        case 18:
            return Accept(File, (PVOID)B, (PULONG)C, Op == 18 ? D : 0);
        case 6:
            Result = LocalAddress(File, &Address);
            return Result ? Result : WriteAddress(&Address, (PVOID)B, (PULONG)C);
        case 7:
            return State->Connected ? WriteAddress(&State->Peer, (PVOID)B, (PULONG)C) : -107;
        case 13:
            if (B > 2)
                return -22;
            if (!State->Connected)
                return -107;
            /* AFD treats SEND|RECV as an abort. Preserve a graceful FIN. */
            Disconnect.DisconnectType = B ? AFD_DISCONNECT_SEND : AFD_DISCONNECT_RECV;
            if (State->Type == LX_STREAM && (B ? !State->WriteClosed : !State->ReadClosed))
            {
                Result = Control(File->Handle, IOCTL_AFD_DISCONNECT, &Disconnect, sizeof(Disconnect), NULL, 0, NULL);
                if (Result)
                    return Result;
            }
            State->ReadClosed |= B != 1;
            State->WriteClosed |= B != 0;
            LxNotify();
            return 0;
        case 14:
        case 15:
            return Option(File, Op == 14, B, C, (PVOID)D, E);
        default:
            return -95;
    }
}

/* AFD stores a UDP default destination but queues every sender. Serialize
 * peeking and discarding a foreign packet with other connected readers.
 * Only issue immediate requests here, then release the lock before waiting. */
static LONG
ReceiveDatagram(LX_FILE *File, AFD_RECV_INFO_UDP *Receive, INET_ADDRESS *Address, PULONG_PTR Bytes)
{
    INET_STATE *State = INET(File);
    ULONG Flags = Receive->TdiFlags, Count;
    LONG Result = -11;

    if (!State->Connected)
        return Control(File->Handle, IOCTL_AFD_RECV_DATAGRAM, Receive, sizeof(*Receive), NULL, 0, Bytes);
    LxIpcLock();
    for (Count = 0; Count < 32; ++Count)
    {
        *Receive->AddressLength = sizeof(*Address);
        Result = Control(File->Handle, IOCTL_AFD_RECV_DATAGRAM, Receive, sizeof(*Receive), NULL, 0, Bytes);
        if (Result || (Address->Address == State->Peer.Address && Address->Port == State->Peer.Port))
            break;
        if (Flags & TDI_RECEIVE_PEEK)
        {
            Receive->TdiFlags &= ~TDI_RECEIVE_PEEK;
            Result = Control(File->Handle, IOCTL_AFD_RECV_DATAGRAM, Receive, sizeof(*Receive), NULL, 0, Bytes);
            Receive->TdiFlags = Flags;
            if (Result)
                break;
        }
        Result = -11;
    }
    LxIpcUnlock();
    return Result;
}

LONG
LxInetMessage(LX_FILE *File, LX_MESSAGE *Message, ULONG Flags, BOOLEAN Write, PUCHAR Data, ULONG Size)
{
    INET_STATE *State = INET(File);
    INET_ADDRESS Address = State->Peer;
    AFD_WSABUF Buffer = {Size, (PCHAR)Data};
    AFD_SEND_INFO Send = {&Buffer, 1, AFD_IMMEDIATE, 0};
    AFD_RECV_INFO_UDP Receive = {&Buffer, 1, AFD_IMMEDIATE, TDI_RECEIVE_NORMAL};
    AFD_SEND_INFO_UDP Datagram = {&Buffer, 1, AFD_IMMEDIATE};
    TA_IP_ADDRESS Target;
    INT Length = sizeof(Address);
    BOOLEAN Udp = State->Type == LX_DGRAM;
    ULONG_PTR Bytes;
    LONG Result;

    if (Write && State->WriteClosed)
        return -32;
    if (!Write && State->ReadClosed)
        return 0;
    if (Flags & 1)
        return -95;
    if (!Write && (Flags & 0x2000))
        return -11;
    if (!Udp)
    {
        if (State->Connecting)
            LxInetEvents(File, NULL, NULL, NULL);
        if (!State->Connected)
            return State->Connecting ? -11 : Write ? -32 : -107;
        if (!Size)
            return 0;
        Buffer.len = min(Size, Write ? State->SendSize : State->RecvSize);
    }
    else
    {
        if (Write)
        {
            if (Size > 65507)
                return -90;
            if (Message->Name)
            {
                Result = ReadAddress(&Address, Message->Name, Message->NameLength);
                if (Result)
                    return Result;
            }
            else if (!State->Connected)
                return -89;
            TransportAddress((PTRANSPORT_ADDRESS)&Target, &Address);
            Datagram.TdiConnection.RemoteAddress = &Target;
            Datagram.TdiConnection.RemoteAddressLength = sizeof(Target);
        }
        Result = AutoBind(File);
        if (Result)
            return Result;
        if (!Write)
        {
            Receive.Address = &Address;
            Receive.AddressLength = &Length;
            /* AFD discards excess data on a short read. Receive the complete
             * datagram so MSG_TRUNC can report its original length. */
            if (Size < 65535)
            {
                Buffer.len = 65535;
                Buffer.buf = RtlAllocateHeap(RtlGetProcessHeap(), 0, Buffer.len);
                if (!Buffer.buf)
                    return -12;
            }
        }
    }
    if (Flags & LX_PEEK)
        Receive.TdiFlags |= TDI_RECEIVE_PEEK;
    for (;;)
    {
        if (Write && Udp)
            Result = Control(File->Handle, IOCTL_AFD_SEND_DATAGRAM, &Datagram, sizeof(Datagram), NULL, 0, &Bytes);
        else if (Write)
            Result = Control(File->Handle, IOCTL_AFD_SEND, &Send, sizeof(Send), NULL, 0, &Bytes);
        else if (Udp)
            Result = ReceiveDatagram(File, &Receive, &Address, &Bytes);
        else
            Result = Control(File->Handle, IOCTL_AFD_RECV, &Receive, sizeof(AFD_RECV_INFO), NULL, 0, &Bytes);
        if (Result != -11)
            break;
        Result = Retry(File, Flags);
        if (Result)
            break;
    }
    if (Buffer.buf != (PCHAR)Data)
    {
        if (!Result)
            RtlCopyMemory(Data, Buffer.buf, min(Bytes, Size));
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer.buf);
    }
    if (Result)
        return Result;
    if (!Write)
    {
        Message->Flags = Bytes > Size ? LX_TRUNC : 0;
        Message->ControlLength = 0;
        if (Message->Name)
        {
            if (FileCopyOut(Message->Name, &Address, min(Message->NameLength, sizeof(Address))))
                return -14;
            Message->NameLength = sizeof(Address);
        }
        if (!(Flags & LX_PEEK))
        {
            LxIpcLock();
            State->Events &= ~(LX_POLLIN | LX_POLLRDNORM);
            LxIpcUnlock();
        }
    }
    return (Flags & LX_TRUNC) ? Bytes : min(Bytes, Size);
}

typedef struct
{
    ULONG Length;
    USHORT Type, Flags;
    ULONG Sequence, Port;
} LX_NETLINK_HEADER;

typedef struct
{
    UCHAR Family, Prefix, Flags, Scope;
    ULONG Index;
} LX_ADDRESS_INFO;

typedef struct
{
    UCHAR Family, Pad;
    USHORT Type;
    ULONG Index, Flags, Change;
} LX_LINK_INFO;

typedef struct
{
    UCHAR Family, Prefix, SourcePrefix, Tos;
    UCHAR Table, Protocol, Scope, Type;
    ULONG Flags;
} LX_ROUTE_INFO;

/* Layout of the TCP/IP driver's IPROUTE_ENTRY. */
typedef struct
{
    ULONG Destination, Index, Metric[4], Gateway, Type, Protocol, Age, Mask, Metric5, Info;
} LX_IP_ROUTE;

static UCHAR
PrefixLength(ULONG Mask)
{
    UCHAR Prefix = 0;
    while (Mask)
    {
        Mask &= Mask - 1;
        ++Prefix;
    }
    return Prefix;
}

static VOID
RouteAttribute(LX_NETLINK_HEADER *Header, USHORT Type, PVOID Data, ULONG Length)
{
    PUSHORT Attribute = (PUSHORT)((PUCHAR)Header + Header->Length);
    Attribute[0] = Length + 4;
    Attribute[1] = Type;
    RtlCopyMemory(Attribute + 2, Data, Length);
    Header->Length += ALIGN_UP_BY(Length + 4, 4);
}

static LONG
RouteError(LX_NETLINK_HEADER *Request, ULONG Port, PUCHAR Output, LONG Error)
{
    LX_NETLINK_HEADER *Reply = (LX_NETLINK_HEADER *)Output;

    Reply->Length = 2 * sizeof(*Reply) + sizeof(Error);
    Reply->Type = 2; /* NLMSG_ERROR */
    Reply->Flags = 0x100; /* NLM_F_CAPPED */
    Reply->Sequence = Request->Sequence;
    Reply->Port = Port;
    RtlCopyMemory(Reply + 1, &Error, sizeof(Error));
    RtlCopyMemory(Output + sizeof(*Reply) + sizeof(Error), Request, sizeof(*Request));
    return Reply->Length;
}

static ULONG
RouteMessage(LX_NETLINK_HEADER *Reply, ULONG Sequence, ULONG Port, LX_IP_ROUTE *Route,
             IPAddrEntry *Entry, PULONG Destination)
{
    LX_ROUTE_INFO *Info = (LX_ROUTE_INFO *)(Reply + 1);
    BOOLEAN Direct = !Route->Gateway || Route->Gateway == Entry->iae_addr;

    RtlZeroMemory(Reply, sizeof(*Reply) + sizeof(*Info));
    Reply->Length = sizeof(*Reply) + sizeof(*Info);
    Reply->Type = 24; /* RTM_NEWROUTE */
    Reply->Flags = Destination ? 0 : 2;
    Reply->Sequence = Sequence;
    Reply->Port = Port;
    Info->Family = LX_INET;
    Info->Prefix = Destination ? 32 : PrefixLength(Route->Mask);
    Info->Table = 254; /* RT_TABLE_MAIN */
    Info->Scope = Direct ? 253 : 0;
    Info->Type = 1; /* RTN_UNICAST */
    if (Destination || Route->Mask)
        RouteAttribute(Reply, 1, Destination ? Destination : &Route->Destination, 4);
    RouteAttribute(Reply, 4, &Entry->iae_index, 4);
    if (!Direct)
        RouteAttribute(Reply, 5, &Route->Gateway, 4);
    RouteAttribute(Reply, 6, &Route->Metric[0], 4);
    RouteAttribute(Reply, 7, &Entry->iae_addr, 4);
    return Reply->Length;
}

/* Translate the same IP address and interface tables used by IP Helper.
 * The netlink port identifies the recipient, not necessarily its PID. */
LONG
LxRouteDump(PVOID Data, ULONG Length, ULONG Port, PUCHAR Output, ULONG Capacity)
{
    LX_NETLINK_HEADER *Request = Data, *Reply;
    ULONG Used = 0, i, Count;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\Ip");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE Tcp;
    TCP_REQUEST_QUERY_INFORMATION_EX Query = {0};
    TDIEntityID *Entities;
    ULONG_PTR Bytes;
    LONG Result;
    NTSTATUS Status;
    BOOLEAN Links, Routes;
    LX_IP_ROUTE *Table = NULL, Selected, *Best = NULL;
    IPAddrEntry Source = {0};
    ULONG Destination = 0, Interface = 0;
    BOOLEAN Lookup;

    if (Capacity < 128 || Length < sizeof(*Request) + 1 || Request->Length < sizeof(*Request) + 1 || Request->Length > Length)
        return -22;
    Links = Request->Type == 18;
    Routes = Request->Type == 26;
    Lookup = Routes && (Request->Flags & 0x301) == 1;
    if (Lookup)
    {
        ULONG Offset = sizeof(*Request) + sizeof(LX_ROUTE_INFO);
        if (Request->Length < Offset)
            return -22;
        if (*(PUCHAR)(Request + 1) != LX_INET)
            return RouteError(Request, Port, Output, -101);
        while (Offset < Request->Length)
        {
            PUSHORT Attribute = (PUSHORT)((PUCHAR)Request + Offset);
            if (Request->Length - Offset < 4 || Attribute[0] < 4 || Attribute[0] > Request->Length - Offset)
                return -22;
            if (Attribute[1] == 1 || Attribute[1] == 4)
            {
                if (Attribute[0] != 8)
                    return -22;
                RtlCopyMemory(Attribute[1] == 1 ? &Destination : &Interface, Attribute + 2, 4);
            }
            Offset += ALIGN_UP_BY((ULONG)Attribute[0], 4);
        }
    }
    else if ((!Links && !Routes && Request->Type != 22) || (Request->Flags & 0x301) != 0x301)
        return -95;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateFile(&Tcp, GENERIC_EXECUTE, &Attributes, &Io, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF, 0, NULL, 0);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Entities = RtlAllocateHeap(RtlGetProcessHeap(), 0, MAX_TDI_ENTITIES * sizeof(*Entities));
    if (!Entities)
    {
        NtClose(Tcp);
        return -12;
    }
    Query.ID.toi_class = INFO_CLASS_GENERIC;
    Query.ID.toi_type = INFO_TYPE_PROVIDER;
    Query.ID.toi_id = ENTITY_LIST_ID;
    Query.ID.toi_entity.tei_entity = GENERIC_ENTITY;
    Result = Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), Entities,
                     MAX_TDI_ENTITIES * sizeof(*Entities), &Bytes);
    if (Result)
        goto Done;
    Count = min(MAX_TDI_ENTITIES, Bytes / sizeof(*Entities));
    Query.ID.toi_class = INFO_CLASS_PROTOCOL;
    Query.ID.toi_id = Links ? IF_MIB_STATS_ID : IP_MIB_ADDRTABLE_ENTRY_ID;
    if (Routes)
    {
        Table = RtlAllocateHeap(RtlGetProcessHeap(), 0, Capacity);
        if (!Table)
        {
            Result = -12;
            goto Done;
        }
    }
    for (i = 0; i < Count; ++i)
    {
        CHAR Label[16];
        ULONG Index;
        BOOLEAN Loop;
        if (Links ? Entities[i].tei_entity != IF_ENTITY :
            (Entities[i].tei_entity != CL_NL_ENTITY && Entities[i].tei_entity != CO_NL_ENTITY))
            continue;
        if (Capacity - Used < 128)
        {
            Result = -105;
            goto Done;
        }
        Query.ID.toi_entity = Entities[i];
        Reply = (LX_NETLINK_HEADER *)(Output + Used);
        RtlZeroMemory(Reply, 128);
        Reply->Type = Links ? 16 : 20;
        Reply->Flags = 2;
        Reply->Sequence = Request->Sequence;
        Reply->Port = Port;
        if (Links)
        {
            ULONG Storage[128];
            IFEntry *Entry = (IFEntry *)Storage;
            LX_LINK_INFO *Info = (LX_LINK_INFO *)(Reply + 1);
            if (Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), Entry, sizeof(Storage), &Bytes) ||
                Bytes < FIELD_OFFSET(IFEntry, if_descr))
                continue;
            Index = Entry->if_index;
            Loop = Entry->if_type == 24;
            Info->Type = Loop ? 772 : 1;
            Info->Index = Index;
            Info->Flags = (Loop ? 8 : 0x1002) | (Entry->if_adminstatus == 1 ? 1 : 0) |
                          (Entry->if_operstatus >= 4 ? 0x10040 : 0);
            Reply->Length = sizeof(*Reply) + sizeof(*Info);
            RouteAttribute(Reply, 4, &Entry->if_mtu, 4);
            RouteAttribute(Reply, 1, Entry->if_physaddr, min(Entry->if_physaddrlen, sizeof(Entry->if_physaddr)));
        }
        else
        {
            IPAddrEntry Entry;
            LX_ADDRESS_INFO *Info = (LX_ADDRESS_INFO *)(Reply + 1);
            UCHAR Family = *(PUCHAR)(Request + 1);
            if (Family && Family != LX_INET)
                continue;
            if (Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), &Entry, sizeof(Entry), &Bytes) ||
                Bytes != sizeof(Entry) || !Entry.iae_addr)
                continue;
            if (Routes)
            {
                ULONG j;
                Query.ID.toi_id = IP_MIB_ARPTABLE_ENTRY_ID;
                Result = Control(Tcp, IOCTL_TCP_QUERY_INFORMATION_EX, &Query, sizeof(Query), Table, Capacity, &Bytes);
                Query.ID.toi_id = IP_MIB_ADDRTABLE_ENTRY_ID;
                if (Result)
                    goto Done;
                for (j = 0; j < Bytes / sizeof(*Table); ++j)
                {
                    LX_IP_ROUTE *Route = &Table[j];
                    if (Lookup)
                    {
                        if ((Interface && Interface != Entry.iae_index) ||
                            (Destination & Route->Mask) != Route->Destination)
                            continue;
                        if (!Best || PrefixLength(Route->Mask) > PrefixLength(Best->Mask) ||
                            (Route->Mask == Best->Mask && Route->Metric[0] < Best->Metric[0]))
                        {
                            Best = &Selected;
                            *Best = *Route;
                            Source = Entry;
                        }
                        continue;
                    }
                    if (Capacity - Used < 80)
                    {
                        Result = -105;
                        goto Done;
                    }
                    Reply = (LX_NETLINK_HEADER *)(Output + Used);
                    Used += RouteMessage(Reply, Request->Sequence, Port, Route, &Entry, NULL);
                }
                continue;
            }
            Index = Entry.iae_index;
            Loop = (Entry.iae_addr & 255) == 127;
            Info->Family = LX_INET;
            Info->Index = Index;
            Info->Scope = Loop ? 254 : 0;
            Info->Flags = 0x80;
            Info->Prefix = PrefixLength(Entry.iae_mask);
            Reply->Length = sizeof(*Reply) + sizeof(*Info);
            RouteAttribute(Reply, 1, &Entry.iae_addr, 4);
            RouteAttribute(Reply, 2, &Entry.iae_addr, 4);
            if (!Loop)
                RouteAttribute(Reply, 4, &Entry.iae_bcastaddr, 4);
        }
        _snprintf(Label, sizeof(Label), Loop ? "lo" : "eth%lu", Index);
        RouteAttribute(Reply, 3, Label, strlen(Label) + 1);
        Used += Reply->Length;
    }
    if (Lookup)
    {
        Result = Best ? (LONG)RouteMessage((LX_NETLINK_HEADER *)Output, Request->Sequence, Port,
                                          Best, &Source, &Destination) : RouteError(Request, Port, Output, -101);
        goto Done;
    }
    Reply = (LX_NETLINK_HEADER *)(Output + Used);
    Reply->Length = sizeof(*Reply);
    Reply->Type = 3;
    Reply->Flags = 2;
    Reply->Sequence = Request->Sequence;
    Reply->Port = Port;
    Result = Used + sizeof(*Reply);
Done:
    if (Table)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Table);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Entities);
    NtClose(Tcp);
    return Result;
}
